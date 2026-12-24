/*
 * The app's data as a file on the phone and back (data.md 7.3, format 2): the way to move it to
 * another device or over a new installation on devices without a second copy that survives one (Fire TV).
 *
 * GET  /api/backup  {"format":2,"platform":"fire_tv","state":{"row_order":"...","last_channel":"...","custom_skins":[...]},
 *                    "live_history":[...],"favorites":[...],"clips_seen":[...],"vod":[...],"watch_sessions":[...]}.
 *                    The page writes its settings export beside it (app.js): one file, which older versions read too.
 * POST /api/backup  any of these members -> {"ok":true,"taken":n}. The page sends a long list in pieces below the body
 *                    limit; every piece is merged (store_import_json), so nothing on the device is lost by a restore.
 * Never in it: the sign-in, the Home Assistant connection, the paired phones (priv/).
 * Both need a real pairing, also with the PIN off (HTTP_AUTH, like the log): what was watched is nobody else's business.
 * "Allow settings from the browser" off -> 403 {"error":"disabled"}. The work runs on the main thread (store.h); a year of
 * statistics is one save of watch_stats.json.
 */
#include "app.h"
#include "httpd.h"
#include "jw.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "settings_model.h"
#include "sj.h"
#include "store.h"
#include "theme.h"

#include <stdlib.h>
#include <string.h>

int  sapi_allowed(void);                                                                     /* settings_api.c */
int  sapi_read_body(const HttpReq *r, int *status, const char **err, Sj **body);
void dapi_write_value(JsonW *w, const Sj *v);                                                /* design_api.c */

/* this file, also used by the tests */
void api_backup_export(void *json_w);
int  api_backup_import(const Sj *root);

#define SKINS_MAX 10             /* CustomSkins.MAX */

/* main thread */
void api_backup_export(void *json_w)
{
    static const char *const PLATFORMS[] = { "pc", "webos", "android_tv", "fire_tv", "windows" };   /* SD_* */
    JsonW *w = json_w;
    jw_obj(w);
    jw_kint(w, "format", 2);
    jw_kstr(w, "platform", PLATFORMS[sm_device()]);
    jw_key(w, "state");
    jw_obj(w);
    jw_kstr(w, "row_order", pref_str(PREF_pref_row_order));
    jw_kstr(w, "last_channel", pref_str(PREF_pref_start_last_login));
    Sj *skins = sj_parse(pref_str(PREF_pref_custom_skins));
    if (skins && skins->type == SJ_ARR) { jw_key(w, "custom_skins"); dapi_write_value(w, skins); }
    sj_free(skins);
    jw_end(w);
    store_export_json(w, 0);
    jw_end(w);
}

/* only these characters and at most max of them */
static int plain(const char *s, const char *more, size_t max)
{
    size_t n = 0;
    for (; s[n]; n++)
        if (!((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= '0' && s[n] <= '9') || strchr(more, s[n]))) return 0;
    return n > 0 && n <= max;
}

/* the own skins that are not here yet, as long as there is room */
static int import_skins(const Sj *arr)
{
    Sj *own = sj_parse(pref_str(PREF_pref_custom_skins));
    JsonW w;
    int n = 0, taken = 0;
    if (own && own->type != SJ_ARR) { sj_free(own); own = NULL; }
    jw_init(&w, 0);
    jw_arr(&w);
    for (const Sj *e = own ? own->child : NULL; e; e = e->next, n++) dapi_write_value(&w, e);
    for (const Sj *e = arr->child; e && n < SKINS_MAX; e = e->next) {
        const char *id = e->type == SJ_OBJ ? sj_str(e, "id") : "";
        int there = 0;
        for (const Sj *o = own ? own->child : NULL; o; o = o->next) there |= o->type == SJ_OBJ && !strcmp(sj_str(o, "id"), id);
        if (there || !plain(id, "_", 40)) continue;
        dapi_write_value(&w, e);
        n++, taken++;
    }
    jw_end(&w);
    if (taken && !w.oom && custom_skins_valid(jw_cstr(&w), NULL, 0)) pref_set_str(PREF_pref_custom_skins, jw_cstr(&w));
    else taken = 0;
    jw_free(&w);
    sj_free(own);
    return taken;
}

/* main thread; how many entries were new or newer */
int api_backup_import(const Sj *root)
{
    char report[160];
    const Sj *st = sj_get(root, "state"), *skins = st && st->type == SJ_OBJ ? sj_get(st, "custom_skins") : NULL;
    if (skins && skins->type == SJ_ARR) import_skins(skins);
    if (st && st->type == SJ_OBJ) {
        const char *order = sj_str(st, "row_order"), *last = sj_str(st, "last_channel");
        if (plain(order, "_,", 600)) pref_set_str(PREF_pref_row_order, order);
        if (plain(last, "_", 25) && !*pref_str(PREF_pref_start_last_login)) pref_set_str(PREF_pref_start_last_login, last);
    }
    int taken = store_import_json(root, 0, report, sizeof report);
    if (report[0]) LOGI("backup", "taken from the file: %s", report);
    return taken;
}

typedef struct { JsonW w; Sj *root; int taken; } Call;

static void on_main(void *ud)
{
    Call *c = ud;
    if (c->root) c->taken = api_backup_import(c->root);
    else api_backup_export(&c->w);
}

REGISTER_HTTP("*", "/api/backup", api_backup, HTTP_AUTH);
int api_backup(const struct HttpReq *req_, struct HttpResp *resp_)
{
    int status = 0, get = !strcmp(req_->method, "GET");
    const char *err = NULL;
    Sj *body = NULL;
    if (!sapi_allowed()) { http_err(resp_, 403, "disabled"); return HTTP_DONE; }
    if (!get && strcmp(req_->method, "POST")) { http_err(resp_, 405, "method"); return HTTP_DONE; }
    if (!get && sapi_read_body(req_, &status, &err, &body)) { http_err(resp_, status, err); return HTTP_DONE; }
    Call *c = calloc(1, sizeof *c);
    if (!c) { sj_free(body); http_err(resp_, 500, "memory"); return HTTP_DONE; }
    c->root = body;
    jw_init(&c->w, 0);
    /* on a timeout c stays: the main thread may be in the middle of it */
    if (app_call_sync(on_main, c, 10000) != 0) { http_err(resp_, 503, "timeout"); return HTTP_DONE; }
    if (c->w.oom) { jw_free(&c->w); http_err(resp_, 500, "memory"); }
    else {
        if (get) LOGI("backup", "file for the phone: %zu bytes", c->w.len);
        else {
            jw_obj(&c->w);
            jw_kbool(&c->w, "ok", 1);
            jw_kint(&c->w, "taken", c->taken);
            jw_end(&c->w);
        }
        http_json(resp_, 200, &c->w);
    }
    sj_free(body);
    free(c);
    return HTTP_DONE;
}
