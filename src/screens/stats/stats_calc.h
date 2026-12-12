/*
 * Package-local header of P25 (statistics): the pure part of the page, ported from the Android app's stats/StatsPrefs.kt
 * and stats/WatchStats.kt (browse.md 5.1, 5.2). Included only by the .c files of src/screens/stats and tests/test_statstrack.c.
 * Days are counted as epoch days (days since 1970-01-01, the local calendar date), so the LocalDate arithmetic of
 * Android is plain integer arithmetic here.
 */
#ifndef SHRUG_STATS_CALC_H
#define SHRUG_STATS_CALC_H

#include "store.h"

/* ---- settings (StatsPrefs.kt) ---- */
typedef enum { SP_WEEK, SP_DAYS_30, SP_YEAR, SP_MONTH } StatsPeriodKind;
typedef enum { TF_HOURS_MINUTES, TF_COLON, TF_DECIMAL } TimeFormat;
typedef enum { SS_TILES, SS_GRID, SS_MAGAZINE, SS_CLOCK, SS_ARCADE, SS__N } StatsStyle;

typedef struct {
    StatsPeriodKind period;
    TimeFormat time_format;
    int compare, show_tiles, show_activity, show_hours, show_channels, show_categories, show_live, show_clips;
    int top_count;                /* 3, 5, 8, 10 */
    int rank_sessions;            /* RankBy.SESSIONS */
    int activity_line;            /* ActivityStyle.LINE */
    int highlight_busiest;
    int hours_parts;              /* HoursStyle.DAY_PARTS */
    int live_bar;                 /* LiveStyle.BAR */
    StatsStyle style;
} StatsPrefs;

/* StatsPrefs.parse: str(key) = the stored text or NULL, boolf(key, def) = the stored boolean or def. Wrong or missing
 * values fall back to the defaults. */
void stats_prefs_parse(StatsPrefs *out, const char *(*str)(const char *key, void *ud),
                       int (*boolf)(const char *key, int def, void *ud), void *ud);
const char *stats_style_value(StatsStyle s);   /* "tiles", "grid", ... (the stored value) */

/* ---- calendar (epoch days of the local date) ---- */
long long sc_days_from_civil(int y, int m, int d);
void      sc_civil_from_days(long long days, int *y, int *m, int *d);
int       sc_parse_day(const char *s, long long *days);   /* LocalDate.parse (yyyy-MM-dd); 0 = unparsable */
void      sc_format_day(long long days, char out[11]);
int       sc_weekday(long long days);                       /* Monday = 0 */
int       sc_month_len(int y, int m);

/* ---- periods (WatchStats.kt StatsRange) ---- */
typedef struct {
    StatsPeriodKind kind;
    int days;                     /* rolling: 7, 30, 365 */
    int y, m;                     /* month */
} StatsRange;
StatsRange stats_range_of(StatsPeriodKind kind, int y, int m);
void stats_bounds(const StatsRange *r, long long today, long long *from, long long *to);
void stats_previous(const StatsRange *r, long long today, long long *from, long long *to);

/* ---- figures of one period (PeriodStats) ---- */
#define STATS_TOP_MAX 20
#define STATS_BUCKETS_MAX 400

typedef struct { char name[96]; long long seconds; int sessions; } Ranked;
typedef struct { long long start; long long seconds; } Bucket;   /* start: epoch day (first of the month for MONTH) */

typedef struct {
    long long total_sec, live_sec, vod_sec, longest_sec, previous_total_sec, clip_sec;
    int days_watched, sessions, clip_count, period_days;
    long long sec_per_hour[24], sec_per_weekday_hour[7][24], clip_sec_per_hour[24];
    Ranked top_channels[STATS_TOP_MAX], top_categories[STATS_TOP_MAX], top_clip_channels[STATS_TOP_MAX];
    int n_channels, n_categories, n_clip_channels;
    Bucket buckets[STATS_BUCKETS_MAX];
    int n_buckets;
    int bucket_month;             /* BucketUnit.MONTH */
} PeriodStats;

/* WatchStats.compute. rows: at least the period and the one before it; oldest: first day with data (-1 = none).
 * top is coerced to 1..20. Returns 0, or -1 when a row's day does not parse (Android: LocalDate.parse throws, the page
 * shows the error card). */
int  stats_compute(const WatchSession *rows, int n, const StatsRange *range, long long today, long long oldest,
                   int top, int rank_sessions, PeriodStats *out);
int  stats_busiest(const PeriodStats *p);          /* bucket index with the most seconds (> 0), -1 none */
int  stats_peak_hour(const PeriodStats *p);        /* hour with the most seconds (> 0), -1 none */
long long stats_clip_average(const PeriodStats *p);
void stats_day_parts(const long long per_hour[24], long long out[4]);
/* WatchStats.months: every month from the oldest data month (or today's) to today's; returns the count, months as
 * y * 12 + (m - 1). */
int  stats_months(long long oldest, long long today, int *out, int max);
/* the first index of the maximum (Kotlin maxByOrNull keeps the first), -1 for an empty array */
int  stats_argmax(const long long *v, int n);

/* ---- texts (StatsPrefs.kt formatDuration / formatShortDuration, in the UI language) ---- */
void stats_duration(long long sec, TimeFormat f, char *out, size_t n);        /* "1 h 35 min", "1:35 h", "1.6 h" */
void stats_short_duration(long long sec, TimeFormat f, char *out, size_t n);  /* under a minute "34 s" */

#endif
