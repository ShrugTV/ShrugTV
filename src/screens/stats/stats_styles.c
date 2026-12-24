/*
 * The four other looks of the statistics page (P25; browse.md 5.5-5.8, browse-18), ported from the Android app's
 * ui/tv/stats/StatsStyles.kt: a week grid, a magazine, a 24-hour clock and a highscore board. All of them draw the same
 * PeriodStats in a box of STYLE_HEIGHT (392 dp) below the header; only presentation lives here. Every Text of
 * StatsStyles.kt is one line with an ellipsis unless it says `lines`; "Inter" there is the theme's font, the
 * highscore board uses the monospace family (Droid Sans Mono, the Android system's). The grid cells, the clock face, the
 * bar rows and the level blocks are cached layers (st_chart), redrawn only when the figures or the theme change.
 */
#include "fmt.h"
#include "gfx.h"
#include "stats_draw.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "utf.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const Argb CHANNEL_COLORS[6] = { 0xFFFFB86B, 0xFF6EE7B7, 0xFFB9A2FF, 0xFFF472B6, 0xFFFDE68A, 0xFF93C5FD };

/* T(text, size, color, weight, ..., lines): one line (or `lines`) with an ellipsis in max_w; returns the height */
static float T_(const char *s, float sp, Argb c, int weight, float x, float y, float max_w, int lines, TextAlign al,
                int family)
{
    TextStyle ts = st_ts(sp, weight);
    if (family >= 0) ts.family = family;
    if (lines <= 1) {
        st_text(s, &ts, x, y, max_w, al, c);
        return text_line_height(&ts);
    }
    return st_lines(s, &ts, x, y, max_w, lines, c);
}
#define T1(s, sp, c, w, x, y, mw) T_((s), (sp), (c), (w), (x), (y), (mw), 1, TXT_LEFT, -1)

static float lines_h(const char *s, float sp, int weight, float max_w, int lines)
{
    TextStyle ts = st_ts(sp, weight);
    return st_lines_h(s, &ts, max_w, lines);
}

static void upper(const char *in, char *out, size_t n);

static void none(char *out, size_t n) { snprintf(out, n, "%s", tr(S_webos_stats_none)); }

static void peak_text(const PeriodStats *p, char *out, size_t n)
{
    int h = stats_peak_hour(p);
    if (h < 0) none(out, n);
    else TRF(out, n, S_stats_hour_value, TA_D(h));
}

static void compare(const StatsView *v, char *out, size_t n, int *has, int *up)
{
    *has = v->prefs->compare && v->p->previous_total_sec >= 0;
    *up = 1;
    out[0] = 0;
    if (*has) st_compare_text(v, out, n, up);
}

/* ---------------------------------------------------------------- 2 · week grid */

/* Fact: Column on Surface r 12 dp, padding 10 x 7 dp: value 20 sp Bold, label 10 sp textMuted */
static float fact_h(void) { return dp(7) * 2 + st_lh(FS_TITLE, FW_BOLD) + st_lh(FS_SUB, FW_REGULAR); }

static void fact(const char *value, const char *label, Rectf r)
{
    gfx_rrect(r, rad(RAD_M), T.c.surface);
    float x = r.x + dp(10), y = r.y + dp(7), w = r.w - dp(20);
    y += T1(value, FS_TITLE, T.c.text, FW_BOLD, x, y, w);
    T1(label, FS_SUB, T.c.textMuted, FW_REGULAR, x, y, w);
}

typedef struct { const PeriodStats *p; float cell_w, cell_h, gap, label_w; } GridUd;

static void grid_cells(Rectf c, const void *vud)
{
    const GridUd *g = vud;
    long long max = 1;
    for (int d = 0; d < 7; d++)
        for (int h = 0; h < 24; h++) if (g->p->sec_per_weekday_hour[d][h] > max) max = g->p->sec_per_weekday_hour[d][h];
    Argb empty = T.c.surfaceHigh, full = T.c.accentLight;
    for (int d = 0; d < 7; d++) {
        float y = c.y + d * (g->cell_h + dp(5));
        for (int h = 0; h < 24; h++) {
            long long v = g->p->sec_per_weekday_hour[d][h];
            float level = v <= 0 ? 0 : 0.25f + 0.75f * ((float)v / (float)max);
            Argb col = v <= 0 ? empty : lerp_oklab(empty, full, level);
            gfx_rrect(rectf(c.x + h * (g->cell_w + g->gap), y, g->cell_w, g->cell_h), rad(RAD_XS), col);
        }
    }
}

/* ShareBar: live, recordings and clips as one bar with a line of figures under it */
static void share_bar(const StatsView *v, Rectf r)
{
    const PeriodStats *p = v->p;
    long long total = p->live_sec + p->vod_sec + p->clip_sec;
    T1(tr(S_stats_style_share), FS_NOTE, T.c.textMuted, FW_SEMIBOLD, r.x, r.y, r.w);
    float line_h = st_lh(FS_NOTE, FW_REGULAR);
    float top = r.y + st_lh(FS_NOTE, FW_SEMIBOLD), bottom = r.y + r.h - line_h;
    Rectf bar = rectf(r.x, top + (bottom - top - dp(12)) / 2, r.w, dp(12));
    if (total <= 0) {
        gfx_rrect(bar, rad(RAD_XS), T.c.surfaceHigh);
    } else {
        long long segs[3] = { p->live_sec, p->vod_sec, p->clip_sec };
        Argb cols[3] = { T.c.live, T.c.accentLight, CLIP_BLUE };
        st_segments(bar, rad(RAD_XS), dp(2), segs, cols, 3);
    }
    char vod[64], clip[64], line[256];
    st_dur(v, p->vod_sec, vod, sizeof vod);
    st_dur(v, p->clip_sec, clip, sizeof clip);
    TRF(line, sizeof line, S_webos_stats_share_line, TA_D(p->live_sec * 100 / (total < 1 ? 1 : total)),
        TA_S(tr(S_stats_legend_live)), TA_S(vod), TA_S(tr(S_stats_legend_recordings)), TA_S(clip),
        TA_S(tr(S_stats_style_clips)));
    T1(line, FS_NOTE, T.c.textMedium, FW_REGULAR, r.x, bottom, r.w);
}

void stats_draw_grid(const StatsView *v, Rectf a)
{
    const PeriodStats *p = v->p;
    char s[256], t[128];
    int has, up;
    /* left column, 250 dp, spacedBy(12 dp) */
    float lx = a.x, lw = dp(250), y = a.y;
    y += T1(tr(S_stats_total_label), FS_TEXT, T.c.textMuted, FW_SEMIBOLD, lx, y, lw) + dp(12);
    st_dur(v, p->total_sec, s, sizeof s);
    y += T1(s, FIG_TOTAL, T.c.text, FW_EXTRABOLD, lx, y, lw) + dp(12);
    compare(v, s, sizeof s, &has, &up);
    if (has) y += T_(s, FS_NOTE, up ? T.c.accentLight : T.c.textMuted, FW_SEMIBOLD, lx, y, lw, 2, TXT_LEFT, -1) + dp(12);
    float fw = (lw - dp(8)) / 2, fh = fact_h();
    TRF(s, sizeof s, S_webos_stats_ratio, TA_D(p->days_watched), TA_D(p->period_days));
    fact(s, tr(S_stats_tile_days), rectf(lx, y, fw, fh));
    snprintf(t, sizeof t, "%d", p->sessions);
    fact(t, tr(S_stats_tile_sessions), rectf(lx + fw + dp(8), y, fw, fh));
    y += fh + dp(12);
    st_dur(v, p->longest_sec, s, sizeof s);
    fact(s, tr(S_stats_tile_longest), rectf(lx, y, fw, fh));
    peak_text(p, t, sizeof t);
    fact(t, tr(S_stats_style_peak), rectf(lx + fw + dp(8), y, fw, fh));
    y += fh + dp(12);
    y += T1(tr(S_stats_top_channels), FS_TEXT, T.c.textMuted, FW_SEMIBOLD, lx, y, lw) + dp(12);
    for (int i = 0; i < p->n_channels && i < 4; i++) {
        float rh = st_lh(FS_TEXT, FW_SEMIBOLD);
        char num[8];
        snprintf(num, sizeof num, "%d", i + 1);
        st_dur(v, p->top_channels[i].seconds, s, sizeof s);
        float dw = st_w(s, FS_TEXT, FW_REGULAR);
        T1(num, FS_TEXT, T.c.textMuted, FW_BOLD, lx, y + (rh - st_lh(FS_TEXT, FW_BOLD)) / 2, dp(16));
        T1(p->top_channels[i].name, FS_TEXT, T.c.text, FW_SEMIBOLD, lx + dp(16), y, lw - dp(16) - dw);
        T1(s, FS_TEXT, T.c.textMuted, FW_REGULAR, lx + lw - dw, y + (rh - st_lh(FS_TEXT, FW_REGULAR)) / 2, 0);
        y += rh + dp(12);
    }

    /* right column, spacedBy(5 dp) */
    float rx = a.x + lw + dp(22), rw = a.w - lw - dp(22);
    y = a.y;
    float th = st_lh(FS_TITLE, FW_BOLD), hh = st_lh(FS_NOTE, FW_REGULAR), row_h = th > hh ? th : hh;
    T1(tr(S_stats_grid_title), FS_TITLE, T.c.text, FW_BOLD, rx, y + row_h - th, 0);
    float hw = st_w(tr(S_stats_grid_hint), FS_NOTE, FW_REGULAR);
    T1(tr(S_stats_grid_hint), FS_NOTE, T.c.textMuted, FW_REGULAR, rx + rw - hw, y + row_h - hh, 0);
    y += row_h + dp(5);
    /* hour labels: a 30 dp spacer, then 24 equal slots (the cells below sit slightly off them, as on Android) */
    float slot = (rw - dp(30)) / 24;
    TextStyle ax = st_ts(FS_SUB, FW_REGULAR);
    for (int h = 0; h < 24; h += 3) {
        snprintf(t, sizeof t, "%d", h);
        st_text(t, &ax, rx + dp(30) + h * slot, y, slot, TXT_CENTER, T.c.textMuted);
    }
    y += text_line_height(&ax) + dp(5);
    float label_w = dp(27), gap = dp(3), cell_w = (rw - label_w - 24 * gap) / 24, cell_h = dp(22);
    float wd_h = st_lh(FS_NOTE, FW_SEMIBOLD);
    for (int d = 0; d < 7; d++)
        T1(fmt_weekday_short(d), FS_NOTE, T.c.textMedium, FW_SEMIBOLD, rx, y + d * (cell_h + dp(5)) + (cell_h - wd_h) / 2,
           label_w);
    GridUd gu = { p, cell_w, cell_h, gap, label_w };
    st_chart(0x5025000000000010ULL, rectf(rx + label_w + gap, y, rw - label_w - gap, 7 * cell_h + 6 * dp(5)), v->gen,
             grid_cells, &gu);
    y += 7 * cell_h + 7 * dp(5);
    /* legend, end-aligned, spacedBy(5 dp) */
    float lsw = st_w(tr(S_stats_grid_less), FS_SUB, FW_REGULAR), msw = st_w(tr(S_stats_grid_more), FS_SUB, FW_REGULAR);
    float lgw = lsw + 5 * dp(14) + msw + 6 * dp(5), lgh = st_lh(FS_SUB, FW_REGULAR), x = rx + rw - lgw;
    T1(tr(S_stats_grid_less), FS_SUB, T.c.textMuted, FW_REGULAR, x, y, 0);
    x += lsw + dp(5);
    static const float steps[5] = { 0, 0.25f, 0.5f, 0.75f, 1 };
    for (int i = 0; i < 5; i++) {
        Argb col = steps[i] == 0 ? T.c.surfaceHigh : lerp_oklab(T.c.surfaceHigh, T.c.accentLight, steps[i]);
        gfx_rrect(rectf(x, y + (lgh - dp(9)) / 2, dp(14), dp(9)), rad(RAD_XS), col);
        x += dp(14) + dp(5);
    }
    T1(tr(S_stats_grid_more), FS_SUB, T.c.textMuted, FW_REGULAR, x, y, 0);

    /* bottom row, 70 dp: share bar panel (1.4) and clips panel (1) */
    float by = a.y + a.h - dp(70), u = (rw - dp(10)) / 2.4f;
    Rectf p1 = rectf(rx, by, 1.4f * u, dp(70)), p2 = rectf(rx + 1.4f * u + dp(10), by, rw - 1.4f * u - dp(10), dp(70));
    gfx_rrect(p1, rad(RAD_M), T.c.surface);
    gfx_rrect(p2, rad(RAD_M), T.c.surface);
    share_bar(v, rectf(p1.x + dp(16), p1.y + dp(12), p1.w - dp(32), p1.h - dp(24)));
    Rectf in = rectf(p2.x + dp(16), p2.y + dp(12), p2.w - dp(32), p2.h - dp(24));
    float icon = dp(38), cy = in.y + in.h / 2;
    gfx_rrect(rectf(in.x, cy - icon / 2, icon, icon), rad(RAD_S), argb_fade(CLIP_BLUE, 0.18f));
    TextStyle ps = st_ts(FS_TITLE, FW_BOLD);
    float pw = text_measure(tr(S_webos_stats_next), &ps, NULL).w;
    text_draw(tr(S_webos_stats_next), &ps, NULL, in.x + (icon - pw) / 2, cy - text_line_height(&ps) / 2, CLIP_BLUE);
    float cx = in.x + icon + dp(12), cw = in.x + in.w - cx;
    float ch = st_lh(FS_TITLE, FW_BOLD) + st_lh(FS_NOTE, FW_REGULAR), ty = cy - ch / 2;
    TRF(s, sizeof s, S_stats_style_clips_count, TA_D(p->clip_count));
    ty += T1(s, FS_TITLE, T.c.text, FW_BOLD, cx, ty, cw);
    if (p->clip_count > 0) {
        char avg[64], a2[128];
        st_short_dur(v, stats_clip_average(p), avg, sizeof avg);
        TRF(a2, sizeof a2, S_webos_stats_clip_average, TA_S(avg));
        if (p->n_clip_channels > 0) TRF(s, sizeof s, S_webos_stats_pair, TA_S(a2), TA_S(p->top_clip_channels[0].name));
        else snprintf(s, sizeof s, "%s", a2);
    } else {
        none(s, sizeof s);
    }
    T1(s, FS_NOTE, T.c.textMuted, FW_REGULAR, cx, ty, cw);
}

/* ---------------------------------------------------------------- 3 · magazine */

typedef struct { const PeriodStats *p; Argb fg; } BarsUd;

static void mag_bars(Rectf c, const void *vud)
{
    const BarsUd *b = vud;
    const PeriodStats *p = b->p;
    int n = p->n_buckets;
    if (n <= 0) return;
    long long max = 1;
    for (int i = 0; i < n; i++) if (p->buckets[i].seconds > max) max = p->buckets[i].seconds;
    float gap = n > 14 ? dp(1) : dp(5), bw = (c.w - gap * (n - 1)) / n;
    for (int i = 0; i < n; i++) {
        float f = (float)p->buckets[i].seconds / (float)max;
        if (f < 0.04f) f = 0.04f;
        float h = c.h * f;
        gfx_rrect(rectf(c.x + i * (bw + gap), c.y + c.h - h, bw, h), rad(RAD_XS), b->fg);
    }
}

typedef struct { const PeriodStats *p; Argb peak, rest; } HourBarsUd;

static void hour_bars(Rectf c, const void *vud)
{
    const HourBarsUd *u = vud;
    long long max = 1;
    for (int h = 0; h < 24; h++) if (u->p->sec_per_hour[h] > max) max = u->p->sec_per_hour[h];
    int top = stats_peak_hour(u->p);
    float gap = dp(2), bw = (c.w - gap * 23) / 24;
    for (int h = 0; h < 24; h++) {
        float f = (float)u->p->sec_per_hour[h] / (float)max;
        if (f < 0.08f) f = 0.08f;
        float bh = c.h * f;
        gfx_rrect(rectf(c.x + h * (bw + gap), c.y + c.h - bh, bw, bh), rad(RAD_XS), h == top ? u->peak : u->rest);
    }
}

/* MagTile: r 20 dp, padding 18 x 14 dp, label 11 sp Bold fg @ 0.8 at the top, the content at the bottom */
static Rectf mag_tile(Rectf r, Argb bg, Argb fg, const char *label, float content_h)
{
    gfx_rrect(r, rad(RAD_L), bg);
    Rectf in = rectf(r.x + dp(18), r.y + dp(14), r.w - dp(36), r.h - dp(28));
    T1(label, FS_NOTE, argb_fade(fg, 0.8f), FW_BOLD, in.x, in.y, in.w);
    return rectf(in.x, in.y + in.h - content_h, in.w, content_h);
}

void stats_draw_magazine(const StatsView *v, Rectf a)
{
    const PeriodStats *p = v->p;
    char s[256], t[128];
    int has, up;
    float u = (a.w - dp(10)) / 3.2f, lw = 1.2f * u;
    /* left: the purple total */
    Rectf L = rectf(a.x, a.y, lw, a.h);
    gfx_rrect(L, rad(RAD_L), T.c.accent);
    Rectf in = rectf(L.x + dp(22), L.y + dp(22), L.w - dp(44), L.h - dp(44));
    Argb on = T.c.onAccent;
    float top_h = st_lh(FS_TEXT, FW_BOLD), bars_h = dp(46);
    st_dur(v, p->total_sec, s, sizeof s);
    int films = (int)(p->total_sec / 7200);
    char films_s[128];
    TRP(films_s, sizeof films_s, P_stats_mag_films, films, TA_D(films));   /* "1 film", "2 films" (#649 H15) */
    char cmp[256];
    compare(v, cmp, sizeof cmp, &has, &up);
    float mid_h = st_lh(FIG_HOURS, FW_EXTRABOLD) + (films >= 1 ? lines_h(films_s, FS_TITLE, FW_BOLD, in.w, 2) : 0) +
                  (has ? lines_h(cmp, FS_TEXT, FW_SEMIBOLD, in.w, 2) : 0);
    T1(tr(S_stats_mag_time), FS_TEXT, on, FW_BOLD, in.x, in.y, in.w);
    /* SpaceBetween of three: the middle block centred in the free space */
    float free_h = in.h - top_h - mid_h - bars_h, y = in.y + top_h + free_h / 2;
    y += T1(s, FIG_HOURS, on, FW_EXTRABOLD, in.x, y, in.w);
    if (films >= 1) y += T_(films_s, FS_TITLE, on, FW_BOLD, in.x, y, in.w, 2, TXT_LEFT, -1);
    if (has) T_(cmp, FS_TEXT, on, FW_SEMIBOLD, in.x, y, in.w, 2, TXT_LEFT, -1);
    BarsUd bu = { p, on };
    st_chart(0x5025000000000020ULL, rectf(in.x, in.y + in.h - bars_h, in.w, bars_h), v->gen, mag_bars, &bu);

    /* right: two rows of two tiles */
    float rx = a.x + lw + dp(10), rw = a.w - lw - dp(10), th = (a.h - dp(10)) / 2, tw = (rw - dp(10)) / 2;
    Rectf t1 = rectf(rx, a.y, tw, th), t2 = rectf(rx + tw + dp(10), a.y, rw - tw - dp(10), th);
    Rectf t3 = rectf(rx, a.y + th + dp(10), tw, a.h - th - dp(10)), t4 = rectf(t2.x, t3.y, t2.w, t3.h);

    /* 1: your channel: mint with dark ink like the clip and category tiles. The white (ink) tile of before read as the
       focused element of the page (H14) */
    const Argb tile1 = 0xFF6EE7B7, bg1 = 0xFF062A1D;
    if (p->n_channels == 0) {
        Rectf c = mag_tile(t1, tile1, bg1, tr(S_stats_mag_channel), st_lh(FIG_NAME, FW_EXTRABOLD));
        T1(tr(S_webos_stats_none), FIG_NAME, bg1, FW_EXTRABOLD, c.x, c.y, c.w);
    } else {
        const Ranked *top = &p->top_channels[0];
        int share = p->total_sec > 0 ? (int)(top->seconds * 100 / p->total_sec) : 0;
        char d[64], sh[96];
        st_dur(v, top->seconds, d, sizeof d);
        TRF(sh, sizeof sh, S_stats_mag_share, TA_D(share));
        TRF(s, sizeof s, S_webos_stats_pair, TA_S(d), TA_S(sh));
        float circle = dp(42), col_w = t1.w - dp(36) - circle - dp(10);
        float col_h = st_lh(FS_TITLE, FW_EXTRABOLD) + lines_h(s, FS_TEXT, FW_REGULAR, col_w, 2);
        float ch = col_h > circle ? col_h : circle;
        Rectf c = mag_tile(t1, tile1, bg1, tr(S_stats_mag_channel), ch);
        float cy = c.y + ch / 2;
        gfx_circle(c.x + circle / 2, cy, circle / 2, CHANNEL_COLORS[0]);
        /* the initial, upper-cased */
        char ini[16] = "";
        const char *q = top->name;
        if (*q) {
            /* take(1).uppercase() */
            char first[8] = "";
            int cp = utf8_next(&q);
            if (cp > 0) first[utf8_encode((uint32_t)cp, first)] = 0;
            upper(first, ini, sizeof ini);
        }
        TextStyle is = st_ts(FS_TITLE, FW_EXTRABOLD);
        float iw = text_measure(ini, &is, NULL).w;
        text_draw(ini, &is, NULL, c.x + (circle - iw) / 2, cy - text_line_height(&is) / 2, 0xFF111111);
        float cx = c.x + circle + dp(10), yy = cy - col_h / 2;
        yy += T1(top->name, FS_TITLE, bg1, FW_EXTRABOLD, cx, yy, col_w);
        T_(s, FS_TEXT, argb_fade(bg1, 0.75f), FW_REGULAR, cx, yy, col_w, 2, TXT_LEFT, -1);
    }

    /* 2: your hour */
    {
        Rectf c = mag_tile(t2, T.c.surface, T.c.text, tr(S_stats_mag_hour), st_lh(FIG_HOUR, FW_EXTRABOLD) + dp(26));
        peak_text(p, t, sizeof t);
        T1(t, FIG_HOUR, T.c.text, FW_EXTRABOLD, c.x, c.y, c.w);
        HourBarsUd hu = { p, T.c.accentLight, st_over(argb_fade(T.c.textMuted, 0.5f), T.c.surface) };
        st_chart(0x5025000000000021ULL, rectf(c.x, c.y + st_lh(FIG_HOUR, FW_EXTRABOLD), c.w, dp(26)), v->gen,
                 hour_bars, &hu);
    }

    /* 3: clips */
    {
        Argb fg = 0xFF06222C;
        Rectf c = mag_tile(t3, CLIP_BLUE, fg, tr(S_stats_style_clips),
                           st_lh(FIG_CLIPS, FW_EXTRABOLD) + st_lh(FS_TEXT, FW_SEMIBOLD));
        snprintf(t, sizeof t, "%d", p->clip_count);
        float yy = c.y + T1(t, FIG_CLIPS, fg, FW_EXTRABOLD, c.x, c.y, c.w);
        if (p->clip_count > 0) {
            char d[64], avg[64], a2[96];
            st_dur(v, p->clip_sec, d, sizeof d);
            st_short_dur(v, stats_clip_average(p), avg, sizeof avg);
            TRF(a2, sizeof a2, S_webos_stats_clip_average, TA_S(avg));
            TRF(s, sizeof s, S_webos_stats_pair, TA_S(d), TA_S(a2));
        } else {
            none(s, sizeof s);
        }
        T1(s, FS_TEXT, fg, FW_SEMIBOLD, c.x, yy, c.w);
    }

    /* 4: your category */
    {
        Argb fg = 0xFF2A0D05;
        Rectf c = mag_tile(t4, 0xFFFF7A59, fg, tr(S_stats_mag_category),
                           st_lh(FIG_NAME, FW_EXTRABOLD) + st_lh(FS_TEXT, FW_SEMIBOLD));
        const Ranked *cat = p->n_categories > 0 ? &p->top_categories[0] : NULL;
        float yy = c.y + T1(cat ? cat->name : tr(S_webos_stats_none), FIG_NAME, fg, FW_EXTRABOLD, c.x, c.y, c.w);
        char days[96];
        TRF(days, sizeof days, S_stats_mag_days, TA_D(p->days_watched), TA_D(p->period_days));
        if (cat) {
            char d[64];
            st_dur(v, cat->seconds, d, sizeof d);
            TRF(s, sizeof s, S_webos_stats_pair, TA_S(d), TA_S(days));
        } else {
            snprintf(s, sizeof s, "%s", days);
        }
        T1(s, FS_TEXT, fg, FW_SEMIBOLD, c.x, yy, c.w);
    }
}

/* ---------------------------------------------------------------- 4 · 24-hour clock */

static void clock_fact(const char *label, const char *value, float x, float y, float w, float *h)
{
    float lh = st_lh(FS_TEXT, FW_REGULAR), vh = st_lh(FS_SECTION, FW_BOLD), rh = lh > vh ? lh : vh;
    float vw = st_w(value, FS_SECTION, FW_BOLD);
    T1(label, FS_TEXT, T.c.textMedium, FW_REGULAR, x, y + (rh - lh) / 2, w - vw);
    T1(value, FS_SECTION, T.c.text, FW_BOLD, x + w - vw, y + (rh - vh) / 2, 0);
    *h = rh;
}

static void clock_face(Rectf c, const void *vud)
{
    const PeriodStats *p = vud;
    float cx = c.x + c.w / 2, cy = c.y + c.h / 2;
    float outer = (c.w < c.h ? c.w : c.h) / 2 - dp(30), r0 = outer * 0.6f, span = outer - r0;
    long long max = 1, clip_max = 1;
    for (int h = 0; h < 24; h++) {
        if (p->sec_per_hour[h] > max) max = p->sec_per_hour[h];
        if (p->clip_sec_per_hour[h] > clip_max) clip_max = p->clip_sec_per_hour[h];
    }
    float stroke = (float)(2 * M_PI * r0 / 24 * 0.62f);
    int peak = stats_peak_hour(p);
    /* the inner ring: Stroke(1 dp) centred on r0 - 0.9 stroke */
    float ring = r0 - stroke * 0.9f;
    gfx_circle_stroke(cx, cy, ring + dp(1) / 2, dp(1), T.c.surfaceHigh);
    /* over a solid page the ray colour is mixed in (an opaque layer, exact on every renderer); over a gradient or
       tint background it stays translucent */
    Argb ray = argb_fade(T.c.accent, 0.55f);
    if (T.s.background == BG_SOLID) ray = st_over(ray, T.c.background);
    for (int h = 0; h < 24; h++) {
        double a = (h + 0.5) / 24 * 2 * M_PI;
        float dx = (float)sin(a), dy = (float)-cos(a);
        long long v = p->sec_per_hour[h];
        float len = v > 0 ? dp(6) + span * ((float)v / (float)max) : dp(3);
        Argb col = h == peak ? T.c.accentLight : v > 0 ? ray : T.c.surfaceHigh;
        gfx_line(cx + dx * r0, cy + dy * r0, cx + dx * (r0 + len), cy + dy * (r0 + len), stroke, 1, col);
        long long cv = p->clip_sec_per_hour[h];
        if (cv > 0) {
            float from = r0 - dp(8) - dp(10) * ((float)cv / (float)clip_max), to = r0 - dp(6);
            gfx_line(cx + dx * from, cy + dy * from, cx + dx * to, cy + dy * to, stroke * 0.7f, 1, CLIP_BLUE);
        }
    }
    for (int h = 0; h < 24; h += 6) {
        double a = h / 24.0 * 2 * M_PI;
        float dx = (float)sin(a), dy = (float)-cos(a);
        gfx_line(cx + dx * (outer + dp(4)), cy + dy * (outer + dp(4)), cx + dx * (outer + dp(10)),
                 cy + dy * (outer + dp(10)), dp(2), 0, T.c.textMuted);
    }
}

void stats_draw_clock(const StatsView *v, Rectf a)
{
    const PeriodStats *p = v->p;
    char s[256], t[128];
    /* left column, 220 dp, spacedBy(10 dp) */
    float lx = a.x, lw = dp(220), y = a.y, h;
    y += T1(tr(S_stats_clock_title), FS_TITLE, T.c.text, FW_BOLD, lx, y, lw) + dp(10);
    y += T_(tr(S_stats_clock_hint), FS_TEXT, T.c.textMedium, FW_REGULAR, lx, y, lw, 4, TXT_LEFT, -1) + dp(10);
    y += dp(4) + dp(10);
    peak_text(p, t, sizeof t);
    clock_fact(tr(S_stats_style_peak), t, lx, y, lw, &h);
    y += h + dp(10);
    snprintf(t, sizeof t, "%d", p->sessions);
    clock_fact(tr(S_stats_tile_sessions), t, lx, y, lw, &h);
    y += h + dp(10);
    st_dur(v, p->longest_sec, t, sizeof t);
    clock_fact(tr(S_stats_tile_longest), t, lx, y, lw, &h);
    y += h + dp(10);
    TRF(t, sizeof t, S_webos_stats_ratio, TA_D(p->days_watched), TA_D(p->period_days));
    clock_fact(tr(S_stats_tile_days), t, lx, y, lw, &h);

    /* the clock, STYLE_HEIGHT square */
    float box = STATS_STYLE_H, bx = lx + lw + dp(20), by = a.y;
    st_chart(0x5025000000000030ULL, rectf(bx, by, box, box), v->gen, clock_face, p);
    float tot_h = st_lh(FS_TITLE, FW_EXTRABOLD) + st_lh(FS_NOTE, FW_REGULAR), cy = by + box / 2;
    st_dur(v, p->total_sec, s, sizeof s);
    T_(s, FS_TITLE, T.c.text, FW_EXTRABOLD, bx, cy - tot_h / 2, box, 1, TXT_CENTER, -1);
    T_(tr(S_stats_total_label), FS_NOTE, T.c.textMuted, FW_REGULAR, bx, cy - tot_h / 2 + st_lh(FS_TITLE, FW_EXTRABOLD), box, 1,
       TXT_CENTER, -1);
    float eh = st_lh(FS_NOTE, FW_BOLD);
    T_("0", FS_NOTE, T.c.textMuted, FW_BOLD, bx, by, box, 1, TXT_CENTER, -1);
    T_("12", FS_NOTE, T.c.textMuted, FW_BOLD, bx, by + box - eh, box, 1, TXT_CENTER, -1);
    T_("6", FS_NOTE, T.c.textMuted, FW_BOLD, bx, cy - eh / 2, box, 1, TXT_RIGHT, -1);
    T_("18", FS_NOTE, T.c.textMuted, FW_BOLD, bx, cy - eh / 2, 0, 1, TXT_LEFT, -1);

    /* right: your orbit, vertically centred, spacedBy(10 dp) */
    float rx = bx + box + dp(20), rw = a.x + a.w - rx;
    int n = p->n_channels < 4 ? p->n_channels : 4;
    long long max = n > 0 && p->top_channels[0].seconds > 0 ? p->top_channels[0].seconds : 1;
    float d[4], row_h[2] = { 0, 0 };
    for (int i = 0; i < n; i++) {
        d[i] = dp(46 + sqrtf((float)p->top_channels[i].seconds / (float)max) * 42);
        if (d[i] > row_h[i / 2]) row_h[i / 2] = d[i];
    }
    int rows = (n + 1) / 2;
    float leg_h = st_lh(FS_NOTE, FW_REGULAR) > dp(8) ? st_lh(FS_NOTE, FW_REGULAR) : dp(8);
    float total = st_lh(FS_TEXT, FW_BOLD) + leg_h + dp(10) * (1 + rows);
    for (int r = 0; r < rows; r++) total += row_h[r];
    y = a.y + (a.h - total) / 2;
    y += T1(tr(S_stats_clock_orbit), FS_TEXT, T.c.textMuted, FW_BOLD, rx, y, rw) + dp(10);
    for (int r = 0; r < rows; r++) {
        float x = rx;
        for (int i = r * 2; i < n && i < r * 2 + 2; i++) {
            float bcy = y + row_h[r] / 2, nsp = d[i] > dp(70) ? FS_NOTE : FS_LABEL;
            gfx_circle(x + d[i] / 2, bcy, d[i] / 2, CHANNEL_COLORS[i % 6]);
            st_dur(v, p->top_channels[i].seconds, t, sizeof t);
            float ch = st_lh(nsp, FW_BOLD) + st_lh(FS_SUB, FW_REGULAR), ty = bcy - ch / 2;
            ty += T_(p->top_channels[i].name, nsp, 0xFF111111, FW_BOLD, x + dp(4), ty, d[i] - dp(8), 1, TXT_CENTER, -1);
            T_(t, FS_SUB, argb_fade(0xFF111111, 0.8f), FW_REGULAR, x, ty, d[i], 1, TXT_CENTER, -1);
            x += d[i] + dp(8);
        }
        y += row_h[r] + dp(10);
    }
    gfx_circle(rx + dp(4), y + leg_h / 2, dp(4), CLIP_BLUE);
    char cc[96], dd[64];
    TRF(cc, sizeof cc, S_stats_style_clips_count, TA_D(p->clip_count));
    st_dur(v, p->clip_sec, dd, sizeof dd);
    TRF(s, sizeof s, S_webos_stats_pair, TA_S(cc), TA_S(dd));
    T1(s, FS_NOTE, T.c.textMedium, FW_REGULAR, rx + dp(8) + dp(6), y + (leg_h - st_lh(FS_NOTE, FW_REGULAR)) / 2,
       rw - dp(14));
}

/* ---------------------------------------------------------------- 5 · highscore board */

#define ARC_BG     0xFF050307u
#define ARC_YELLOW 0xFFFFD23Fu
#define ARC_PINK   0xFFFF3CACu
#define ARC_CYAN   0xFF5EF2FFu
#define ARC_GREEN  0xFF7CFF6Bu
#define ARC_WHITE  0xFFFFF8E1u
#define ARC_DIM    0xFF6B5A7Au

static float M(const char *s, float sp, Argb c, float x, float y, float max_w, TextAlign al)
{
    return T_(s, sp, c, FW_BOLD, x, y, max_w, 1, al, FONT_MONO);
}

static float mono_lh(float sp)
{
    TextStyle ts = st_ts(sp, FW_BOLD);
    ts.family = FONT_MONO;
    return text_line_height(&ts);
}

static float mono_w(const char *s, float sp)
{
    TextStyle ts = st_ts(sp, FW_BOLD);
    ts.family = FONT_MONO;
    return text_measure(s, &ts, NULL).w;
}

/* a square 2 dp border inside r */
static void frame(Rectf r, Argb c)
{
    float w = dp(2);
    gfx_fill(rectf(r.x, r.y, r.w, w), c);
    gfx_fill(rectf(r.x, r.y + r.h - w, r.w, w), c);
    gfx_fill(rectf(r.x, r.y + w, w, r.h - 2 * w), c);
    gfx_fill(rectf(r.x + r.w - w, r.y + w, w, r.h - 2 * w), c);
}

static float counter_h(void) { return dp(6) * 2 + mono_lh(FS_SUB) + mono_lh(FS_TITLE); }

static void counter(const char *label, const char *value, Argb c, Rectf r)
{
    frame(r, c);
    float x = r.x + dp(10), y = r.y + dp(6), w = r.w - dp(20);
    y += M(label, FS_SUB, c, x, y, w, TXT_LEFT);
    M(value, FS_TITLE, ARC_WHITE, x, y, w, TXT_LEFT);
}

/* String.uppercase for the scripts channel names use most (Latin-1, basic Cyrillic and Greek) */
static void upper(const char *in, char *out, size_t n)
{
    size_t o = 0;
    const char *p = in;
    while (*p && o + 5 < n) {
        int cp = utf8_next(&p);
        if (cp < 0) break;
        if (cp >= 'a' && cp <= 'z') cp -= 32;
        else if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) cp -= 32;
        else if (cp >= 0x3B1 && cp <= 0x3C9 && cp != 0x3C2) cp -= 32;
        else if (cp >= 0x430 && cp <= 0x44F) cp -= 32;
        else if (cp >= 0x450 && cp <= 0x45F) cp -= 80;
        o += (size_t)utf8_encode((uint32_t)cp, out + o);
    }
    out[o] = 0;
}

typedef struct { const Bucket *b; int n; } LevelsUd;

static void levels(Rectf c, const void *vud)
{
    const LevelsUd *u = vud;
    if (u->n <= 0) return;
    long long max = 1;
    for (int i = 0; i < u->n; i++) if (u->b[i].seconds > max) max = u->b[i].seconds;
    float gap = dp(4), cw = (c.w - gap * (u->n - 1)) / u->n, bh = dp(6), bg = dp(2);
    float col_h = 10 * bh + 9 * bg;
    for (int i = 0; i < u->n; i++) {
        long long s = u->b[i].seconds;
        int lit = s <= 0 ? 0 : (int)(1 + s * 9 / max);
        if (lit > 10) lit = 10;
        for (int k = 9; k >= 0; k--) {
            if (k >= lit) continue;
            Argb col = k >= 7 ? ARC_PINK : k >= 4 ? ARC_YELLOW : ARC_GREEN;
            float y = c.y + c.h - col_h + (9 - k) * (bh + bg);
            gfx_fill(rectf(c.x + i * (cw + gap), y, cw, bh), col);
        }
    }
}

void stats_draw_arcade(const StatsView *v, Rectf a)
{
    const PeriodStats *p = v->p;
    char s[256], t[128];
    gfx_rrect(a, rad(RAD_S), ARC_BG);
    Rectf in = rectf(a.x + dp(14), a.y + dp(14), a.w - dp(28), a.h - dp(28));
    /* header: 2 dp pink frame, padding 14 x 6 dp */
    float hh = dp(6) * 2 + (mono_lh(FS_TITLE) > mono_lh(FS_TEXT) ? mono_lh(FS_TITLE) : mono_lh(FS_TEXT));
    Rectf hr = rectf(in.x, in.y, in.w, hh);
    frame(hr, ARC_PINK);
    M(tr(S_stats_arc_title), FS_TITLE, ARC_PINK, hr.x + dp(14), hr.y + (hh - mono_lh(FS_TITLE)) / 2, 0, TXT_LEFT);
    TRF(s, sizeof s, S_webos_stats_arc_player, TA_S(tr(S_stats_arc_you)));
    M(s, FS_TEXT, ARC_YELLOW, hr.x + dp(14), hr.y + (hh - mono_lh(FS_TEXT)) / 2, hr.w - dp(28), TXT_RIGHT);
    float foot_h = mono_lh(FS_SUB);
    float by = in.y + hh + dp(10), bh = in.y + in.h - foot_h - dp(10) - by;
    float u = (in.w - dp(16)) / 2.2f, lw = 1.2f * u, rx = in.x + lw + dp(16), rw = in.w - lw - dp(16);

    /* left: the ranking */
    float y = by, rank_w = dp(52);
    float tw = mono_w(tr(S_stats_arc_time), FS_NOTE);
    M(tr(S_stats_arc_rank), FS_NOTE, ARC_CYAN, in.x, y, rank_w, TXT_LEFT);
    M(tr(S_stats_arc_channel), FS_NOTE, ARC_CYAN, in.x + rank_w, y, lw - rank_w - tw, TXT_LEFT);
    M(tr(S_stats_arc_time), FS_NOTE, ARC_CYAN, in.x + lw - tw, y, 0, TXT_LEFT);
    y += mono_lh(FS_NOTE) + dp(4);
    static const Argb colors[6] = { ARC_YELLOW, ARC_WHITE, 0xFFFFB36B, 0xFFC9B6FF, 0xFFC9B6FF, 0xFFC9B6FF };
    static const StrId places[6] = { S_webos_stats_arc_place_1, S_webos_stats_arc_place_2, S_webos_stats_arc_place_3,
                                     S_webos_stats_arc_place_4, S_webos_stats_arc_place_5, S_webos_stats_arc_place_6 };
    for (int i = 0; i < p->n_channels && i < 6; i++) {
        float rh = mono_lh(FS_TITLE);
        st_dur(v, p->top_channels[i].seconds, t, sizeof t);
        float dw = mono_w(t, FS_TITLE);
        char up[200];
        upper(p->top_channels[i].name, up, sizeof up);
        int dots = 14 - utf16_len(p->top_channels[i].name, -1);
        if (dots < 2) dots = 2;
        size_t o = strlen(up);
        if (o + (size_t)dots + 2 < sizeof up) {
            up[o++] = ' ';
            for (int k = 0; k < dots; k++) up[o++] = '.';
            up[o] = 0;
        }
        M(tr(places[i]), FS_TITLE, colors[i], in.x, y, rank_w, TXT_LEFT);
        M(up, FS_TITLE, colors[i], in.x + rank_w, y, lw - rank_w - dw, TXT_LEFT);
        M(t, FS_TITLE, colors[i], in.x + lw - dw, y + (rh - mono_lh(FS_TITLE)) / 2, 0, TXT_LEFT);
        y += rh + dp(4);
    }
    int b = stats_busiest(p);
    if (b >= 0) {
        st_dur(v, p->buckets[b].seconds, t, sizeof t);
        TRF(s, sizeof s, S_stats_arc_record, TA_S(t));
        M(s, FS_NOTE, ARC_PINK, in.x, by + bh - mono_lh(FS_NOTE), lw, TXT_LEFT);
    }

    /* right: four counters and the levels */
    float ch = counter_h(), cw = (rw - dp(8)) / 2;
    st_dur(v, p->total_sec, t, sizeof t);
    counter(tr(S_stats_arc_total), t, ARC_YELLOW, rectf(rx, by, cw, ch));
    snprintf(s, sizeof s, "%03d", p->sessions);
    counter(tr(S_stats_arc_sessions), s, ARC_PINK, rectf(rx + cw + dp(8), by, rw - cw - dp(8), ch));
    TRF(t, sizeof t, S_webos_stats_ratio, TA_D(p->days_watched), TA_D(p->period_days));
    counter(tr(S_stats_arc_days), t, ARC_CYAN, rectf(rx, by + ch + dp(8), cw, ch));
    char clips[64];
    upper(tr(S_stats_style_clips), clips, sizeof clips);
    snprintf(s, sizeof s, "%03d", p->clip_count);
    counter(clips, s, ARC_GREEN, rectf(rx + cw + dp(8), by + ch + dp(8), rw - cw - dp(8), ch));
    float ly = by + 2 * (ch + dp(8));
    Rectf lr = rectf(rx, ly, rw, by + bh - ly);
    frame(lr, ARC_CYAN);
    float lx = lr.x + dp(8), lyy = lr.y + dp(8), lww = lr.w - dp(16);
    lyy += M(tr(S_stats_arc_levels), FS_SUB, ARC_CYAN, lx, lyy, lww, TXT_LEFT) + dp(4);
    int nb = p->n_buckets > 14 ? 14 : p->n_buckets;
    LevelsUd lu = { p->buckets + (p->n_buckets - nb), nb };
    st_chart(0x5025000000000040ULL, rectf(lx, lyy, lww, lr.y + lr.h - dp(8) - lyy), v->gen, levels, &lu);

    /* footer */
    float fy = in.y + in.h - foot_h;
    M(tr(S_stats_arc_hint), FS_SUB, ARC_WHITE, in.x, fy, 0, TXT_LEFT);
    M(tr(S_webos_stats_arc_credit), FS_SUB, ARC_DIM, in.x, fy, in.w, TXT_RIGHT);
}
