/*
 * Companion routes of the remembered devices and the update tab, and the "Forget all devices" action (P30;
 * companion.md 4 rows 17, 18, 20-22, 10 companion-15; Android CompanionServer.devicesApi/update, UpdateApi.kt,
 * SettingsActions "pref_companion_disconnect", Companion.disconnectAll).
 *
 * - GET /api/devices: {"remember":bool,"current"?:"<id>","devices":[{id,name,paired,seen}]} (last seen first, from
 *   pairing.c); "Allow settings from the browser" off -> 403 {"error":"disabled"}. "current" is the asking device
 *   (a remembered one; a QR/PIN session is no device). The store always exists here, so Android's
 *   {"devices":[]} without a store cannot happen.
 * - POST /api/devices/remove {"id":"..."}: settings guard first, then non-POST or a foreign Origin -> 400
 *   {"error":"method"}; id = Gson asString of any primitive (not format-checked); {"ok":bool}. pair_forget restarts
 *   the server 500 ms later (Companion.restart).
 * - /api/update: UpdateApi.info. The private edition (UPDATE_CHECK and UPDATE_INSTALL false): status "unsupported",
 *   edition "private". The public edition: update.c's state (edition "public", check_supported, status
 *   available/current/unknown, latest; no install). /api/update/check and /install: non-POST 400
 *   "method", foreign Origin 403 "origin", settings off 403 "disabled", then the info; check starts update.c's check
 *   in the public edition; install records Android's fail("disabled") (phase "error", message "disabled"), which then
 *   stays for the process like Android's @Volatile fields.
 *   "android" carries the OS line the page labels "Android" (app.js 2102): "webOS <release>" on the TV, "PC" on the
 *   PC (a neutral field needs app.js in both apps: proposal in P30.md).
 * - REGISTER_ACTION pref_companion_disconnect: pair_forget(NULL) (sessions, devices, restart) and Android's hint.
 */
#include "app.h"
#include "httpd.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "strings_ids.h"
#include "tr.h"
#include "update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void err(HttpResp *o, int code, const char *e) { http_err(o, code, e); }

static int is_post(const HttpReq *r) { return r->method && !strcmp(r->method, "POST"); }

/* Gson JsonElement.getAsString on a member: a string as is, a number as its text, a bool as true/false; NULL for a
 * missing member, null, an object or an array (Android: an exception, caught -> null) */
const char *api_gson_str(const Sj *v, char *buf, size_t n)
{
    if (!v) return NULL;
    switch (v->type) {
    case SJ_STR: return v->str ? v->str : "";
    case SJ_NUM: snprintf(buf, n, "%s", v->str ? v->str : "0"); return buf;
    case SJ_BOOL: return v->num != 0 ? "true" : "false";
    case SJ_ARR:
        /* Gson: a one-element array answers for its element */
        if (sj_len(v) == 1) return api_gson_str(sj_at(v, 0), buf, n);
        return NULL;
    default: return NULL;
    }
}

static Sj *parse_body(const HttpReq *r)
{
    if (!r->body) return NULL;
    Sj *b = sj_parse_n(r->body, r->body_len);
    if (b && b->type != SJ_OBJ) { sj_free(b); b = NULL; }
    return b;
}

/* ---- /api/devices ---- */

static int is_device_id(const char *s)
{
    if (!s || strlen(s) != 12) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

REGISTER_HTTP("*", "/api/devices", api_devices, 0);
int api_devices(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (!pref_bool(PREF_pref_companion_settings)) { err(resp_, 403, "disabled"); return HTTP_DONE; }
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kbool(&w, "remember", pref_bool(PREF_pref_companion_remember));
    if (is_device_id(req_->device_id)) jw_kstr(&w, "current", req_->device_id);
    jw_key(&w, "devices");
    /* without the PIN rule any phone in the LAN gets here: names and ids only for a paired one */
    if (req_->device_id[0]) pair_devices(&w);
    else { jw_arr(&w); jw_end(&w); }
    jw_end(&w);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}

REGISTER_HTTP("*", "/api/devices/remove", api_devices_remove, HTTP_AUTH);
int api_devices_remove(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (!pref_bool(PREF_pref_companion_settings)) { err(resp_, 403, "disabled"); return HTTP_DONE; }
    if (!is_post(req_) || !http_same_origin(req_)) { err(resp_, 400, "method"); return HTTP_DONE; }
    Sj *b = parse_body(req_);
    char nb[64];
    const char *id = b ? api_gson_str(sj_get(b, "id"), nb, sizeof nb) : NULL;
    int ok = id != NULL && pair_forget(id) > 0;
    sj_free(b);
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kbool(&w, "ok", ok);
    jw_end(&w);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}

/* ---- /api/update (UpdateApi.info; the public edition's state comes from update.c) ---- */

static volatile int install_failed;   /* UpdateApi.fail("disabled") happened */

static void os_line(char *out, size_t n)
{
#ifdef SHRUG_WINDOWS
    snprintf(out, n, "Windows");     /* */
    return;
#endif
    if (!app_is_tv()) { snprintf(out, n, "PC"); return; }
    snprintf(out, n, "webOS");
    FILE *f = fopen("/var/run/nyx/os_info.json", "rb");
    if (!f) return;
    char buf[4096];
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = 0;
    Sj *j = sj_parse(buf);
    const char *rel = j ? sj_str(j, "webos_release") : "";
    if (*rel) snprintf(out, n, "webOS %s", rel);
    sj_free(j);
}

void api_update_json(JsonW *w, int failed, const char *version, const char *device, const char *os)
{
    jw_obj(w);
    jw_kstr(w, "version", version);
    jw_kstr(w, "edition", "private");
    jw_kstr(w, "device", device);
    jw_kstr(w, "android", os);
    jw_kbool(w, "check_supported", 0);
    jw_kbool(w, "check_enabled", 0);
    jw_kbool(w, "install_supported", 0);
    jw_kbool(w, "install_enabled", 0);
    jw_kbool(w, "may_install", 0);
    jw_kint(w, "last_check", 0);
    jw_kbool(w, "checking", 0);
    jw_kstr(w, "status", "unsupported");
    jw_key(w, "install");
    jw_obj(w);
    jw_kstr(w, "phase", failed ? "error" : "");
    jw_kint(w, "percent", 0);
    jw_kstr(w, "message", failed ? "disabled" : "");
    jw_end(w);
    jw_end(w);
}

static void update_info(HttpResp *o)
{
    char os[96];
    os_line(os, sizeof os);
    JsonW w;
    jw_init(&w, 0);
    /* Build.MODEL: the same device name as the log tab (log.c) */
#ifdef SHRUG_WINDOWS
    const char *device = "Windows";
#else
    const char *device = app_is_tv() ? "webOS" : "PC";
#endif
    if (update_supported())
        update_write_json(&w, install_failed, app_version(), device, os);
    else
        api_update_json(&w, install_failed, app_version(), device, os);
    http_json(o, 200, &w);
}

REGISTER_HTTP("*", "/api/update", api_update, 0);
int api_update(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    update_info(resp_);
    return HTTP_DONE;
}

static int update_guard(const HttpReq *r, HttpResp *o)
{
    if (!is_post(r)) { err(o, 400, "method"); return 1; }
    if (!http_same_origin(r)) { err(o, 403, "origin"); return 1; }
    if (!pref_bool(PREF_pref_companion_settings)) { err(o, 403, "disabled"); return 1; }
    return 0;
}

REGISTER_HTTP("*", "/api/update/check", api_update_check, 0);
int api_update_check(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (update_guard(req_, resp_)) return HTTP_DONE;
    update_check_now(0);                /* private edition: nothing starts, "checking" stays false */
    update_info(resp_);
    return HTTP_DONE;
}

REGISTER_HTTP("*", "/api/update/install", api_update_install, 0);
int api_update_install(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (update_guard(req_, resp_)) return HTTP_DONE;
    install_failed = 1;                 /* !installAllowed -> fail("disabled") */
    update_info(resp_);
    return HTTP_DONE;
}

/* ---- settings action "Forget all devices" ---- */

REGISTER_ACTION("pref_companion_disconnect", api_action_disconnect);
int api_action_disconnect(const char *akey_, char *msg_, size_t msg_n_)
{
    (void)akey_;
    pair_forget(NULL);
    snprintf(msg_, msg_n_, "%s", tr(S_settings_companion_disconnect));
    return 1;
}
