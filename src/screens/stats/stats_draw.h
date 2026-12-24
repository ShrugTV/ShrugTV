/*
 * Package-local header of P25: drawing helpers shared by the page frame and TILES (stats.c) and the four other looks
 * (stats_styles.c). Included only by the .c files of src/screens/stats.
 */
#ifndef SHRUG_STATS_DRAW_H
#define SHRUG_STATS_DRAW_H

#include "gfx.h"
#include "scale.h"
#include "stats_calc.h"
#include "text.h"
#include "theme.h"

/* STYLE_HEIGHT of StatsStyles.kt: 392 dp, the page area below the period buttons on a 1080p TV */
#define STATS_STYLE_H dp(392)
/* The big figures of the page are pictures, no text steps (scale.h): one size per figure. */
#define FIG_TOTAL 34              /* the hours: the overview, the week grid */
#define FIG_HOURS 38              /* the magazine: the hours */
#define FIG_HOUR 40               /* the magazine: the hour of the day */
#define FIG_CLIPS 46              /* the magazine: the number of clips */
#define FIG_NAME 28               /* the magazine: the category */
#define CLIP_BLUE 0xFF4CC9F0u

/* What a look draws: the figures, the settings read when the page opened, and a content generation that changes with
 * the data, the settings and the theme (the key of the cached chart layers). */
typedef struct {
    const PeriodStats *p;
    const StatsPrefs *prefs;
    unsigned gen;
} StatsView;

/* Text in the theme's family ("Inter" of the Android code is the theme's font), Android sp, default letter spacing. */
TextStyle st_ts(float sp, int weight);
float st_lh(float sp, int weight);                       /* the line box of one line */
float st_w(const char *s, float sp, int weight);         /* single-line width */
/* One line at the top-left (x, y); max_w > 0 ellipsizes; align places the measured line inside max_w. Returns its
 * width. */
float st_text(const char *s, const TextStyle *ts, float x, float y, float max_w, TextAlign align, Argb c);
/* One line clipped (TextOverflow.Clip, no ellipsis), centred in [x, x + w). */
void  st_text_clip_centre(const char *s, const TextStyle *ts, float x, float y, float w, Argb c);

/* A chart drawn into a cached layer (gfx_cached_*): fn draws in local px (0, 0, r.w, r.h); redrawn only when gen
 * changes. Without render targets fn draws straight into the frame. */
void st_chart(uint64_t key, Rectf r, unsigned gen, void (*fn)(Rectf local, const void *ud), const void *ud);
/* An arc of a ring, stroke centred on radius r, from start_deg clockwise (0 = 3 o'clock, -90 = 12 o'clock), butt
 * caps (Compose drawArc with Stroke). */
void  st_arc(float cx, float cy, float r, float width, float start_deg, float sweep_deg, Argb c);

/* c over an opaque bg: charts on a card are drawn opaque, so their cached layer composes exactly on every renderer
 * (the PC's software renderer has no premultiplied blend) and the TV blends nothing */
Argb  st_over(Argb c, Argb bg);
/* Segments of a bar inside a rounded track (a Row with clip(r) and spacedBy(gap)): widths by value, the first and the
 * last segment rounded at the track's ends; values <= 0 are left out. */
void  st_segments(Rectf bar, float radius, float gap, const long long *v, const Argb *c, int n);
/* Text of up to `lines` lines in max_w with Compose's default line height (24 sp between lines, the outer extra space
 * trimmed, so one line is as tall as its font). Returns the height. */
float st_lines(const char *s, const TextStyle *ts, float x, float y, float max_w, int lines, Argb c);
float st_lines_h(const char *s, const TextStyle *ts, float max_w, int lines);

/* Formats with the page's time format. */
void  st_dur(const StatsView *v, long long sec, char *out, size_t n);
void  st_short_dur(const StatsView *v, long long sec, char *out, size_t n);
/* "▲ 7 h 54 min compared with the period before" (diff >= 0 up) */
void  st_compare_text(const StatsView *v, char *out, size_t n, int *up);

/* the four other looks (StatsStyles.kt), drawn in area (x, y, 1728, STATS_STYLE_H) */
void stats_draw_grid(const StatsView *v, Rectf area);
void stats_draw_magazine(const StatsView *v, Rectf area);
void stats_draw_clock(const StatsView *v, Rectf area);
void stats_draw_arcade(const StatsView *v, Rectf area);

#ifdef SHRUG_DESKTOP
void stats__set_today(long long epoch_day);              /* testdrive: the day the page treats as today (-1 = real) */
#endif

#endif
