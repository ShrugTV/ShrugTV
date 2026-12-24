/*
 * The statistics page (P25; browse.md 5.3-5.4, browse-17): a port of the Android app's StatsActivity.kt (page frame and
 * the TILES look); the other four looks are in stats_styles.c, the figures in stats_calc.c, the recording in
 * src/services/statstrack.c.
 *
 * NAV_STATS (home nav "Statistics") pushes it. A vertically scrolled Column on the theme's page background, padding
 * 48 x 26 dp, spacing 12 dp: header (title; four period chips that select ON FOCUS, the "View: <look>" chip, and for
 * the month tab ◀ <month> ▶), the body (the look, or a card with the status note), the footer (delete with an
 * OK-again confirmation that focus loss resets, the hint). Keys: Left/Right move along the header, Up/Down between
 * header, the body's "Try again" and the footer (Compose's 2D search: Up from below lands on the leftmost header chip,
 * so it also switches to the week); OK runs the focused chip; Menu anywhere (key-up) switches to the next look and
 * stores it in pref_stats_style; Back closes. The page scrolls like tv-material's bring-into-view (the focused item at
 * 30 % of the screen, clamped).
 *
 * Settings are read once when the page opens (StatsPrefs.from); only the look changes on the page. The figures of a
 * period are computed at once on the main thread from the in-memory store (a year of sessions takes well under a
 * millisecond), so a period switch shows its figures in the same frame as the focus move; Android computes on a
 * worker and keeps the old figures until then, which looks the same without the delay. Charts are cached layers,
 * redrawn only when the figures, the settings or the theme change.
 * Home's icon rail stays on the page (siderail.h,; Statistics marked): the left padding is 160 px
 * instead of 48 dp; Left from the first chip, the body or the footer enters it, Right comes back.
 */
#include "emptystate.h"
#include "icons_ids.h"
#include "account.h"
#include "app.h"
#include "events.h"
#include "focus.h"
#include "fmt.h"
#include "gfx.h"
#include "keys.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "scroll.h"
#include "siderail.h"
#include "stats_draw.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"
#include "clock.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- shared helpers (stats_draw.h) ---- */

TextStyle st_ts(float sp, int weight) { return text_style(sp, weight); }

float st_lh(float sp, int weight)
{
    TextStyle t = st_ts(sp, weight);
    return text_line_height(&t);
}

float st_w(const char *s, float sp, int weight)
{
    TextStyle t = st_ts(sp, weight);
    return text_measure(s, &t, NULL).w;
}

float st_text(const char *s, const TextStyle *ts, float x, float y, float max_w, TextAlign align, Argb c)
{
    TextBox box = { max_w > 0 ? max_w : 0, 1, TXT_LEFT };
    TextMetrics m = text_measure(s, ts, &box);
    float dx = 0;
    if (max_w > 0 && align == TXT_CENTER) dx = (max_w - m.w) / 2;
    else if (max_w > 0 && align == TXT_RIGHT) dx = max_w - m.w;
    text_draw(s, ts, &box, x + dx, y, c);
    return m.w;
}

void st_segments(Rectf bar, float radius, float gap, const long long *v, const Argb *c, int n)
{
    long long total = 0;
    int k = 0, first = -1, last = -1;
    for (int i = 0; i < n; i++) if (v[i] > 0) { total += v[i]; k++; if (first < 0) first = i; last = i; }
    if (k == 0) return;
    float free_w = bar.w - gap * (k - 1), x = bar.x;
    for (int i = 0; i < n; i++) {
        if (v[i] <= 0) continue;
        float w = free_w * (float)v[i] / (float)total;
        float l = i == first ? radius : 0, r = i == last ? radius : 0;
        if (l > w / 2) l = w / 2;
        if (r > w / 2) r = w / 2;
        gfx_rrect_corners(rectf(x, bar.y, w, bar.h), l, r, r, l, c[i]);
        x += w + gap;
    }
}

/* wrapped lines: 1.3 x the font size (at least the natural line box). The fixed 24 sp of before doubled the gap
 * of an 11-13 sp line that wrapped (H15) */
static TextStyle multi(const TextStyle *ts)
{
    TextStyle m = *ts;
    float nat = text_line_height(ts), lh = roundf(text_px(ts) * 1.3f);
    m.line_h = lh > nat ? lh : nat;
    return m;
}

float st_lines_h(const char *s, const TextStyle *ts, float max_w, int lines)
{
    TextBox box = { max_w, lines, TXT_LEFT };
    TextMetrics one = text_measure(s, ts, &box);
    if (one.lines <= 1) return one.h;
    TextStyle m = multi(ts);
    float nat = text_line_height(ts), lh = text_line_height(&m);
    return nat + (one.lines - 1) * lh;
}

float st_lines(const char *s, const TextStyle *ts, float x, float y, float max_w, int lines, Argb c)
{
    TextBox box = { max_w, lines, TXT_LEFT };
    TextMetrics one = text_measure(s, ts, &box);
    if (one.lines <= 1) {
        text_draw(s, ts, &box, x, y, c);
        return one.h;
    }
    TextStyle m = multi(ts);
    float nat = text_line_height(ts), lh = text_line_height(&m);
    text_draw(s, &m, &box, x, y - (lh - nat) / 2, c);
    return nat + (one.lines - 1) * lh;
}

void st_text_clip_centre(const char *s, const TextStyle *ts, float x, float y, float w, Argb c)
{
    TextMetrics m = text_measure(s, ts, NULL);
    gfx_push_clip(rectf(x, y, w, text_line_height(ts)));
    text_draw(s, ts, NULL, x + (w - m.w) / 2, y, c);
    gfx_pop_clip();
}

void st_chart(uint64_t key, Rectf r, unsigned gen, void (*fn)(Rectf local, const void *ud), const void *ud)
{
    float x = floorf(r.x + 0.5f), y = floorf(r.y + 0.5f);
    int w = (int)ceilf(r.w), h = (int)ceilf(r.h);
    if (w <= 0 || h <= 0) return;
    Layer *l = gfx_cached_layer(key, w, h);
    if (!l) {
        gfx_push_translate(x, y);
        fn(rectf(0, 0, r.w, r.h), ud);
        gfx_pop_translate();
        return;
    }
    if (gfx_cached_panel(l, gen)) {
        fn(rectf(0, 0, r.w, r.h), ud);
        gfx_cached_end();
    }
    gfx_cached_draw(l, rectf(x, y, (float)w, (float)h), 1.0f);
}

void st_arc(float cx, float cy, float r, float width, float start_deg, float sweep_deg, Argb c)
{
    if (sweep_deg <= 0) return;
    int steps = (int)ceilf(sweep_deg / 3.0f);
    if (steps < 1) steps = 1;
    float ri = r - width / 2, ro = r + width / 2;
    for (int i = 0; i < steps; i++) {
        float a0 = (start_deg + sweep_deg * i / steps) * (float)M_PI / 180.0f;
        float end = start_deg + sweep_deg * (i + 1) / steps + (i + 1 < steps ? 0.6f : 0.0f);
        float a1 = end * (float)M_PI / 180.0f;
        SDL_FPoint q[4] = {
            { cx + ri * cosf(a0), cy + ri * sinf(a0) }, { cx + ro * cosf(a0), cy + ro * sinf(a0) },
            { cx + ro * cosf(a1), cy + ro * sinf(a1) }, { cx + ri * cosf(a1), cy + ri * sinf(a1) },
        };
        gfx_poly(q, 4, c);
    }
}

Argb st_over(Argb c, Argb bg)
{
    float a = ARGB_A(c) / 255.0f;
    Uint8 r = (Uint8)lroundf(ARGB_R(c) * a + ARGB_R(bg) * (1 - a));
    Uint8 g = (Uint8)lroundf(ARGB_G(c) * a + ARGB_G(bg) * (1 - a));
    Uint8 b = (Uint8)lroundf(ARGB_B(c) * a + ARGB_B(bg) * (1 - a));
    return ARGB(ARGB_A(bg), ((Uint32)r << 16) | ((Uint32)g << 8) | b);
}

void st_dur(const StatsView *v, long long sec, char *out, size_t n) { stats_duration(sec, v->prefs->time_format, out, n); }
void st_short_dur(const StatsView *v, long long sec, char *out, size_t n)
{
    stats_short_duration(sec, v->prefs->time_format, out, n);
}

void st_compare_text(const StatsView *v, char *out, size_t n, int *up)
{
    long long diff = v->p->total_sec - v->p->previous_total_sec;
    char d[64], vs[160];
    st_dur(v, diff < 0 ? -diff : diff, d, sizeof d);
    TRF(vs, sizeof vs, S_stats_vs_before, TA_S(d));
    TRF(out, n, diff >= 0 ? S_webos_stats_up : S_webos_stats_down, TA_S(vs));
    *up = diff >= 0;
}

/* ---- page state ---- */

enum { TAB_WEEK, TAB_DAYS_30, TAB_YEAR, TAB_MONTH, N_TABS };
enum { HC_STYLE = N_TABS, HC_PREV, HC_NEXT };       /* header chip indices after the four tabs */
enum { AREA_HEADER, AREA_BODY, AREA_FOOTER };

/* Android pads 48 dp on both sides; the left one makes room for home's icon rail here */
#define PAD_H RAIL_CONTENT_X
#define PAD_R dp(48)
#define PAD_V dp(26)
#define GAP dp(12)
#define HGAP dp(14)              /* the header row: Android spacedBy(6 dp); 14 dp so the focused chip (x1.10) keeps clear of its neighbours (H16) */
#define CONTENT_W (SCREEN_W - PAD_H - PAD_R)
#define MONTHS_MAX 1200

typedef struct {
    StatsPrefs prefs;
    long long today;
    int tab, ym;                  /* ym = year * 12 + month - 1 */
    int start_tab;
    StatsStyle style;
    PeriodStats ps;
    int loaded, failed;
    long long oldest;             /* -1 = no data */
    unsigned data_gen;
    int confirm_delete;
    int area, chip;               /* focus: area, and the header chip */
    Scroller scroll;
    float note_h;                 /* height of the status note last drawn */
    float hint_right;             /* right edge of the footer hint last drawn (test drive) */
    int hint_lines;               /* its line count */
    Uint32 compute_us;            /* last compute (debug log) */
    SideRail rail;                /* home's icon rail, "Statistics" marked */
} Stats;

extern const ScreenDef stats_def;
static unsigned gen_counter;

#ifdef SHRUG_DESKTOP
static long long today_override = -1;
void stats__set_today(long long epoch_day) { today_override = epoch_day; }
#endif

static long long today_of_device(void)
{
#ifdef SHRUG_DESKTOP
    if (today_override >= 0) return today_override;
#endif
    struct tm tm;
    local_time(wall_ms(), &tm);
    return sc_days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static const char *pref_text(const char *key, void *ud)
{
    (void)ud;
    PrefId id = pref_id(key);
    if (id == PREF_NONE) return NULL;
    int is_bool = 0, b = 0;
    const char *s = NULL;
    /* p.all[k]?.toString(): only what is stored; a boolean stored under the key reads as "true"/"false" */
    if (!prefs_raw_get(key, &is_bool, &b, &s)) return NULL;
    return is_bool ? (b ? "true" : "false") : s;
}

static int pref_flag(const char *key, int def, void *ud)
{
    (void)ud;
    int is_bool = 0, b = 0;
    const char *s = NULL;
    if (!prefs_raw_get(key, &is_bool, &b, &s)) return def;
    return is_bool ? b : def;     /* getBoolean on a string throws: runCatching gives the default */
}

static StatsRange range_of(const Stats *st)
{
    static const StatsPeriodKind kinds[N_TABS] = { SP_WEEK, SP_DAYS_30, SP_YEAR, SP_MONTH };
    return stats_range_of(kinds[st->tab], st->ym / 12, st->ym % 12 + 1);
}

/* WatchStatsStore.load + WatchStats.compute */
static void load(Stats *st)
{
    StatsRange r = range_of(st);
    long long from, to, pfrom, pto;
    stats_bounds(&r, st->today, &from, &to);
    stats_previous(&r, st->today, &pfrom, &pto);
    char a[11], b[11], oldest[11];
    sc_format_day(pfrom < from ? pfrom : from, a);
    sc_format_day(to, b);
    Uint32 t0 = SDL_GetTicks();
    Uint64 c0 = SDL_GetPerformanceCounter();
    WatchSession *rows = NULL;
    int n = stats_range(a, b, &rows);
    st->oldest = -1;
    if (stats_oldest_day(oldest)) sc_parse_day(oldest, &st->oldest);
    int rc = stats_compute(rows, n, &r, st->today, st->oldest, st->prefs.top_count, st->prefs.rank_sessions, &st->ps);
    free(rows);
    (void)t0;
    st->compute_us = (Uint32)((SDL_GetPerformanceCounter() - c0) * 1000000ULL / SDL_GetPerformanceFrequency());
    if (rc == 0) { st->loaded = 1; st->failed = 0; }
    else st->failed = 1;          /* "loaded" keeps the previous figures, as Android does */
    st->data_gen = ++gen_counter;
    app_dirty();
}

static int n_header_chips(const Stats *st) { return st->tab == TAB_MONTH ? HC_NEXT + 1 : HC_STYLE + 1; }
static int body_focusable(const Stats *st) { return st->failed; }   /* "Try again" exists only for ERROR */

/* ---- geometry ---- */

static ButtonSpec chip_spec(const char *label, BtnKind kind)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = label;
    b.icon = IC_NONE;
    b.kind = kind;
    b.sp = 12;
    b.pad_h_dp = 12;
    b.pad_v_dp = 5;
    b.bold = kind == BTN_SELECTED;
    return b;
}

static float chip_w(const char *label, int selected)
{
    ButtonSpec b = chip_spec(label, selected ? BTN_SELECTED : BTN_PLAIN);
    return w_button_width(&b);
}

#define CHIP_H dp(40)             /* tv-material Button MinHeight: a 12 sp chip is 40 dp tall */
#define TITLE_GAP dp(16)          /* title to the first chip: room for the focused chip's 1.10 scale */
#define ROW_GAP dp(8)             /* title line to the chip row when the header wraps */

static const StrId TAB_NAMES[N_TABS] = { S_stats_tab_week, S_stats_tab_30_days, S_stats_tab_year, S_stats_tab_month };
static const StrId STYLE_NAMES[SS__N] = { S_stats_style_tiles, S_stats_style_grid, S_stats_style_magazine,
                                          S_stats_style_clock, S_stats_style_arcade };

typedef struct {
    char style[96], month[48];
    const char *labels[HC_NEXT + 1];
    int n;
} HeaderText;

static void month_label(const Stats *st, char *out, size_t n)
{
    TRF(out, n, S_webos_stats_month_year, TA_S(fmt_month(st->ym % 12, 0)), TA_D(st->ym / 12));
}

static void header_text(const Stats *st, HeaderText *h)
{
    TRF(h->style, sizeof h->style, S_stats_style_button, TA_S(tr(STYLE_NAMES[st->style])));
    month_label(st, h->month, sizeof h->month);
    for (int i = 0; i < N_TABS; i++) h->labels[i] = tr(TAB_NAMES[i]);
    h->labels[HC_STYLE] = h->style;
    h->labels[HC_PREV] = tr(S_webos_stats_prev);
    h->labels[HC_NEXT] = tr(S_webos_stats_next);
    h->n = n_header_chips(st);
}

static TextStyle title_style(void) { return st_ts(FS_HEADLINE, FW_BOLD); }
static TextStyle month_style(void) { return st_ts(FS_SECTION, FW_SEMIBOLD); }

/* natural width of the chip row: the chips with HGAP between them, the month text after ◀ */
static float chips_natural_w(const Stats *st, const HeaderText *h)
{
    TextStyle ms = month_style();
    float w = 0;
    for (int i = 0; i < h->n; i++) {
        w += (i ? HGAP : 0) + chip_w(h->labels[i], i < N_TABS && i == st->tab);
        if (i == HC_PREV) w += HGAP + text_measure(h->month, &ms, NULL).w;
    }
    return w;
}

/* The chips sit right of the title when title, TITLE_GAP and the row fit the content width; otherwise (French,
 * Spanish, the month tab) they move to a second line under the title instead of covering it (H4) */
static int header_wrapped(const Stats *st)
{
    HeaderText h;
    header_text(st, &h);
    TextStyle title = title_style();
    return text_measure(tr(S_stats_title), &title, NULL).w + TITLE_GAP + chips_natural_w(st, &h) > CONTENT_W;
}

static float header_h(const Stats *st)
{
    if (!header_wrapped(st)) return CHIP_H;
    TextStyle title = title_style();
    return text_line_height(&title) + ROW_GAP + CHIP_H;
}

static float tiles_lists_h(const StatsPrefs *p)
{
    float h = 38.0f + p->top_count * 25.0f;
    return dp(h < 110 ? 110 : h);
}

static float tiles_h(const StatsPrefs *p)
{
    float h = dp(88);
    if (p->show_activity || p->show_hours) h += dp(10) + dp(112);
    if (p->show_clips) h += dp(10) + dp(64);
    if (p->show_channels || p->show_categories || p->show_live) h += dp(10) + tiles_lists_h(p);
    return h;
}

static int showing_status(const Stats *st) { return st->failed || !st->loaded || st->ps.sessions == 0; }

static float body_h(const Stats *st)
{
    if (showing_status(st)) return dp(10) * 2 + st->note_h;
    return st->style == SS_TILES ? tiles_h(&st->prefs) : STATS_STYLE_H;
}

static float body_y(const Stats *st) { return PAD_V + header_h(st) + GAP; }
static float footer_y(const Stats *st) { return body_y(st) + body_h(st) + GAP; }

/* Footer row (StatsActivity.kt :218-232): the delete chip, then stats_hint as a Text in the Row, which wraps in the
 * rest of the content width; the row is as tall as the taller of the two, both centred. */
static const char *footer_label(const Stats *st) { return tr(st->confirm_delete ? S_stats_delete_confirm : S_stats_delete); }
static TextBox hint_box(const Stats *st)
{
    ButtonSpec c = chip_spec(footer_label(st), BTN_DANGER);
    TextBox b = { CONTENT_W - w_button_width(&c) - GAP, 0, TXT_LEFT };
    return b;
}
static float footer_h(const Stats *st)
{
    TextStyle hs = st_ts(FS_TEXT, FW_REGULAR);
    TextBox b = hint_box(st);
    float h = text_measure(tr(S_stats_hint), &hs, &b).h;
    return h > CHIP_H ? h : CHIP_H;
}
static float content_h(const Stats *st) { return footer_y(st) + footer_h(st) + PAD_V; }

static void follow_focus(Stats *st, int snap)
{
    st->scroll.viewport = SCREEN_H;
    st->scroll.content = content_h(st);
    float y = PAD_V, h = header_h(st);
    if (st->area == AREA_FOOTER) { y = footer_y(st); h = footer_h(st); }
    else if (st->area == AREA_BODY) { y = body_y(st) + dp(10) + st->note_h - CHIP_H; h = CHIP_H; }
    if (snap) scroller_snap(&st->scroll, scroll_pivot_target(y, h, SCREEN_H, st->scroll.content, PIVOT_DEFAULT));
    else scroller_focus(&st->scroll, y, h, PIVOT_DEFAULT);
}

/* ---- focus moves ---- */

static void set_tab(Stats *st, int tab)
{
    if (st->tab == tab) return;
    st->tab = tab;
    load(st);
}

static void focus_header(Stats *st, int chip)
{
    if (st->area == AREA_FOOTER) st->confirm_delete = 0;     /* onBlur of the delete chip */
    st->area = AREA_HEADER;
    st->chip = chip;
    if (chip < N_TABS) set_tab(st, chip);                   /* the period chips select on focus */
    follow_focus(st, 0);
}

static void focus_area(Stats *st, int area)
{
    if (st->area == AREA_FOOTER && area != AREA_FOOTER) st->confirm_delete = 0;
    st->area = area;
    follow_focus(st, 0);
}

static void next_style(Stats *st)
{
    st->style = (StatsStyle)((st->style + 1) % SS__N);
    pref_set_str(PREF_pref_stats_style, stats_style_value(st->style));
    follow_focus(st, 0);          /* the body height may change (TILES is taller) */
    app_dirty();
}

static void step_month(Stats *st, int dir)
{
    static int months[MONTHS_MAX];
    /* before the first load the oldest month is unknown: WatchStats.months(null, today) = only this month */
    int n = stats_months(st->loaded ? st->oldest : -1, st->today, months, MONTHS_MAX);
    int i = 0;
    while (i < n && months[i] != st->ym) i++;
    if (i == n) i = 0;            /* indexOf(...).coerceAtLeast(0) */
    int j = i + dir;
    if (j < 0 || j >= n) return;
    st->ym = months[j];
    load(st);
}

static void ok_on_focus(Stats *st)
{
    if (st->area == AREA_HEADER) {
        if (st->chip == HC_STYLE) next_style(st);
        else if (st->chip == HC_PREV) step_month(st, -1);
        else if (st->chip == HC_NEXT) step_month(st, +1);
    } else if (st->area == AREA_BODY) {
        load(st);                 /* "Try again": version++ */
        if (!st->failed) focus_area(st, AREA_FOOTER);
    } else {
        if (st->confirm_delete) {
            st->confirm_delete = 0;
            stats_clear();
            load(st);
            follow_focus(st, 0);
        } else {
            st->confirm_delete = 1;
        }
    }
    app_dirty();
}

/* ---- screen ---- */

static void sp_enter(Screen *s, const void *arg)
{
    (void)arg;
    Stats *st = s->st;
    stats_prefs_parse(&st->prefs, pref_text, pref_flag, NULL);
    st->today = today_of_device();
    int y, m, d;
    sc_civil_from_days(st->today, &y, &m, &d);
    st->ym = y * 12 + m - 1;
    static const int tab_of[] = { TAB_WEEK, TAB_DAYS_30, TAB_YEAR, TAB_MONTH };
    st->tab = st->start_tab = tab_of[st->prefs.period];
    st->style = st->prefs.style;
    st->oldest = -1;
    st->note_h = st_lh(FS_TEXT, FW_REGULAR);
    st->area = AREA_HEADER;
    st->chip = st->start_tab;
    load(st);
    follow_focus(st, 1);
}

static int sp_key(Screen *s, const KeyEv *k)
{
    Stats *st = s->st;
    if (k->code == K_MENU) {
        /* the menu key switches the look wherever the focus is; the down event is swallowed */
        if (k->act == KA_UP) next_style(st);
        return 1;
    }
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    }
    if (st->rail.on) {
        int r = rail_key(&st->rail, k, RAIL_STATS);
        if (r == RAIL_KEY_CLICK) { rail_go(st->rail.sel, NAV_STATS, acc_signed_in()); return 1; }
        if (r == RAIL_KEY_RIGHT) { st->rail.on = 0; app_dirty(); }
        return 1;
    }
    int move = k->act == KA_DOWN || k->act == KA_REPEAT;
    switch (k->code) {
    case K_LEFT:
        if (move && st->area == AREA_HEADER && st->chip > 0) focus_header(st, st->chip - 1);
        else if (move) {          /* the left edge (the first chip, the body, the footer): the rail */
            st->confirm_delete = 0;
            rail_focus(&st->rail, RAIL_STATS);
            return 1;
        }
        break;
    case K_RIGHT:
        if (move && st->area == AREA_HEADER && st->chip + 1 < n_header_chips(st)) focus_header(st, st->chip + 1);
        break;
    case K_UP:
        if (!move) break;
        if (st->area == AREA_FOOTER && body_focusable(st)) focus_area(st, AREA_BODY);
        else if (st->area != AREA_HEADER) focus_header(st, 0);
        break;
    case K_DOWN:
        if (!move) break;
        if (st->area == AREA_HEADER && body_focusable(st)) focus_area(st, AREA_BODY);
        else if (st->area != AREA_FOOTER) focus_area(st, AREA_FOOTER);
        break;
    case K_OK: case K_ENTER:
        if (k->act == KA_CLICK) ok_on_focus(st);
        break;
    default: break;
    }
    if (st->area == AREA_BODY && !body_focusable(st)) focus_area(st, AREA_FOOTER);
    app_dirty();
    return 1;
}

static void sp_event(Screen *s, int ev, int a, void *data)
{
    (void)s; (void)a; (void)data;
    if (ev == EV_THEME) app_dirty();
}

/* ---- drawing: header and footer ---- */

static void draw_header(Stats *st, float y)
{
    TextStyle title = title_style();
    HeaderText ht;
    header_text(st, &ht);
    const char **labels = ht.labels;
    const char *month = ht.month;
    int n = ht.n;
    int wrapped = header_wrapped(st);
    float tlh = text_line_height(&title);
    st_text(tr(S_stats_title), &title, PAD_H, wrapped ? y : y + (CHIP_H - tlh) / 2, 0, TXT_LEFT, T.c.text);
    if (wrapped) y += tlh + ROW_GAP;
    /* Row(SpaceBetween) { title; Row(spacedBy 6 dp) { chips } } at the right edge with TITLE_GAP to the title; a row
       too wide for that wraps under the title (header_wrapped). Only a row wider than the whole content width still
       squeezes and clips its last children, as Compose does */
    TextStyle ms = month_style();
    float avail = wrapped ? CONTENT_W : CONTENT_W - text_measure(tr(S_stats_title), &title, NULL).w - TITLE_GAP;
    float nat[HC_NEXT + 2], wd[HC_NEXT + 2], total = 0;   /* items in row order; the month text after ◀ */
    int item_chip[HC_NEXT + 2], m = 0;
    for (int i = 0; i < n; i++) {
        item_chip[m] = i;
        nat[m++] = chip_w(labels[i], i < N_TABS && i == st->tab);
        if (i == HC_PREV) { item_chip[m] = -1; nat[m++] = text_measure(month, &ms, NULL).w; }
    }
    float rest = avail;
    for (int k = 0; k < m; k++) {
        float gap = k ? HGAP : 0;
        float room = rest - gap;
        wd[k] = nat[k] < room ? nat[k] : room > 0 ? room : 0;
        rest -= gap + wd[k];
        total += gap + wd[k];
    }
    float x = wrapped ? PAD_H : PAD_H + CONTENT_W - total, xs[HC_NEXT + 1], ws[HC_NEXT + 1];
    for (int k = 0; k < m; k++) {
        if (k) x += HGAP;
        if (item_chip[k] < 0) {
            gfx_push_clip(rectf(x, y, wd[k], CHIP_H));
            text_draw(month, &ms, NULL, x, y + (CHIP_H - text_line_height(&ms)) / 2, T.c.text);
            gfx_pop_clip();
        } else {
            xs[item_chip[k]] = x;
            ws[item_chip[k]] = wd[k];
        }
        x += wd[k];
    }
    int focus = st->area == AREA_HEADER && !st->rail.on ? st->chip : -1;
    for (int k = 0; k < n; k++) {
        int i = focus_draw_order(k, focus < 0 ? n - 1 : focus, n);
        if (ws[i] <= 0) continue;
        int squeezed = ws[i] < chip_w(labels[i], i < N_TABS && i == st->tab) - 0.5f;
        if (squeezed) gfx_push_clip(rectf(xs[i], y - dp(8), ws[i], CHIP_H + dp(16)));
        w_chip(fid(st, 1, i), labels[i], i < N_TABS && i == st->tab, xs[i], y, i == focus);
        if (squeezed) gfx_pop_clip();
    }
}

static void draw_footer(Stats *st, float y)
{
    float fh = footer_h(st);
    /* deleting is red like every destructive action (BTN_DANGER, H5) */
    ButtonSpec del = chip_spec(footer_label(st), BTN_DANGER);
    float w = w_button(fid(st, 3, 0), &del, PAD_H, y + (fh - CHIP_H) / 2, st->area == AREA_FOOTER && !st->rail.on, 0);
    TextStyle hs = st_ts(FS_TEXT, FW_REGULAR);
    TextBox hb = hint_box(st);
    TextMetrics hm = text_measure(tr(S_stats_hint), &hs, &hb);
    hm = text_draw(tr(S_stats_hint), &hs, &hb, PAD_H + w + GAP, y + (fh - hm.h) / 2, T.c.textMuted);
    st->hint_right = PAD_H + w + GAP + hm.w;
    st->hint_lines = hm.lines;
}

static void draw_status(Stats *st, float y)
{
    /* centred empty/error state with symbol, heading and line (H8) instead of a sentence in a
     * card; note_h keeps its meaning (the state's height below y + 10 dp, the retry button at its bottom) */
    NoteKind kind = st->failed ? NOTE_ERROR : !st->loaded ? NOTE_LOADING : NOTE_EMPTY;
    EmptyState e = { kind, IC_home_stats, tr(S_stats_empty), NULL, NULL, 0 };
    float h = dp(30) + w_empty_state(fid(st, 2, 0), &e, rectf(PAD_H, y + dp(10) + dp(30), CONTENT_W, 0),
                                     st->area == AREA_BODY && !st->rail.on, 0, NULL);
    if (fabsf(h - st->note_h) > 0.5f) {
        st->note_h = h;
        follow_focus(st, 0);
        app_dirty();
    }
}

/* ---- TILES (StatsActivity.kt Content) ---- */

#define CARD_PAD_H dp(14)
#define CARD_PAD_V dp(10)

static void card(Rectf r) { gfx_rrect(r, rad(RAD_M), T.c.surface); }
static Rectf inner(Rectf r) { return rectf(r.x + CARD_PAD_H, r.y + CARD_PAD_V, r.w - 2 * CARD_PAD_H, r.h - 2 * CARD_PAD_V); }

/* Label: 12 sp SemiBold textMuted, one line, ellipsis */
static float label(const char *s, float x, float y, float max_w)
{
    TextStyle t = st_ts(FS_TEXT, FW_SEMIBOLD);
    st_text(s, &t, x, y, max_w, TXT_LEFT, T.c.textMuted);
    return text_line_height(&t);
}

static void hero(const StatsView *v, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    char total[64], cmp[256];
    int up = 1, has_cmp = v->prefs->compare && v->p->previous_total_sec >= 0;
    st_dur(v, v->p->total_sec, total, sizeof total);
    if (has_cmp) st_compare_text(v, cmp, sizeof cmp, &up);
    float h = st_lh(FS_TEXT, FW_SEMIBOLD) + st_lh(FIG_TOTAL, FW_BOLD) + (has_cmp ? st_lh(FS_NOTE, FW_SEMIBOLD) : 0);
    float y = in.y + (in.h - h) / 2;
    y += label(tr(S_stats_total_label), in.x, y, in.w);
    TextStyle big = st_ts(FIG_TOTAL, FW_BOLD);
    text_draw(total, &big, NULL, in.x, y, T.c.text);        /* softWrap false: never cut */
    y += text_line_height(&big);
    if (has_cmp) {
        TextStyle cs = st_ts(FS_NOTE, FW_SEMIBOLD);
        st_text(cmp, &cs, in.x, y, in.w, TXT_LEFT, up ? T.c.accentLight : T.c.textMuted);
    }
}

static void tile(const char *value, const char *lab, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    TextStyle vs = st_ts(FS_HEADLINE, FW_BOLD), ls = st_ts(FS_TEXT, FW_SEMIBOLD);
    float h = text_line_height(&vs) + text_line_height(&ls);
    float y = in.y + (in.h - h) / 2;
    float w = text_measure(value, &vs, NULL).w;
    text_draw(value, &vs, NULL, in.x + (in.w - w) / 2, y, T.c.text);
    st_text(lab, &ls, in.x, y + text_line_height(&vs), in.w, TXT_CENTER, T.c.textMuted);
}

/* the busiest bucket's name: "Wed 11 Nov" (day) or "May 2026" (month) */
static void bucket_name(long long start, int month_unit, char *out, size_t n)
{
    int y, m, d;
    sc_civil_from_days(start, &y, &m, &d);
    if (month_unit) TRF(out, n, S_webos_stats_month_year, TA_S(fmt_month(m - 1, 1)), TA_D(y));
    else TRF(out, n, S_webos_stats_day_name, TA_S(fmt_weekday_short(sc_weekday(start))), TA_D(d), TA_S(fmt_month(m - 1, 0)));
}

static void axis_label(long long start, int month_unit, int count, char *out, size_t n)
{
    int y, m, d;
    sc_civil_from_days(start, &y, &m, &d);
    if (month_unit) snprintf(out, n, "%s", fmt_month(m - 1, 2));
    else if (count <= 7) snprintf(out, n, "%s", fmt_weekday_short(sc_weekday(start)));
    else snprintf(out, n, "%d", d);
}

typedef struct { const StatsView *v; int busiest; } ActivityUd;

static void activity_chart(Rectf c, const void *vud)
{
    const ActivityUd *a = vud;
    const PeriodStats *p = a->v->p;
    int n = p->n_buckets;
    if (n <= 0) return;
    long long max = 1;
    for (int i = 0; i < n; i++) if (p->buckets[i].seconds > max) max = p->buckets[i].seconds;
    int hl = a->v->prefs->highlight_busiest;
    Argb accent = T.c.accent, soft = st_over(argb_fade(T.c.accentLight, 0.5f), T.c.surface), empty = T.c.surfaceHigh;
    if (a->v->prefs->activity_line) {
        if (n < 2) return;
        float pad = dp(4), h = c.h - pad, step = c.w / n;
#define LX(i) (c.x + step * (i) + step / 2)
#define LY(sec) (c.y + pad + h * (1.0f - (float)(sec) / (float)max))
        /* area under the line: one convex trapezoid per segment, AccentLight @ 0.5 x 0.22 */
        Argb area = st_over(argb_fade(T.c.accentLight, 0.5f * 0.22f), T.c.surface);
        Argb line = st_over(argb_fade(T.c.accentLight, 0.5f * 0.95f), T.c.surface);
        for (int i = 0; i + 1 < n; i++) {
            SDL_FPoint q[4] = { { LX(i), c.y + c.h }, { LX(i), LY(p->buckets[i].seconds) },
                                { LX(i + 1), LY(p->buckets[i + 1].seconds) }, { LX(i + 1), c.y + c.h } };
            gfx_poly(q, 4, area);
        }
        for (int i = 0; i + 1 < n; i++)
            gfx_line(LX(i), LY(p->buckets[i].seconds), LX(i + 1), LY(p->buckets[i + 1].seconds), dp(2), 1, line);
        if (hl && a->busiest >= 0) gfx_circle(LX(a->busiest), LY(p->buckets[a->busiest].seconds), dp(4.5f), accent);
#undef LX
#undef LY
        return;
    }
    float gap = n > 14 ? dp(2) : dp(6), bw = (c.w - gap * (n - 1)) / n;
    for (int i = 0; i < n; i++) {
        long long v = p->buckets[i].seconds;
        float f = (float)v / (float)max;
        if (f < 0.04f) f = 0.04f;
        float bh = c.h * f, x = c.x + i * (bw + gap);
        Argb col = v <= 0 ? empty : hl && i == a->busiest ? accent : soft;
        gfx_rrect_corners(rectf(x, c.y + c.h - bh, bw, bh), dp(3), dp(3), 0, 0, col);
    }
}

static void activity(const StatsView *v, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    const PeriodStats *p = v->p;
    int busiest = stats_busiest(p);
    float lh = label(tr(S_stats_activity), in.x, in.y, 0);
    if (busiest >= 0 && v->prefs->highlight_busiest) {
        char name[64], d[64], s[200];
        bucket_name(p->buckets[busiest].start, p->bucket_month, name, sizeof name);
        st_dur(v, p->buckets[busiest].seconds, d, sizeof d);
        TRF(s, sizeof s, S_stats_busiest, TA_S(name), TA_S(d));
        TextStyle bs = st_ts(FS_TEXT, FW_SEMIBOLD);
        float lw = st_w(tr(S_stats_activity), FS_TEXT, FW_SEMIBOLD);
        float max_w = in.w - lw;
        float w = text_measure(s, &bs, &(TextBox){ max_w, 1, TXT_LEFT }).w;
        st_text(s, &bs, in.x + in.w - w, in.y, max_w, TXT_LEFT, T.c.accentLight);
    }
    TextStyle ax = st_ts(FS_SUB, FW_REGULAR);
    float axis_h = text_line_height(&ax);
    Rectf chart = rectf(in.x, in.y + lh + dp(4), in.w, in.h - lh - dp(4) - dp(4) - axis_h);
    ActivityUd ud = { v, busiest };
    st_chart(0x5025000000000001ULL, chart, v->gen, activity_chart, &ud);
    /* axis: one label per slot, the bar gaps (none for the line) */
    int n = p->n_buckets;
    if (n <= 0) return;
    float gap = v->prefs->activity_line ? 0 : n > 14 ? dp(2) : dp(6), sw = (in.w - gap * (n - 1)) / n;
    float ay = chart.y + chart.h + dp(4);
    for (int i = 0; i < n; i++) {
        int show = p->bucket_month || n <= 7 || i % 5 == 0 || i == n - 1;
        if (!show) continue;
        char s[32];
        axis_label(p->buckets[i].start, p->bucket_month, n, s, sizeof s);
        st_text_clip_centre(s, &ax, in.x + i * (sw + gap), ay, sw, T.c.textMuted);
    }
}

static const StrId PARTS[4] = { S_stats_part_night, S_stats_part_morning, S_stats_part_afternoon, S_stats_part_evening };

typedef struct { const long long *values; int n, peak, parts; } HoursUd;

static void hours_chart(Rectf c, const void *vud)
{
    const HoursUd *h = vud;
    long long max = 1;
    for (int i = 0; i < h->n; i++) if (h->values[i] > max) max = h->values[i];
    float gap = h->parts ? dp(6) : dp(2), bw = (c.w - gap * (h->n - 1)) / h->n;
    for (int i = 0; i < h->n; i++) {
        float f = (float)h->values[i] / (float)max;
        if (f < 0.04f) f = 0.04f;
        float bh = c.h * f;
        Argb col = h->values[i] <= 0 ? T.c.surfaceHigh : i == h->peak ? T.c.accent
                 : st_over(argb_fade(T.c.accentLight, 0.5f), T.c.surface);
        gfx_rrect_corners(rectf(c.x + i * (bw + gap), c.y + c.h - bh, bw, bh), dp(2), dp(2), 0, 0, col);
    }
}

static void hours(const StatsView *v, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    const PeriodStats *p = v->p;
    int parts = v->prefs->hours_parts;
    long long dp4[4];
    stats_day_parts(p->sec_per_hour, dp4);
    const long long *values = parts ? dp4 : p->sec_per_hour;
    int n = parts ? 4 : 24;
    int peak = stats_argmax(values, n);
    if (peak >= 0 && values[peak] <= 0) peak = -1;
    float lh = label(tr(S_stats_hours_title), in.x, in.y, 0);
    if (peak >= 0) {
        char ptxt[64], s[128];
        if (parts) snprintf(ptxt, sizeof ptxt, "%s", tr(PARTS[peak]));
        else TRF(ptxt, sizeof ptxt, S_webos_stats_hour, TA_D(peak));
        TRF(s, sizeof s, S_stats_hours_peak, TA_S(ptxt));
        TextStyle bs = st_ts(FS_TEXT, FW_SEMIBOLD);
        float max_w = in.w - st_w(tr(S_stats_hours_title), FS_TEXT, FW_SEMIBOLD);
        float w = text_measure(s, &bs, &(TextBox){ max_w, 1, TXT_LEFT }).w;
        st_text(s, &bs, in.x + in.w - w, in.y, max_w, TXT_LEFT, T.c.accentLight);
    }
    TextStyle ax = st_ts(FS_SUB, FW_REGULAR);
    float axis_h = text_line_height(&ax);
    Rectf chart = rectf(in.x, in.y + lh + dp(4), in.w, in.h - lh - dp(4) - dp(4) - axis_h);
    HoursUd ud = { values, n, peak, parts };
    st_chart(0x5025000000000002ULL, chart, v->gen, hours_chart, &ud);
    float ay = chart.y + chart.h + dp(4);
    if (parts) {
        float sw = (in.w - dp(6) * 3) / 4;
        for (int i = 0; i < 4; i++) st_text_clip_centre(tr(PARTS[i]), &ax, in.x + i * (sw + dp(6)), ay, sw, T.c.textMuted);
    } else {
        static const char *const marks[5] = { "0", "6", "12", "18", "24" };
        float ws[5], sum = 0;
        for (int i = 0; i < 5; i++) { ws[i] = text_measure(marks[i], &ax, NULL).w; sum += ws[i]; }
        float space = (in.w - sum) / 4, x = in.x;
        for (int i = 0; i < 5; i++) { text_draw(marks[i], &ax, NULL, x, ay, T.c.textMuted); x += ws[i] + space; }
    }
}

/* Clip figure: Column(spacedBy 2 dp) of Label and a value */
static float clip_figure(const char *value, const char *lab, float x, float cy)
{
    TextStyle ls = st_ts(FS_TEXT, FW_SEMIBOLD), vs = st_ts(FS_TITLE, FW_BOLD);
    float h = text_line_height(&ls) + dp(2) + text_line_height(&vs);
    float y = cy - h / 2;
    float w1 = text_measure(lab, &ls, NULL).w, w2 = text_measure(value, &vs, NULL).w;
    text_draw(lab, &ls, NULL, x, y, T.c.textMuted);
    text_draw(value, &vs, NULL, x, y + text_line_height(&ls) + dp(2), T.c.text);
    return w1 > w2 ? w1 : w2;
}

static void clips(const StatsView *v, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    const PeriodStats *p = v->p;
    float cy = in.y + in.h / 2, x = in.x;
    char s[64], t[64];
    snprintf(s, sizeof s, "%d", p->clip_count);
    x += clip_figure(s, tr(S_stats_clips_title), x, cy) + dp(22);
    st_dur(v, p->clip_sec, s, sizeof s);
    x += clip_figure(s, tr(S_stats_clips_time), x, cy) + dp(22);
    if (p->clip_count > 0) st_short_dur(v, stats_clip_average(p), t, sizeof t);
    else snprintf(t, sizeof t, "%s", tr(S_webos_stats_none));
    x += clip_figure(t, tr(S_stats_clips_average), x, cy) + dp(22);
    /* the channels most clips came from: "name n   ·   name n   ·   name n" */
    char line[512] = "";
    int k = p->n_clip_channels < 3 ? p->n_clip_channels : 3;
    for (int i = 0; i < k; i++) {
        char one[160], prev[512];
        TRF(one, sizeof one, S_webos_stats_name_count, TA_S(p->top_clip_channels[i].name),
            TA_D(p->top_clip_channels[i].sessions));
        if (i == 0) snprintf(line, sizeof line, "%s", one);
        else { snprintf(prev, sizeof prev, "%s", line); TRF(line, sizeof line, S_webos_stats_join, TA_S(prev), TA_S(one)); }
    }
    if (!k) snprintf(line, sizeof line, "%s", tr(S_webos_stats_none));
    TextStyle ls = st_ts(FS_TEXT, FW_SEMIBOLD), vs = st_ts(FS_TEXT, FW_REGULAR);
    float h = text_line_height(&ls) + dp(2) + text_line_height(&vs), y = cy - h / 2, w = in.x + in.w - x;
    st_text(tr(S_stats_clips_channels), &ls, x, y, w, TXT_LEFT, T.c.textMuted);
    st_text(line, &vs, x, y + text_line_height(&ls) + dp(2), w, TXT_LEFT, T.c.text);
}

static void rank_card(const StatsView *v, const char *title, const Ranked *rows, int n, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    int by_sessions = v->prefs->rank_sessions;
    float y = in.y + label(title, in.x, in.y, in.w) + dp(4);
    if (n == 0) {
        TextStyle es = st_ts(FS_SECTION, FW_REGULAR);
        text_draw(tr(S_webos_stats_none), &es, NULL, in.x, y, T.c.textMuted);
        return;
    }
    long long max = 1;
    for (int i = 0; i < n; i++) {
        long long val = by_sessions ? rows[i].sessions : rows[i].seconds;
        if (val > max) max = val;
    }
    TextStyle rs = st_ts(FS_TEXT, FW_BOLD), vs = st_ts(FS_TEXT, FW_REGULAR);
    for (int i = 0; i < n; i++) {
        TextStyle ns = st_ts(FS_TEXT, i == 0 ? FW_BOLD : FW_REGULAR);
        float row_h = text_line_height(&ns);
        if (text_line_height(&rs) > row_h) row_h = text_line_height(&rs);
        char num[8], val[64];
        snprintf(num, sizeof num, "%d", i + 1);
        if (by_sessions) TRF(val, sizeof val, S_stats_sessions_short, TA_D(rows[i].sessions));
        else st_dur(v, rows[i].seconds, val, sizeof val);
        float vw = text_measure(val, &vs, NULL).w;
        text_draw(num, &rs, NULL, in.x, y + (row_h - text_line_height(&rs)) / 2, i == 0 ? T.c.accent : T.c.textMuted);
        st_text(rows[i].name, &ns, in.x + dp(16), y + (row_h - text_line_height(&ns)) / 2, in.w - dp(16) - dp(8) - vw,
                TXT_LEFT, T.c.text);
        text_draw(val, &vs, NULL, in.x + in.w - vw, y + (row_h - text_line_height(&vs)) / 2, T.c.textMedium);
        y += row_h + dp(2);
        Rectf track = rectf(in.x + dp(16), y, in.w - dp(16), dp(4));
        gfx_rrect(track, rad(RAD_XS), T.c.surfaceHigh);
        float f = (float)(by_sessions ? rows[i].sessions : rows[i].seconds) / (float)max;
        if (f > 0) {
            float rr = rad(RAD_XS), full = f >= 0.999f ? rr : 0;
            gfx_rrect_corners(rectf(track.x, track.y, track.w * f, track.h), rr, full, full, rr,
                              i == 0 ? T.c.accent : argb_fade(T.c.accentLight, 0.6f));
        }
        y += dp(4) + dp(4);
    }
}

static void legend(Argb c, const char *name, const char *time, float x, float y, float right)
{
    gfx_push_clip(rectf(x, y - dp(4), right - x, dp(40)));
    TextStyle ns = st_ts(FS_TEXT, FW_SEMIBOLD), ts = st_ts(FS_NOTE, FW_REGULAR);
    /* "Aufzeichnungen" is wider than the tile's rest: smaller instead of cut off */
    for (int sp = FS_NOTE; sp >= FS_SUB && text_measure(name, &ns, NULL).w > right - x - dp(14); sp--)
        ns = st_ts(sp, FW_SEMIBOLD);
    float h = text_line_height(&ns) + text_line_height(&ts);
    gfx_circle(x + dp(4), y + h / 2, dp(4), c);
    text_draw(name, &ns, NULL, x + dp(8) + dp(6), y, T.c.text);
    text_draw(time, &ts, NULL, x + dp(8) + dp(6), y + text_line_height(&ns), T.c.textMuted);
    gfx_pop_clip();
}

static float legend_h(void) { return st_lh(FS_TEXT, FW_SEMIBOLD) + st_lh(FS_NOTE, FW_REGULAR); }

typedef struct { float live; long long live_sec, vod_sec; } RingUd;

static void ring_chart(Rectf c, const void *vud)
{
    const RingUd *u = vud;
    float stroke = dp(9), d = c.w - stroke, cx = c.x + c.w / 2, cy = c.y + c.h / 2;
    gfx_circle_stroke(cx, cy, d / 2 + stroke / 2, stroke, T.c.surfaceHigh);
    if (u->live_sec > 0) st_arc(cx, cy, d / 2, stroke, -90, 360 * u->live, T.c.live);
    if (u->vod_sec > 0) st_arc(cx, cy, d / 2, stroke, -90 + 360 * u->live, 360 * (1 - u->live), T.c.accentLight);
}

static void live_share(const StatsView *v, Rectf r)
{
    card(r);
    Rectf in = inner(r);
    const PeriodStats *p = v->p;
    long long total = p->live_sec + p->vod_sec;
    if (total < 1) total = 1;
    float live = (float)p->live_sec / (float)total;
    char pct[16], lt[64], vt[64];
    TRF(pct, sizeof pct, S_webos_stats_percent, TA_D((int)(live * 100)));
    st_dur(v, p->live_sec, lt, sizeof lt);
    st_dur(v, p->vod_sec, vt, sizeof vt);
    float lh = label(tr(S_stats_live_title), in.x, in.y, in.w);
    Rectf rest = rectf(in.x, in.y + lh + dp(6), in.w, in.h - lh - dp(6));
    if (v->prefs->live_bar) {
        TextStyle ps = st_ts(FS_HEADLINE, FW_BOLD);
        float h = text_line_height(&ps) + dp(8) * 2 + dp(10) + 2 * legend_h();
        float y = rest.y + (rest.h - h) / 2;
        text_draw(pct, &ps, NULL, rest.x, y, T.c.text);
        y += text_line_height(&ps) + dp(8);
        Rectf bar = rectf(rest.x, y, rest.w, dp(10));
        gfx_rrect(bar, rad(RAD_XS), T.c.surfaceHigh);
        long long segs[2] = { p->live_sec, p->vod_sec };
        Argb cols[2] = { T.c.live, T.c.accentLight };
        st_segments(bar, rad(RAD_XS), 0, segs, cols, 2);
        y += dp(10) + dp(8);
        legend(T.c.live, tr(S_stats_legend_live), lt, rest.x, y, rest.x + rest.w);
        legend(T.c.accentLight, tr(S_stats_legend_recordings), vt, rest.x, y + legend_h(), rest.x + rest.w);
        return;
    }
    float box = dp(74), cy = rest.y + rest.h / 2;
    RingUd ud = { live, p->live_sec, p->vod_sec };
    st_chart(0x5025000000000003ULL, rectf(rest.x, cy - box / 2, box, box), v->gen, ring_chart, &ud);
    TextStyle ps = st_ts(FS_SECTION, FW_BOLD);
    float pw = text_measure(pct, &ps, NULL).w;
    text_draw(pct, &ps, NULL, rest.x + (box - pw) / 2, cy - text_line_height(&ps) / 2, T.c.text);
    float lx = rest.x + box + dp(10), lgh = 2 * legend_h() + dp(4), ly = cy - lgh / 2;
    legend(T.c.live, tr(S_stats_legend_live), lt, lx, ly, rest.x + rest.w);
    legend(T.c.accentLight, tr(S_stats_legend_recordings), vt, lx, ly + legend_h() + dp(4), rest.x + rest.w);
}

static void draw_tiles(const StatsView *v, float y)
{
    const StatsPrefs *pr = v->prefs;
    const PeriodStats *p = v->p;
    char a[32], b[32], c[64];
    float x = PAD_H, W = CONTENT_W, gap = dp(10);
    /* row 1: total with the comparison, then three figures (weights 1.5 / 0.8 / 0.8 / 1) */
    if (pr->show_tiles) {
        float u = (W - 3 * gap) / 4.1f;
        hero(v, rectf(x, y, 1.5f * u, dp(88)));
        float tx = x + 1.5f * u + gap;
        snprintf(a, sizeof a, "%d", p->days_watched);
        tile(a, tr(S_stats_tile_days), rectf(tx, y, 0.8f * u, dp(88)));
        tx += 0.8f * u + gap;
        snprintf(b, sizeof b, "%d", p->sessions);
        tile(b, tr(S_stats_tile_sessions), rectf(tx, y, 0.8f * u, dp(88)));
        tx += 0.8f * u + gap;
        st_dur(v, p->longest_sec, c, sizeof c);
        tile(c, tr(S_stats_tile_longest), rectf(tx, y, x + W - tx, dp(88)));
    } else {
        hero(v, rectf(x, y, W, dp(88)));
    }
    y += dp(88);
    /* row 2: activity and time of day (1.7 / 1) */
    if (pr->show_activity || pr->show_hours) {
        y += gap;
        if (pr->show_activity && pr->show_hours) {
            float u = (W - gap) / 2.7f;
            activity(v, rectf(x, y, 1.7f * u, dp(112)));
            hours(v, rectf(x + 1.7f * u + gap, y, W - 1.7f * u - gap, dp(112)));
        } else if (pr->show_activity) {
            activity(v, rectf(x, y, W, dp(112)));
        } else {
            hours(v, rectf(x, y, W, dp(112)));
        }
        y += dp(112);
    }
    if (pr->show_clips) {
        y += gap;
        clips(v, rectf(x, y, W, dp(64)));
        y += dp(64);
    }
    /* who and what, and live against recordings (1.25 / 1.25 / 0.9) */
    if (pr->show_channels || pr->show_categories || pr->show_live) {
        y += gap;
        float h = tiles_lists_h(pr);
        float weights = (pr->show_channels ? 1.25f : 0) + (pr->show_categories ? 1.25f : 0) + (pr->show_live ? 0.9f : 0);
        int k = pr->show_channels + pr->show_categories + pr->show_live;
        float u = (W - gap * (k - 1)) / weights, cx = x;
        if (pr->show_channels) {
            rank_card(v, tr(S_stats_top_channels), p->top_channels, p->n_channels, rectf(cx, y, 1.25f * u, h));
            cx += 1.25f * u + gap;
        }
        if (pr->show_categories) {
            rank_card(v, tr(S_stats_top_categories), p->top_categories, p->n_categories, rectf(cx, y, 1.25f * u, h));
            cx += 1.25f * u + gap;
        }
        if (pr->show_live) live_share(v, rectf(cx, y, x + W - cx, h));
    }
}

static void sp_draw(Screen *s)
{
    Stats *st = s->st;
    gfx_tag("stats");
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    st->scroll.content = content_h(st);
    float off = scroller_offset(&st->scroll);
    gfx_push_translate(0, -off);
    draw_header(st, PAD_V);
    float y = body_y(st);
    if (showing_status(st)) {
        draw_status(st, y);
    } else {
        StatsView v = { &st->ps, &st->prefs, st->data_gen * 2654435761u + theme_gen() * 40503u + (unsigned)st->style };
        Rectf area = rectf(PAD_H, y, CONTENT_W, STATS_STYLE_H);
        switch (st->style) {
        case SS_TILES: draw_tiles(&v, y); break;
        case SS_GRID: stats_draw_grid(&v, area); break;
        case SS_MAGAZINE: stats_draw_magazine(&v, area); break;
        case SS_CLOCK: stats_draw_clock(&v, area); break;
        case SS_ARCADE: stats_draw_arcade(&v, area); break;
        default: break;
        }
    }
    draw_footer(st, footer_y(st));
    gfx_pop_translate();
    rail_draw_st(&st->rail, &st->rail, RAIL_STATS);
    gfx_tag(NULL);
}

/* Android: the activity's default window animation; here the kernel's 160 ms page fade (scr.c) */
const ScreenDef stats_def = {
    "stats", sizeof(Stats), SCR_OPAQUE | SCR_OK_ON_DOWN, TRANS_FADE, TRANS_FADE,
    sp_enter, NULL, NULL, NULL, sp_key, NULL, NULL, sp_draw, sp_event, NULL
};
REGISTER_SCREEN(stats_def);

REGISTER_ROUTE(NAV_STATS, stats_route, 10);
void stats_route(const struct NavArg *a)
{
    (void)a;
    Screen *t = nav_top();
    if (t && t->def == &stats_def) return;
    nav_push(&stats_def, NULL);
}

#ifdef SHRUG_DESKTOP
/* for dev_stats.c: the open page's state */
int stats__page_info(int *tab, int *style, int *area, int *chip, int *confirm, int *sessions, unsigned *compute_us,
                     float *scroll)
{
    Screen *s = nav_find(&stats_def);
    if (!s) return 0;
    Stats *st = s->st;
    *tab = st->tab; *style = st->style; *area = st->area; *chip = st->chip; *confirm = st->confirm_delete;
    *sessions = st->loaded ? st->ps.sessions : -1;
    *compute_us = st->compute_us;
    *scroll = st->scroll.s.target;
    return 1;
}

/* for dev_stats.c: the footer hint last drawn (right edge in px, line count) */
int stats__hint_info(float *right, int *lines)
{
    Screen *s = nav_find(&stats_def);
    if (!s) return 0;
    Stats *st = s->st;
    *right = st->hint_right;
    *lines = st->hint_lines;
    return 1;
}
#endif
