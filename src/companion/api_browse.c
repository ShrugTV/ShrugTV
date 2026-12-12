/*
 * The find tab of the phone page (P30; companion.md 4 rows 3-8, companion-12, companion-18; Android
 * CompanionServer.liveCards/lists/search/browse/card, BrowseApi.kt, SwitcherLists.kt, HomeData.kt).
 *
 * Routes (any method, like Android's `when (uri)`):
 *   /api/live                 followed live channels, favourites first, at most 50, kept 20 s; empty on any failure
 *   /api/lists?name=<tab>     one list of the channel switcher without the playing channel; unknown -> 404
 *                             {"error":"unknown list"}; no answer -> 502 {"error":"twitch","name","enabled","playing"}
 *   /api/search?q=            channels + categories, q trimmed and cut to 100 UTF-16 units, kept 30 s per lower-case
 *                             q (40 entries); empty q -> both arrays empty; failure -> 502 {"error":"twitch"}
 *   /api/category?id=         live channels of a category, most viewers first (avatars when Twitch gives them)
 *   /api/channel/videos?id=   past broadcasts (archive, first 50), vod_id as a string, image null for a placeholder
 *   /api/channel/clips?id=    most viewed clips of all time (first 30), slug-checked
 *   bad id (not 1-12 digits) -> 400 {"error":"bad id"}; failure -> 502 {"error":"twitch"}.
 * Null semantics (companion-18): Gson writes nulls, so every member Android adds is present, null where the value
 * is (a missing Helix field, a picture that is not https); "id"/"favorite" and a category item's "avatar" only when
 * known, as Android adds them conditionally.
 *
 * Threads: the handler (httpd thread) checks the parameters, calls http_defer() and queues a JP_BACKGROUND job; the
 * job asks Twitch on the ui lane within the 8 s budget of Android's listTimeoutMs (one deadline for all requests of a
 * route); done() runs on the main thread, where the favourites table lives (store.h), builds the answer and completes
 * the deferred response. The httpd poll loop never waits on the network (ARCHITECTURE.md 2 rule 5).
 * Android's search gate (two searches at once, a third waits 3 s) becomes the jobs' dedupe: a search still queued
 * when the next one comes is dropped and answers 502 like a search that gave up.
 * Twitch failures: Android's lists catch every Helix error into an empty list and only a timeout gives the error
 * card; here a request without any answer (no network) gives the error card at once instead of after 8 s, an
 * answer with an error status the empty list.
 */
#include "app.h"
#include "httpd.h"
#include "hub.h"
#include "jobs.h"
#include "jw.h"
#include "net.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "utf.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ITEMS 50
#define BUDGET_MS 8000
#define LIVE_CACHE_MS 20000
#define SEARCH_CACHE_MS 30000
#define SEARCH_CACHE_N 40

typedef int (*FavFn)(const char *user_id);

/* ================================================================== pure helpers (test_api_browse) */

static int starts(const char *s, const char *p) { return s && !strncmp(s, p, strlen(p)); }

static void replace_all(char *s, size_t n, const char *from, const char *to)
{
    size_t fl = strlen(from), tl = strlen(to);
    char *p = s;
    while ((p = strstr(p, from)) != NULL) {
        size_t rest = strlen(p + fl);
        if ((size_t)(p - s) + tl + rest + 1 > n) return;
        memmove(p + tl, p + fl, rest + 1);
        memcpy(p, to, tl);
        p += tl;
    }
}

/* BrowseApi.sized: only https:// addresses; the four placeholders, then a trailing -<w>x<h>.(jpg|jpeg|png).
 * Returns out, or NULL (null in JSON). */
const char *api_sized(const char *url, int w, int h, char *out, size_t n)
{
    if (!starts(url, "https://")) return NULL;
    char ws[16], hs[16];
    snprintf(ws, sizeof ws, "%d", w);
    snprintf(hs, sizeof hs, "%d", h);
    snprintf(out, n, "%s", url);
    replace_all(out, n, "%{width}", ws);
    replace_all(out, n, "%{height}", hs);
    replace_all(out, n, "{width}", ws);
    replace_all(out, n, "{height}", hs);
    /* Regex("""-\d+x\d+\.(jpg|jpeg|png)$""") */
    static const char *const ext[3] = { ".jpg", ".jpeg", ".png" };
    size_t len = strlen(out);
    for (int e = 0; e < 3; e++) {
        size_t el = strlen(ext[e]);
        if (len <= el || strcmp(out + len - el, ext[e])) continue;
        size_t i = len - el;
        size_t hd = i;
        while (hd > 0 && isdigit((unsigned char)out[hd - 1])) hd--;
        if (hd == i || hd == 0 || out[hd - 1] != 'x') break;
        size_t wd = hd - 1;
        while (wd > 0 && isdigit((unsigned char)out[wd - 1])) wd--;
        if (wd == hd - 1 || wd == 0 || out[wd - 1] != '-') break;
        char tail[16];
        snprintf(tail, sizeof tail, "%s", ext[e]);
        snprintf(out + wd - 1, n - (wd - 1), "-%dx%d%s", w, h, tail);
        break;
    }
    return out;
}

/* BrowseApi.durationSeconds: "1h2m3s" (each part optional, in that order); 0 when it does not match */
long long api_duration_s(const char *t)
{
    if (!t) return 0;
    long long total = 0;
    const char *p = t;
    static const char units[3] = { 'h', 'm', 's' };
    static const long long mul[3] = { 3600, 60, 1 };
    int u = 0;
    while (*p) {
        const char *d = p;
        long long v = 0;
        int digits = 0, overflow = 0;
        while (isdigit((unsigned char)*p)) {
            if (v > 100000000000000LL) overflow = 1;
            v = v * 10 + (*p - '0');
            p++;
            digits++;
        }
        if (!digits) return 0;
        while (u < 3 && units[u] != *p) u++;
        if (u == 3) return 0;
        (void)d;
        /* toLongOrNull of a too long run is null: that part counts 0 */
        if (!overflow) total += v * mul[u];
        p++;
        u++;
    }
    return total;
}

/* JsonObject.str: a primitive member as Gson's getAsString, else NULL */
static const char *jstr(const Sj *o, const char *k, char *buf, size_t n)
{
    const Sj *v = o ? sj_get(o, k) : NULL;
    if (!v) return NULL;
    if (v->type == SJ_STR) return v->str ? v->str : "";
    if (v->type == SJ_NUM) { snprintf(buf, n, "%s", v->str ? v->str : "0"); return buf; }
    if (v->type == SJ_BOOL) return v->num != 0 ? "true" : "false";
    return NULL;
}

/* JsonObject.num: asDouble.toLong() of a primitive (a string that is a number counts), else 0 */
static long long jnum(const Sj *o, const char *k)
{
    const Sj *v = o ? sj_get(o, k) : NULL;
    if (!v) return 0;
    if (v->type == SJ_NUM || v->type == SJ_BOOL) {
        if (v->type == SJ_BOOL) return 0;             /* asDouble of a boolean throws */
        double d = v->num;
        return d != d ? 0 : d >= 9.2e18 ? INT64_MAX : d <= -9.2e18 ? INT64_MIN : (long long)d;
    }
    if (v->type == SJ_STR && v->str) {
        char *end;
        double d = strtod(v->str, &end);
        while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') end++;
        if (end == v->str || *end || d != d) return 0;
        return d >= 9.2e18 ? INT64_MAX : d <= -9.2e18 ? INT64_MIN : (long long)d;
    }
    return 0;
}

static int matches_numeric(const char *s, int max)
{
    int n = 0;
    if (!s) return 0;
    for (; s[n]; n++)
        if (s[n] < '0' || s[n] > '9') return 0;
    return n >= 1 && n <= max;
}

/* ^[A-Za-z0-9_-]{5,120}$ */
static int clip_slug(const char *s)
{
    int n = 0;
    if (!s) return 0;
    for (; s[n]; n++)
        if (!(isalnum((unsigned char)s[n]) || s[n] == '_' || s[n] == '-')) return 0;
    return n >= 5 && n <= 120;
}

/* dataOf: NULL for no answer or an error object; data missing or not an array -> empty (returns the root then) */
static const Sj *data_of(const Sj *root, int *empty)
{
    *empty = 0;
    if (!root || sj_has(root, "error")) return NULL;
    const Sj *d = sj_get(root, "data");
    if (!d || d->type != SJ_ARR) { *empty = 1; return root; }
    return d;
}

#define FOR_OBJ(arr, empty, o) for (const Sj *o = (empty) ? NULL : (arr)->child; o; o = o->next) if (o->type == SJ_OBJ)

/* BrowseApi.searchJson; channels/categories: the Helix answers (roots) */
int api_search_json(JsonW *w, const Sj *channels_root, const Sj *categories_root, FavFn is_fav)
{
    int e1, e2;
    const Sj *ch = data_of(channels_root, &e1), *cat = data_of(categories_root, &e2);
    if (!ch || !cat) return -1;
    char b[64], b2[64];
    jw_obj(w);
    jw_key(w, "items");
    jw_arr(w);
    FOR_OBJ(ch, e1, o) {
        jw_obj(w);
        const char *id = jstr(o, "id", b, sizeof b);
        if (id) {
            jw_kstr(w, "id", id);
            jw_kbool(w, "favorite", is_fav && is_fav(id));
        }
        jw_kstr(w, "login", jstr(o, "broadcaster_login", b2, sizeof b2));
        jw_kstr(w, "name", jstr(o, "display_name", b2, sizeof b2));
        jw_kstr(w, "category", jstr(o, "game_name", b2, sizeof b2));
        jw_kstr(w, "title", jstr(o, "title", b2, sizeof b2));
        /* addProperty("live", is_live?.asBoolean ?: false): Gson asBoolean of a primitive */
        const char *lt = jstr(o, "is_live", b2, sizeof b2);
        int lv = lt && !SDL_strcasecmp(lt, "true");
        jw_kbool(w, "live", lv);
        jw_kstr(w, "avatar", jstr(o, "thumbnail_url", b2, sizeof b2));
        jw_end(w);
    }
    jw_end(w);
    jw_key(w, "categories");
    jw_arr(w);
    FOR_OBJ(cat, e2, o) {
        const char *id = jstr(o, "id", b, sizeof b);
        if (!matches_numeric(id, 15)) continue;
        char sized[400];
        jw_obj(w);
        jw_kstr(w, "id", id);
        jw_kstr(w, "name", jstr(o, "name", b2, sizeof b2));
        char raw[400];
        const char *art = jstr(o, "box_art_url", raw, sizeof raw);
        jw_kstr(w, "image", api_sized(art, 144, 192, sized, sizeof sized));
        jw_end(w);
    }
    jw_end(w);
    jw_end(w);
    return 0;
}

typedef struct { const Sj *o; long long viewers; int idx; } Row;

static int by_viewers(const void *a, const void *b)
{
    const Row *x = a, *y = b;
    if (x->viewers != y->viewers) return x->viewers < y->viewers ? 1 : -1;
    return x->idx - y->idx;                            /* sortedByDescending is stable */
}

/* BrowseApi.category; users_root may be NULL (avatars are a nicety) */
int api_category_json(JsonW *w, const Sj *streams_root, const Sj *users_root, FavFn is_fav)
{
    int e1, e2;
    const Sj *streams = data_of(streams_root, &e1);
    if (!streams) return -1;
    int cap = e1 ? 0 : sj_len(streams);
    Row *rows = calloc((size_t)(cap > 0 ? cap : 1), sizeof *rows);
    if (!rows) return -1;
    int n = 0, idx = 0;
    char b[600], b2[600];
    FOR_OBJ(streams, e1, o) {
        const char *login = jstr(o, "user_login", b, sizeof b);
        idx++;
        if (!login || !*login) continue;
        rows[n].o = o;
        rows[n].viewers = jnum(o, "viewer_count");
        rows[n].idx = idx;
        n++;
    }
    qsort(rows, (size_t)n, sizeof *rows, by_viewers);
    if (n > MAX_ITEMS) n = MAX_ITEMS;
    const Sj *users = data_of(users_root, &e2);
    jw_obj(w);
    const char *game = NULL;
    for (int i = 0; i < n && !game; i++) game = jstr(rows[i].o, "game_name", b, sizeof b);
    jw_kstr(w, "name", game ? game : "");
    jw_key(w, "items");
    jw_arr(w);
    for (int i = 0; i < n; i++) {
        const Sj *o = rows[i].o;
        char idb[64];
        const char *id = jstr(o, "user_id", idb, sizeof idb);
        jw_obj(w);
        if (id) {
            jw_kstr(w, "id", id);
            jw_kbool(w, "favorite", is_fav && is_fav(id));
        }
        jw_kstr(w, "login", jstr(o, "user_login", b, sizeof b));
        const char *name = jstr(o, "user_name", b, sizeof b);
        if (!name || !*name) name = jstr(o, "user_login", b, sizeof b);
        jw_kstr(w, "name", name);
        jw_kstr(w, "category", jstr(o, "game_name", b, sizeof b));
        jw_kstr(w, "title", jstr(o, "title", b, sizeof b));
        jw_kint(w, "viewers", rows[i].viewers);
        char sized[700];
        jw_kstr(w, "image", api_sized(jstr(o, "thumbnail_url", b, sizeof b), 320, 180, sized, sizeof sized));
        /* avatars[id]: the last user object with that id and a profile_image_url wins (HashMap put) */
        if (id && users) {
            const char *av = NULL;
            FOR_OBJ(users, e2, u) {
                char ub[64];
                const char *uid = jstr(u, "id", ub, sizeof ub);
                if (!uid || strcmp(uid, id)) continue;
                const char *p = jstr(u, "profile_image_url", b2, sizeof b2);
                if (p) av = p;
            }
            if (av) jw_kstr(w, "avatar", av);
        }
        jw_end(w);
    }
    jw_end(w);
    jw_end(w);
    free(rows);
    return 0;
}

/* BrowseApi.videos */
int api_videos_json(JsonW *w, const Sj *root)
{
    int e;
    const Sj *data = data_of(root, &e);
    if (!data) return -1;
    char b[600], idb[64], sized[700];
    int count = 0;
    jw_obj(w);
    jw_key(w, "items");
    jw_arr(w);
    FOR_OBJ(data, e, o) {
        const char *id = jstr(o, "id", idb, sizeof idb);
        if (!matches_numeric(id, 15)) continue;
        jw_obj(w);
        jw_kstr(w, "vod_id", id);
        jw_kstr(w, "title", jstr(o, "title", b, sizeof b));
        jw_kstr(w, "name", jstr(o, "user_name", b, sizeof b));
        const char *img = api_sized(jstr(o, "thumbnail_url", b, sizeof b), 320, 180, sized, sizeof sized);
        if (img && strstr(img, "404")) img = NULL;   /* the placeholder of a running broadcast's archive */
        jw_kstr(w, "image", img);
        jw_kint(w, "duration_s", api_duration_s(jstr(o, "duration", b, sizeof b)));
        jw_kint(w, "views", jnum(o, "view_count"));
        const char *date = jstr(o, "published_at", b, sizeof b);
        if (!date) date = jstr(o, "created_at", b, sizeof b);
        jw_kstr(w, "date", date);
        jw_end(w);
        if (++count >= MAX_ITEMS) break;
    }
    jw_end(w);
    jw_end(w);
    return 0;
}

/* BrowseApi.clips */
int api_clips_json(JsonW *w, const Sj *root)
{
    int e;
    const Sj *data = data_of(root, &e);
    if (!data) return -1;
    char b[600], idb[160], sized[700];
    int count = 0;
    jw_obj(w);
    jw_key(w, "items");
    jw_arr(w);
    FOR_OBJ(data, e, o) {
        const char *slug = jstr(o, "id", idb, sizeof idb);
        if (!clip_slug(slug)) continue;
        jw_obj(w);
        jw_kstr(w, "clip", slug);
        jw_kstr(w, "title", jstr(o, "title", b, sizeof b));
        jw_kstr(w, "name", jstr(o, "broadcaster_name", b, sizeof b));
        jw_kstr(w, "image", api_sized(jstr(o, "thumbnail_url", b, sizeof b), 480, 272, sized, sizeof sized));
        long long d = jnum(o, "duration");
        jw_kint(w, "duration_s", d < 1 ? 1 : d);
        jw_kint(w, "views", jnum(o, "view_count"));
        jw_kstr(w, "date", jstr(o, "created_at", b, sizeof b));
        jw_end(w);
        if (++count >= MAX_ITEMS) break;
    }
    jw_end(w);
    jw_end(w);
    return 0;
}

/* CompanionServer.card of a parsed stream (Movie) */
void api_card_json(JsonW *w, const Item *m, FavFn is_fav)
{
    int has_id = m->user_id[0] && strcmp(m->user_id, "0") && m->user_id[0] != '-';
    jw_obj(w);
    if (has_id) jw_kstr(w, "id", m->user_id);
    jw_kstr(w, "login", m->login);
    jw_kstr(w, "name", m->name[0] ? m->name : m->login);
    jw_kstr(w, "category", m->game);
    jw_kstr(w, "title", m->title);
    jw_kint(w, "viewers", (int)m->viewers);
    /* cardImageUrl = thumbnailUrl (Movie.setThumbnailUrl: {width} 800, {height} 450) ?: boxArt */
    char img[400];
    if (m->thumb[0]) {
        snprintf(img, sizeof img, "%s", m->thumb);
        replace_all(img, sizeof img, "{width}", "800");
        replace_all(img, sizeof img, "{height}", "450");
    } else {
        snprintf(img, sizeof img, "%s", m->box_art);
    }
    jw_kstr(w, "image", img[0] ? img : NULL);
    jw_kstr(w, "avatar", m->avatar[0] ? m->avatar : NULL);
    jw_kbool(w, "favorite", m->favorite || (has_id && is_fav && is_fav(m->user_id)));
    jw_end(w);
}

/* the six lists of ChannelSwitcherTab, in its order */
static const char *const TABS[6] = { "followed", "same_game", "same_game_language", "history", "top_streams",
                                     "top_language" };
static const PrefId *tab_prefs(void)
{
    static PrefId p[6];
    p[0] = PREF_pref_switcher_list_followed;
    p[1] = PREF_pref_switcher_list_same_game;
    p[2] = PREF_pref_switcher_list_same_game_language;
    p[3] = PREF_pref_switcher_list_history;
    p[4] = PREF_pref_switcher_list_top_streams;
    p[5] = PREF_pref_switcher_list_top_language;
    return p;
}

int api_list_index(const char *name)
{
    for (int i = 0; i < 6; i++)
        if (!strcmp(name, TABS[i])) return i;
    return -1;
}

/* name, enabled (SwitcherNav.enabled: the lists switched on, "followed" when none), playing */
void api_list_head(JsonW *w, int tab, int playing)
{
    const PrefId *p = tab_prefs();
    jw_kstr(w, "name", TABS[tab]);
    jw_key(w, "enabled");
    jw_arr(w);
    int any = 0;
    for (int i = 0; i < 6; i++)
        if (pref_bool(p[i])) { jw_str(w, TABS[i]); any = 1; }
    if (!any) jw_str(w, TABS[0]);
    jw_end(w);
    jw_kbool(w, "playing", playing);
}

/* ================================================================== deferred routes */

enum { R_LIVE, R_LIST, R_SEARCH, R_CATEGORY, R_VIDEOS, R_CLIPS };

typedef struct {
    int route;
    HttpDefer *d;
    char arg[420];                /* id, or the trimmed q as typed */
    char key[420];                /* search cache key: q case-folded (Kotlin lowercase(); folding differs only in
                                     rare letters such as the final sigma) */
    int tab;
    char playing[64];
    char lang[16];
    char hist[100][24];
    int nhist;
    Uint32 t0;
    /* results */
    int answered;                 /* any Twitch answer at all (status != 0) */
    int ok;
    Sj *a, *b;                    /* raw answers */
    ItemList items;
} BJob;

static Uint32 left_ms(const BJob *j)
{
    Uint32 el = SDL_GetTicks() - j->t0;
    return el >= BUDGET_MS ? 1 : BUDGET_MS - el;
}

static int helix(BJob *j, const char *q, Sj **root)
{
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = (long)left_ms(j);
    *root = NULL;
    int st = tapi_helix(&o, q, root);
    if (st != 0) j->answered = 1;
    return st;
}

static int streams_into(BJob *j, const char *q, RowType row, ItemList *out)
{
    Sj *root = NULL;
    int st = helix(j, q, &root);
    int r = -1;
    if (st >= 200 && st < 300 && root) {
        const Sj *data = sj_get(root, "data");
        if (data && data->type == SJ_ARR) r = tapi_items(out, data, tapi_item_stream, row) < 0 ? -1 : 0;
        else r = 0;
    }
    sj_free(root);
    return r;
}

static void form_enc(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && k + 4 < n; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '.' || c == '-' || c == '*' || c == '_') out[k++] = (char)c;
        else if (c == ' ') out[k++] = '+';
        else { out[k++] = '%'; out[k++] = hex[c >> 4]; out[k++] = hex[c & 15]; }
    }
    out[k] = 0;
}

static int by_viewers_item(const Item *a, const Item *b) { return a->viewers < b->viewers ? 1 : a->viewers > b->viewers ? -1 : 0; }

static void sort_items_viewers(ItemList *l)
{
    for (int i = 1; i < l->n; i++) {
        Item t = l->v[i];
        int k = i;
        while (k > 0 && by_viewers_item(&l->v[k - 1], &t) > 0) { l->v[k] = l->v[k - 1]; k--; }
        l->v[k] = t;
    }
}

/* SwitcherLists.load on the ui lane */
static void run_list(BJob *j)
{
    char q[2700];
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = (long)left_ms(j);
    switch (j->tab) {
    case 0: {
        int r = tw_followed_live(&o, &j->items);
        j->answered = 1;          /* tw_followed_live does not tell a missing answer from an error */
        j->ok = 1;
        if (r < 0) items_free(&j->items);
        break;
    }
    case 1: case 2: {
        /* HomeData.gameIdOfLogin: the playing channel's category, 0 when offline or unknown -> empty list */
        char gid[32] = "", lg[160];
        j->ok = 1;
        if (!j->playing[0]) { j->answered = 1; break; }
        form_enc(j->playing, lg, sizeof lg);
        snprintf(q, sizeof q, "streams?user_login=%s", lg);
        ItemList one;
        memset(&one, 0, sizeof one);
        if (streams_into(j, q, ROW_NONE, &one) == 0 && one.n > 0 && strcmp(one.v[0].game_id, "0"))
            snprintf(gid, sizeof gid, "%s", one.v[0].game_id);
        items_free(&one);
        if (!gid[0]) break;
        if (j->tab == 1) snprintf(q, sizeof q, "streams?game_id=%s&first=100", gid);
        else snprintf(q, sizeof q, "streams?game_id=%s&first=100&language=%s", gid, j->lang);
        streams_into(j, q, j->tab == 1 ? ROW_CATEGORY : ROW_CATEGORY_LANG, &j->items);
        sort_items_viewers(&j->items);
        break;
    }
    case 3: {
        /* LiveStreamHistory.getLiveChannels: the live ones of the history, in history order */
        j->ok = 1;
        if (j->nhist <= 0) { j->answered = 1; break; }
        size_t k = (size_t)snprintf(q, sizeof q, "streams?first=100");
        for (int i = 0; i < j->nhist && k + 40 < sizeof q; i++) k += (size_t)snprintf(q + k, sizeof q - k, "&user_id=%s", j->hist[i]);
        ItemList got;
        memset(&got, 0, sizeof got);
        streams_into(j, q, ROW_LIVE_HISTORY, &got);
        for (int i = 0; i < j->nhist; i++)
            for (int g = 0; g < got.n; g++)
                if (!strcmp(got.v[g].user_id, j->hist[i])) {
                    Item *it = items_add(&j->items);
                    if (it) *it = got.v[g];
                    break;
                }
        items_free(&got);
        break;
    }
    case 4:
        j->ok = 1;
        streams_into(j, "streams?first=100", ROW_TOP_STREAMS, &j->items);
        sort_items_viewers(&j->items);
        break;
    case 5:
        j->ok = 1;
        snprintf(q, sizeof q, "streams?first=100&language=%s", j->lang);
        streams_into(j, q, ROW_LANGUAGE_STREAMS, &j->items);
        sort_items_viewers(&j->items);
        break;
    }
    if (j->items.n) {
        TapiOpts ou = o;
        ou.timeout_ms = (long)left_ms(j);
        tapi_users_fill(&ou, &j->items);   /* ChannelAvatarLoader: the avatars of the cards */
    }
}

static void bjob_run(void *ud)
{
    BJob *j = ud;
    char q[600];
    switch (j->route) {
    case R_LIVE: {
        TapiOpts o;
        memset(&o, 0, sizeof o);
        o.prio = NETP_BACKGROUND;
        o.timeout_ms = BUDGET_MS;
        if (tw_followed_live(&o, &j->items) < 0) items_free(&j->items);
        else if (j->items.n) { o.timeout_ms = (long)left_ms(j); tapi_users_fill(&o, &j->items); }
        j->ok = 1;
        break;
    }
    case R_LIST:
        run_list(j);
        break;
    case R_SEARCH: {
        char enc[400];
        form_enc(j->arg, enc, sizeof enc);
        snprintf(q, sizeof q, "search/channels?query=%s&first=5&live_only=false", enc);
        helix(j, q, &j->a);
        if (j->a) {
            snprintf(q, sizeof q, "search/categories?query=%s&first=5", enc);
            helix(j, q, &j->b);
        }
        j->ok = j->a && j->b;
        break;
    }
    case R_CATEGORY: {
        snprintf(q, sizeof q, "streams?game_id=%s&first=50", j->arg);
        helix(j, q, &j->a);
        int e;
        const Sj *data = data_of(j->a, &e);
        if (data && !e) {
            /* users?id=..: the avatars, at most 100 ids (only rows with a login, at most 50 of them count) */
            char *uq = malloc(4096);
            if (uq) {
                size_t k = (size_t)snprintf(uq, 4096, "users?");
                int n = 0;
                char b[64];
                FOR_OBJ(data, 0, o) {
                    const char *login = jstr(o, "user_login", b, sizeof b);
                    if (!login || !*login) continue;
                    const char *id = jstr(o, "user_id", b, sizeof b);
                    if (!id || n >= 100 || k + 40 > 4096) continue;
                    k += (size_t)snprintf(uq + k, 4096 - k, "%sid=%s", n ? "&" : "", id);
                    n++;
                }
                if (n) {
                    int st = helix(j, uq, &j->b);
                    (void)st;
                }
                free(uq);
            }
        }
        j->ok = j->a != NULL;
        break;
    }
    case R_VIDEOS:
        snprintf(q, sizeof q, "videos?user_id=%s&first=50&type=archive", j->arg);
        helix(j, q, &j->a);
        j->ok = j->a != NULL;
        break;
    case R_CLIPS:
        snprintf(q, sizeof q, "clips?broadcaster_id=%s&first=30", j->arg);
        helix(j, q, &j->a);
        j->ok = j->a != NULL;
        break;
    }
}

/* ---- caches (main thread only: filled and read in done() and on_main) ---- */

static ItemList live_cache;
static Uint32 live_at;
static int live_valid;

typedef struct { char q[420]; Uint32 at; char *a, *b; } SearchEntry;
static SearchEntry scache[SEARCH_CACHE_N];
static Uint32 scache_tick;
static Uint32 scache_used[SEARCH_CACHE_N];

static SearchEntry *search_find(const char *q)
{
    for (int i = 0; i < SEARCH_CACHE_N; i++)
        if (scache[i].a && !strcmp(scache[i].q, q)) { scache_used[i] = ++scache_tick; return &scache[i]; }
    return NULL;
}

static void search_put(const char *q, const char *a, const char *b)
{
    int slot = 0;
    for (int i = 0; i < SEARCH_CACHE_N; i++) {
        if (!scache[i].a) { slot = i; break; }
        if (scache_used[i] < scache_used[slot]) slot = i;
    }
    free(scache[slot].a);
    free(scache[slot].b);
    snprintf(scache[slot].q, sizeof scache[slot].q, "%s", q);
    scache[slot].a = strdup(a);
    scache[slot].b = strdup(b);
    if (!scache[slot].a || !scache[slot].b) { free(scache[slot].a); free(scache[slot].b); scache[slot].a = scache[slot].b = NULL; }
    scache[slot].at = SDL_GetTicks();
    scache_used[slot] = ++scache_tick;
}

/* Sj tree back to text, for the search cache */
static void sj_write(JsonW *w, const Sj *v)
{
    switch (v->type) {
    case SJ_NULL: jw_null(w); break;
    case SJ_BOOL: jw_bool(w, v->num != 0); break;
    case SJ_NUM: jw_raw(w, v->str ? v->str : "0"); break;
    case SJ_STR: jw_str(w, v->str); break;
    case SJ_ARR:
        jw_arr(w);
        for (const Sj *c = v->child; c; c = c->next) sj_write(w, c);
        jw_end(w);
        break;
    case SJ_OBJ:
        jw_obj(w);
        for (const Sj *c = v->child; c; c = c->next) { jw_key(w, c->key ? c->key : ""); sj_write(w, c); }
        jw_end(w);
        break;
    }
}

static char *sj_text(const Sj *v)
{
    JsonW w;
    jw_init(&w, 0);
    sj_write(&w, v);
    return jw_take(&w, NULL);
}

static int fav_main(const char *id) { return fav_has(id); }

static void fail_twitch(HttpDefer *d) { http_defer_err(d, 502, "twitch"); }

static void list_failed(BJob *j)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "error", "twitch");
    api_list_head(&w, j->tab, j->playing[0] != 0);
    jw_end(&w);
    http_defer_json(j->d, 502, &w);
}

/* favourites first (stable), at most 50 cards */
static void live_answer(HttpDefer *d, const ItemList *l)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_key(&w, "items");
    jw_arr(&w);
    int n = 0;
    for (int pass = 0; pass < 2 && n < MAX_ITEMS; pass++)
        for (int i = 0; i < l->n && n < MAX_ITEMS; i++) {
            const Item *m = &l->v[i];
            int fav = m->favorite || (m->user_id[0] && fav_has(m->user_id));
            if (fav != (pass == 0)) continue;
            api_card_json(&w, m, fav_main);
            n++;
        }
    jw_end(&w);
    jw_end(&w);
    http_defer_json(d, 200, &w);
}

static void bjob_free(BJob *j)
{
    sj_free(j->a);
    sj_free(j->b);
    items_free(&j->items);
    free(j);
}

static void bjob_done(void *ud, int dropped)
{
    BJob *j = ud;
    if (dropped) {
        if (j->route == R_LIVE) live_answer(j->d, &j->items);
        else if (j->route == R_LIST) list_failed(j);
        else fail_twitch(j->d);
        bjob_free(j);
        return;
    }
    JsonW w;
    jw_init(&w, 0);
    switch (j->route) {
    case R_LIVE:
        jw_free(&w);
        if (j->items.n) {
            items_free(&live_cache);
            items_copy(&live_cache, &j->items);
            live_at = SDL_GetTicks();
            live_valid = 1;
        }
        live_answer(j->d, &j->items);
        break;
    case R_LIST:
        if (!j->answered) { jw_free(&w); list_failed(j); break; }
        jw_obj(&w);
        api_list_head(&w, j->tab, j->playing[0] != 0);
        jw_key(&w, "items");
        jw_arr(&w);
        for (int i = 0, n = 0; i < j->items.n && n < MAX_ITEMS; i++) {
            const Item *m = &j->items.v[i];
            if (!m->login[0] || (j->playing[0] && !SDL_strcasecmp(m->login, j->playing))) continue;
            api_card_json(&w, m, fav_main);
            n++;
        }
        jw_end(&w);
        jw_end(&w);
        http_defer_json(j->d, 200, &w);
        break;
    case R_SEARCH:
        if (j->ok && api_search_json(&w, j->a, j->b, fav_main) == 0) {
            char *ta = sj_text(j->a), *tb = sj_text(j->b);
            if (ta && tb) search_put(j->key, ta, tb);
            free(ta);
            free(tb);
            http_defer_json(j->d, 200, &w);
        } else {
            jw_free(&w);
            fail_twitch(j->d);
        }
        break;
    case R_CATEGORY:
        if (api_category_json(&w, j->a, j->b, fav_main) == 0) http_defer_json(j->d, 200, &w);
        else { jw_free(&w); fail_twitch(j->d); }
        break;
    case R_VIDEOS:
        if (api_videos_json(&w, j->a) == 0) http_defer_json(j->d, 200, &w);
        else { jw_free(&w); fail_twitch(j->d); }
        break;
    case R_CLIPS:
        if (api_clips_json(&w, j->a) == 0) http_defer_json(j->d, 200, &w);
        else { jw_free(&w); fail_twitch(j->d); }
        break;
    }
    bjob_free(j);
}

/* main thread: caches, the live history, then the job */
static void start_main(void *ud)
{
    BJob *j = ud;
    Uint32 now = SDL_GetTicks();
    if (j->route == R_LIVE && live_valid && now - live_at < LIVE_CACHE_MS) {
        live_answer(j->d, &live_cache);
        bjob_free(j);
        return;
    }
    if (j->route == R_SEARCH) {
        SearchEntry *e = search_find(j->key);
        if (e && now - e->at < SEARCH_CACHE_MS) {
            Sj *a = sj_parse(e->a), *b = sj_parse(e->b);
            JsonW w;
            jw_init(&w, 0);
            if (a && b && api_search_json(&w, a, b, fav_main) == 0) http_defer_json(j->d, 200, &w);
            else { jw_free(&w); fail_twitch(j->d); }
            sj_free(a);
            sj_free(b);
            bjob_free(j);
            return;
        }
    }
    if (j->route == R_LIST && j->tab == 3) j->nhist = livehist_list(j->hist, 100);
    j->t0 = SDL_GetTicks();
    /* a search still waiting when the next one comes is dropped (it answers 502, as Android's gate gives up) */
    if (!jobs_submit(JP_BACKGROUND, 0, j->route == R_SEARCH ? "companion_search" : NULL, bjob_run, bjob_done, j)) {
        if (j->route == R_LIST) list_failed(j);
        else fail_twitch(j->d);
        bjob_free(j);
    }
}

static int defer_job(HttpResp *o, BJob *j)
{
    j->d = http_defer(o);
    if (!j->d) { free(j); http_err(o, 502, "twitch"); return HTTP_DONE; }
    app_post(start_main, j);
    return HTTP_DEFERRED;
}

static BJob *new_job(int route)
{
    BJob *j = calloc(1, sizeof *j);
    if (j) j->route = route;
    return j;
}

REGISTER_HTTP("*", "/api/live", api_live, 0);
int api_live(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    BJob *j = new_job(R_LIVE);
    if (!j) { http_err(resp_, 502, "twitch"); return HTTP_DONE; }
    return defer_job(resp_, j);
}

REGISTER_HTTP("*", "/api/lists", api_lists, 0);
int api_lists(const struct HttpReq *req_, struct HttpResp *resp_)
{
    char name[64];
    const char *nm = http_query(req_, "name", name, sizeof name);
    int tab = api_list_index(nm ? nm : "followed");
    if (tab < 0) { http_err(resp_, 404, "unknown list"); return HTTP_DONE; }
    BJob *j = new_job(R_LIST);
    if (!j) { http_err(resp_, 502, "twitch"); return HTTP_DONE; }
    j->tab = tab;
    HubState s;
    hub_get(&s);
    snprintf(j->playing, sizeof j->playing, "%s", s.login);
    pref_str_copy(PREF_prefs_languagerow, j->lang, sizeof j->lang);
    if (!j->lang[0]) snprintf(j->lang, sizeof j->lang, "en");
    return defer_job(resp_, j);
}

/* q?.trim()?.take(100): Kotlin trim (chars <= ' ') and 100 UTF-16 units */
void api_search_query(const char *q, char *out, size_t n)
{
    out[0] = 0;
    if (!q) return;
    while (*q && (unsigned char)*q <= ' ') q++;
    size_t len = strlen(q);
    while (len && (unsigned char)q[len - 1] <= ' ') len--;
    if (len >= n) len = n - 1;
    memcpy(out, q, len);
    out[len] = 0;
    utf8_truncate_u16(out, 100);
}

REGISTER_HTTP("*", "/api/search", api_search, 0);
int api_search(const struct HttpReq *req_, struct HttpResp *resp_)
{
    char raw[1200], q[420];
    api_search_query(http_query(req_, "q", raw, sizeof raw), q, sizeof q);
    if (!q[0]) {
        JsonW w;
        jw_init(&w, 0);
        jw_obj(&w);
        jw_key(&w, "items");
        jw_arr(&w);
        jw_end(&w);
        jw_key(&w, "categories");
        jw_arr(&w);
        jw_end(&w);
        jw_end(&w);
        http_json(resp_, 200, &w);
        return HTTP_DONE;
    }
    BJob *j = new_job(R_SEARCH);
    if (!j) { http_err(resp_, 502, "twitch"); return HTTP_DONE; }
    /* the cache key is q.lowercase(); Twitch gets q as typed */
    snprintf(j->arg, sizeof j->arg, "%s", q);
    utf8_casefold(q, j->key, sizeof j->key);
    return defer_job(resp_, j);
}

static int browse_route(const HttpReq *r, HttpResp *o, int route)
{
    char id[64];
    const char *v = http_query(r, "id", id, sizeof id);
    if (!matches_numeric(v, 12)) { http_err(o, 400, "bad id"); return HTTP_DONE; }
    BJob *j = new_job(route);
    if (!j) { http_err(o, 502, "twitch"); return HTTP_DONE; }
    if (route == R_CATEGORY) snprintf(j->arg, sizeof j->arg, "%lld", strtoll(v, NULL, 10));   /* id.toLong() */
    else snprintf(j->arg, sizeof j->arg, "%s", v);
    return defer_job(o, j);
}

REGISTER_HTTP("*", "/api/category", api_category, 0);
int api_category(const struct HttpReq *req_, struct HttpResp *resp_) { return browse_route(req_, resp_, R_CATEGORY); }

REGISTER_HTTP("*", "/api/channel/videos", api_channel_videos, 0);
int api_channel_videos(const struct HttpReq *req_, struct HttpResp *resp_) { return browse_route(req_, resp_, R_VIDEOS); }

REGISTER_HTTP("*", "/api/channel/clips", api_channel_clips, 0);
int api_channel_clips(const struct HttpReq *req_, struct HttpResp *resp_) { return browse_route(req_, resp_, R_CLIPS); }

REGISTER_QUIT(api_browse_quit, 150);
void api_browse_quit(void)
{
    items_free(&live_cache);
    for (int i = 0; i < SEARCH_CACHE_N; i++) { free(scache[i].a); free(scache[i].b); scache[i].a = scache[i].b = NULL; }
}
