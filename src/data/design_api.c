/* The companion's own-skin API (P14): POST /api/design, ported 1:1 from SettingsApi.design and the /api/design branch
 * of CompanionServer.settings (companion.md 4.4, data.md 4). The skins themselves are P08's (skins.c, CustomSkins.kt):
 * this file only routes the ops, reads the body like Gson and applies Android's limits:
 *   save {name}   -> {"ok":true} | {"ok":false,"error":"full"|"name"}
 *   delete {id}   -> {"ok":bool}
 *   pick {id}     -> {"ok":bool} (a built-in or own skin; clears the overrides)
 *   import {json} -> {"ok":true,"name":...} | {"ok":false,"error":"full"|"format"} (the file text <= 20 000 UTF-16
 *                    units; read like Gson's JsonParser.parseString, lenient, decision (c) of 2026-12-01)
 *   export {name} -> {"ok":true,"json":"<the design file>"}
 *   anything else -> {"ok":false,"error":"op"}
 * Threads: the route runs on the httpd thread, the ops on the main thread (app_call_sync). */
#include "theme.h"
#include "prefs.h"
#include "app.h"
#include "reg.h"
#include "jw.h"
#include "sj.h"
#include "httpd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* settings_api.c (package-internal) */
Sj  *sapi_gson_parse(const char *text, size_t n);
long sapi_utf16_len(const char *utf8);
int  sapi_gson_str(const Sj *v, const char **out);
int  sapi_is_primitive(const Sj *v);
int  sapi_allowed(void);
int  sapi_read_body(const HttpReq *r, int *status, const char **err, Sj **body);

/* this file, also used by the tests */
void dapi_design(const Sj *body, JsonW *w);
int  dapi_handle(const HttpReq *r, JsonW *out);
char *dapi_normalise(const char *text);
void dapi_write_value(JsonW *w, const Sj *v);      /* also api_backup.c */

#define CUSTOM_MAX 10            /* CustomSkins.MAX */
#define IMPORT_MAX_UNITS 20000

void dapi_write_value(JsonW *w, const Sj *v)
{
    switch (v->type) {
    case SJ_NULL: jw_null(w); break;
    case SJ_BOOL: jw_bool(w, v->num != 0); break;
    case SJ_NUM: jw_raw(w, v->str ? v->str : "0"); break;
    case SJ_STR: jw_str(w, v->str ? v->str : ""); break;
    case SJ_ARR:
        jw_arr(w);
        for (const Sj *c = v->child; c; c = c->next) dapi_write_value(w, c);
        jw_end(w);
        break;
    case SJ_OBJ:
        jw_obj(w);
        for (const Sj *c = v->child; c; c = c->next) { jw_key(w, c->key ? c->key : ""); dapi_write_value(w, c); }
        jw_end(w);
        break;
    }
}

/* The design file as Gson reads it (lenient syntax, last duplicate key wins at the first one's place, numbers with
 * their source text), written back as strict compact JSON for skins.c's reader. NULL = Gson would throw. */
char *dapi_normalise(const char *text)
{
    Sj *v = sapi_gson_parse(text, strlen(text));
    if (!v) return NULL;
    JsonW w;
    jw_init(&w, 0);
    dapi_write_value(&w, v);
    sj_free(v);
    return jw_take(&w, NULL);
}

static const char *prim_str(const Sj *body, const char *key, const char *def)   /* get(k)?.takeIf{primitive}?.asString */
{
    const char *s;
    Sj *v = sj_get(body, key);
    return sapi_is_primitive(v) && !sapi_gson_str(v, &s) ? s : def;
}

/* SettingsApi.design; main thread */
void dapi_design(const Sj *body, JsonW *w)
{
    const char *op = prim_str(body, "op", NULL);
    jw_obj(w);
    if (op && !strcmp(op, "save")) {
        char id[48];
        int rc = custom_skin_save(NULL, prim_str(body, "name", ""), id, sizeof id);
        jw_kbool(w, "ok", rc == 0);
        if (rc) jw_kstr(w, "error", theme_custom_count() >= CUSTOM_MAX ? "full" : "name");
    } else if (op && !strcmp(op, "delete")) {
        jw_kbool(w, "ok", custom_skin_delete(prim_str(body, "id", "")) == 0);
    } else if (op && !strcmp(op, "pick")) {
        const char *id = prim_str(body, "id", "");
        int known = 0;
        for (int i = 0; i < theme_skin_count() && !known; i++) known = !strcmp(theme_skin(i)->id, id);
        for (int i = 0; i < theme_custom_count() && !known; i++) known = !strcmp(theme_custom(i)->id, id);
        if (known) theme_pick_skin(id);
        jw_kbool(w, "ok", known);
    } else if (op && !strcmp(op, "import")) {
        const char *text = prim_str(body, "json", "");
        int full = theme_custom_count() >= CUSTOM_MAX;
        char name[128] = "";
        int rc = -1;
        if (!full && sapi_utf16_len(text) <= IMPORT_MAX_UNITS) {
            char *norm = dapi_normalise(text);
            rc = norm ? custom_skin_import(norm, name, sizeof name) : -1;
            free(norm);
        }
        jw_kbool(w, "ok", rc == 0);
        if (rc == 0) jw_kstr(w, "name", name);
        else jw_kstr(w, "error", full || rc == -2 ? "full" : "format");
    } else if (op && !strcmp(op, "export")) {
        char *json = custom_skin_export(prim_str(body, "name", "ShrugTV"));
        jw_kbool(w, "ok", 1);
        jw_kstr(w, "json", json ? json : "");
        free(json);
    } else {
        jw_kbool(w, "ok", 0);
        jw_kstr(w, "error", "op");
    }
    jw_end(w);
}

typedef struct { const Sj *body; JsonW *out; } DCall;

static void on_main(void *ud) { DCall *c = ud; dapi_design(c->body, c->out); }

static int err_json(JsonW *w, int status, const char *e)
{
    jw_obj(w);
    jw_kstr(w, "error", e);
    jw_end(w);
    return status;
}

/* CompanionServer.settings for /api/design: disabled -> method -> origin -> size -> bad json -> the op */
int dapi_handle(const HttpReq *r, JsonW *out)
{
    if (!sapi_allowed()) return err_json(out, 403, "disabled");
    if (strcmp(r->method, "POST")) return err_json(out, 405, "method");
    int status = 0;
    const char *err = NULL;
    Sj *body = NULL;
    if (sapi_read_body(r, &status, &err, &body)) return err_json(out, status, err);
    DCall c = { body, out };
    int rc = app_is_main_thread() ? (on_main(&c), 0) : app_call_sync(on_main, &c, 10000);
    sj_free(body);
    if (rc) { jw_free(out); jw_init(out, 0); return err_json(out, 503, "timeout"); }
    return 200;
}

static int design_route(const struct HttpReq *req, struct HttpResp *resp)
{
    JsonW w;
    jw_init(&w, 0);
    int status = dapi_handle(req, &w);
    http_json(resp, status, &w);
    return HTTP_DONE;
}

/* every method, no flags: see settings_api.c */
REGISTER_HTTP("*", "/api/design", api_design, 0);
int api_design(const struct HttpReq *req_, struct HttpResp *resp_) { return design_route(req_, resp_); }
