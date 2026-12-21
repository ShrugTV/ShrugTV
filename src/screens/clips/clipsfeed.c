/*
 * The clips feed engine (P24; browse-9, home-33; Android clips/ClipsFeed.kt, clips/ClipsSeen.kt, ClipsSettings).
 *
 * One pool per set of choices: the followed channels (tw_followed_channels: 11 pages, favourites first), at most 100
 * of them asked for their clips of the period (helix/clips, 30 per channel or 50 for "relative"), merged and sorted
 * (clipsmerge.c), the category names looked up (helix/games, 100 ids per call, kept for the app run). The last 4 pools
 * stay 10 minutes (LRU); "load more" asks every channel with a cursor for its next page, up to 2000 clips. The
 * per-channel lists are kept per (channel, period) and shared by the pools: pools that differ in sort, seen mode or
 * language ask a channel once, and a seen mark only builds the pools again. Every pool built
 * from the network is also written to disk, for the page's first visit of the next app run; the page's first load
 * does not wait behind a run of another pool (busy_take).
 *
 * Android asks 6 channels at a time on 6 coroutines; here 6 threads do (the calling worker and 5 more), each with its
 * own reused connection. The time is Twitch's: a helix answer takes ~150-300 ms on the TV and on the PC alike, the TLS
 * handshake ~35 ms, so one after the other 72 channels took 21.5 s on the TV and 19.1 s on the PC, 6 at once 3.3 s on
 * the PC. net.c's gate decides how many really run (6 slots, images and background at most 5,
 * one on a TLS library without thread support). The answers keep the order of the channels, as with awaitAll.
 *
 * Worker threads, except clips_settings_load / clips_mark_seen_flags / clips_open_mark (main thread).
 */
#include "clips_int.h"
#include "clipsfeed.h"

#include "account.h"
#include "app.h"
#include "clock.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#define CACHE_DIR winapp_cache_dir   /* %LOCALAPPDATA%, not the roaming data folder */
#else
#define CACHE_DIR app_data_dir
#endif

#define TAG "clips"
#define CACHE_N 4

/* ---- settings ---- */

void clips_settings_load(ClipsSettings *s)
{
    memset(s, 0, sizeof *s);
    s->source = clips_key_index(CLIPS_SOURCE_KEYS, CSRC__N, pref_str(PREF_pref_clips_source), CSRC_FOLLOWED);
    s->period = clips_key_index(CLIPS_PERIOD_KEYS, CP__N, pref_str(PREF_pref_clips_period), CP_WEEK);
    s->sort = clips_key_index(CLIPS_SORT_KEYS, CO__N, pref_str(PREF_pref_clips_sort), CO_VIEWS);
    long long c = pref_int(PREF_pref_clips_count);
    s->count = c < 10 ? 10 : c > 100 ? 100 : (int)c;                 /* coerceIn(10, 100) */
    if (pref_is_set(PREF_pref_clips_seen)) {
        static const char *const seen_keys[] = { "show", "dim", "hide" };
        s->seen = clips_key_index(seen_keys, 3, pref_str(PREF_pref_clips_seen), CSEEN_DIM);
    } else {                                                          /* unset: the switch of 1.45.0 (on = hide) */
        int is_bool = 0, b = 0;
        const char *str = NULL;
        s->seen = prefs_raw_get("pref_clips_hide_seen", &is_bool, &b, &str) == 1 && is_bool && b ? CSEEN_HIDE : CSEEN_DIM;
    }
    s->autoplay = pref_bool(PREF_pref_clips_autoplay);
    s->queue_skips_seen = strcmp(pref_str(PREF_pref_clips_queue_seen), "include") != 0;
    s->only_app_lang = !strcmp(pref_str(PREF_pref_clips_language), "app");
    if (s->only_app_lang) snprintf(s->lang, sizeof s->lang, "%s", pref_str(PREF_prefs_languagerow));
    const Account *a = acc_get();
    if (a) snprintf(s->user_id, sizeof s->user_id, "%s", a->user_id);
    s->seen_ver = store_version(ST_CLIPS_SEEN);
}

static void settings_main(void *ud) { clips_settings_load(ud); }

void clips_settings_get(ClipsSettings *s)
{
    if (app_is_main_thread()) clips_settings_load(s);
    else if (app_call_sync(settings_main, s, 3000) != 0) {
        memset(s, 0, sizeof *s);                                     /* main thread busy: the defaults */
        s->period = CP_WEEK;
        s->seen = CSEEN_DIM;
        s->count = 20;
        s->autoplay = s->queue_skips_seen = 1;
    }
}

/* ---- seen list ---- */

void clips_mark_seen_flags(ItemList *l, int mode)
{
    for (int i = 0; i < l->n; i++) {
        Item *it = &l->v[i];
        it->seen = mode != CSEEN_SHOW && clipsseen_has(it->id);
        it->dimmed = mode == CSEEN_DIM && it->seen;
    }
}

typedef struct { ItemList *l; int n, mode; } SeenCall;
static void seen_main(void *ud)
{
    SeenCall *c = ud;
    for (int i = 0; i < c->n; i++) clips_mark_seen_flags(&c->l[i], c->mode);
}

/* n lists in one go: one trip to the main thread for all of them (the seen list is main-thread API). One call per
 * channel list cost a loop pass each, a vsync frame while something animates: up to 1.2 s for 72 channels in "hide"
 * mode. */
static void mark_seen_n(ItemList *l, int n, int mode)
{
    int any = 0;
    for (int i = 0; i < n && !any; i++) any = l[i].n > 0;
    if (!any) return;
    SeenCall c = { l, n, mode };
    if (app_is_main_thread()) seen_main(&c);
    else app_call_sync(seen_main, &c, 3000);
}

static void mark_seen(ItemList *l, int mode) { mark_seen_n(l, 1, mode); }

void clips_open_mark(const Item *it)
{
    if (!it || it->kind != IT_CLIP) return;
    clipsseen_mark(it->id);
    /* ClipsSeen.mark -> ClipsFeed.forget() in Android; here the mark raises store_version(ST_CLIPS_SEEN) and the next
     * load builds the pools again from the kept channel lists, without the network */
}

static TapiOpts opts_of(const ClipsSettings *s)
{
    TapiOpts o = { s && s->net_prio ? (NetPrio)s->net_prio : NETP_BACKGROUND, 0, 0 };
    return o;
}

/* ---- category names (process-wide, like ClipsFeed.gameNames) ---- */

typedef struct { char id[24], name[96]; } GameName;
static GameName *games;
static int n_games, cap_games;
static SDL_SpinLock games_lock;

static int game_find(const char *id)
{
    for (int i = 0; i < n_games; i++)
        if (!strcmp(games[i].id, id)) return i;
    return -1;
}

static void games_apply(ItemList *l)
{
    SDL_AtomicLock(&games_lock);
    for (int i = 0; i < l->n; i++) {
        int g = game_find(l->v[i].game_id);
        if (g >= 0) snprintf(l->v[i].game, sizeof l->v[i].game, "%s", games[g].name);
    }
    SDL_AtomicUnlock(&games_lock);
}

static void games_add(const Sj *data)
{
    SDL_AtomicLock(&games_lock);
    for (const Sj *g = data && data->type == SJ_ARR ? data->child : NULL; g; g = g->next) {
        const char *id = sj_str(g, "id"), *name = sj_str(g, "name");
        if (atoll(id) <= 0 || !name[0] || game_find(id) >= 0) continue;
        if (n_games == cap_games) {
            int nc = cap_games ? cap_games * 2 : 64;
            GameName *ng = realloc(games, sizeof *ng * (size_t)nc);
            if (!ng) break;
            games = ng;
            cap_games = nc;
        }
        snprintf(games[n_games].id, sizeof games[n_games].id, "%s", id);
        snprintf(games[n_games].name, sizeof games[n_games].name, "%s", name);
        n_games++;
    }
    SDL_AtomicUnlock(&games_lock);
}

/* nameGames: the names of the categories not known yet, 100 per call; errors are ignored (runCatching) */
static void games_lookup(ItemList *pool, const ClipsSettings *s)
{
    char (*miss)[24] = malloc(sizeof *miss * (size_t)(pool->n ? pool->n : 1));
    if (!miss) return;
    int nm = 0;
    SDL_AtomicLock(&games_lock);
    for (int i = 0; i < pool->n; i++) {
        const char *id = pool->v[i].game_id;
        if (atoll(id) <= 0 || game_find(id) >= 0) continue;
        int dup = 0;
        for (int k = 0; k < nm && !dup; k++) dup = !strcmp(miss[k], id);
        if (!dup) snprintf(miss[nm++], 24, "%s", id);
    }
    SDL_AtomicUnlock(&games_lock);
    TapiOpts o = opts_of(s);
    for (int at = 0; at < nm && !jobs_cancelled(); at += 100) {
        char q[100 * 28 + 16];
        size_t k = (size_t)snprintf(q, sizeof q, "games?");
        for (int i = at; i < nm && i < at + 100; i++)
            k += (size_t)snprintf(q + k, sizeof q - k, "%sid=%s", i > at ? "&" : "", miss[i]);
        Sj *root = NULL;
        if (tapi_helix(&o, q, &root) == 200 && root) games_add(sj_get(root, "data"));
        sj_free(root);
    }
    free(miss);
    games_apply(pool);
}

/* ---- pool state and cache (ClipsFeed.PoolState, cache) ----
 * The per-channel lists live in `chans`, shared by the pools: a pool keeps which channels it asked and how many clips
 * of each it takes. Before, every pool asked its channels itself, so the home rows "Top clips" and "Surprise hits"
 * (same channels, same week) asked each followed channel twice (2 x 72 = 144 requests on a cold start), and every
 * opened clip dropped all pools. */

typedef struct {
    int used;
    Uint64 lru;
    char key[200];
    Uint32 at;
    ClipsSettings s;              /* s.seen_ver: the seen list the pool was built with */
    ItemList channels;            /* the channels asked */
    int *have;                    /* per channel: the first clips of its list (chans) in the pool */
    ItemList pool;
    int limit;
} PoolState;

static PoolState cache[CACHE_N];
static ClipsChans chans;          /* cache_mtx */
static Uint64 lru_tick;
static SDL_mutex *cache_mtx, *busy_mtx;
static SDL_SpinLock init_lock;

static void ensure_mutexes(void)
{
    SDL_AtomicLock(&init_lock);
    if (!cache_mtx) cache_mtx = SDL_CreateMutex();
    if (!busy_mtx) busy_mtx = SDL_CreateMutex();
    SDL_AtomicUnlock(&init_lock);
}

/* busy_mtx: one load or "more" at a time, so two runs do not ask the same channels. busy_key (cache_mtx) names the
 * pool of the run holding it. A load with no_wait (the page's first load, nothing on screen yet) waits only behind a
 * run of its own pool, whose answer it takes from the cache; behind a run of another pool it goes on without
 * busy_mtx (the page waited 4.3 s behind a home row's run, then asked all 72 channels itself).
 * Everything shared is under cache_mtx, so a run without busy_mtx is safe; it may ask a channel twice. */
static char busy_key[200];

static int busy_take(const char *key, int no_wait)
{
    if (!no_wait || SDL_TryLockMutex(busy_mtx) != 0) {
        if (no_wait) {
            SDL_LockMutex(cache_mtx);
            int other = strcmp(busy_key, key) != 0;
            SDL_UnlockMutex(cache_mtx);
            if (other) {
                LOGI(TAG, "pool: not waiting behind the run of another pool");
                return 0;
            }
        }
        SDL_LockMutex(busy_mtx);
    }
    SDL_LockMutex(cache_mtx);
    snprintf(busy_key, sizeof busy_key, "%s", key);
    SDL_UnlockMutex(cache_mtx);
    return 1;
}

static void busy_give(int held)
{
    if (!held) return;
    SDL_LockMutex(cache_mtx);
    busy_key[0] = 0;
    SDL_UnlockMutex(cache_mtx);
    SDL_UnlockMutex(busy_mtx);
}

static void ps_free(PoolState *p)
{
    free(p->have);
    items_free(&p->channels);
    items_free(&p->pool);
    memset(p, 0, sizeof *p);
}

/* Android: userId|source|period|sort|language|seenMode|seenCount. The seen count is not part of the key here: a pool
 * built with an older seen list is built again from its channel lists (clips_pool_load), which shows what Android's
 * forget-and-reload shows, without asking the channels again. */
static void key_of(const ClipsSettings *s, char *out, size_t n)
{
    snprintf(out, n, "%s|%d|%d|%d|%s|%d", s->user_id, s->source, s->period, s->sort, s->only_app_lang ? s->lang : "",
             s->seen);
}

static PoolState *cache_find(const char *key)   /* cache_mtx held */
{
    for (int i = 0; i < CACHE_N; i++)
        if (cache[i].used && !strcmp(cache[i].key, key)) { cache[i].lru = ++lru_tick; return &cache[i]; }
    return NULL;
}

static PoolState *cache_slot(void)              /* cache_mtx held: a free slot or the least recently used */
{
    PoolState *best = &cache[0];
    for (int i = 0; i < CACHE_N; i++) {
        if (!cache[i].used) return &cache[i];
        if (cache[i].lru < best->lru) best = &cache[i];
    }
    ps_free(best);
    return best;
}

void clips_pool_forget(void)
{
    ensure_mutexes();
    SDL_LockMutex(cache_mtx);
    for (int i = 0; i < CACHE_N; i++) ps_free(&cache[i]);
    clips_chans_free(&chans);
    SDL_UnlockMutex(cache_mtx);
}

static ClipsChan *chan_of(const PoolState *p, int c)   /* cache_mtx held */
{
    return clips_chan_find(&chans, p->channels.v[c].user_id, p->s.period);
}

/* copies of the pool's per-channel lists (cache_mtx held); NULL on OOM */
static ItemList *slices_of(const PoolState *p)
{
    int n = p->channels.n;
    ItemList *l = calloc((size_t)(n ? n : 1), sizeof *l);
    for (int c = 0; l && c < n; c++) clips_chan_slice(chan_of(p, c), p->have[c], &l[c]);
    return l;
}

static void slices_free(ItemList *l, int n)
{
    for (int c = 0; l && c < n; c++) items_free(&l[c]);
    free(l);
}

/* keeps the lists a pool uses, drops the other old ones (cache_mtx held) */
static void chans_prune(void)
{
    for (int i = 0; i < chans.n; i++) chans.v[i].keep = 0;
    for (int k = 0; k < CACHE_N; k++)
        for (int c = 0; cache[k].used && c < cache[k].channels.n; c++) {
            ClipsChan *e = chan_of(&cache[k], c);
            if (e) e->keep = 1;
        }
    clips_chans_prune(&chans, now_ms());
}

/* rebuild: merged, filtered, sorted, cut to the limit, with the dimming marks. Never under cache_mtx: the seen marks
 * call the main thread. */
static void build_pool(const ClipsSettings *s, ItemList *lists, int n, int limit, ItemList *pool)
{
    if (s->seen == CSEEN_HIDE) mark_seen_n(lists, n, CSEEN_HIDE);
    clips_merge(lists, n, s->sort, limit, s->seen == CSEEN_HIDE, s->only_app_lang ? s->lang : "", pool);
    mark_seen(pool, s->seen);
    for (int i = 0; i < pool->n; i++) pool->v[i].row = ROW_CLIPS_PAGE;
    games_lookup(pool, s);
}

#ifdef SHRUG_DESKTOP
/* testdrive "clips_net_delay <ms>" (dev_clipstest.c): every per-channel request waits that long first, so a replayed
 * pool takes as long as a live one (72 channels, about 17 s). PC only. */
int clips_dbg_delay_ms;
#endif

/* One page of clips of one channel; 0 = answered (the list may be empty), -1 = no answer. */
static int fetch_page(const ClipsSettings *s, const Item *ch, const char *from, int first, const char *after, ItemList *out,
                      char cursor[160])
{
    char q[512];
    snprintf(q, sizeof q, "clips?broadcaster_id=%s&first=%d%s%s%s%s", ch->user_id, first, from[0] ? "&started_at=" : "",
             from, after && after[0] ? "&after=" : "", after ? after : "");
    TapiOpts o = opts_of(s);
#ifdef SHRUG_DESKTOP
    if (clips_dbg_delay_ms > 0) SDL_Delay((Uint32)clips_dbg_delay_ms);
#endif
    Sj *root = NULL;
    int st = tapi_helix(&o, q, &root);
    cursor[0] = 0;
    if (st != 200 || !root) { sj_free(root); return -1; }
    int before = out->n;
    tapi_items(out, sj_get(root, "data"), tapi_item_clip, ROW_CLIPS_PAGE);
    for (int i = before; i < out->n; i++) {
        Item *it = &out->v[i];
        snprintf(it->avatar, sizeof it->avatar, "%s", ch->avatar);   /* parseClips(..., ch.avatarUrl) */
        if (ch->login[0]) snprintf(it->login, sizeof it->login, "%s", ch->login);
        if (!it->name[0]) snprintf(it->name, sizeof it->name, "%s", ch->name);
    }
    const Sj *c = sj_get(sj_get(root, "pagination"), "cursor");
    if (out->n - before >= first && c && c->type == SJ_STR && c->str[0]) snprintf(cursor, 160, "%s", c->str);
    sj_free(root);
    return 0;
}

/* ---- the per-channel requests (6 at a time, like Android) ----
 * CLIPS_PARALLEL threads take the next channel until none is left; how many requests really run at once is net.c's
 * gate. Every answer lands in its channel's slot, so the order is the channels' order. */
typedef struct {
    int n;
    int *first;                   /* per channel: clips to ask, 0 = not asked */
    char (*from)[32];             /* started_at */
    char (*after)[160];           /* cursor, "" = first page */
    ItemList *lists;              /* the answers */
    char (*cursors)[160];         /* the cursors after them */
    signed char *ok;              /* 1 = answered */
} ChanJob;

static int job_init(ChanJob *j, int n)
{
    size_t m = (size_t)(n ? n : 1);
    memset(j, 0, sizeof *j);
    j->n = n;
    j->first = calloc(m, sizeof *j->first);
    j->from = calloc(m, sizeof *j->from);
    j->after = calloc(m, sizeof *j->after);
    j->lists = calloc(m, sizeof *j->lists);
    j->cursors = calloc(m, sizeof *j->cursors);
    j->ok = calloc(m, sizeof *j->ok);
    return j->first && j->from && j->after && j->lists && j->cursors && j->ok ? 0 : -1;
}

static void job_free(ChanJob *j)
{
    for (int c = 0; j->lists && c < j->n; c++) items_free(&j->lists[c]);
    free(j->first);
    free(j->from);
    free(j->after);
    free(j->lists);
    free(j->cursors);
    free(j->ok);
    memset(j, 0, sizeof *j);
}

typedef struct {
    const ClipsSettings *s;
    const ItemList *chans;
    ChanJob *j;
    SDL_atomic_t *ctl;            /* [0] next index, [1] answered, [2] stop */
} Fetch;

static int fetch_loop(Fetch *f, int coordinator)
{
    ChanJob *j = f->j;
    for (;;) {
        if (coordinator && jobs_cancelled()) SDL_AtomicSet(&f->ctl[2], 1);
        if (SDL_AtomicGet(&f->ctl[2])) return 0;
        int i = SDL_AtomicAdd(&f->ctl[0], 1);
        if (i >= f->chans->n) return 0;
        if (!j->first[i]) continue;
        if (fetch_page(f->s, &f->chans->v[i], j->from[i], j->first[i], j->after[i], &j->lists[i], j->cursors[i]) == 0) {
            j->ok[i] = 1;
            SDL_AtomicAdd(&f->ctl[1], 1);
        }
    }
}

static int fetch_thread(void *ud) { return fetch_loop(ud, 0); }

/* the number of channels that answered (0 when none was to be asked), -1 when the job was cancelled */
static int fetch_all(Fetch *f)
{
    int todo = 0;
    for (int c = 0; c < f->chans->n; c++) todo += f->j->first[c] > 0;
    if (!todo) return 0;
    SDL_atomic_t ctl[3];
    memset(ctl, 0, sizeof ctl);
    f->ctl = ctl;
    SDL_Thread *th[CLIPS_PARALLEL];
    int nt = 0;
    for (int k = 1; k < CLIPS_PARALLEL && k < todo; k++) {
        th[nt] = SDL_CreateThread(fetch_thread, "clips", f);
        if (th[nt]) nt++;
    }
    fetch_loop(f, 1);
    for (int k = 0; k < nt; k++) SDL_WaitThread(th[k], NULL);
    return SDL_AtomicGet(&ctl[2]) ? -1 : SDL_AtomicGet(&ctl[1]);
}

int clips_pool_cached(const ClipsSettings *s, ItemList *out, int *fresh)
{
    char key[200];
    key_of(s, key, sizeof key);
    ensure_mutexes();
    SDL_LockMutex(cache_mtx);
    PoolState *p = cache_find(key);
    /* any age and any seen list: the page marks the seen clips itself (rebuild_shown); fresh = clips_pool_load would
     * answer the same without the network */
    int found = p != NULL;
    if (fresh) *fresh = found && now_ms() - p->at < CLIPS_CACHE_MS;
    if (found) items_copy(out, &p->pool);
    SDL_UnlockMutex(cache_mtx);
    return found;
}

/* ---- the pools on disk ----
 * Every pool a network load built goes to HOME/clips/pool_<hash of its key>.bin (clips_pool_pack, written on the io
 * thread); the page shows it at once when the app run has none in memory and loads it again behind it. */
static char *disk_path(char *out, size_t n, const char *key)
{
    char dir[600], name[40];
    fs_join(dir, sizeof dir, CACHE_DIR(), "clips");
    static SDL_atomic_t made;
    if (!SDL_AtomicGet(&made)) { fs_mkdirs(dir); SDL_AtomicSet(&made, 1); }
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)key; *p; p++) h = (h ^ *p) * 16777619u;
    snprintf(name, sizeof name, "pool_%08x.bin", (unsigned)h);
    return fs_join(out, n, dir, name);
}

typedef struct { char path[700]; char *data; size_t n; } DiskWrite;

static void disk_write_io(void *ud)
{
    DiskWrite *w = ud;
    if (fs_write_atomic(w->path, w->data, w->n) != 0) LOGW(TAG, "pool: could not write %s", w->path);
    free(w->data);
    free(w);
}

static void disk_save(const char *key, const ItemList *pool)
{
    DiskWrite *w = calloc(1, sizeof *w);
    if (!w) return;
    if (clips_pool_pack(key, pool, &w->data, &w->n) != 0) { free(w); return; }
    disk_path(w->path, sizeof w->path, key);
    io_submit(disk_write_io, w);
}

int clips_pool_disk(const ClipsSettings *s, ItemList *out)
{
    char key[200], path[700];
    key_of(s, key, sizeof key);
    Uint32 t0 = now_ms();
    size_t n = 0;
    char *data = fs_read_all(disk_path(path, sizeof path, key), &n);
    if (!data) return 0;
    int ok = clips_pool_unpack(data, n, key, out) == 0 && out->n > 0;
    free(data);
    LOGI(TAG, "pool: %d clips from disk (%u KB) in %u ms%s", ok ? out->n : 0, (unsigned)(n / 1024), now_ms() - t0,
         ok ? "" : ", refused");
    return ok;
}

/* the pool `key` built again from its channel lists with the seen list of s (cache_mtx not held) */
static int pool_rebuild(const char *key, const ClipsSettings *s, ItemList *out)
{
    Uint32 t0 = now_ms();
    SDL_LockMutex(cache_mtx);
    PoolState *p = cache_find(key);
    int n = p ? p->channels.n : 0, limit = p ? p->limit : 0;
    ItemList *lists = p ? slices_of(p) : NULL;
    SDL_UnlockMutex(cache_mtx);
    if (!lists) return -1;
    ItemList pool = { 0 };
    build_pool(s, lists, n, limit, &pool);
    slices_free(lists, n);
    SDL_LockMutex(cache_mtx);
    p = cache_find(key);
    if (p) {
        items_free(&p->pool);
        p->pool = pool;
        memset(&pool, 0, sizeof pool);
        p->s.seen_ver = s->seen_ver;
        items_copy(out, &p->pool);
    } else {
        items_copy(out, &pool);
    }
    SDL_UnlockMutex(cache_mtx);
    LOGI(TAG, "pool: %d clips rebuilt from %d channel lists in %u ms", out->n, n, now_ms() - t0);
    items_free(&pool);
    return 0;
}

int clips_pool_load(const ClipsSettings *s, int force, ItemList *out, int *failed)
{
    char key[200];
    key_of(s, key, sizeof key);
    ensure_mutexes();
    *failed = 0;
    /* a fresh hit with the same seen list first, without busy_mtx: it does not wait behind a pool another job is
     * loading (the home rows' clips in the background) */
    if (!force) {
        SDL_LockMutex(cache_mtx);
        PoolState *h = cache_find(key);
        int ok = h && now_ms() - h->at < CLIPS_CACHE_MS && h->s.seen_ver == s->seen_ver;
        if (ok) items_copy(out, &h->pool);
        SDL_UnlockMutex(cache_mtx);
        if (ok) return 0;
    }
    int held = busy_take(key, s->no_wait);
    SDL_LockMutex(cache_mtx);
    PoolState *hit = cache_find(key);
    if (hit && !force && now_ms() - hit->at < CLIPS_CACHE_MS) {
        int same = hit->s.seen_ver == s->seen_ver;
        if (same) items_copy(out, &hit->pool);
        SDL_UnlockMutex(cache_mtx);
        int rc = same ? 0 : pool_rebuild(key, s, out);   /* a clip was marked seen meanwhile */
        busy_give(held);
        return rc;
    }
    SDL_UnlockMutex(cache_mtx);

    Uint32 t0 = now_ms();
    PoolState st;
    memset(&st, 0, sizeof st);
    snprintf(st.key, sizeof st.key, "%s", key);
    st.s = *s;
    st.limit = CLIPS_POOL_LIMIT;
    char from[32];
    clips_started_at(s->period, wall_ms(), from);

    TapiOpts o = opts_of(s);
    ItemList followed = { 0 };
    tw_followed_channels(&o, &followed);
    /* signed out the followed list always fails: that is "no clips", not a network error */
    int followed_failed = followed.failed && acc_signed_in();
    clips_pick_channels(&followed, s->source, &st.channels);
    items_free(&followed);
    int nch = st.channels.n;
    int need = s->sort == CO_RELATIVE ? CLIPS_PER_CHANNEL_RELATIVE : CLIPS_PER_CHANNEL;
    ChanJob j;
    st.have = calloc((size_t)(nch ? nch : 1), sizeof *st.have);
    if (job_init(&j, nch) || !st.have) { job_free(&j); ps_free(&st); busy_give(held); return -1; }
    /* a channel whose list of this period is fresh and long enough is not asked again */
    int asked = 0;
    SDL_LockMutex(cache_mtx);
    Uint32 now = now_ms();
    for (int c = 0; c < nch; c++) {
        if (!force && clips_chan_serves(clips_chan_find(&chans, st.channels.v[c].user_id, s->period), now, need)) continue;
        j.first[c] = need;
        snprintf(j.from[c], sizeof j.from[c], "%s", from);
        asked++;
    }
    SDL_UnlockMutex(cache_mtx);
    Fetch f = { s, &st.channels, &j, NULL };
    int answered = fetch_all(&f);
    /* the answers are kept even when the job was cancelled: the next load asks only the others */
    SDL_LockMutex(cache_mtx);
    now = now_ms();
    for (int c = 0; c < nch; c++) {
        if (!j.ok[c]) continue;
        ClipsChan *e = clips_chan_put(&chans, st.channels.v[c].user_id, s->period);
        if (!e) continue;
        items_free(&e->clips);
        e->clips = j.lists[c];
        memset(&j.lists[c], 0, sizeof j.lists[c]);
        snprintf(e->cursor, sizeof e->cursor, "%s", j.cursors[c]);
        snprintf(e->from, sizeof e->from, "%s", j.from[c]);
        e->at = now;
    }
    int served = 0;
    ItemList *lists = NULL;
    if (answered >= 0) {
        for (int c = 0; c < nch; c++) {
            ClipsChan *e = chan_of(&st, c);
            if (!e || (j.first[c] && !j.ok[c])) continue;     /* no answer: an empty list, as before */
            st.have[c] = e->clips.n < need ? e->clips.n : need;
            served++;
        }
        lists = slices_of(&st);
    }
    SDL_UnlockMutex(cache_mtx);
    job_free(&j);
    if (!lists) {                                  /* cancelled (or OOM) */
        ps_free(&st);
        SDL_LockMutex(cache_mtx);
        chans_prune();
        SDL_UnlockMutex(cache_mtx);
        busy_give(held);
        return -1;
    }
    build_pool(s, lists, nch, st.limit, &st.pool);
    slices_free(lists, nch);
    if (st.pool.n > 0) disk_save(key, &st.pool);
    *failed = st.pool.n == 0 && ((nch > 0 && served == 0) || (nch == 0 && followed_failed));
    items_copy(out, &st.pool);
    LOGI(TAG, "pool: %d clips from %d channels (%d asked, %d answered, %d kept) in %u ms", st.pool.n, nch, asked,
         answered, nch - asked, now_ms() - t0);
    SDL_LockMutex(cache_mtx);
    if (st.pool.n > 0) {                       /* a failed run is not kept: the next call asks again */
        st.at = now_ms();
        st.used = 1;
        PoolState *old = cache_find(key);
        if (old) ps_free(old);
        PoolState *slot = old ? old : cache_slot();
        *slot = st;
        slot->lru = ++lru_tick;
    } else {
        ps_free(&st);
    }
    chans_prune();
    SDL_UnlockMutex(cache_mtx);
    busy_give(held);
    return 0;
}

/* clips beyond the pool's or a cursor in one of its channels, below the hard limit (cache_mtx held) */
static int pool_can_more(const PoolState *p)
{
    if (p->limit >= CLIPS_HARD_LIMIT) return 0;
    for (int c = 0; c < p->channels.n; c++) {
        const ClipsChan *e = chan_of(p, c);
        if (e && (e->clips.n > p->have[c] || e->cursor[0])) return 1;
    }
    return 0;
}

int clips_pool_can_more(const ClipsSettings *s)
{
    char key[200];
    key_of(s, key, sizeof key);
    ensure_mutexes();
    SDL_LockMutex(cache_mtx);
    int more = 0;
    for (int i = 0; i < CACHE_N && !more; i++)
        more = cache[i].used && !strcmp(cache[i].key, key) && pool_can_more(&cache[i]);
    SDL_UnlockMutex(cache_mtx);
    return more;
}

int clips_pool_more(const ClipsSettings *s, ItemList *out)
{
    char key[200];
    key_of(s, key, sizeof key);
    ensure_mutexes();
    busy_take(key, 0);
    SDL_LockMutex(cache_mtx);
    PoolState *p = cache_find(key);
    if (!p || !pool_can_more(p)) {                                   /* nothing (more): emptyList() / the pool */
        if (p) items_copy(out, &p->pool);
        SDL_UnlockMutex(cache_mtx);
        busy_give(1);
        return 0;
    }
    /* every channel CLIPS_PER_CHANNEL more: from its list when it has them (another pool asked for more), else the
     * next page after the list's cursor. The network runs outside the cache lock; busy_mtx keeps loads out. */
    int nch = p->channels.n, period = p->s.period;
    ItemList chs = { 0 };
    items_copy(&chs, &p->channels);
    ChanJob j;
    int ok = job_init(&j, nch) == 0;
    for (int c = 0; ok && c < nch; c++) {
        const ClipsChan *e = chan_of(p, c);
        int want = p->have[c] + CLIPS_PER_CHANNEL;
        if (!e || e->clips.n >= want || !e->cursor[0]) continue;
        int first = want - e->clips.n;
        j.first[c] = first < CLIPS_PER_CHANNEL ? CLIPS_PER_CHANNEL : first > 100 ? 100 : first;
        snprintf(j.from[c], sizeof j.from[c], "%s", e->from);
        snprintf(j.after[c], sizeof j.after[c], "%s", e->cursor);
    }
    SDL_UnlockMutex(cache_mtx);
    if (ok) {
        Fetch f = { s, &chs, &j, NULL };
        ok = fetch_all(&f) >= 0;
    }
    ItemList *lists = NULL;
    ClipsSettings ss = *s;
    int limit = 0;
    if (ok) {
        SDL_LockMutex(cache_mtx);
        for (int c = 0; c < nch; c++) {             /* a failed page counts as empty and drops that channel's cursor */
            if (!j.first[c]) continue;
            ClipsChan *e = clips_chan_find(&chans, chs.v[c].user_id, period);
            if (!e || strcmp(e->cursor, j.after[c])) continue;
            for (int i = 0; j.ok[c] && i < j.lists[c].n; i++) {
                Item *it = items_add(&e->clips);
                if (it) *it = j.lists[c].v[i];
            }
            snprintf(e->cursor, sizeof e->cursor, "%s", j.ok[c] ? j.cursors[c] : "");
        }
        p = cache_find(key);
        if (p && p->channels.n == nch) {
            for (int c = 0; c < nch; c++) {
                const ClipsChan *e = chan_of(p, c);
                int want = p->have[c] + CLIPS_PER_CHANNEL;
                p->have[c] = !e ? 0 : e->clips.n < want ? e->clips.n : want;
            }
            p->limit = p->limit + CLIPS_POOL_LIMIT < CLIPS_HARD_LIMIT ? p->limit + CLIPS_POOL_LIMIT : CLIPS_HARD_LIMIT;
            ss = p->s;
            ss.seen_ver = s->seen_ver;
            limit = p->limit;
            lists = slices_of(p);
        }
        SDL_UnlockMutex(cache_mtx);
    }
    if (lists) {
        ItemList pool = { 0 };
        build_pool(&ss, lists, nch, limit, &pool);   /* relative scores over the grown per-channel lists */
        SDL_LockMutex(cache_mtx);
        p = cache_find(key);
        if (p) {
            items_free(&p->pool);
            p->pool = pool;
            memset(&pool, 0, sizeof pool);
            p->s.seen_ver = ss.seen_ver;
            items_copy(out, &p->pool);
        }
        SDL_UnlockMutex(cache_mtx);
        items_free(&pool);
        slices_free(lists, nch);
    }
    job_free(&j);
    items_free(&chs);
    busy_give(1);
    return ok ? 0 : -1;
}

/* ---- clipsfeed.h (home rows, companion, other screens) ---- */

static int period_of_days(int days)
{
    if (days <= 0) return CP_ALL;
    if (days <= 1) return CP_DAY;
    if (days <= 7) return CP_WEEK;
    if (days <= 30) return CP_MONTH;
    return CP_YEAR;
}

static void take(ItemList *out, const ItemList *pool, int max, RowType row)
{
    for (int i = 0; i < pool->n && (max <= 0 || i < max); i++) {
        Item *it = items_add(out);
        if (!it) return;
        *it = pool->v[i];
        it->row = row;
    }
}

/* helix/clips of one category or channel (clip rows of the category and channel pages) */
static int fetch_by(const ClipsQuery *q, const ClipsSettings *s, ItemList *out)
{
    char from[32] = "", path[400];
    if (q->period_days > 0) {
        int64_t t = wall_ms() - (int64_t)q->period_days * 86400000LL;
        t -= ((t % 1000) + 1000) % 1000;
        fmt_rfc3339_ms(t, 0, from);
    }
    int first = q->max > 0 && q->max < 100 ? q->max : 100;
    snprintf(path, sizeof path, "clips?%s=%s&first=%d%s%s", q->source == CF_CATEGORY ? "game_id" : "broadcaster_id", q->id,
             first, from[0] ? "&started_at=" : "", from);
    TapiOpts o = { NETP_BACKGROUND, 0, 0 };
    Sj *root = NULL;
    int st = tapi_helix(&o, path, &root);
    if (st != 200 || !root) { sj_free(root); out->failed = 1; return -1; }
    ItemList got = { 0 };
    tapi_items(&got, sj_get(root, "data"), tapi_item_clip, q->source == CF_CATEGORY ? ROW_CATEGORY : ROW_CHANNEL_CLIPS);
    sj_free(root);
    tapi_users_fill(&o, &got);
    games_lookup(&got, s);
    int mode = q->hide_seen ? CSEEN_HIDE : s->seen;
    mark_seen(&got, mode);
    for (int i = 0; i < got.n; i++) {
        if (mode == CSEEN_HIDE && got.v[i].seen) continue;
        Item *it = items_add(out);
        if (it) *it = got.v[i];
    }
    items_free(&got);
    return 0;
}

int clipsfeed_fetch(const ClipsQuery *q, ItemList *out)
{
    if (!q || !out) return -1;
    ClipsSettings s;
    clips_settings_get(&s);
    if (q->source == CF_CATEGORY || q->source == CF_CHANNEL) return fetch_by(q, &s, out);
    /* CF_TOP = the page's choices (the home row "Top clips"); CF_FOLLOWED / CF_FAVORITES pick the channels and, with
     * period_days, the period */
    if (q->source == CF_FOLLOWED) s.source = CSRC_FOLLOWED;
    if (q->source == CF_FAVORITES) s.source = CSRC_FAVORITES;
    if (q->source != CF_TOP) s.period = period_of_days(q->period_days);
    if (q->hide_seen) s.seen = CSEEN_HIDE;
    ItemList pool = { 0 };
    int failed = 0;
    int rc = clips_pool_load(&s, 0, &pool, &failed);
    take(out, &pool, q->max, q->source == CF_TOP ? ROW_CLIPS : ROW_CLIPS_PAGE);
    out->failed = failed || rc != 0;
    items_free(&pool);
    return rc;
}

typedef struct { int top_on, surprise_on; } RowsOn;
static void rows_on_main(void *ud)
{
    RowsOn *r = ud;
    r->top_on = pref_bool(PREF_pref_clips_row);
    r->surprise_on = pref_bool(PREF_pref_clips_surprise_row);
}

int clipsfeed_home_rows(ItemList *top, ItemList *surprise)
{
    RowsOn on = { 1, 0 };
    if (app_is_main_thread()) rows_on_main(&on);
    else app_call_sync(rows_on_main, &on, 3000);
    ClipsSettings s;
    clips_settings_get(&s);
    int rc = 0;
    /* only the rows that are switched on: each one asks up to 100 channels */
    /* "Surprise hits" first: its 50 clips per channel serve the 30 of "Top clips" when both take the week, so each
     * channel is asked once */
    if (surprise && on.surprise_on) {
        ClipsSettings su = s;                       /* ClipsSettings.surprise: last week, relative to the channel */
        su.period = CP_WEEK;
        su.sort = CO_RELATIVE;
        ItemList pool = { 0 };
        int failed = 0;
        if (clips_pool_load(&su, 0, &pool, &failed) != 0) rc = -1;
        take(surprise, &pool, su.count, ROW_CLIPS_SURPRISE);
        surprise->failed = failed;
        items_free(&pool);
    }
    if (top && on.top_on) {
        ItemList pool = { 0 };
        int failed = 0;
        if (clips_pool_load(&s, 0, &pool, &failed) != 0) rc = -1;
        take(top, &pool, s.count, ROW_CLIPS);
        top->failed = failed;
        items_free(&pool);
    }
    return rc;
}
