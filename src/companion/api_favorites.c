/*
 * The stars from the phone (P30; companion.md 4 rows 10, 11; Android CompanionServer.favorites).
 *
 * - /api/favorites (any method): {"ids":["<user id>",...]} sorted as strings; no settings guard.
 * - /api/favorite: non-POST -> 400 {"error":"method"}; the body is read (bad JSON is no error yet); foreign Origin
 *   -> 403 {"error":"origin"}; "Allow settings from the browser" off -> 403 {"error":"disabled"}; then id (Gson
 *   asString of a primitive: a number counts by its text) must be 1-12 digits and on (Gson asBoolean of a primitive:
 *   a bool, else Boolean.parseBoolean of its text) present, else 400 {"error":"bad request"};
 *   {"ok":true,"id":"...","favorite":bool}.
 * The favourites table (store.h) is main-thread API: both routes run their store part through app_call_sync (2 s;
 * a main thread that does not answer gives 503 {"error":"timeout"}, the transport's own answer for late routes).
 */
#include "app.h"
#include "httpd.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *api_gson_str(const Sj *v, char *buf, size_t n);   /* api_misc.c */

#define MAX_FAVS 1000

typedef struct {
    char (*ids)[24];
    int n;
    char id[24];
    int on;
} FavCall;

static int cmp_id(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void list_main(void *ud)
{
    FavCall *c = ud;
    c->n = fav_list(c->ids, MAX_FAVS);
    if (c->n < 0) c->n = 0;
}

static void set_main(void *ud)
{
    FavCall *c = ud;
    fav_set(c->id, c->on);
}

/* ids sorted as Kotlin's sorted() on strings (UTF-16 order equals byte order for digits) */
void api_favorites_json(JsonW *w, char (*ids)[24], int n)
{
    qsort(ids, (size_t)n, sizeof *ids, cmp_id);
    jw_obj(w);
    jw_key(w, "ids");
    jw_arr(w);
    for (int i = 0; i < n; i++) jw_str(w, ids[i]);
    jw_end(w);
    jw_end(w);
}

/* ^[0-9]{1,12}$ */
int api_numeric_id(const char *s, int max)
{
    int n = 0;
    if (!s) return 0;
    for (; s[n]; n++)
        if (s[n] < '0' || s[n] > '9') return 0;
    return n >= 1 && n <= max;
}

/* Gson JsonPrimitive.getAsBoolean: a bool as is, any other primitive by Boolean.parseBoolean(text) ("true" in any
 * case); -1 for a missing member, null, an object or an array */
int api_gson_bool(const Sj *v)
{
    char b[64];
    if (!v) return -1;
    if (v->type == SJ_BOOL) return v->num != 0;
    if (v->type == SJ_ARR && sj_len(v) == 1) return api_gson_bool(sj_at(v, 0));
    const char *s = (v->type == SJ_STR || v->type == SJ_NUM) ? api_gson_str(v, b, sizeof b) : NULL;
    if (!s) return -1;
#ifdef _WIN32
    return _stricmp(s, "true") == 0;
#else
    return strcasecmp(s, "true") == 0;
#endif
}

static int is_primitive(const Sj *v) { return v && (v->type == SJ_STR || v->type == SJ_NUM || v->type == SJ_BOOL); }

REGISTER_HTTP("*", "/api/favorites", api_favorites, 0);
int api_favorites(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    FavCall c;
    memset(&c, 0, sizeof c);
    c.ids = calloc(MAX_FAVS, sizeof *c.ids);
    if (!c.ids || app_call_sync(list_main, &c, 2000) != 0) {
        free(c.ids);
        http_err(resp_, 503, "timeout");
        return HTTP_DONE;
    }
    JsonW w;
    jw_init(&w, 0);
    api_favorites_json(&w, c.ids, c.n);
    free(c.ids);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}

REGISTER_HTTP("*", "/api/favorite", api_favorite, 0);
int api_favorite(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (!req_->method || strcmp(req_->method, "POST")) { http_err(resp_, 400, "method"); return HTTP_DONE; }
    Sj *b = req_->body ? sj_parse_n(req_->body, req_->body_len) : NULL;
    if (b && b->type != SJ_OBJ) { sj_free(b); b = NULL; }
    if (!http_same_origin(req_)) { sj_free(b); http_err(resp_, 403, "origin"); return HTTP_DONE; }
    if (!pref_bool(PREF_pref_companion_settings)) { sj_free(b); http_err(resp_, 403, "disabled"); return HTTP_DONE; }
    char nb[64];
    Sj *idv = b ? sj_get(b, "id") : NULL, *onv = b ? sj_get(b, "on") : NULL;
    const char *id = is_primitive(idv) ? api_gson_str(idv, nb, sizeof nb) : NULL;
    int on = is_primitive(onv) ? api_gson_bool(onv) : -1;
    if (!api_numeric_id(id, 12) || on < 0) {
        sj_free(b);
        http_err(resp_, 400, "bad request");
        return HTTP_DONE;
    }
    FavCall c;
    memset(&c, 0, sizeof c);
    snprintf(c.id, sizeof c.id, "%s", id);
    c.on = on;
    sj_free(b);
    if (app_call_sync(set_main, &c, 2000) != 0) { http_err(resp_, 503, "timeout"); return HTTP_DONE; }
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kbool(&w, "ok", 1);
    jw_kstr(&w, "id", c.id);
    jw_kbool(&w, "favorite", c.on);
    jw_end(&w);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}
