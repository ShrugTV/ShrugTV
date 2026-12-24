/* Package-local header of P24 (clips): included only by the .c files of src/screens/clips and tests/test_clipsmerge.c.
 * Android: clips/ClipsFeed.kt (ClipsSettings, ClipsFeed), clips/ClipsSeen.kt, ui/tv/clips/ClipsState.kt (ClipsUi),
 * ui/tv/clips/ClipsCommon.kt (building blocks), ui/tv/clips/ClipsFormat.kt. Spec: docs/parity/browse.md 4. */
#ifndef SHRUG_CLIPS_INT_H
#define SHRUG_CLIPS_INT_H

#include <stdint.h>
#include "model.h"

/* ---- choices (ClipsFeed.kt enums; stored keys in the order of the Android enums) ---- */
typedef enum { CL_FINE, CL_STAGE, CL_CHARTS, CL_TV, CL__N } ClipsLayout;
typedef enum { CP_DAY, CP_WEEK, CP_MONTH, CP_YEAR, CP_ALL, CP__N } ClipsPeriod;
typedef enum { CSRC_FOLLOWED, CSRC_FAVORITES, CSRC__N } ClipsSrc;
typedef enum { CO_VIEWS, CO_RELATIVE, CO_NEWEST, CO_SHORTEST, CO__N } ClipsSort;
typedef enum { CSEEN_SHOW, CSEEN_DIM, CSEEN_HIDE } ClipsSeenMode;

extern const char *const CLIPS_LAYOUT_KEYS[CL__N];   /* fine stage charts tv */
extern const char *const CLIPS_PERIOD_KEYS[CP__N];   /* day week month year all */
extern const char *const CLIPS_SOURCE_KEYS[CSRC__N]; /* followed favorites */
extern const char *const CLIPS_SORT_KEYS[CO__N];     /* views relative newest shortest */
extern const int CLIPS_PERIOD_DAYS[CP__N];           /* 1 7 30 365 0 (0 = no limit) */

int clips_key_index(const char *const *keys, int n, const char *v, int fallback);   /* ClipsX.of(key) */

/* ClipsSettings.load + the parts of the pool cache key that live outside the prefs (user id, seen list version). */
typedef struct {
    int source, period, sort, count, seen;
    int autoplay, queue_skips_seen, only_app_lang;
    char lang[16];                /* AppState.streamLanguageCode when only_app_lang, else "" */
    char user_id[24];
    unsigned seen_ver;            /* store_version(ST_CLIPS_SEEN): Android keys the cache on the seen count; here a
                                     newer one rebuilds the cached pool from its channel lists */
    int net_prio;                 /* NetPrio of the requests (not part of the cache key): NETP_VISIBLE for the page on
                                     screen, 0 = NETP_BACKGROUND (home rows, companion) */
    int no_wait;                  /* not part of the key: clips_pool_load does not wait behind a load of another pool
                                     (the page's first load) */
} ClipsSettings;

/* Main thread: the settings from the prefs (pref_clips_*, legacy pref_clips_hide_seen). */
void clips_settings_load(ClipsSettings *s);
/* Any thread (app_call_sync to the main thread when needed). */
void clips_settings_get(ClipsSettings *s);
static inline int clips_ranked(const ClipsSettings *s) { return s->sort == CO_VIEWS || s->sort == CO_RELATIVE; }

/* ---- pure parts (clipsmerge.c, unit-tested) ---- */
#define CLIPS_MAX_CHANNELS 100
#define CLIPS_PER_CHANNEL 30
#define CLIPS_PER_CHANNEL_RELATIVE 50
#define CLIPS_POOL_LIMIT 500
#define CLIPS_HARD_LIMIT 2000
#define CLIPS_PARALLEL 6
#define CLIPS_CACHE_MS (10 * 60 * 1000)
#define CLIPS_SEEN_MAX 500

/* started_at for the period: RFC 3339 seconds of now - days; "" = no limit. */
void clips_started_at(int period, int64_t now_ms, char out[32]);
/* ClipsFeed.channels: user id > 0, favourites only for CSRC_FAVORITES, favourites first, at most 100. */
void clips_pick_channels(const ItemList *followed, int source, ItemList *out);
/* ClipsFeed.merge over per-channel lists: distinct by slug, without hide-seen ones (Item.seen set by the caller and
 * hide = 1), only `lang` (case-insensitive, "" = any), sorted by `sort`, at most `limit`. */
void clips_merge(const ItemList *lists, int n_lists, int sort, int limit, int hide_seen, const char *lang, ItemList *out);
/* ClipsFeed.relativeScores of one channel's list: the usual views (median from 5 clips, else mean, at least 1). */
double clips_usual_views(const ItemList *l);
/* ClipsFeed.categories: (game id, name) of the pool, most clips first (stable for ties). Returns the count. */
typedef struct { char id[24]; char name[96]; int n; } ClipsCat;
int clips_categories(const ItemList *pool, ClipsCat *out, int max);
int clips_grow(int shown, int step, int total);       /* ClipsFeed.grow */
/* ClipsFormat.duration: 0:18, 1:05, 1:02:03 */
void clips_duration(int seconds, char *out, size_t n);
/* n widths (at most 8) that together need more than room: the widest shrink to one common width, the rest keep theirs */
void clips_fit_widths(float *w, int n, float room);
/* ChannelLine text: "name  ·  game  ·  extra" without the empty parts. */
void clips_join(char *out, size_t n, const char *a, const char *b, const char *c);

/* ---- per-channel clip lists shared by the pools (clipsmerge.c, pure; clipsfeed.c locks them) ----
 * One entry per (channel, period): the clips in Twitch's order as far as they were asked, and the cursor after them.
 * A pool takes the first `have` clips of each of its channels, so pools that differ only in sort, seen mode or
 * language (the home rows "Top clips" and "Surprise hits": week, 30 and 50 per channel) ask each channel once, and a
 * seen mark rebuilds the pools without the network. */
#define CLIPS_CHAN_MAX (CLIPS_MAX_CHANNELS * 4)   /* entries kept beyond the ones the pools use */
typedef struct {
    char id[24];                  /* broadcaster id */
    int period;
    uint32_t at;                  /* now_ms() of the first page */
    char from[32];                /* started_at of the first page; the next pages keep it */
    ItemList clips;
    char cursor[160];             /* "" = no more pages */
    int keep;                     /* set by the caller before clips_chans_prune: a pool uses it */
} ClipsChan;
typedef struct { ClipsChan *v; int n, cap; } ClipsChans;

ClipsChan *clips_chan_find(ClipsChans *c, const char *id, int period);   /* NULL = none */
ClipsChan *clips_chan_put(ClipsChans *c, const char *id, int period);    /* found or new (empty); NULL on OOM */
/* the entry answers `need` clips without the network: younger than CLIPS_CACHE_MS and need clips or no more pages */
int  clips_chan_serves(const ClipsChan *e, uint32_t now, int need);
/* the first min(have, n) clips into out (replaced) */
void clips_chan_slice(const ClipsChan *e, int have, ItemList *out);
/* drops the entries without keep that are older than CLIPS_CACHE_MS, then the oldest without keep beyond
 * CLIPS_CHAN_MAX. Invalidates entry pointers. */
void clips_chans_prune(ClipsChans *c, uint32_t now);
void clips_chans_free(ClipsChans *c);

/* ---- a pool on disk (clipsmerge.c, pure) ---- */
/* the pool and its cache key in one malloc'ed block (*out, *n); 0 = ok */
int  clips_pool_pack(const char *key, const ItemList *pool, char **out, size_t *n);
/* back into out (replaced) when the block is whole and was packed for key; 0 = ok, -1 = refused (out untouched) */
int  clips_pool_unpack(const char *data, size_t n, const char *key, ItemList *out);

/* ---- pool engine (clipsfeed.c; worker threads unless noted) ---- */
/* ClipsFeed.loadResult: the pool for s (copy into out), *failed per ClipsFeed. 0 = ok. honours jobs_cancelled().
 * A cached pool whose seen_ver is behind is rebuilt from the kept channel lists, without the network. */
int  clips_pool_load(const ClipsSettings *s, int force, ItemList *out, int *failed);
int  clips_pool_can_more(const ClipsSettings *s);    /* any thread */
/* ClipsFeed.more: the next page of every channel with a cursor; out = the new pool (or the old one). 0 = ok. */
int  clips_pool_more(const ClipsSettings *s, ItemList *out);
void clips_pool_forget(void);                         /* any thread: drops every pool and channel list */
/* cachedPool: no network, any age and seen list (the caller marks the seen clips); 1 = found, *fresh (may be NULL) = 1
 * when it is younger than CLIPS_CACHE_MS (clips_pool_load would answer it without the network) */
int  clips_pool_cached(const ClipsSettings *s, ItemList *out, int *fresh);
/* the pool of these choices as the last network load of any app run left it on disk (worker thread):
 * 1 = found (always old: the caller loads it again behind it), 0 = none */
int  clips_pool_disk(const ClipsSettings *s, ItemList *out);

/* ---- seen list (store.h is main-thread API) ---- */
void clips_mark_seen_flags(ItemList *l, int mode);    /* main thread: Item.seen / Item.dimmed per pref_clips_seen */
void clips_open_mark(const Item *it);                 /* main thread: Destinations.open marks a clip seen */

#endif
