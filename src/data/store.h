/* CONTRACT v1 - owner: P00b, implemented by P09. Destination: src/data/store.h.
 * Equivalents of Android's Room tables and state lists, data-compatible with the Android exports (data.md 1, 5, 7.2):
 *   favorites.json     ["123","456"]                      (favorite_info; sorted as strings)
 *   vod.json           [{Room column names of vod_info}]  (max 200, pruning as MainApp.kt, 90 % = finished;
 *                      rows carry the Room "id" column too: pruning step 2 deletes by id, MainApp.kt:200-206)
 *   watch_stats.json   [{watch_session columns}]          (upsert by id, prune by pref_stats_keep_months;
 *                      is_vod/is_clip written as JSON booleans (data.md 7.3), 0/1 read too)
 *   live history       pref_live_stream_history_channel_ids (pref value, newest first, max 100)
 *   clips_seen.json    {"slugs":"a,b,c"} = Android prefs file clips_seen, key slugs (newest last, max 500)
 *   home.bin           saved home screen (opaque blob of the home package, per user id)
 *   priv/<name>.json       never exported: auth, companion devices, MQTT
 * All writes are atomic on the io thread (debounced 500 ms); reads happen at start into memory. Main thread API;
 * every change emits EV_STORE with the StoreKind.
 * progress_save keeps only IT_VOD items: the live archive of the rewind package (Android archiveOfLive) must not be
 * passed as IT_VOD, or it lands in the history (VodProgressStore.save returns early for it). */
#ifndef SHRUG_STORE_H
#define SHRUG_STORE_H

#include <stddef.h>
#include "model.h"

struct JsonW; struct Sj;

typedef enum { ST_FAVORITES, ST_LIVE_HISTORY, ST_PROGRESS, ST_CLIPS_SEEN, ST_STATS, ST_HOMECACHE, ST_DEVICES } StoreKind;

int  store_init(void);                                  /* REGISTER_INIT after prefs */
unsigned store_version(StoreKind k);

/* favourites */
int  fav_has(const char *user_id);
void fav_set(const char *user_id, int on);
int  fav_list(char (*out)[24], int max);

/* live history */
void livehist_add(const char *user_id);
int  livehist_list(char (*out)[24], int max);
void livehist_clear(void);

/* VOD progress / history (vod_info; field names are the Room column names, including "vod_legth") */
typedef struct {
    long long broadcast_id;
    long position_s, vod_legth_s;
    char last_access[32];         /* ISO 8601 as Android writes it */
    char title[576], channel_id[24], channel_name[96], channel_name_english[64], category_name[96];
    char video_thumbnail[320], logo_image[320];
} VodRow;
long progress_position_ms(long long vod_id);            /* resume position (a finished one's too), 0 = none */
int  progress_percent(long long vod_id, int duration_s);/* -1 = none */
void progress_save(const Item *vod, long pos_ms, long dur_ms);   /* VodProgressStore rules */
int  vodhist_list(VodRow *out, int max);                /* newest first (Continue watching row) */
void vodhist_clear(void);                               /* settings "Clear recording history" */

/* clips seen */
void clipsseen_mark(const char *slug);
int  clipsseen_has(const char *slug);

/* watch statistics (watch_session) */
typedef struct {
    long long id;                 /* session start, epoch ms */
    char channel_id[24], channel_login[64], channel_name[96], category[96];
    int is_vod, is_clip;
    long long played_sec;
    char day[11];                 /* "2026-11-30" local */
    int hour;
} WatchSession;
void stats_upsert(const WatchSession *w);
void stats_checkpoint(const WatchSession *w);          /* the running session: in memory like stats_upsert, on disk only
                                                          the small watch_session.json until stats_upsert */
int  stats_range(const char *from_day, const char *to_day, WatchSession **out);   /* caller frees *out */
int  stats_oldest_day(char out[11]);                    /* 0 = no data */
int  stats_saw_live(const Item *vod);                   /* a past broadcast of which at least half was watched live */
void stats_clear(void);
void stats_prune(void);                                 /* pref_stats_keep_months */

/* saved home screen */
int   homecache_save(const char *user_id, const void *blob, size_t n);
void *homecache_load(const char *user_id, size_t *n);   /* caller frees */
void  homecache_clear(void);

/* private files (never exported) */
int  priv_read(const char *name, char **json);          /* 0 = read; caller frees *json */
int  priv_write(const char *name, const char *json);    /* atomic */

/* Full backup (data.md 7.3, format 2,; src/companion/api_backup.c): what = a mask of 1u << StoreKind
 * (favourites, live history, progress, clips seen, statistics), 0 = all of them. The export writes the members into the
 * object that is open in w (0 = ok, -1 = no memory); the import merges what root has of them and returns how many
 * entries were new or newer, with the counts per kind in report. */
int  store_export_json(struct JsonW *w, unsigned what);
int  store_import_json(const struct Sj *root, unsigned what, char *report, size_t n);

/* v1 append (P09, cr_P09.md 1) */
void livehist_remove(const char *user_id);      /* LiveStreamHistory.removeFromHistory; EV_STORE ST_LIVE_HISTORY */
void store_flush(void);                         /* write every pending store file now (quit runs it; before an export) */

#endif
