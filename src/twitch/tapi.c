/*
 * The Twitch request core (tapi.h, P13): Helix and GQL with the client ids, the user token, one
 * retry after a 401 (the authenticator of Http.kt, login_misc-8), a second try when Twitch stumbles (exchange below),
 * timeouts and priorities, pagination, the parsers of the shared types (HelixParser.kt) and the process-wide avatar
 * cache (ChannelAvatarLoader.kt). Worker threads only.
 */
#include "tapi.h"
#include "account.h"
#include "clock.h"
#include "jobs.h"
#include "log.h"
#include "twitch.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "tapi"

static void cp(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

/* testdrive tapi_401 in dev_tapi.c: Helix answers 401 so far, and Helix requests asked for
 * without a token so far (answered here, nothing is sent). */
static int helix_401, helix_no_token;

int tapi__helix_401(void) { return __atomic_load_n(&helix_401, __ATOMIC_RELAXED); }
int tapi__helix_no_token(void) { return __atomic_load_n(&helix_no_token, __ATOMIC_RELAXED); }

static NetPrio prio_of(const TapiOpts *o) { return o ? o->prio : NETP_VISIBLE; }
static long timeout_of(const TapiOpts *o) { return o && o->timeout_ms > 0 ? o->timeout_ms : 10000; }

/* ---- Twitch stumbles ----
 * A reading request gets one more try: 500 ms after a 500/502/503/504, and after a 429 once the time Twitch names in
 * Ratelimit-Reset has passed (at most 10 s; 2 s when it names none). Background requests to the same service that come
 * meanwhile wait too instead of using up the next minute's points. Sending (chat) is never repeated, and a stream start
 * has its own retry (playstart.c), so it does not wait out a 429 here. The wait ends early when the page closes. */
enum { AGAIN_MS = 500, LIMIT_DEFAULT_S = 2, LIMIT_MAX_S = 10 };
enum { SV_HELIX, SV_GQL, SV__N };
static Uint32 limited_until[SV__N];      /* SDL ticks, 0 = not limited; relaxed atomics, a late look costs one 429 */

/* 1 = the whole time passed, 0 = the job's page closed meanwhile */
static int pause_ms(Uint32 ms)
{
    Uint32 t0 = SDL_GetTicks();
    while (SDL_GetTicks() - t0 < ms) {
        if (jobs_cancelled()) return 0;
        SDL_Delay(50);
    }
    return 1;
}

static void exchange(int sv, const char *url, const NetOpts *no, int reading, Buf *out)
{
    if (no->prio >= NETP_BACKGROUND) {
        Uint32 until = __atomic_load_n(&limited_until[sv], __ATOMIC_RELAXED);
        Sint32 left = (Sint32)(until - SDL_GetTicks());
        if (until && left > 0 && left <= LIMIT_MAX_S * 1000) pause_ms((Uint32)left);
    }
    net_request_ex(url, no, out);
    if (!reading) return;
    long st = out->status;
    Uint32 wait = st == 500 || st == 502 || st == 503 || st == 504 ? AGAIN_MS : 0;
    if (st == 429) {
        long s = out->wait_s > 0 ? out->wait_s : LIMIT_DEFAULT_S;
        wait = (Uint32)(s < LIMIT_MAX_S ? s : LIMIT_MAX_S) * 1000;
        Uint32 until = SDL_GetTicks() + wait;
        __atomic_store_n(&limited_until[sv], until ? until : 1, __ATOMIC_RELAXED);
        if (no->prio == NETP_PLAY) wait = 0;
    }
    if (!wait) return;
    LOGI(TAG, "%s: HTTP %ld, once more in %u ms", sv == SV_GQL ? "gql" : "helix", st, (unsigned)wait);
    if (!pause_ms(wait)) return;
    Buf again;
    net_request_ex(url, no, &again);
    if (!again.status) { buf_free(&again); return; }     /* no answer at all: the first one says more */
    buf_free(out);
    *out = again;
}

/* One Helix exchange. Android: Authorization "Bearer <token>" and Client-ID on every Helix call (HelixApi.kt:21-27);
 * the authenticator retries a 401 once, only for api.twitch.tv requests that carried Authorization and were not
 * marked X-Twitch-Retry yet (Http.kt:30-44). Without a token no Authorization header is sent, so a 401 goes back.
 * A token whose known expiry has passed is refreshed before the first try: the round trip into
 * the 401 cost ~230 ms per request at a start after a long standby. Signed out, or with an expired sign-in
 * (acc_login_dead), the 401 is given here without asking: Helix answers nothing without a user token. */
int tapi__helix_raw(const void *opts, const char *method, const char *pq, const char *body, Buf *out)
{
    const TapiOpts *o = opts;
    memset(out, 0, sizeof *out);
    size_t ul = strlen(pq ? pq : "") + 40;
    char *url = malloc(ul);
    if (!url) return -1;
    snprintf(url, ul, "https://api.twitch.tv/helix/%s", pq ? pq : "");
    char tok[256] = "", cid[96], auth[300];
    static int told_out;                 /* once per signed-out phase, not per request */
    const char *m = method && *method ? method : "GET";
    if (!(o && o->no_auth)) acc__refresh_if_expired();
    int with_auth = !(o && o->no_auth) && acc_token(tok, sizeof tok) == 0 && tok[0];
    if (!with_auth) __atomic_fetch_add(&helix_no_token, 1, __ATOMIC_RELAXED);
    if (!with_auth && !(o && o->no_auth)) {
        out->status = 401;
        out->data = calloc(1, 1);
        if (!__atomic_exchange_n(&told_out, 1, __ATOMIC_RELAXED))
            LOGI(TAG, "helix %s %.80s not sent: %s", m, pq ? pq : "", acc_login_dead() ? "the sign-in has expired" : "signed out");
        free(url);
        return 0;
    }
    if (with_auth) __atomic_store_n(&told_out, 0, __ATOMIC_RELAXED);
    snprintf(cid, sizeof cid, "Client-ID: %s", acc__client_id());
    int is_send = !strcmp(m, "POST") || !strcmp(m, "PUT") || !strcmp(m, "PATCH");
    for (int attempt = 0; attempt < 2; attempt++) {
        const char *h[6];
        int k = 0;
        h[k++] = cid;
        if (with_auth) { snprintf(auth, sizeof auth, "Authorization: Bearer %s", tok); h[k++] = auth; }
        if (body || is_send) h[k++] = "Content-Type: application/json";
        if (attempt) h[k++] = "X-Twitch-Retry: 1";
        h[k] = NULL;
        /* net.h: body NULL = GET unless method says otherwise; a POST/PUT/PATCH without body sends an empty one
         * (Http.kt: ByteArray(0)) */
        NetOpts no = { prio_of(o), timeout_of(o), h, body ? body : is_send ? "" : NULL,
                       strcmp(m, "GET") && strcmp(m, "POST") ? m : NULL, 0 };
        exchange(SV_HELIX, url, &no, !strcmp(m, "GET"), out);
        if (out->status != 401 || !with_auth || attempt) break;
        char fresh[256];
        if (acc__refresh_on_401(tok, fresh, sizeof fresh) != 0 || !fresh[0]) break;
        cp(tok, sizeof tok, fresh);
        buf_free(out);
        memset(out, 0, sizeof *out);
    }
    if (out->status == 401) __atomic_fetch_add(&helix_401, 1, __ATOMIC_RELAXED);
    if (out->status < 200 || out->status > 299)
        LOGW(TAG, "helix %s %.80s -> HTTP %ld", m, pq ? pq : "", out->status);
    free(url);
    return 0;
}

/* GQL: Client-ID = the web client id, Content-Type application/json, no Authorization (GqlApi.kt:16-27, home.md 4.1). */
int tapi__gql_raw(const void *opts, const char *json_body, Buf *out)
{
    const TapiOpts *o = opts;
    memset(out, 0, sizeof *out);
    static const char *const h[] = { "Client-ID: " TW_GQL_CLIENT_ID, "Content-Type: application/json", NULL };
    NetOpts no = { prio_of(o), timeout_of(o), h, json_body ? json_body : "", NULL, 0 };
    exchange(SV_GQL, "https://gql.twitch.tv/gql", &no, 1, out);   /* the app sends queries only, no mutation */
    if (out->status != 200) LOGW(TAG, "gql -> HTTP %ld", out->status);
    return 0;
}

/* 2xx with a body: *root = the parsed answer (-1 when it is not JSON). Anything else: *root = NULL and the status.
 * Error bodies are not handed out, so a caller that only checks "!= 200" never leaks one. */
static int finish(Buf *b, Sj **root)
{
    if (root) *root = NULL;
    long st = b->status;
    if (st >= 200 && st < 300 && b->data && b->len) {
        Sj *r = sj_parse_n(b->data, b->len);
        buf_free(b);
        if (!r) return -1;
        if (root) *root = r;
        else sj_free(r);
        return (int)st;
    }
    buf_free(b);
    return (int)st;
}

int tapi_helix(const TapiOpts *o, const char *path_query, Sj **root)
{
    Buf b;
    tapi__helix_raw(o, "GET", path_query, NULL, &b);
    return finish(&b, root);
}

int tapi_helix_send(const TapiOpts *o, const char *method, const char *path_query, const char *json_body, Sj **root)
{
    Buf b;
    tapi__helix_raw(o, method, path_query, json_body, &b);
    return finish(&b, root);
}

int tapi_helix_paged(const TapiOpts *o, const char *path_query, int first, int max_pages, TapiPage cb, void *ud)
{
    char cursor[256] = "";
    size_t un = strlen(path_query) + sizeof cursor + 40;
    char *url = malloc(un);
    if (!url) return -1;
    int pages = 0, status = 0;
    while (pages < max_pages) {
        snprintf(url, un, "%s%sfirst=%d%s%s", path_query, strchr(path_query, '?') ? "&" : "?", first,
                 cursor[0] ? "&after=" : "", cursor);
        Sj *root = NULL;
        status = tapi_helix(o, url, &root);
        if (status != 200 || !root) { sj_free(root); break; }
        pages++;
        int stop = cb(root, ud);
        Sj *c = sj_get(sj_get(root, "pagination"), "cursor");
        cp(cursor, sizeof cursor, c && c->type == SJ_STR ? c->str : "");
        sj_free(root);
        if (stop || !cursor[0]) break;
    }
    free(url);
    return status;
}

int tapi_gql(const TapiOpts *o, const char *json_body, Sj **root)
{
    Buf b;
    tapi__gql_raw(o, json_body, &b);
    return finish(&b, root);
}

/* ---- parsers (HelixParser.kt) ---- */

/* The asString of Gson takes a number member as its text: viewer_count may come as number or string. */
static long long num_or_str(const Sj *o, const char *key) { return sj_ll(o, key, 0); }

/* parseStream (HelixParser.kt:153-167); parseStreams drops a stream with an empty display name (:49). */
int tapi_item_stream(Item *it, const Sj *s)
{
    if (!s || s->type != SJ_OBJ) return -1;
    it->kind = IT_STREAM;
    cp(it->id, sizeof it->id, sj_str(s, "id"));
    cp(it->user_id, sizeof it->user_id, sj_str(s, "user_id"));
    cp(it->login, sizeof it->login, sj_str(s, "user_login"));
    cp(it->name, sizeof it->name, sj_str(s, "user_name"));
    cp(it->title, sizeof it->title, sj_str(s, "title"));
    cp(it->game_id, sizeof it->game_id, sj_str(s, "game_id"));
    cp(it->game, sizeof it->game, sj_str(s, "game_name"));
    cp(it->language, sizeof it->language, sj_str(s, "language"));
    cp(it->type, sizeof it->type, sj_str(s, "type"));
    cp(it->thumb, sizeof it->thumb, sj_str(s, "thumbnail_url"));
    it->viewers = num_or_str(s, "viewer_count");
    it->started_ms = parse_rfc3339_ms(sj_str(s, "started_at"));
    if (it->started_ms < 0) it->started_ms = 0;
    it->live = 1;
    return it->name[0] ? 0 : -1;
}

/* parseUserObject (HelixParser.kt:202-220): thumbnail and avatar are the profile image; the description goes to
 * the title (the second line of a channel card). */
int tapi_item_user(Item *it, const Sj *u)
{
    if (!u || u->type != SJ_OBJ) return -1;
    it->kind = IT_CHANNEL;
    cp(it->id, sizeof it->id, sj_str(u, "id"));
    cp(it->user_id, sizeof it->user_id, sj_str(u, "id"));
    cp(it->login, sizeof it->login, sj_str(u, "login"));
    cp(it->name, sizeof it->name, sj_str(u, "display_name"));
    cp(it->title, sizeof it->title, sj_str(u, "description"));
    cp(it->avatar, sizeof it->avatar, sj_str(u, "profile_image_url"));
    cp(it->thumb, sizeof it->thumb, it->avatar);
    return 0;
}

int tapi_item_game(Item *it, const Sj *g)
{
    if (!g || g->type != SJ_OBJ) return -1;
    it->kind = IT_GAME;
    cp(it->id, sizeof it->id, sj_str(g, "id"));
    cp(it->game_id, sizeof it->game_id, sj_str(g, "id"));
    cp(it->name, sizeof it->name, sj_str(g, "name"));
    cp(it->game, sizeof it->game, sj_str(g, "name"));
    cp(it->box_art, sizeof it->box_art, sj_str(g, "box_art_url"));
    return 0;
}

/* TimeUtil.twitchDuration: "1h2m3s"; -1 when it does not parse (HelixParser.parseDurationSeconds). */
static int twitch_duration(const char *d)
{
    if (!d || !*d) return -1;
    int total = 0, num = 0, digits = 0;
    for (; *d; d++) {
        if (*d >= '0' && *d <= '9') { num = num * 10 + (*d - '0'); digits++; continue; }
        if (!digits || (*d != 'h' && *d != 'm' && *d != 's')) return -1;
        total += num * (*d == 'h' ? 3600 : *d == 'm' ? 60 : 1);
        num = 0;
        digits = 0;
    }
    return digits ? -1 : total;
}

int tapi_item_video(Item *it, const Sj *v)
{
    if (!v || v->type != SJ_OBJ) return -1;
    it->kind = IT_VOD;
    cp(it->id, sizeof it->id, sj_str(v, "id"));
    cp(it->user_id, sizeof it->user_id, sj_str(v, "user_id"));
    cp(it->login, sizeof it->login, sj_str(v, "user_login"));
    cp(it->name, sizeof it->name, sj_str(v, "user_name"));
    cp(it->title, sizeof it->title, sj_str(v, "title"));
    cp(it->thumb, sizeof it->thumb, sj_str(v, "thumbnail_url"));
    cp(it->language, sizeof it->language, sj_str(v, "language"));
    const char *t = sj_str(v, "type");
    it->vod_type = !strcmp(t, "highlight") ? VOD_HIGHLIGHT : !strcmp(t, "upload") ? VOD_UPLOAD : VOD_ARCHIVE;
    it->views = num_or_str(v, "view_count");
    const char *pub = sj_str(v, "published_at");
    it->published_ms = parse_rfc3339_ms(pub[0] ? pub : sj_str(v, "created_at"));
    if (it->published_ms < 0) it->published_ms = 0;
    it->vod_id = atoll(it->id);
    it->duration_s = twitch_duration(sj_str(v, "duration"));
    return 0;
}

int tapi_item_clip(Item *it, const Sj *c)
{
    if (!c || c->type != SJ_OBJ) return -1;
    it->kind = IT_CLIP;
    cp(it->id, sizeof it->id, sj_str(c, "id"));
    cp(it->user_id, sizeof it->user_id, sj_str(c, "broadcaster_id"));
    cp(it->name, sizeof it->name, sj_str(c, "broadcaster_name"));
    cp(it->creator, sizeof it->creator, sj_str(c, "creator_name"));
    cp(it->title, sizeof it->title, sj_str(c, "title"));
    cp(it->game_id, sizeof it->game_id, sj_str(c, "game_id"));
    cp(it->language, sizeof it->language, sj_str(c, "language"));
    cp(it->thumb, sizeof it->thumb, sj_str(c, "thumbnail_url"));
    it->views = num_or_str(c, "view_count");
    Sj *dur = sj_get(c, "duration");
    it->duration_s = dur && dur->type == SJ_NUM ? (int)(dur->num + 0.5) : 0;
    it->published_ms = parse_rfc3339_ms(sj_str(c, "created_at"));
    if (it->published_ms < 0) it->published_ms = 0;
    it->vod_id = atoll(sj_str(c, "video_id"));
    Sj *off = sj_get(c, "vod_offset");
    it->offset_s = off && off->type == SJ_NUM ? (int)off->num : -1;
    return 0;
}

int tapi_items(ItemList *out, const Sj *data_array, int (*parse)(Item *, const Sj *), RowType row)
{
    int n = 0;
    if (!data_array || data_array->type != SJ_ARR) return 0;
    for (const Sj *e = data_array->child; e; e = e->next) {
        Item *it = items_add(out);
        if (!it) return -1;
        if (parse(it, e) != 0) { out->n--; continue; }
        it->row = row;
        n++;
    }
    return n;
}

/* ---- avatar cache (ChannelAvatarLoader.CACHE: user id -> avatar URL and login, process-wide) ---- */

typedef struct { char id[24], avatar[320], login[64]; } Av;
static Av *avs;
static int n_avs, cap_avs;
static SDL_SpinLock av_lock;

static int av_find(const char *id)
{
    for (int i = 0; i < n_avs; i++) if (!strcmp(avs[i].id, id)) return i;
    return -1;
}

/* cacheUsers: only users with an id and a non-empty avatar */
static void av_put(const char *id, const char *avatar, const char *login)
{
    if (!id[0] || !avatar[0]) return;
    SDL_AtomicLock(&av_lock);
    int i = av_find(id);
    if (i < 0) {
        if (n_avs == cap_avs) {
            int nc = cap_avs ? cap_avs * 2 : 256;
            Av *nv = nc <= 16384 ? realloc(avs, sizeof *avs * (size_t)nc) : NULL;
            if (!nv) n_avs = 0;                  /* full: start over rather than grow without end */
            else { avs = nv; cap_avs = nc; }
        }
        if (n_avs < cap_avs) i = n_avs++;
    }
    if (i >= 0) {
        cp(avs[i].id, sizeof avs[i].id, id);
        cp(avs[i].avatar, sizeof avs[i].avatar, avatar);
        cp(avs[i].login, sizeof avs[i].login, login);
    }
    SDL_AtomicUnlock(&av_lock);
}

static int av_apply(Item *it)
{
    int hit = 0;
    SDL_AtomicLock(&av_lock);
    int i = av_find(it->user_id);
    if (i >= 0) {
        cp(it->avatar, sizeof it->avatar, avs[i].avatar);
        if (avs[i].login[0]) cp(it->login, sizeof it->login, avs[i].login);
        hit = 1;
    }
    SDL_AtomicUnlock(&av_lock);
    return hit;
}

/* HelixParser.parseUsers -> ChannelAvatarLoader.cacheUsers: every users answer fills the cache (tw_follow.c too). */
void tapi__cache_users(const Sj *data)
{
    for (const Sj *e = data && data->type == SJ_ARR ? data->child : NULL; e; e = e->next)
        av_put(sj_str(e, "id"), sj_str(e, "profile_image_url"), sj_str(e, "login"));
}

void tapi__cache_user(const char *id, const char *avatar, const char *login)
{
    av_put(id ? id : "", avatar ? avatar : "", login ? login : "");
}

static int valid_uid(const char *id)
{
    if (!id || !*id) return 0;
    for (const char *p = id; *p; p++) if (*p < '0' || *p > '9') return 0;
    return atoll(id) > 0;                        /* ChannelAvatarLoader skips userId <= 0 */
}

/* loadAvatars (ChannelAvatarLoader.kt:30-82): cached ids at once; the others in one users?id= request per 100
 * (Android sends all in one; Helix takes at most 100); errors only leave the avatars empty. */
int tapi_users_fill(const TapiOpts *o, ItemList *l)
{
    if (!l || !l->n) return 0;
    int missing = 0;
    for (int i = 0; i < l->n; i++)
        if (valid_uid(l->v[i].user_id) && !av_apply(&l->v[i])) missing++;
    if (!missing) return 0;
    size_t qn = 100 * 28 + 16;
    char *q = malloc(qn);
    char (*seen)[24] = malloc(100 * sizeof *seen);
    if (!q || !seen) { free(q); free(seen); return -1; }
    int rc = 0, i = 0;
    while (i < l->n) {
        int k = 0, len = 0;
        for (; i < l->n && k < 100; i++) {
            const char *id = l->v[i].user_id;
            if (!valid_uid(id) || l->v[i].avatar[0] || av_apply(&l->v[i])) continue;   /* came with an earlier chunk */
            int dup = 0;
            for (int j = 0; j < k && !dup; j++) dup = !strcmp(seen[j], id);
            if (dup) continue;
            cp(seen[k++], sizeof seen[0], id);
            len += snprintf(q + len, qn - (size_t)len, "%sid=%s", k == 1 ? "users?" : "&", id);
        }
        if (!k) break;
        Sj *root = NULL;
        if (tapi_helix(o, q, &root) == 200 && root) tapi__cache_users(sj_get(root, "data"));
        else rc = -1;
        sj_free(root);
    }
    free(q);
    free(seen);
    for (int j = 0; j < l->n; j++) if (valid_uid(l->v[j].user_id)) av_apply(&l->v[j]);
    return rc;
}

/* getFollowRelation (HelixApi.kt, player_live.md 16): followed if data is non-empty. */
int tapi_follows_channel(const TapiOpts *o, const char *broadcaster_id)
{
    Account a;
    acc_copy(&a);
    if (!a.user_id[0] || !broadcaster_id || !*broadcaster_id) return -1;
    char path[160];
    snprintf(path, sizeof path, "channels/followed?user_id=%s&broadcaster_id=%s", a.user_id, broadcaster_id);
    Sj *root = NULL;
    int st = tapi_helix(o, path, &root);
    int r = -1;
    if (st == 200 && root) {
        Sj *d = sj_get(root, "data");
        r = d && d->type == SJ_ARR ? sj_len(d) > 0 : -1;
    }
    sj_free(root);
    return r;
}

