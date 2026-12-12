/* LINK: jw.c utf.c unicode_tables.c */
/* Tests for src/companion/api_browse.c (P30, companion-12, companion-18): the find tab routes of the phone page as
 * CompanionServer and BrowseApi answer them. Ported from CompanionServerTest.kt ("a failed Twitch request is an error",
 * "search finds categories, a category lists its live channels", "recordings and clips of a channel", "switcher lists
 * ... refuse unknown names"), plus BrowseApi.sized/durationSeconds and the null members Gson writes.
 * Twitch, the job lanes, the deferred answers and the main thread are fakes: a route runs to its answer at once.
 * python tools/build.py test --pkg P30 --only test_api_browse */
#define SDL_MAIN_HANDLED
#include "app.h"
#include "httpd.h"
#include "hub.h"
#include "jobs.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "utf.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*FavFn)(const char *);
const char *api_sized(const char *url, int w, int h, char *out, size_t n);
long long api_duration_s(const char *t);
int api_search_json(JsonW *w, const Sj *channels_root, const Sj *categories_root, FavFn is_fav);
int api_category_json(JsonW *w, const Sj *streams_root, const Sj *users_root, FavFn is_fav);
int api_videos_json(JsonW *w, const Sj *root);
int api_clips_json(JsonW *w, const Sj *root);
void api_card_json(JsonW *w, const Item *m, FavFn is_fav);
void api_search_query(const char *q, char *out, size_t n);
int api_live(const struct HttpReq *, struct HttpResp *);
int api_lists(const struct HttpReq *, struct HttpResp *);
int api_search(const struct HttpReq *, struct HttpResp *);
int api_category(const struct HttpReq *, struct HttpResp *);
int api_channel_videos(const struct HttpReq *, struct HttpResp *);
int api_channel_clips(const struct HttpReq *, struct HttpResp *);
void api_browse_quit(void);

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- fakes: tests do not link SDL ---- */
static Uint32 ticks = 1000;
Uint32 SDL_GetTicks(void) { return ticks; }
int SDL_strcasecmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}

/* ---- fakes: the answer of the last route ---- */
static int r_code;
static char r_body[16384];
static int n_helix;
static const char *(*twitch)(const char *q);   /* NULL answer = no answer */
static int prefs_on[6] = { 1, 1, 1, 1, 1, 1 };
static char playing[64];

struct HttpResp { int x; };
struct HttpDefer { int x; };
static struct HttpDefer the_defer;

static void answer(int code, JsonW *w)
{
    r_code = code;
    snprintf(r_body, sizeof r_body, "%s", w ? jw_cstr(w) : "");
    if (w) jw_free(w);
}
void http_json(HttpResp *o, int code, struct JsonW *w) { (void)o; answer(code, w); }
void http_err(HttpResp *o, int code, const char *e)
{
    (void)o;
    r_code = code;
    snprintf(r_body, sizeof r_body, "{\"error\":\"%s\"}", e);
}
HttpDefer *http_defer(HttpResp *o) { (void)o; return &the_defer; }
void http_defer_json(HttpDefer *d, int code, struct JsonW *w) { (void)d; answer(code, w); }
void http_defer_err(HttpDefer *d, int code, const char *e) { http_err(NULL, code, e); (void)d; }
const char *http_query(const HttpReq *r, const char *name, char *buf, size_t n)
{
    /* query "a=b&c=d" without decoding (the tests use plain values) */
    size_t l = strlen(name);
    for (const char *p = r->query; p && *p;) {
        const char *amp = strchr(p, '&'), *end = amp ? amp : p + strlen(p);
        if (!strncmp(p, name, l) && p[l] == '=') {
            size_t k = (size_t)(end - p - (ptrdiff_t)l - 1);
            if (k >= n) k = n - 1;
            memcpy(buf, p + l + 1, k);
            buf[k] = 0;
            return buf;
        }
        p = amp ? amp + 1 : end;
    }
    return NULL;
}
void app_post(void (*fn)(void *ud), void *ud) { fn(ud); }
Job *jobs_submit(JobPrio p, unsigned group, const char *tag, JobRun run, JobDone done, void *ud)
{
    (void)p; (void)group; (void)tag;
    run(ud);
    done(ud, 0);
    return (Job *)&the_defer;
}
int tapi_helix(const TapiOpts *o, const char *pq, Sj **root)
{
    (void)o;
    n_helix++;
    const char *a = twitch ? twitch(pq) : NULL;
    *root = NULL;
    if (!a) return 0;
    if (!strncmp(a, "401", 3)) return 401;
    *root = sj_parse(a);
    return 200;
}
int tapi_item_stream(Item *it, const Sj *s)
{
    snprintf(it->login, sizeof it->login, "%s", sj_str(s, "user_login"));
    snprintf(it->name, sizeof it->name, "%s", sj_str(s, "user_name"));
    snprintf(it->user_id, sizeof it->user_id, "%s", sj_str(s, "user_id"));
    snprintf(it->game, sizeof it->game, "%s", sj_str(s, "game_name"));
    snprintf(it->game_id, sizeof it->game_id, "%s", sj_str(s, "game_id"));
    snprintf(it->title, sizeof it->title, "%s", sj_str(s, "title"));
    snprintf(it->thumb, sizeof it->thumb, "%s", sj_str(s, "thumbnail_url"));
    it->viewers = sj_num(s, "viewer_count");
    return 0;
}
int tapi_items(ItemList *out, const Sj *data, int (*parse)(Item *, const Sj *), RowType row)
{
    for (const Sj *o = data->child; o; o = o->next) {
        Item *it = items_add(out);
        if (!it) return -1;
        parse(it, o);
        it->row = row;
    }
    return out->n;
}
int tapi_users_fill(const TapiOpts *o, ItemList *l) { (void)o; (void)l; return 0; }
static int followed_rc = -1;
int tw_followed_live(const TapiOpts *o, ItemList *out)
{
    (void)o;
    if (followed_rc < 0) return -1;
    Item *a = items_add(out), *b = items_add(out);
    snprintf(a->login, sizeof a->login, "alpha");
    snprintf(a->user_id, sizeof a->user_id, "11");
    a->viewers = 50;
    snprintf(b->login, sizeof b->login, "beta");
    snprintf(b->name, sizeof b->name, "Beta");
    snprintf(b->user_id, sizeof b->user_id, "22");
    b->viewers = 10;
    return 0;
}
Item *items_add(ItemList *l)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        Item *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }
    Item *it = &l->v[l->n++];
    memset(it, 0, sizeof *it);
    return it;
}
void items_free(ItemList *l) { free(l->v); memset(l, 0, sizeof *l); }
void items_copy(ItemList *dst, const ItemList *src)
{
    memset(dst, 0, sizeof *dst);
    for (int i = 0; i < src->n; i++) { Item *it = items_add(dst); if (it) *it = src->v[i]; }
}
int pref_bool(PrefId id)
{
    static const char *const keys[6] = { "f", "sg", "sgl", "h", "ts", "tl" };
    (void)keys;
    if (id == PREF_pref_switcher_list_followed) return prefs_on[0];
    if (id == PREF_pref_switcher_list_same_game) return prefs_on[1];
    if (id == PREF_pref_switcher_list_same_game_language) return prefs_on[2];
    if (id == PREF_pref_switcher_list_history) return prefs_on[3];
    if (id == PREF_pref_switcher_list_top_streams) return prefs_on[4];
    if (id == PREF_pref_switcher_list_top_language) return prefs_on[5];
    return 0;
}
void pref_str_copy(PrefId id, char *out, size_t n) { (void)id; snprintf(out, n, "de"); }
void hub_get(HubState *out) { memset(out, 0, sizeof *out); snprintf(out->login, sizeof out->login, "%s", playing); }
int fav_has(const char *id) { return !strcmp(id, "22") || !strcmp(id, "4711"); }
int livehist_list(char (*out)[24], int max) { (void)max; snprintf(out[0], 24, "22"); snprintf(out[1], 24, "11"); return 2; }

/* ---- helpers ---- */

static int route(int (*fn)(const struct HttpReq *, struct HttpResp *), const char *query)
{
    HttpReq r;
    memset(&r, 0, sizeof r);
    r.method = "GET";
    r.query = query;
    struct HttpResp o;
    r_code = 0;
    r_body[0] = 0;
    fn(&r, &o);
    return r_code;
}

static const char *data_rows(const char *rows)
{
    static char b[8192];
    snprintf(b, sizeof b, "{\"data\":[%s]}", rows);
    return b;
}

static const char *none(const char *q) { (void)q; return NULL; }

static const char *half(const char *q)
{
    if (strstr(q, "search/categories")) return "{\"error\":\"Unauthorized\",\"status\":401}";
    return "{\"data\":[]}";
}

static const char *browse_twitch(const char *q)
{
    if (strstr(q, "search/channels"))
        return data_rows("{\"id\":\"4711\",\"broadcaster_login\":\"somechannel\",\"display_name\":\"SomeChannel\","
                         "\"is_live\":true,\"thumbnail_url\":\"https://x/a.png\"},{\"broadcaster_login\":\"noid\"}");
    if (strstr(q, "search/categories"))
        return "{\"data\":[{\"id\":\"33214\",\"name\":\"Some Game\",\"box_art_url\":\"https://x/art/33214-52x72.jpg\"},"
               "{\"id\":\"no number\",\"name\":\"bad\"}]}";
    if (!strncmp(q, "streams?game_id=33214", 21))
        return "{\"data\":[{\"user_id\":\"1\",\"user_login\":\"small\",\"user_name\":\"Small\",\"game_name\":\"Some Game\","
               "\"viewer_count\":5,\"thumbnail_url\":\"https://x/live_small-{width}x{height}.jpg\"},"
               "{\"user_id\":\"2\",\"user_login\":\"big\",\"user_name\":\"Big\",\"game_name\":\"Some Game\",\"viewer_count\":900},"
               "{\"user_id\":\"3\",\"user_login\":\"\",\"viewer_count\":99999}]}";
    if (!strncmp(q, "users?", 6)) return "{\"data\":[{\"id\":\"2\",\"profile_image_url\":\"https://x/big.png\"}]}";
    if (!strncmp(q, "videos?", 7))
        return "{\"data\":[{\"id\":\"2233445566\",\"title\":\"Stream\",\"duration\":\"1h2m3s\",\"view_count\":12,"
               "\"published_at\":\"2026-11-20T18:00:00Z\",\"thumbnail_url\":\"https://x/v/%{width}x%{height}.jpg\"},"
               "{\"id\":\"not-a-number\"},{\"id\":\"77\",\"thumbnail_url\":\"https://vod-secure.twitch.tv/_404/404_processing_%{width}x%{height}.png\","
               "\"created_at\":\"2026-11-21T00:00:00Z\"}]}";
    if (!strncmp(q, "clips?", 6))
        return "{\"data\":[{\"id\":\"FunnyClip-abc_123\",\"title\":\"Clip\",\"duration\":27.6,\"view_count\":99,"
               "\"thumbnail_url\":\"https://x/c.jpg\"},{\"id\":\"bad slug!\"},{\"id\":\"Tiny0\",\"duration\":0.4}]}";
    if (!strncmp(q, "streams?user_login=", 19)) return "{\"data\":[{\"user_login\":\"me\",\"game_id\":\"509658\"}]}";
    if (!strncmp(q, "streams?", 8))
        return "{\"data\":[{\"user_id\":\"11\",\"user_login\":\"alpha\",\"viewer_count\":3},{\"user_id\":\"22\","
               "\"user_login\":\"Me\",\"viewer_count\":9},{\"user_id\":\"33\",\"user_login\":\"gamma\",\"viewer_count\":7}]}";
    return NULL;
}

/* ---- the checks ---- */

static void sized(void)
{
    char b[300];
    CHECK(!strcmp(api_sized("https://x/art/33214-52x72.jpg", 144, 192, b, sizeof b), "https://x/art/33214-144x192.jpg"));
    CHECK(!strcmp(api_sized("https://x/live-{width}x{height}.jpg", 320, 180, b, sizeof b), "https://x/live-320x180.jpg"));
    CHECK(!strcmp(api_sized("https://x/v/%{width}x%{height}.jpg", 320, 180, b, sizeof b), "https://x/v/320x180.jpg"));
    CHECK(!strcmp(api_sized("https://x/a-1x2.jpeg", 3, 4, b, sizeof b), "https://x/a-3x4.jpeg"));
    CHECK(!strcmp(api_sized("https://x/a-1x2.gif", 3, 4, b, sizeof b), "https://x/a-1x2.gif"));
    CHECK(!strcmp(api_sized("https://x/a1x2.png", 3, 4, b, sizeof b), "https://x/a1x2.png"));
    CHECK(api_sized("http://x/a.png", 3, 4, b, sizeof b) == NULL);
    CHECK(api_sized(NULL, 3, 4, b, sizeof b) == NULL);
    CHECK(api_duration_s("1h2m3s") == 3723);
    CHECK(api_duration_s("45m") == 2700);
    CHECK(api_duration_s("7s") == 7);
    CHECK(api_duration_s("") == 0);
    CHECK(api_duration_s("3s2m") == 0);
    CHECK(api_duration_s("1h1h") == 0);
    CHECK(api_duration_s("x") == 0);
    CHECK(api_duration_s(NULL) == 0);
    char q[420];
    api_search_query("  gta v \t", q, sizeof q);
    CHECK(!strcmp(q, "gta v"));
    char longq[300];
    memset(longq, 'a', 150);
    longq[150] = 0;
    api_search_query(longq, q, sizeof q);
    CHECK(strlen(q) == 100);
}

static void failures(void)
{
    /* a failed Twitch request is an error, not an empty list */
    twitch = none;
    CHECK(route(api_search, "q=failsearch") == 502 && !strcmp(r_body, "{\"error\":\"twitch\"}"));
    CHECK(route(api_category, "id=33214") == 502 && !strcmp(r_body, "{\"error\":\"twitch\"}"));
    CHECK(route(api_channel_videos, "id=12826") == 502);
    CHECK(route(api_channel_clips, "id=12826") == 502);
    twitch = half;
    CHECK(route(api_search, "q=halfsearch") == 502);
    CHECK(route(api_category, "id=abc") == 400 && !strcmp(r_body, "{\"error\":\"bad id\"}"));
    CHECK(route(api_category, "id=1234567890123") == 400);
    CHECK(route(api_category, "") == 400);
    CHECK(route(api_channel_clips, "id=-1") == 400);
    /* a switcher list without any answer: error, and still the lists that are on */
    twitch = none;
    CHECK(route(api_lists, "name=top_streams") == 502);
    CHECK(!strcmp(r_body, "{\"error\":\"twitch\",\"name\":\"top_streams\",\"enabled\":[\"followed\",\"same_game\","
                          "\"same_game_language\",\"history\",\"top_streams\",\"top_language\"],\"playing\":false}"));
    CHECK(route(api_lists, "name=nonsense") == 404 && !strcmp(r_body, "{\"error\":\"unknown list\"}"));
    CHECK(route(api_lists, "name=Followed") == 404);
    /* an empty query is an empty answer without asking Twitch */
    int before = n_helix;
    CHECK(route(api_search, "q=") == 200 && !strcmp(r_body, "{\"items\":[],\"categories\":[]}"));
    CHECK(route(api_search, "") == 200 && n_helix == before);
}

static void browse(void)
{
    twitch = browse_twitch;
    CHECK(route(api_search, "q=okSearch") == 200);
    CHECK(!strcmp(r_body,
        "{\"items\":[{\"id\":\"4711\",\"favorite\":true,\"login\":\"somechannel\",\"name\":\"SomeChannel\",\"category\":null,"
        "\"title\":null,\"live\":true,\"avatar\":\"https://x/a.png\"},{\"login\":\"noid\",\"name\":null,\"category\":null,"
        "\"title\":null,\"live\":false,\"avatar\":null}],\"categories\":[{\"id\":\"33214\",\"name\":\"Some Game\","
        "\"image\":\"https://x/art/33214-144x192.jpg\"}]}"));
    /* kept 30 s per lower-case query: the same words again do not ask Twitch */
    int before = n_helix;
    CHECK(route(api_search, "q=OKSEARCH") == 200 && n_helix == before);
    CHECK(strstr(r_body, "\"somechannel\"") != NULL);

    CHECK(route(api_category, "id=33214") == 200);
    CHECK(!strcmp(r_body,
        "{\"name\":\"Some Game\",\"items\":[{\"id\":\"2\",\"favorite\":false,\"login\":\"big\",\"name\":\"Big\","
        "\"category\":\"Some Game\",\"title\":null,\"viewers\":900,\"image\":null,\"avatar\":\"https://x/big.png\"},"
        "{\"id\":\"1\",\"favorite\":false,\"login\":\"small\",\"name\":\"Small\",\"category\":\"Some Game\",\"title\":null,"
        "\"viewers\":5,\"image\":\"https://x/live_small-320x180.jpg\"}]}"));

    CHECK(route(api_channel_videos, "id=12826") == 200);
    CHECK(!strcmp(r_body,
        "{\"items\":[{\"vod_id\":\"2233445566\",\"title\":\"Stream\",\"name\":null,\"image\":\"https://x/v/320x180.jpg\","
        "\"duration_s\":3723,\"views\":12,\"date\":\"2026-11-20T18:00:00Z\"},{\"vod_id\":\"77\",\"title\":null,\"name\":null,"
        "\"image\":null,\"duration_s\":0,\"views\":0,\"date\":\"2026-11-21T00:00:00Z\"}]}"));

    CHECK(route(api_channel_clips, "id=12826") == 200);
    CHECK(!strcmp(r_body,
        "{\"items\":[{\"clip\":\"FunnyClip-abc_123\",\"title\":\"Clip\",\"name\":null,\"image\":\"https://x/c.jpg\","
        "\"duration_s\":27,\"views\":99,\"date\":null},{\"clip\":\"Tiny0\",\"title\":null,\"name\":null,\"image\":null,"
        "\"duration_s\":1,\"views\":0,\"date\":null}]}"));
}

static void lists(void)
{
    twitch = browse_twitch;
    /* the playing channel ("me", any case) is left out; history keeps the history order; favourites from the table */
    snprintf(playing, sizeof playing, "me");
    CHECK(route(api_lists, "name=history") == 200);
    CHECK(strstr(r_body, "\"name\":\"history\"") && strstr(r_body, "\"playing\":true"));
    CHECK(strstr(r_body, "\"Me\"") == NULL);
    CHECK(strstr(r_body, "\"login\":\"alpha\"") != NULL);
    CHECK(route(api_lists, "name=top_streams") == 200);
    const char *g = strstr(r_body, "gamma"), *a = strstr(r_body, "alpha");
    CHECK(g && a && g < a);                             /* most viewers first */
    CHECK(strstr(r_body, "\"image\":null,\"avatar\":null,\"favorite\":false") != NULL);
    CHECK(route(api_lists, "name=same_game") == 200 && strstr(r_body, "gamma"));
    playing[0] = 0;
    CHECK(route(api_lists, "name=same_game_language") == 200 && strstr(r_body, "\"items\":[]"));
    /* the lists switched on; none -> followed (SwitcherNav.enabled) */
    prefs_on[5] = 0;
    CHECK(route(api_lists, NULL) == 200);
    CHECK(strstr(r_body, "\"enabled\":[\"followed\",\"same_game\",\"same_game_language\",\"history\",\"top_streams\"]"));
    for (int i = 0; i < 6; i++) prefs_on[i] = 0;
    route(api_lists, "name=top_language");
    CHECK(strstr(r_body, "\"enabled\":[\"followed\"]") != NULL);
    for (int i = 0; i < 6; i++) prefs_on[i] = 1;
}

static void live(void)
{
    /* followed live: favourites first, failures are an empty list, a filled list is kept 20 s */
    followed_rc = -1;
    CHECK(route(api_live, "") == 200 && !strcmp(r_body, "{\"items\":[]}"));
    followed_rc = 0;
    CHECK(route(api_live, "") == 200);
    CHECK(!strcmp(r_body,
        "{\"items\":[{\"id\":\"22\",\"login\":\"beta\",\"name\":\"Beta\",\"category\":\"\",\"title\":\"\",\"viewers\":10,"
        "\"image\":null,\"avatar\":null,\"favorite\":true},{\"id\":\"11\",\"login\":\"alpha\",\"name\":\"alpha\","
        "\"category\":\"\",\"title\":\"\",\"viewers\":50,\"image\":null,\"avatar\":null,\"favorite\":false}]}"));
    followed_rc = -1;
    CHECK(route(api_live, "") == 200 && strstr(r_body, "beta"));   /* from the cache */

    Item m;
    memset(&m, 0, sizeof m);
    snprintf(m.login, sizeof m.login, "x");
    snprintf(m.thumb, sizeof m.thumb, "https://t/live_user_x-{width}x{height}.jpg");
    JsonW w;
    jw_init(&w, 0);
    api_card_json(&w, &m, NULL);
    CHECK(!strcmp(jw_cstr(&w), "{\"login\":\"x\",\"name\":\"x\",\"category\":\"\",\"title\":\"\",\"viewers\":0,"
                               "\"image\":\"https://t/live_user_x-800x450.jpg\",\"avatar\":null,\"favorite\":false}"));
    jw_free(&w);
}

int main(void)
{
    sized();
    failures();
    browse();
    lists();
    live();
    api_browse_quit();
    printf("test_api_browse: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
