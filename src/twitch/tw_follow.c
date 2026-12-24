/*
 * Followed channels and followed live streams (tapi.h; P13).
 * tw_followed_channels = FollowedChannels.kt (browse-v1, home-14): Helix channels/followed pages of 100 (at most
 * MAX_PAGES + 1 = 11), a users?id= lookup per page for avatar and description, the raw list cached 10 min per user id
 * (signed out or another account is a miss; a refreshed token is not), one load at a time (a second
 * caller waits and takes the cached list), favourites applied fresh on every call: favourites first, then by login.
 * tw_followed_live = HelixApi.followedStreamsUrl + HomeData's sort by viewers (home-15). Worker threads only.
 * tw_follows_cached / tw_follows_peek: "does the user follow this channel?" from that cached list
 * first; the context menu, the channel page and the player asked Helix every time (441 ms of the menu's 450 ms on the
 * C3, then the channel page the same question again). A list cut off at the page limit only answers "yes".
 */
#include "tapi.h"
#include "account.h"
#include "app.h"
#include "clock.h"
#include "jobs.h"
#include "log.h"
#include "store.h"
#include "twitch.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "follow"
#define CACHE_MS 600000u   /* 10 min: up to 22 requests in a row, and a follow/unfollow here invalidates it (#478) */
#define MAX_PAGES 10
#define MAX_FAVS 4096

static void cp(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

/* ---- cache (TimedCache of FollowedChannels.cache) ---- */

static SDL_SpinLock cache_lock;
static ItemList cached;
static char cached_key[24];                      /* the user id */
static Uint32 cached_at;
static int have_cache;
static int cached_complete;                      /* the last page had no cursor: a channel not in it is not followed */

static SDL_mutex *loading;                       /* FollowedChannels.loading */
static SDL_SpinLock loading_init;

static SDL_mutex *loading_mutex(void)
{
    if (!loading) {
        SDL_AtomicLock(&loading_init);
        if (!loading) loading = SDL_CreateMutex();
        SDL_AtomicUnlock(&loading_init);
    }
    return loading;
}

static void cache_key(char *key, size_t n)       /* "" when signed out: no hit */
{
    Account a;
    acc_copy(&a);
    cp(key, n, a.signed_in ? a.user_id : "");
}

static int cache_get(const char *key, ItemList *out)
{
    int hit = 0;
    SDL_AtomicLock(&cache_lock);
    if (have_cache && key[0] && !strcmp(key, cached_key) && now_ms() - cached_at < CACHE_MS) {
        items_copy(out, &cached);
        hit = 1;
    }
    SDL_AtomicUnlock(&cache_lock);
    return hit;
}

static void cache_put(const char *key, const ItemList *l, int complete)
{
    SDL_AtomicLock(&cache_lock);
    items_free(&cached);
    memset(&cached, 0, sizeof cached);
    items_copy(&cached, l);
    cp(cached_key, sizeof cached_key, key);
    cached_at = now_ms();
    have_cache = 1;
    cached_complete = complete;
    SDL_AtomicUnlock(&cache_lock);
}

void tw_followed_invalidate(void)
{
    SDL_AtomicLock(&cache_lock);
    have_cache = 0;
    cached_complete = 0;
    items_free(&cached);
    memset(&cached, 0, sizeof cached);
    SDL_AtomicUnlock(&cache_lock);
}

/* ---- favourites: the store is main-thread API, so a worker reads them through app_call_sync ---- */

typedef struct { char (*ids)[24]; int n; } FavSnap;

static void fav_snap_main(void *ud)
{
    FavSnap *f = ud;
    f->n = fav_list(f->ids, MAX_FAVS);
}

static int favourites(char (*ids)[24])
{
    FavSnap f = { ids, 0 };
    if (app_is_main_thread()) fav_snap_main(&f);
    else if (app_call_sync(fav_snap_main, &f, 2000) != 0) return 0;   /* main thread busy: no favourites this time */
    return f.n;
}

/* ---- pages (FollowedChannels.loadPages, HelixParser.parseFollowedChannels) ---- */

static int bad_answer(const Sj *root)
{
    return !root || sj_get(root, "error") || sj_get(root, "errors") || !sj_get(root, "data")
        || sj_get(root, "data")->type != SJ_ARR;
}

/* The users answer of one page: avatar, card image (= profile image) and description for each channel found. */
static void enrich(Item *first, int n, const Sj *users)
{
    for (int i = 0; i < n; i++) {
        Item *it = &first[i];
        for (const Sj *u = users && users->type == SJ_ARR ? users->child : NULL; u; u = u->next) {
            if (atoll(sj_str(u, "id")) != atoll(it->user_id)) continue;   /* by Int userId, as associateBy */
            cp(it->avatar, sizeof it->avatar, sj_str(u, "profile_image_url"));
            cp(it->thumb, sizeof it->thumb, it->avatar);
            cp(it->title, sizeof it->title, sj_str(u, "description"));
            break;
        }
    }
}

static int load_pages(const TapiOpts *o, const char *uid, ItemList *all, int *complete)
{
    char cursor[256] = "", path[400];
    size_t qn = 100 * 28 + 16;
    char *q = malloc(qn);
    if (!q) return -1;
    int rc = 0;
    *complete = 0;
    for (int index = 0; index <= MAX_PAGES; index++) {
        if (jobs_cancelled()) { rc = -1; break; }          /* ensureActive: a left page stops between requests */
        snprintf(path, sizeof path, "channels/followed?first=100&user_id=%s%s%s", uid, cursor[0] ? "&after=" : "", cursor);
        Sj *root = NULL;
        int st = tapi_helix(o, path, &root);
        if (st != 200 || bad_answer(root)) { sj_free(root); rc = -1; break; }
        Sj *c = sj_get(sj_get(root, "pagination"), "cursor");
        cp(cursor, sizeof cursor, c && c->type == SJ_STR ? c->str : "");
        int start = all->n, len = 0;
        for (const Sj *e = sj_get(root, "data")->child; e; e = e->next) {
            if (e->type != SJ_OBJ) break;                 /* "?.asJsonObject ?: return list" */
            Item *it = items_add(all);
            if (!it) { rc = -1; break; }
            it->kind = IT_CHANNEL;
            it->row = ROW_FOLLOWED_CHANNELS;
            /* userId = int("broadcaster_id", -1): kept as the text Twitch sent */
            cp(it->user_id, sizeof it->user_id, sj_str(e, "broadcaster_id"));
            cp(it->id, sizeof it->id, it->user_id);
            cp(it->login, sizeof it->login, sj_str(e, "broadcaster_login"));
            cp(it->name, sizeof it->name, sj_str(e, "broadcaster_name"));
            it->started_ms = 0;
            /* 100 were asked for; the channels of a longer page stay, without a picture */
            if (all->n - start <= 100)
                len += snprintf(q + len, qn - (size_t)len, "%sid=%s", all->n - start == 1 ? "users?" : "&", it->user_id);
        }
        sj_free(root);
        if (rc) break;
        if (all->n > start) {
            Sj *users = NULL;
            if (tapi_helix(o, q, &users) == 200 && users) {
                tapi__cache_users(sj_get(users, "data"));
                enrich(&all->v[start], all->n - start, sj_get(users, "data"));
            }
            sj_free(users);
        }
        if (!cursor[0]) { *complete = 1; break; }
    }
    free(q);
    return rc;
}

/* sortFavoritesFirst: stable by login (String order; logins are ASCII), favourites in front, both keeping that order */
static int by_login(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    int c = strcmp(x->login, y->login);
    if (c) return c;
    return x->rank < y->rank ? -1 : x->rank > y->rank;   /* rank holds the load order while sorting: stable */
}

static void sort_favourites_first(ItemList *l, char (*favs)[24], int nf)
{
    for (int i = 0; i < l->n; i++) {
        l->v[i].rank = i;
        l->v[i].favorite = 0;
        for (int j = 0; j < nf; j++)
            if (atoll(favs[j]) == atoll(l->v[i].user_id) && favs[j][0]) { l->v[i].favorite = 1; break; }   /* toIntOrNull */
    }
    qsort(l->v, (size_t)l->n, sizeof *l->v, by_login);
    Item *tmp = malloc(sizeof *tmp * (size_t)(l->n ? l->n : 1));
    if (tmp) {
        int k = 0;
        for (int pass = 1; pass >= 0; pass--)
            for (int i = 0; i < l->n; i++) if ((int)l->v[i].favorite == pass) tmp[k++] = l->v[i];
        memcpy(l->v, tmp, sizeof *tmp * (size_t)l->n);
        free(tmp);
    }
    for (int i = 0; i < l->n; i++) l->v[i].rank = 0;
}

int tw_followed_channels(const TapiOpts *o, ItemList *out)
{
    Account a;
    acc_copy(&a);
    char key[24];
    cache_key(key, sizeof key);
    char (*favs)[24] = malloc(sizeof *favs * MAX_FAVS);
    int nf = favs ? favourites(favs) : 0;
    ItemList list = { 0 };
    int rc = 0;
    SDL_LockMutex(loading_mutex());
    if (!cache_get(key, &list)) {
        int complete = 0;
        rc = load_pages(o, a.user_id, &list, &complete);
        if (rc == 0) cache_put(key, &list, complete);
    }
    SDL_UnlockMutex(loading_mutex());
    if (rc == 0) {
        sort_favourites_first(&list, favs, nf);
        for (int i = 0; i < list.n; i++) {
            Item *it = items_add(out);
            if (!it) { rc = -1; break; }
            *it = list.v[i];
        }
    } else {
        out->failed = 1;
        LOGW(TAG, "followed channels failed");
    }
    items_free(&list);
    free(favs);
    return rc;
}

/* ---- "follows?" from the cache ---- */

int tw_follows_peek(const char *broadcaster_id)
{
    if (!broadcaster_id || !*broadcaster_id) return -1;
    char key[24];
    cache_key(key, sizeof key);
    if (!key[0]) return -1;
    long long want = atoll(broadcaster_id);
    int r = -1;
    SDL_AtomicLock(&cache_lock);
    if (have_cache && !strcmp(key, cached_key) && now_ms() - cached_at < CACHE_MS) {
        for (int i = 0; i < cached.n && r < 0; i++)
            if (!strcmp(cached.v[i].user_id, broadcaster_id) || (want > 0 && atoll(cached.v[i].user_id) == want)) r = 1;
        if (r < 0 && cached_complete) r = 0;
    }
    SDL_AtomicUnlock(&cache_lock);
    return r;
}

int tw_follows_cached(const char *broadcaster_id, NetPrio prio, long timeout_ms)
{
    int r = tw_follows_peek(broadcaster_id);
    if (r >= 0) {
        LOGD(TAG, "follows %s: %d (from the followed list)", broadcaster_id, r);
        return r;
    }
    TapiOpts o = { prio, timeout_ms, 0 };
    return tapi_follows_channel(&o, broadcaster_id);
}

static int by_viewers_desc(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    if (x->viewers != y->viewers) return x->viewers > y->viewers ? -1 : 1;
    return x->rank < y->rank ? -1 : x->rank > y->rank;   /* sortedByDescending is stable */
}

void tw_favourites_front(ItemList *l)
{
    if (!l || l->n < 1) return;
    char (*favs)[24] = calloc(MAX_FAVS, sizeof *favs);
    if (!favs) return;
    int nf = favourites(favs);
    Item *tmp = nf > 0 ? malloc(sizeof *tmp * (size_t)l->n) : NULL;
    if (tmp) {
        for (int i = 0; i < l->n; i++) {
            l->v[i].favorite = 0;
            for (int j = 0; j < nf; j++)
                if (favs[j][0] && atoll(favs[j]) == atoll(l->v[i].user_id)) { l->v[i].favorite = 1; break; }
        }
        int k = 0;
        for (int pass = 1; pass >= 0; pass--)
            for (int i = 0; i < l->n; i++) if ((int)l->v[i].favorite == pass) tmp[k++] = l->v[i];
        memcpy(l->v, tmp, sizeof *tmp * (size_t)l->n);
        free(tmp);
    }
    free(favs);
}

int tw_followed_live(const TapiOpts *o, ItemList *out)
{
    Account a;
    acc_copy(&a);
    /* signed out: no request, the same answer the 401 gave; the end-of-stream suggestion,
     * the companion's live list and the notification poll call this without a check of their own */
    if (!a.signed_in) { out->failed = 1; return -1; }
    char path[160];
    snprintf(path, sizeof path, "streams/followed?user_id=%s&first=100", a.user_id);
    Sj *root = NULL;
    int st = tapi_helix(o, path, &root);
    if (st != 200 || !root) { sj_free(root); out->failed = 1; return -1; }
    ItemList l = { 0 };
    tapi_items(&l, sj_get(root, "data"), tapi_item_stream, ROW_FOLLOWED_LIVE);
    sj_free(root);
    tapi_users_fill(o, &l);
    for (int i = 0; i < l.n; i++) l.v[i].rank = i;
    qsort(l.v, (size_t)l.n, sizeof *l.v, by_viewers_desc);
    int rc = 0;
    for (int i = 0; i < l.n; i++) {
        l.v[i].rank = 0;
        Item *it = items_add(out);
        if (!it) { rc = -1; break; }
        *it = l.v[i];
    }
    items_free(&l);
    return rc;
}
