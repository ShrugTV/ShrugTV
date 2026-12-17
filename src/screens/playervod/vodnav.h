/*
 * Pure logic of the VOD and clip player (P27; player_vod.md 3.1.1, 3.2, 4.5, 6, 7, 8.1, 2.2, 2.4-2.6): the growing seek
 * steps, the time formats, chapters, the chapter colours (Java String.hashCode), the next recording
 * (VodNext.pick), the clip queue (ClipQueue), the restricted-VOD quality order and the parsers of the GQL answers.
 * No SDL state, no network: testable by the testdrive word vod_selftest. Package-local header (P27 only).
 */
#ifndef SHRUG_VODNAV_H
#define SHRUG_VODNAV_H

#include "model.h"
#include "utf.h"

#include <stddef.h>
#include <stdint.h>

struct Sj;

/* ---- seek stepper (VodNavigation.kt SeekStepper) ---- */
typedef struct {
    int streak, last_dir, have;
    uint32_t last_at;
    long total_ms;
} SeekStepper;
#define SEEK_RESET_GAP_MS 800
long seek_press(SeekStepper *s, int dir, uint32_t now_ms, long *total_ms);   /* signed step of this press */
void seek_hud_text(long total_ms, long target_ms, char *out, size_t n);       /* "+1:30  ->  01:42:10" */
void vod_hms(long sec, char *out, size_t n);                                  /* "%02d:%02d:%02d" (TimeUtil.hms) */
void vod_format_time(long ms, char *out, size_t n);                           /* "1:02:03" / "04:05" */
/* remaining time and end: the wall-clock time the rest takes at speed rate (rate <= 0 = 1.0),
 * 0 when pos is at or past dur, -1 when dur is not known */
long vod_left_ms(long pos_ms, long dur_ms, float rate);
/* a clock time in the app's format pref_clock_time_format: "h:mm a" -> "9:05 PM", "HH:mm" -> "09:05", else "9:05" */
void vod_clock_hm(int hour, int min, const char *fmt, char *out, size_t n);

/* ---- chapters (VodChapters, GqlParser.parseVideoChapters) ---- */
typedef struct {
    char name[96];
    long pos_ms, dur_ms;
    char image[320];
} VodChapter;
#define VOD_CHAPTERS_MAX 100
int  chapter_index_at(const VodChapter *c, int n, long pos);
long chapter_end_ms(const VodChapter *c, int n, int i, long dur);
int  chapter_next(const VodChapter *c, int n, long pos);       /* index or -1 */
int  chapter_previous(const VodChapter *c, int n, long pos);   /* index or -1 */
uint32_t chapter_color(const char *name);                       /* palette[floorMod(hash, 8)] */
int  vod_parse_chapters(const struct Sj *root, VodChapter *out, int max);   /* sorted by position */

/* ---- next recording (VodNext) ---- */
typedef struct {
    long long id;
    long long published_ms;       /* 0 = none */
    int progress_pct;
} VodCandidate;
int vod_next_pick(long long cur_id, long long cur_pub_ms, const VodCandidate *c, int n);   /* index or -1 */

/* ---- clip queue (ClipQueue; process-wide, in memory) ---- */
void clipq_set(const Item *items, int n);                      /* keeps only IT_CLIP */
void clipq_set_one(const Item *it);
void clipq_clear(void);
int  clipq_size(void);
int  clipq_position(const char *slug, int *index1, int *size); /* 0 = alone or not in the list */
const Item *clipq_neighbor(const char *slug, int step);
/* the first clip after slug that skip() does not reject (skip NULL = none) */
const Item *clipq_next(const char *slug, int (*skip)(const char *slug));

/* ---- clip source and live check (ClipSource.kt) ---- */
typedef struct {
    long long video_id;
    long offset_s;
    char user_id[24], login[64], name[96], title[576];
} ClipSourceInfo;
void vod_slug_filter(const char *in, char *out, size_t n);      /* letters/digits/'-'/'_' */
void vod_login_filter(const char *in, char *out, size_t n);     /* letters/digits/'_', lower case */
int  vod_parse_clip_source(const struct Sj *root, ClipSourceInfo *out);   /* 0 = ok */
int  vod_parse_user_live(const struct Sj *root);               /* 1 live, 0 not */

/* ---- restricted VODs (RestrictedVodPlaylist; 2.2) ---- */
int  vod_restricted_marker(const char *master_body);            /* 1 = the body says the VOD is restricted */
/* names: chansub.restricted_bitrates of the token value; builds base/<name>/index-dvr.m3u8 (or highlight-<id>.m3u8)
 * and sorts like sortQualities. Returns the count; out/urls hold max entries. */
int  vod_restricted_qualities(const char *video_id, const char *token_value_json, const char *broadcast_type,
                              const char *animated_preview_url, char names[][24], char urls[][400], int max);

/* ---- seek previews (storyboards) ---- */
/* GQL video.seekPreviewsURL names <base>/storyboards/<id>-info.json: a list with one entry per quality ("low", "high")
 * of count tiles, interval seconds apart, on sprite sheets (images) of cols x rows tiles of width x height px. */
#define VOD_SB_SHEETS 16
typedef struct {
    int count, cols, rows, w, h;  /* tiles in all; tiles per sheet cols x rows; tile size in px */
    long interval_ms;
    int nimg;
    char img[VOD_SB_SHEETS][96];  /* sheet file names, relative to the info file's folder */
} VodStoryboard;
/* the "high" entry, else the first usable one; 0 = usable (count clamped to the sheets' tiles) */
int  vod_parse_storyboard(const struct Sj *root, VodStoryboard *out);
/* the tile shown for position ms (clamped to the first and the last tile): its index, sheet, column and row; -1 when
 * sb is not usable */
int  vod_storyboard_tile(const VodStoryboard *sb, long ms, int *sheet, int *col, int *row);
/* <folder of info_url>/<file>; 0 = ok */
int  vod_storyboard_url(const char *info_url, const char *file, char *out, size_t n);

/* ---- for the other player extensions (P34, cr_P34.md 3) ---- */
/* 1 = the mode's own overlay (speed menu, chapters) is shown: player_overlay_open() does not see it, and Back must
 * close it before an extension acts on Back (player_live.md 2.6 step 1). Implemented in playervod.c. */
int  pv_overlay_open(void);

#endif
