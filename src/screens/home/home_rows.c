/*
 * The rows of the home screen (home.md 4.3, home-13 to home-19, home-34): the kind table and the order of
 * HomeActivity.builtInRows / HomeRowOrder.kt, the loaders of HomeData.kt and the apihelpers (FollowedGames, TopGames,
 * LiveStreamHistory, PastBroadcast), and the saved home screen of HomeCache.kt as a JSON blob.
 * Loaders run on the ui lane (jobs.h) and swallow their errors like Android: a failed row comes back empty (and
 * marked failed), so it is hidden and never fails the page (home-v1).
 * Signed out the page shows what everybody may see: top streams, top categories and the top
 * streams in the viewer's language, over GQL (tw_browse.h), and "Continue watching", which is local.
 */
#include "home.h"

#include "account.h"
#include "clipsfeed.h"
#include "clock.h"
#include "filter.h"
#include "jobs.h"
#include "jw.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "tw_schedule.h"
#include "tapi.h"
#include "tr.h"
#include "tw_browse.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const HomeRowKind KINDS[RK__N] = {
    { "followed_live", S_home_row_followed_live, PREF_pref_show_Followed, ROW_FOLLOWED_LIVE },
    { "upcoming", S_webos_plan_row, PREF_pref_show_upcoming, ROW_UPCOMING },
    { "live_history", S_home_row_live_history, PREF_pref_show_LiveStreamHistory, ROW_LIVE_HISTORY },
    { "continue_watching", S_home_row_continue_watching, PREF_pref_show_VodHistory, ROW_CONTINUE },
    { "followed_channels", S_home_row_followed_channels, PREF_pref_show_FollowedChannels, ROW_FOLLOWED_CHANNELS },
    { "clips", S_home_row_clips, PREF_pref_clips_row, ROW_CLIPS },
    { "clips_surprise", S_home_row_clips_surprise, PREF_pref_clips_surprise_row, ROW_CLIPS_SURPRISE },
    { "followed_categories", S_home_row_followed_categories, PREF_pref_show_FollowedGames, ROW_FOLLOWED_CATEGORIES },
    { "past_broadcasts", S_home_row_past_broadcasts, PREF_pref_show_PastBroadcasts, ROW_PAST_BROADCASTS },
    { "top_categories", S_home_row_top_categories, PREF_pref_show_top_games, ROW_TOP_CATEGORIES },
    { "top_streams", S_home_row_top_streams, PREF_pref_show_top_streamers, ROW_TOP_STREAMS },
    { "language_streams", S_home_row_language_streams, PREF_pref_show_language_row, ROW_LANGUAGE_STREAMS },
};

const HomeRowKind *home_row_kind(int k) { return k >= 0 && k < RK__N ? &KINDS[k] : NULL; }

int home_row_by_id(const char *id)
{
    for (int k = 0; id && k < RK__N; k++)
        if (!strcmp(KINDS[k].id, id)) return k;
    return -1;
}

int home_row_order_of(const char *saved, int out[RK__N])
{
    int n = 0, used[RK__N] = { 0 };
    const char *p = saved ? saved : "";
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        while (len && (*p == ' ' || *p == '\t')) { p++; len--; }        /* String.trim */
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        char id[48];
        if (len < sizeof id) {
            memcpy(id, p, len);
            id[len] = 0;
            int k = home_row_by_id(id);
            if (k >= 0 && !used[k]) { used[k] = 1; out[n++] = k; }
        }
        if (!e) break;
        p = e + 1;
    }
    for (int k = 0; k < RK__N; k++) {
        if (used[k]) continue;
        int at = n;
        /* an order saved before the row existed: beside the live channels, not at the very end */
        for (int i = 0; k == RK_UPCOMING && i < n; i++) if (out[i] == RK_FOLLOWED_LIVE) at = i + 1;
        memmove(out + at + 1, out + at, sizeof *out * (size_t)(n - at));
        out[at] = k;
        n++;
    }
    return n;
}

int home_row_order(int out[RK__N])
{
    char saved[512];
    pref_str_copy(PREF_pref_row_order, saved, sizeof saved);
    return home_row_order_of(saved, out);
}

int home_row_on(int k) { return k >= 0 && k < RK__N && pref_bool(KINDS[k].pref); }

/* Streams before categories, unless the user has an order of his own. The language row is off by default, for people
 * who have rows of their own; here it shows until the user switches it off himself. */
int home_rows_public(int out[RK__N])
{
    static const int def[] = { RK_CONTINUE, RK_TOP_STREAMS, RK_TOP_CATEGORIES, RK_LANGUAGE_STREAMS };
    enum { N = sizeof def / sizeof def[0] };
    int order[RK__N], n = 0, total = N;
    memcpy(order, def, sizeof def);
    if (pref_is_set(PREF_pref_row_order)) total = home_row_order(order);
    for (int i = 0; i < total; i++) {
        int k = order[i], known = 0;
        for (int j = 0; j < N; j++) known |= def[j] == k;
        if (known && (home_row_on(k) || (k == RK_LANGUAGE_STREAMS && !pref_is_set(PREF_pref_show_language_row)))) out[n++] = k;
    }
    return n;
}

/* ---- loaders (worker) ---- */

static TapiOpts opts(void)
{
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    o.timeout_ms = 3000;          /* HelixApi / GqlApi: 3000 ms */
    return o;
}

static void cp(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

static int by_viewers_desc(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    if (x->viewers != y->viewers) return x->viewers > y->viewers ? -1 : 1;
    return x->rank - y->rank;     /* stable: Kotlin sortedByDescending keeps the order of equal ones */
}

static void sort_viewers(ItemList *l)
{
    for (int i = 0; i < l->n; i++) l->v[i].rank = i;
    qsort(l->v, (size_t)l->n, sizeof *l->v, by_viewers_desc);
    for (int i = 0; i < l->n; i++) l->v[i].rank = 0;
}

/* HelixParser.parseStreams on a streams answer: drops empty display names, filters (addIfNotFiltered), avatars. */
static int streams(const TapiOpts *o, const char *path, RowType row, int sort, ItemList *out)
{
    Sj *root = NULL;
    int st = tapi_helix(o, path, &root);
    if (st != 200 || !root || sj_get(root, "error")) { sj_free(root); out->failed = 1; return -1; }
    tapi_items(out, sj_get(root, "data"), tapi_item_stream, row);
    sj_free(root);
    filter_apply(out);
    tapi_users_fill(o, out);
    if (sort) sort_viewers(out);
    return 0;
}

static const char *num_or_str(const Sj *o, const char *key, char *buf, size_t n)
{
    const char *s = sj_str(o, key);
    if (*s) return s;
    if (!sj_has(o, key)) return "";
    snprintf(buf, n, "%lld", sj_ll(o, key, 0));
    return buf;
}

/* GqlParser.parseGame: id, displayName (title + game name), boxArtURL, viewersCount; only viewers > 0, filters. */
static void gql_game(ItemList *out, const Sj *node, RowType row)
{
    if (!node) return;
    long long viewers = sj_ll(node, "viewersCount", 0);
    if (viewers <= 0) return;
    Item *it = items_add(out);
    if (!it) return;
    char buf[32];
    it->kind = IT_GAME;
    it->row = row;
    cp(it->id, sizeof it->id, num_or_str(node, "id", buf, sizeof buf));
    cp(it->name, sizeof it->name, sj_str(node, "displayName"));
    cp(it->game, sizeof it->game, it->name);
    cp(it->title, sizeof it->title, it->name);
    cp(it->game_id, sizeof it->game_id, it->id);
    cp(it->box_art, sizeof it->box_art, sj_str(node, "boxArtURL"));
    it->viewers = viewers;
    if (filter_hides_item(it)) out->n--;
}

/* GqlApi.kt:34-37, the first page only (home.md 4.5) */
static const char TOP_GAMES_BODY[] =
    "{\"query\":\"query {\\r\\n    games(first:100){    \\r\\n        edges {\\r\\n            node {\\r\\n"
    "                id\\r\\n                displayName\\r\\n                viewersCount\\r\\n"
    "            boxArtURL(width:245, height:342)\\r\\n            }\\r\\n            cursor\\r\\n        }\\r\\n"
    "    }\\r\\n}\",\"variables\":{}}";

static int top_categories(const TapiOpts *o, ItemList *out)
{
    Sj *root = NULL;
    if (tapi_gql(o, TOP_GAMES_BODY, &root) != 200 || !root) { sj_free(root); out->failed = 1; return -1; }
    const Sj *edges = sj_get(sj_get(sj_get(root, "data"), "games"), "edges");
    for (int i = 0; i < sj_len(edges); i++) gql_game(out, sj_get(sj_at(edges, i), "node"), ROW_TOP_CATEGORIES);
    sj_free(root);
    return 0;
}

/* GqlApi.kt:46-49 with the signed-in login; FollowedGames.kt: viewers > 0, filters, by viewers desc */
static int followed_categories(const TapiOpts *o, const HomeLoadCtx *c, ItemList *out)
{
    if (!c->login[0]) { out->failed = 1; return -1; }
    char login[64];
    size_t j = 0;
    for (const char *p = c->login; *p && j + 1 < sizeof login; p++)   /* logins are a-z0-9_ */
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')
            login[j++] = *p;
    login[j] = 0;
    char body[600];
    snprintf(body, sizeof body,
             "{\"query\":\"query {\\r\\n  user(login: \\\"%s\\\") {\\r\\n    followedGames(first: 100)\\r\\n    {\\r\\n"
             "        nodes\\r\\n        {\\r\\n            id\\r\\n            displayName\\r\\n            boxArtURL\\r\\n"
             "            viewersCount \\r\\n        }\\r\\n    }\\r\\n  }\\r\\n}\"}", login);
    Sj *root = NULL;
    if (tapi_gql(o, body, &root) != 200 || !root) { sj_free(root); out->failed = 1; return -1; }
    const Sj *nodes = sj_get(sj_get(sj_get(sj_get(root, "data"), "user"), "followedGames"), "nodes");
    for (int i = 0; i < sj_len(nodes); i++) gql_game(out, sj_at(nodes, i), ROW_FOLLOWED_CATEGORIES);
    sj_free(root);
    sort_viewers(out);
    return 0;
}

/* LiveStreamHistory.getLiveChannels: streams?user_id=a&user_id=b (no "first"), filters, avatars, history order */
static int live_history(const TapiOpts *o, const HomeLoadCtx *c, ItemList *out)
{
    if (c->n_ids <= 0) return 0;
    size_t cap = (size_t)c->n_ids * 34 + 32, len = 0;
    char *path = malloc(cap);
    if (!path) { out->failed = 1; return -1; }
    len = (size_t)snprintf(path, cap, "streams?");
    for (int i = 0; i < c->n_ids && i < 100; i++)
        len += (size_t)snprintf(path + len, cap - len, "%suser_id=%s", i ? "&" : "", c->ids[i]);
    ItemList l = { 0 };
    int rc = streams(o, path, ROW_LIVE_HISTORY, 0, &l);
    free(path);
    if (rc) { items_free(&l); out->failed = 1; return -1; }
    for (int i = 0; i < c->n_ids; i++)
        for (int j = 0; j < l.n; j++)
            if (!strcmp(l.v[j].user_id, c->ids[i])) {
                Item *it = items_add(out);
                if (it) *it = l.v[j];
                break;
            }
    items_free(&l);
    return 0;
}

static int by_published_desc(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    if (x->published_ms != y->published_ms) return x->published_ms > y->published_ms ? -1 : 1;
    return x->rank - y->rank;
}

/* The per-channel videos of "Past broadcasts", PB_PARALLEL at a time (before, one after another:
 * 20 favourites were 20 round trips in a row). Threads take the next channel until none is left, like clipsfeed.c's
 * fetch_all; how many requests really run at once is net.c's gate. Each answer lands in its channel's slot, so the
 * merge below sees the channels' order as before. Only the job's own thread (the coordinator) may ask
 * jobs_cancelled(), the flag belongs to its worker. */
enum { PB_PARALLEL = 6 };

typedef struct {
    const TapiOpts *o;
    const ItemList *users;
    ItemList *lists;              /* [users->n]: the channel's videos that have a thumbnail */
    SDL_atomic_t next, stop;
} PbFetch;

static void pb_videos(const TapiOpts *o, const Item *user, ItemList *out)
{
    char q[96];
    snprintf(q, sizeof q, "videos?user_id=%s&first=5&type=archive", user->user_id);
    Sj *vr = NULL;
    if (tapi_helix(o, q, &vr) == 200 && vr) {
        ItemList v = { 0 };
        tapi_items(&v, sj_get(vr, "data"), tapi_item_video, ROW_PAST_BROADCASTS);
        for (int i = 0; i < v.n; i++) {
            if (!v.v[i].thumb[0]) continue;
            Item *it = items_add(out);
            if (!it) break;
            *it = v.v[i];
            cp(it->avatar, sizeof it->avatar, user->avatar);
        }
        items_free(&v);
    }
    sj_free(vr);
}

static void pb_loop(PbFetch *f, int coordinator)
{
    for (;;) {
        if (coordinator && jobs_cancelled()) SDL_AtomicSet(&f->stop, 1);
        if (SDL_AtomicGet(&f->stop)) return;
        int u = SDL_AtomicAdd(&f->next, 1);
        if (u >= f->users->n) return;
        pb_videos(f->o, &f->users->v[u], &f->lists[u]);
    }
}

static int pb_thread(void *ud)
{
    pb_loop(ud, 0);
    return 0;
}

/* PastBroadcast.getList: favourites only; users?id=... once, then per channel videos?user_id=&first=5&type=archive
 * (in parallel, see PbFetch); videos without a thumbnail (still recording) dropped; newest first. Resume positions:
 * home.c (main thread). */
static int past_broadcasts(const TapiOpts *o, const HomeLoadCtx *c, ItemList *out)
{
    if (c->n_ids <= 0) return 0;
    size_t cap = (size_t)c->n_ids * 30 + 16, len = 0;
    char *path = malloc(cap);
    if (!path) { out->failed = 1; return -1; }
    len = (size_t)snprintf(path, cap, "users");
    for (int i = 0; i < c->n_ids && i < 100; i++)
        len += (size_t)snprintf(path + len, cap - len, "%cid=%s", i ? '&' : '?', c->ids[i]);
    Sj *root = NULL;
    int st = tapi_helix(o, path, &root);
    free(path);
    if (st != 200 || !root) { sj_free(root); out->failed = 1; return -1; }
    ItemList users = { 0 };
    tapi_items(&users, sj_get(root, "data"), tapi_item_user, ROW_PAST_BROADCASTS);
    sj_free(root);
    PbFetch f;
    memset(&f, 0, sizeof f);
    f.o = o;
    f.users = &users;
    f.lists = calloc((size_t)(users.n ? users.n : 1), sizeof *f.lists);
    if (!f.lists) { items_free(&users); out->failed = 1; return -1; }
    SDL_Thread *th[PB_PARALLEL];
    int nt = 0;
    for (int k = 1; k < PB_PARALLEL && k < users.n; k++) {
        th[nt] = SDL_CreateThread(pb_thread, "home-pb", &f);
        if (th[nt]) nt++;
    }
    pb_loop(&f, 1);
    for (int k = 0; k < nt; k++) SDL_WaitThread(th[k], NULL);
    for (int u = 0; u < users.n; u++) {
        for (int i = 0; i < f.lists[u].n; i++) {
            Item *it = items_add(out);
            if (!it) break;
            *it = f.lists[u].v[i];
        }
        items_free(&f.lists[u]);
    }
    free(f.lists);
    items_free(&users);
    for (int i = 0; i < out->n; i++) out->v[i].rank = i;
    qsort(out->v, (size_t)out->n, sizeof *out->v, by_published_desc);
    for (int i = 0; i < out->n; i++) out->v[i].rank = 0;
    return 0;
}

static int by_start(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    if (x->started_ms != y->started_ms) return x->started_ms < y->started_ms ? -1 : 1;
    return strcmp(x->login, y->login);
}

/* "Live soon": the favourites that plan a stream within the next 24 hours, by time. One request
 * per channel, one after another; tw_schedule.c keeps the answers, so a reload asks nothing. After UPCOMING_RUN requests
 * the job ends with a cursor and home.c submits it again: other idle jobs (notify) get their turn. No answer ends the
 * round (-1); the next one goes on with the channels still missing. */
#define UPCOMING_MS (24 * 3600000LL)
enum { UPCOMING_RUN = 8 };

static int upcoming(const HomeLoadCtx *c, ItemList *out)
{
    static int asked;             /* of the whole round, for the log line; only one JP_IDLE job runs at a time */
    static Uint32 busy;
    Uint32 t0 = now_ms();
    int before = tw_schedule_requests(), rc = 0;
    for (int i = 0; i < c->n_ids && i < 100 && !rc; i++) {
        SchedNext p;
        int has = 0;
        if (tw_schedule_requests() - before >= UPCOMING_RUN) rc = 1;
        else if (jobs_cancelled() || (has = tw_schedule_next(c->ids[i], &p)) < 0) rc = -1;
        if (rc || !has || p.start_ms > wall_ms() + UPCOMING_MS) continue;
        Item *it = items_add(out);
        if (!it) break;
        it->kind = IT_CHANNEL;
        cp(it->id, sizeof it->id, c->ids[i]);
        cp(it->user_id, sizeof it->user_id, c->ids[i]);
        cp(it->login, sizeof it->login, p.login);
        cp(it->name, sizeof it->name, p.name);
        cp(it->title, sizeof it->title, p.title);
        cp(it->game_id, sizeof it->game_id, p.game_id);
        cp(it->game, sizeof it->game, p.game);
        it->started_ms = p.start_ms;
    }
    asked += tw_schedule_requests() - before;
    busy += now_ms() - t0;
    if (rc) return rc;
    qsort(out->v, (size_t)out->n, sizeof *out->v, by_start);
    filter_apply(out);
    TapiOpts o = { NETP_BACKGROUND, 3000, 0 };
    tapi_users_fill(&o, out);
    if (asked) LOGAI(LA_NAV, "home: live soon: %d of %d favourites, %d requests in %u ms", out->n, c->n_ids, asked,
                     (unsigned)busy);
    asked = 0;
    busy = 0;
    return 0;
}

int home_upcoming_over(const Item *it) { return it->started_ms <= wall_ms() - SCHED_LATE_MS; }

int home_load_row(int k, const HomeLoadCtx *c, ItemList *out)
{
    TapiOpts o = opts();
    char path[96];
    int rc = 0;
    switch (k) {
    case RK_FOLLOWED_LIVE:
        rc = tw_followed_live(&o, out);
        if (!rc) filter_apply(out);
        /* "Favourites before the followed streams": before, only zapping honoured it */
        if (!rc && pref_bool(PREF_pref_favorites_in_front_of_followed)) tw_favourites_front(out);
        break;
    case RK_UPCOMING:
        out->cursor[0] = 0;
        rc = upcoming(c, out);
        if (rc > 0) { items_free(out); cp(out->cursor, sizeof out->cursor, "more"); return 0; }
        break;
    case RK_LIVE_HISTORY: rc = live_history(&o, c, out); break;
    case RK_FOLLOWED_CHANNELS: rc = tw_followed_channels(&o, out); break;
    case RK_CLIPS:
    case RK_CLIPS_SURPRISE: {
        ItemList top = { 0 }, sur = { 0 };
        rc = clipsfeed_home_rows(&top, &sur);
        ItemList *mine = k == RK_CLIPS ? &top : &sur;
        for (int i = 0; !rc && i < mine->n; i++) {
            Item *it = items_add(out);
            if (!it) break;
            *it = mine->v[i];
            it->row = KINDS[k].row;
        }
        items_free(&top);
        items_free(&sur);
        break;
    }
    case RK_FOLLOWED_CATEGORIES: rc = followed_categories(&o, c, out); break;
    case RK_PAST_BROADCASTS: rc = past_broadcasts(&o, c, out); break;
    case RK_TOP_CATEGORIES: rc = top_categories(&o, out); break;
    /* signed out Helix gives no streams: the directory over GQL, viewers first (30 streams, avatars included) */
    case RK_TOP_STREAMS:
        rc = acc_signed_in() ? streams(&o, "streams?&first=100", ROW_TOP_STREAMS, 1, out)
                             : twb_streams_sorted(NULL, NULL, TWB_SORT_VIEWERS, NULL, out);
        break;
    case RK_LANGUAGE_STREAMS:
        snprintf(path, sizeof path, "streams?&first=100&language=%s", c->lang[0] ? c->lang : "en");
        rc = acc_signed_in() ? streams(&o, path, ROW_LANGUAGE_STREAMS, 1, out)
                             : twb_streams_sorted(NULL, c->lang, TWB_SORT_VIEWERS, NULL, out);
        break;
    default: break;                 /* RK_CONTINUE is local: home_continue_items */
    }
    if (rc) {
        items_free(out);
        out->failed = 1;
        return -1;
    }
    for (int i = 0; i < out->n; i++) out->v[i].row = KINDS[k].row;
    return 0;
}

/* UserSession.vodHistoryToItems over VodInfoDao.getHistory (last_access and channel_name_english not null), newest
 * first; Movie.resumeProgressPercent = position * 100 / duration. */
void home_continue_items(ItemList *out)
{
    enum { MAXV = 200 };
    VodRow *rows = calloc(MAXV, sizeof *rows);
    if (!rows) return;
    int n = vodhist_list(rows, MAXV);
    for (int i = 0; i < n; i++) {
        const VodRow *r = &rows[i];
        if (!r->last_access[0] || !r->channel_name_english[0]) continue;
        Item *it = items_add(out);
        if (!it) break;
        it->kind = IT_VOD;
        it->row = ROW_CONTINUE;
        it->vod_type = VOD_ARCHIVE;
        snprintf(it->id, sizeof it->id, "%lld", r->broadcast_id);
        it->vod_id = r->broadcast_id;
        cp(it->title, sizeof it->title, r->title);
        cp(it->name, sizeof it->name, r->channel_name);
        cp(it->login, sizeof it->login, r->channel_name_english);
        cp(it->user_id, sizeof it->user_id, r->channel_id);
        cp(it->avatar, sizeof it->avatar, r->logo_image);
        cp(it->thumb, sizeof it->thumb, r->video_thumbnail);
        cp(it->game, sizeof it->game, r->category_name);
        it->duration_s = (int)r->vod_legth_s;
        it->views = -1;
        it->progress_pct = r->vod_legth_s > 0 ? (int)(r->position_s * 100 / r->vod_legth_s) : -1;
    }
    free(rows);
}

/* ---- saved home screen: {"v":1,"rows":[{"id":"followed_live","items":[{...}]}]} (fields that are set only) ---- */

#define CACHE_VERSION 1

static void kstr(JsonW *w, const char *k, const char *v) { if (v && *v) jw_kstr(w, k, v); }
static void kint(JsonW *w, const char *k, long long v, long long def) { if (v != def) jw_kint(w, k, v); }

char *home_cache_pack(const HomeCacheRow *rows, int n, size_t *len)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kint(&w, "v", CACHE_VERSION);
    jw_key(&w, "rows");
    jw_arr(&w);
    for (int r = 0; r < n; r++) {
        if (rows[r].kind < 0 || rows[r].kind >= RK__N || rows[r].items.n <= 0) continue;
        jw_obj(&w);
        jw_kstr(&w, "id", KINDS[rows[r].kind].id);
        jw_key(&w, "items");
        jw_arr(&w);
        for (int i = 0; i < rows[r].items.n; i++) {
            const Item *it = &rows[r].items.v[i];
            jw_obj(&w);
            jw_kint(&w, "k", it->kind);
            kstr(&w, "id", it->id);
            kstr(&w, "uid", it->user_id);
            kstr(&w, "login", it->login);
            kstr(&w, "name", it->name);
            kstr(&w, "title", it->title);
            kstr(&w, "gid", it->game_id);
            kstr(&w, "game", it->game);
            kstr(&w, "lang", it->language);
            kstr(&w, "type", it->type);
            kstr(&w, "thumb", it->thumb);
            kstr(&w, "avatar", it->avatar);
            kstr(&w, "box", it->box_art);
            kstr(&w, "creator", it->creator);
            kint(&w, "viewers", it->viewers, 0);
            kint(&w, "views", it->views, 0);
            kint(&w, "followers", it->followers, 0);
            kint(&w, "dur", it->duration_s, 0);
            kint(&w, "off", it->offset_s, -1);
            kint(&w, "pct", it->progress_pct, -1);
            kint(&w, "vt", it->vod_type, 0);
            kint(&w, "started", it->started_ms, 0);
            kint(&w, "pub", it->published_ms, 0);
            kint(&w, "vod", it->vod_id, 0);
            kint(&w, "live", it->live, 0);
            kint(&w, "seen", it->seen, 0);
            jw_end(&w);
        }
        jw_end(&w);
        jw_end(&w);
    }
    jw_end(&w);
    jw_end(&w);
    if (w.oom) { jw_free(&w); return NULL; }
    return jw_take(&w, len);
}

int home_cache_unpack(const char *blob, size_t n, HomeCacheRow *rows, int max)
{
    if (!blob || !n) return 0;
    Sj *root = sj_parse_n(blob, n);
    if (!root || sj_ll(root, "v", 0) != CACHE_VERSION) { sj_free(root); return 0; }
    const Sj *arr = sj_get(root, "rows");
    int out = 0;
    for (int r = 0; r < sj_len(arr) && out < max; r++) {
        const Sj *row = sj_at(arr, r);
        int k = home_row_by_id(sj_str(row, "id"));
        if (k < 0) continue;
        HomeCacheRow *hr = &rows[out];
        memset(hr, 0, sizeof *hr);
        hr->kind = k;
        const Sj *items = sj_get(row, "items");
        for (int i = 0; i < sj_len(items); i++) {
            const Sj *o = sj_at(items, i);
            Item *it = items_add(&hr->items);
            if (!it) break;
            it->kind = (ItemKind)sj_ll(o, "k", 0);
            it->row = KINDS[k].row;
            cp(it->id, sizeof it->id, sj_str(o, "id"));
            cp(it->user_id, sizeof it->user_id, sj_str(o, "uid"));
            cp(it->login, sizeof it->login, sj_str(o, "login"));
            cp(it->name, sizeof it->name, sj_str(o, "name"));
            cp(it->title, sizeof it->title, sj_str(o, "title"));
            cp(it->game_id, sizeof it->game_id, sj_str(o, "gid"));
            cp(it->game, sizeof it->game, sj_str(o, "game"));
            cp(it->language, sizeof it->language, sj_str(o, "lang"));
            cp(it->type, sizeof it->type, sj_str(o, "type"));
            cp(it->thumb, sizeof it->thumb, sj_str(o, "thumb"));
            cp(it->avatar, sizeof it->avatar, sj_str(o, "avatar"));
            cp(it->box_art, sizeof it->box_art, sj_str(o, "box"));
            cp(it->creator, sizeof it->creator, sj_str(o, "creator"));
            it->viewers = sj_ll(o, "viewers", 0);
            it->views = sj_ll(o, "views", 0);
            it->followers = sj_ll(o, "followers", 0);
            it->duration_s = (int)sj_ll(o, "dur", 0);
            it->offset_s = (int)sj_ll(o, "off", -1);
            it->progress_pct = (int)sj_ll(o, "pct", -1);
            it->vod_type = (VodType)sj_ll(o, "vt", 0);
            it->started_ms = sj_ll(o, "started", 0);
            it->published_ms = sj_ll(o, "pub", 0);
            it->vod_id = sj_ll(o, "vod", 0);
            it->live = sj_ll(o, "live", 0) ? 1 : 0;
            it->seen = sj_ll(o, "seen", 0) ? 1 : 0;
        }
        if (hr->items.n > 0) out++;
        else items_free(&hr->items);
    }
    sj_free(root);
    return out;
}
