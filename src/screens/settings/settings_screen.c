/*
 * The settings screen (P29; settings.md 1-6; Android ui/tv/settings/SettingsScreen.kt, SettingsActivity.kt).
 *
 * Left the rail: "Settings", the Account row, the groups (the visible top-level pages of settings_model.h) and the
 * info pages About / Changes / Privacy / Licences. Right the open page: a breadcrumb, the list panel with every row
 * type of settings.md 3 and, on the four preview pages (Home, Appearance, Player, Chat), the live preview pinned
 * beside the list; while the focus is in such a list the rail shrinks to icons over 300 ms (FastOutSlowIn) and the
 * list + preview block slides left with it.
 *
 * Behaviour copied from the Android app (its current effective behaviour, also where it looks odd):
 *  - focus moving in the rail selects the group (the right side follows the D-pad); Account never selects;
 *  - Right in the rail scrolls the selected page to the top and aims at its first row (also from Account);
 *  - a sub-page opens on OK, Back returns to the row that opened it; Back on the top level closes the settings;
 *  - each page keeps its scroll position while the screen lives; the focused row's top goes to 30 % of the panel;
 *  - settings.md 6.1 point 5 / settings-v2: the open page shows the structure captured when its group was selected
 *    (values, greying, markers and "Place n" stay live; rows that appear or vanish and the "Rows" re-sort show after
 *    the group is selected again), and `selected` is an index into the rail, so a group inserted before it moves the
 *    highlight. Re-resolving by id would fix both; that is a visible change and stays a proposal (docs/arch/P29.md).
 * Dialogs are P12's (dialog.h); the colour dialog and the skin tiles are settings_color.c, the preview
 * settings_preview.c, the actions settings_actions.c, the info pages src/screens/infopages.
 *
 * Performance: rows are laid out in tick only when something changed (focus, a value, the theme, the language); draw
 * reads cached text and a cached preview layer; nothing animates while idle.
 */
#include "settings_int.h"

#include "account.h"
#include "anim.h"
#include "app.h"
#include "dialog.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "jobs.h"
#include "keys.h"
#include "osk.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "settings_model.h"
#include "settings_tree_gen.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- text helpers (shared with the other P29 files) */

TextStyle st_font(float sp, int weight, float tracking_sp)
{
    TextStyle s = text_style(sp, weight);
    s.tracking = tracking_sp * 2.0f * T.s.textScale;
    return s;
}

float st_block(const char *s, const TextStyle *st0, float line_h_sp, float max_w, int max_lines, float x, float y,
               Argb c, int draw)
{
    if (!s || !*s) return 0;
    TextStyle st = *st0;
    TextBox box = { max_w, max_w > 0 ? max_lines : 0, TXT_LEFT };
    TextMetrics m = text_measure(s, &st, max_w > 0 ? &box : NULL);
    float nat = text_line_height(&st);
    if (m.lines <= 1 || line_h_sp <= 0) {
        if (draw) text_draw(s, &st, max_w > 0 ? &box : NULL, x, y, c);
        return m.lines > 1 ? m.h : nat;
    }
    float lh = line_h_sp * 2.0f * T.s.textScale;
    float extra = lh - nat, top = nat > 0 ? extra * m.ascent / nat : 0;
    st.line_h = lh;
    if (draw) text_draw(s, &st, &box, x, y - top, c);
    return (m.lines - 1) * lh + nat;
}

void st_round_corners(Rectf r, float radius, Argb bg)
{
    if (radius <= 0.5f) return;
    gfx_push_clip(r);
    gfx_rrect_stroke(rectf(r.x - radius, r.y - radius, r.w + 2 * radius, r.h + 2 * radius), 2 * radius, radius, bg);
    gfx_pop_clip();
}

/* ---------------------------------------------------------------- state */

#define MAX_ROWS 200
#define MAX_DEPTH 8
#define MAX_RAIL 48

/* DR_EMPTY: an item that draws nothing but still takes the list's 2 dp gap: Android's rows() emits an item for the
 * preview entry (EntryRow draws Unit for it) and for a blank guide (GuideRow returns early); measured in refs 59 / 62 /
 * 64: preview pages start 4 px lower than the others */
typedef enum { DR_HEADER, DR_GUIDE, DR_ENTRY, DR_STATIC, DR_SKINS, DR_RESET, DR_EMPTY } DrKind;

typedef struct {
    unsigned char kind;
    short node;                   /* SetNode index (-1 for the reset row) */
    short guide;                  /* header: its first guide child (the (i) button), -1 none */
    float y, h;                   /* in the list content (y from the panel's top inside edge) */
} DRow;

typedef struct {
    /* rail */
    int sel;                      /* selected rail entry: groups 0..G-1, then the info pages (Android `selected`) */
    int rail_focus;               /* 0 Account, 1 + k = entry k */
    int in_list;                  /* the focus is in the right column */
    Scroller rail_sc;
    /* path of open pages (node indices) and the structure captured when the group was selected */
    int path[MAX_DEPTH], depth;
    int *snap_first, *snap_n, *pool, pool_n;
    short *opened_from;           /* per page node: the row node that opened its sub-page */
    Scroller *page_sc;            /* per page node: its scroll position */
    unsigned char *page_sc_set;
    /* rows of the open page */
    DRow rows[MAX_ROWS];
    int nrows, rows_page;
    float content_h;
    int focus;                    /* row index with the list focus, -1 none */
    int tile;                     /* skin row: focused tile */
    Scroller tiles_sc;
    int focus_key_node;           /* LocalFocusReport: the last focused entry row (preview scene), -1 none */
    /* info pages */
    int info_focus;               /* card index, -1 none */
    Scroller info_sc;
    float info_y[64], info_h[64];
    int info_n, info_first;
    float info_content;
    /* shrink of the rail */
    Tween shrink;
    int shrink_to;
    /* what the layout was built from */
    unsigned seen_prefs, seen_theme, seen_font, seen_sm;
    int seen_lang, seen_signed;
    char seen_name[96];
    int dirty_layout;
    /* dialogs */
    int dlg_node;
    char dlg_orig[96];
} St;

static Screen *the_screen;        /* the open instance (at most one) */

/* ---------------------------------------------------------------- tree helpers */

static const SetNode *N(int i) { return sm_node(i); }
static int xml_of(int i) { return i >= 0 && i < sm_count() ? gen_set_x[i].xml : -1; }
static int is_guide(int i) { return xml_of(i) == SX_GUIDE; }
static int is_preview(int i) { return xml_of(i) == SX_PREVIEW; }
static int is_container(int i) { const SetNode *n = N(i); return n && (n->kind == SN_SCREEN || n->kind == SN_CATEGORY); }
static const char *title_of(int i) { const SetNode *n = N(i); return n && n->title >= 0 ? tr(n->title) : ""; }

/* an action row the user can press: selectable and with a key (rowId != null) */
static int is_action_row(int i)
{
    const SetNode *n = N(i);
    if (!n || xml_of(i) != SX_ACTION) return 0;
    return gen_set_x[i].selectable && n->key && n->key[0];
}

static int groups(int *out, int max) { return sm_children(sm_root(), out, max); }

/* live rail: Account, groups, info pages */
static int rail_entries(void) { int g[MAX_RAIL]; return groups(g, MAX_RAIL) + INFO__N; }

static int info_of(int sel)
{
    int g[MAX_RAIL], n = groups(g, MAX_RAIL);
    int k = sel - n;
    return k >= 0 && k < INFO__N ? k : -1;
}

/* ---------------------------------------------------------------- snapshot (the captured page structure) */

static void snap_capture(St *st, int node)
{
    if (node < 0 || !is_container(node)) return;
    int tmp[256];
    int n = sm_children(node, tmp, 256);
    if (st->pool_n + n > sm_count() * 2) n = sm_count() * 2 - st->pool_n;
    if (n < 0) n = 0;
    st->snap_first[node] = st->pool_n;
    st->snap_n[node] = n;
    memcpy(st->pool + st->pool_n, tmp, sizeof(int) * (size_t)n);
    st->pool_n += n;
    for (int k = 0; k < n; k++) snap_capture(st, tmp[k]);
}

static int snap_children(St *st, int node, const int **out)
{
    if (node < 0 || node >= sm_count() || st->snap_first[node] < 0) {
        /* not captured (e.g. a page opened by route before the group was selected): capture it now */
        snap_capture(st, node);
        if (node < 0 || node >= sm_count() || st->snap_first[node] < 0) { *out = NULL; return 0; }
    }
    *out = st->pool + st->snap_first[node];
    return st->snap_n[node];
}

static void snap_reset(St *st)
{
    for (int i = 0; i < sm_count(); i++) st->snap_first[i] = -1, st->snap_n[i] = 0;
    st->pool_n = 0;
}

static int page_has_preview(St *st, int page)
{
    const int *c;
    int n = snap_children(st, page, &c);
    for (int k = 0; k < n; k++) if (is_preview(c[k])) return 1;
    return 0;
}

static int preview_node(St *st, int page)
{
    const int *c;
    int n = snap_children(st, page, &c);
    for (int k = 0; k < n; k++) if (is_preview(c[k])) return c[k];
    return -1;
}

/* ---------------------------------------------------------------- rows of the open page */

static void add_row(St *st, int kind, int node, int guide)
{
    if (st->nrows >= MAX_ROWS) return;
    DRow *r = &st->rows[st->nrows++];
    memset(r, 0, sizeof *r);
    r->kind = (unsigned char)kind;
    r->node = (short)node;
    r->guide = (short)guide;
}

static const char *guide_text(int node)
{
    const SetNode *n = N(node);
    return n && n->summary >= 0 ? tr(n->summary) : "";
}

static int blank(const char *s)
{
    for (; s && *s; s++) if (*s != ' ' && *s != '\t' && *s != '\n') return 0;
    return 1;
}

/* SettingsScreen.kt rows(): a category gets its header (its first guide child becomes the (i) button and leaves the
 * rows) and then its rows inline, nested categories in the same look; guides outside a category are guide rows */
static void add_list(St *st, const int *c, int n, int skip)
{
    for (int k = 0; k < n; k++) {
        int e = c[k];
        const SetNode *s = N(e);
        if (!s || e == skip) continue;
        if (s->kind == SN_CATEGORY) {
            const int *cc;
            int m = snap_children(st, e, &cc), guide = -1;
            for (int j = 0; j < m; j++) if (is_guide(cc[j])) { guide = cc[j]; break; }
            add_row(st, DR_HEADER, e, guide >= 0 && !blank(guide_text(guide)) ? guide : -1);
            add_list(st, cc, m, guide);
        } else if (is_guide(e)) {
            add_row(st, blank(guide_text(e)) ? DR_EMPTY : DR_GUIDE, e, -1);
        } else if (is_preview(e)) {
            add_row(st, DR_EMPTY, e, -1);                      /* pinned beside the list; the item stays empty */
        } else if (s->kind == SN_SKINS) {
            add_row(st, DR_SKINS, e, -1);
        } else if (xml_of(e) == SX_ACTION && !is_action_row(e)) {
            add_row(st, DR_STATIC, e, -1);
        } else {
            add_row(st, DR_ENTRY, e, -1);
        }
    }
}

static void add_rows(St *st, int parent)
{
    const int *c;
    int n = snap_children(st, parent, &c);
    add_list(st, c, n, -1);
}

/* PageChanges.changedKeys(page): the page's own changed values, looking into its categories, not its sub-pages */
static int own_changes(St *st, int node)
{
    const int *c;
    int n = snap_children(st, node, &c), count = 0;
    for (int k = 0; k < n; k++) {
        const SetNode *s = N(c[k]);
        if (!s) continue;
        if (s->kind == SN_CATEGORY) count += own_changes(st, c[k]);
        else if (s->kind != SN_SCREEN && sm_changed(c[k])) count++;
    }
    return count;
}

static int top_page(St *st) { return st->depth > 0 ? st->path[st->depth - 1] : -1; }

static int focusable(const DRow *r)
{
    switch (r->kind) {
    case DR_GUIDE: case DR_ENTRY: case DR_SKINS: case DR_RESET: return 1;
    case DR_HEADER: return r->guide >= 0;
    default: return 0;
    }
}

static void build_rows(St *st)
{
    int page = top_page(st);
    int keep = st->focus >= 0 && st->focus < st->nrows ? st->rows[st->focus].node : -2;
    int keep_kind = st->focus >= 0 && st->focus < st->nrows ? st->rows[st->focus].kind : -1;
    int same = page == st->rows_page;
    st->nrows = 0;
    st->rows_page = page;
    if (page < 0) { st->focus = -1; return; }
    add_rows(st, page);
    if (own_changes(st, page) > 0) add_row(st, DR_RESET, -1, -1);
    if (!same) return;
    /* keep the focus on the same row (a value change re-built the rows) */
    st->focus = -1;
    for (int i = 0; i < st->nrows && keep != -2; i++)
        if (st->rows[i].node == keep && st->rows[i].kind == keep_kind) { st->focus = i; break; }
    if (st->focus < 0 && keep_kind == DR_RESET) {
        /* the reset row went away: Compose moves the focus to the nearest row above */
        for (int i = st->nrows - 1; i >= 0; i--) if (focusable(&st->rows[i])) { st->focus = i; break; }
    }
}

/* ---------------------------------------------------------------- geometry */

#define RAIL_WIDE 620.0f
#define RAIL_SLIM 128.0f
#define PAD_START_WIDE 144.0f
#define PAD_START_SLIM 24.0f
#define PAD_END_WIDE 32.0f
#define PAD_END_SLIM 8.0f
#define LIST_PAD dp(8)
#define ROW_GAP dp(2)
#define PINNED_LIST_W dp(380)
#define PREVIEW_GAP dp(16)

typedef struct {
    float shrink, rail_w, pad_s, pad_e, item_w;
    int compact;
    float col_x, bc_y, panel_y, list_x, list_w, preview_x;
    int pinned;
    float rail_list_y;
} Geo;

static TextStyle ts_rail_title(void) { return st_font(22, FW_EXTRABOLD, 0.5f); }
static TextStyle ts_breadcrumb(void) { return st_font(16, FW_BOLD, 0.5f); }

static int pinned_now(St *st)
{
    if (info_of(st->sel) >= 0) return 0;
    int page = top_page(st);
    return page >= 0 && page_has_preview(st, page);
}

static Geo geo(St *st)
{
    Geo g;
    TextStyle tt = ts_rail_title(), bt = ts_breadcrumb();
    g.shrink = tween_value(&st->shrink);
    g.rail_w = RAIL_WIDE + (RAIL_SLIM - RAIL_WIDE) * g.shrink;
    g.pad_s = PAD_START_WIDE + (PAD_START_SLIM - PAD_START_WIDE) * g.shrink;
    g.pad_e = PAD_END_WIDE + (PAD_END_SLIM - PAD_END_WIDE) * g.shrink;
    g.item_w = g.rail_w - g.pad_s - g.pad_e;
    g.compact = g.shrink > 0.5f;
    g.rail_list_y = dp(48) + text_line_height(&tt) + dp(14) + dp(4);
    g.col_x = g.rail_w + dp(24);
    g.bc_y = dp(48);
    g.panel_y = g.bc_y + text_line_height(&bt) + dp(14);
    g.pinned = pinned_now(st);
    g.list_x = g.col_x;
    /* A page with a preview narrows its list to make room for it, but the preview shows only beside the narrow rail:
     * with the wide rail (focus on the menu) the list takes the whole width and narrows with the shrink. A window
     * wider than 1920 (the Windows app) gives its extra width to the list, not to an empty right side
     *. */
    float avail = SCREEN_W - dp(60) - g.col_x;
    float pin = PINNED_LIST_W + (SCREEN_W > 1920 ? (float)(SCREEN_W - 1920) : 0.0f);
    if (pin > avail) pin = avail;
    g.list_w = g.pinned ? avail + (pin - avail) * g.shrink : avail;
    g.preview_x = g.list_x + g.list_w + PREVIEW_GAP;
    return g;
}

static float panel_view_h(const Geo *g) { return SCREEN_H - g->panel_y; }

/* ---------------------------------------------------------------- entry rows (ListRow from the model) */

typedef struct {
    char value[192];
    char desc[2400];
    char own_hex[24];
} RowText;

static void fill_row(int node, ListRow *lr, RowText *t)
{
    const SetNode *n = N(node);
    memset(lr, 0, sizeof *lr);
    lr->icon = IC_NONE;
    lr->toggle = -1;
    /* the actions that delete at once, without asking: red */
    lr->danger = n->key && (!strcmp(n->key, "pref_clear_caches") || !strcmp(n->key, "pref_clear_vod_history") ||
                            !strcmp(n->key, "pref_live_channel_history_clear_history"));
    t->value[0] = t->desc[0] = t->own_hex[0] = 0;
    if (!n) return;
    lr->title = title_of(node);
    sm_summary(node, t->desc, sizeof t->desc);
    lr->desc = t->desc[0] && !blank(t->desc) ? t->desc : NULL;
    lr->disabled = !sm_enabled(node);
    switch (n->kind) {
    case SN_SCREEN:
        lr->icon = n->icon >= 0 ? n->icon : IC_NONE;
        lr->chevron = 1;
        lr->changed_n = sm_changed_count(node);
        break;
    case SN_SWITCH:
        lr->toggle = n->pref >= 0 ? pref_bool(n->pref) : 0;
        break;
    case SN_LIST: case SN_TEXT: case SN_NUMBER:
        sm_value_label(node, t->value, sizeof t->value);
        lr->value = t->value;
        break;
    case SN_COLOR:
        sc_own_hex(n->key, t->own_hex, sizeof t->own_hex);
        break;
    default:
        break;
    }
}

/* height of a colour row (w_color_row has no height function): the row_geo of widgets.c with its trailing text + dot */
static float color_row_h(const ListRow *lr, const char *own_hex, float w, int focused)
{
    char v[48];
    if (own_hex && *own_hex) snprintf(v, sizeof v, "\xE2\x97\x8F %s", own_hex);
    else snprintf(v, sizeof v, "%s", tr(S_theme_from_skin));
    TextStyle ts = st_font(13, FW_SEMIBOLD, 0.2f), ds = st_font(10, FW_REGULAR, 0.2f), vs = st_font(12, FW_MEDIUM, 0.1f);
    float trail = ceilf(text_measure(v, &vs, NULL).w) + dp(8) + dp(22) + dp(8);
    float tw = w - dp(16) - dp(16) - trail;
    if (tw < dp(20)) tw = dp(20);
    float th = st_block(lr->title, &ts, 24, tw, 0, 0, 0, 0, 0);
    float dh = lr->desc ? st_block(lr->desc, &ds, 16, tw, focused ? 6 : 1, 0, 0, 0, 0) : 0;
    float content = th + dh;
    if (content < dp(22)) content = dp(22);
    float h = content + 2 * dp(12);
    float min_h = dp(lr->desc ? 64 : 48);
    return h < min_h ? min_h : h;
}

static TextStyle ts_header(void) { return st_font(11, FW_BOLD, 0.5f); }
static TextStyle ts_guide(void) { return st_font(11, FW_MEDIUM, 0.2f); }
static TextStyle ts_reset_t(void) { return st_font(13, FW_SEMIBOLD, 0.2f); }
static TextStyle ts_reset_d(void) { return st_font(10, FW_REGULAR, 0.2f); }
static TextStyle ts_static_t(void) { return st_font(12, FW_SEMIBOLD, 0.5f); }
static TextStyle ts_static_d(void) { return st_font(10, FW_REGULAR, 0.5f); }

static float header_h(const DRow *r)
{
    TextStyle hs = ts_header();
    float lh = text_line_height(&hs);
    float c = r->guide >= 0 && lh < dp(30) ? dp(30) : lh;
    return dp(10) + c;
}

static float row_h(St *st, const DRow *r, float w, int focused)
{
    (void)st;
    switch (r->kind) {
    case DR_HEADER: return header_h(r);
    case DR_GUIDE: {
        TextStyle gs = ts_guide();
        float h = text_line_height(&gs) + 2 * dp(12);
        return h < dp(56) ? dp(56) : h;
    }
    case DR_RESET: {
        TextStyle a = ts_reset_t(), b = ts_reset_d();
        float h = text_line_height(&a) + text_line_height(&b) + 2 * dp(12);
        return h < dp(64) ? dp(64) : h;
    }
    case DR_STATIC: {
        TextStyle a = ts_static_t(), b = ts_static_d();
        char d[1024];
        sm_summary(r->node, d, sizeof d);
        float h = dp(20) + st_block(title_of(r->node), &a, 0, w - dp(32), 0, 0, 0, 0, 0);
        if (!blank(d)) h += st_block(d, &b, 0, w - dp(32), 0, 0, 0, 0, 0);
        return h;
    }
    case DR_SKINS: return sc_skin_row_height(r->node, w);
    case DR_EMPTY: return 0;
    case DR_ENTRY: {
        ListRow lr;
        static RowText t;
        fill_row(r->node, &lr, &t);
        if (N(r->node)->kind == SN_COLOR) return color_row_h(&lr, t.own_hex, w, focused);
        return w_list_row_height(&lr, w, focused);
    }
    }
    return 0;
}

static void layout(St *st)
{
    Geo g = geo(st);
    float w = g.list_w - 2 * LIST_PAD, y = LIST_PAD;
    for (int i = 0; i < st->nrows; i++) {
        DRow *r = &st->rows[i];
        r->h = row_h(st, r, w, i == st->focus && st->in_list);
        r->y = y;
        y += r->h + ROW_GAP;
    }
    if (st->nrows) y -= ROW_GAP;
    st->content_h = y + LIST_PAD;
    int page = top_page(st);
    if (page >= 0) {
        Scroller *sc = &st->page_sc[page];
        sc->content = st->content_h;
        sc->viewport = panel_view_h(&g);
    }
    int info = info_of(st->sel);
    if (info >= 0) {
        st->info_n = ip_layout(info, SCREEN_W - dp(60) - g.col_x, st->info_y, st->info_h, 64, &st->info_first,
                               &st->info_content);
        st->info_sc.content = st->info_content;
        st->info_sc.viewport = panel_view_h(&g);
    }
    st->dirty_layout = 0;
}

static Scroller *cur_sc(St *st)
{
    int page = top_page(st);
    return page >= 0 ? &st->page_sc[page] : NULL;
}

static void bring_focus(St *st, int snap)
{
    Scroller *sc = cur_sc(st);
    if (!sc || st->focus < 0 || st->focus >= st->nrows) return;
    const DRow *r = &st->rows[st->focus];
    float target = scroll_pivot_target(r->y, r->h, sc->viewport, sc->content, PIVOT_DEFAULT);
    if (snap) scroller_snap(sc, target);
    else scroller_focus(sc, r->y, r->h, PIVOT_DEFAULT);
}

static void report_focus(St *st)
{
    if (st->focus >= 0 && st->focus < st->nrows && st->rows[st->focus].kind == DR_ENTRY)
        st->focus_key_node = st->rows[st->focus].node;
}

/* ---------------------------------------------------------------- rail */

static void rail_item_geo(St *st, int idx, float *y, float *h, int compact)
{
    /* idx 0 = Account; its subtitle makes it 64 dp in the wide rail */
    (void)st;
    float acc_h = compact ? dp(48) : dp(64);
    if (idx == 0) { *y = dp(4); *h = acc_h; return; }
    *y = dp(4) + acc_h + dp(4) + (idx - 1) * (dp(48) + dp(4));
    *h = dp(48);
}

/* content height of the rail list: the items with their 4 dp gaps and the 4 dp content padding at both ends */
static float rail_content_h(St *st, int compact)
{
    float y, h;
    rail_item_geo(st, 1 + rail_entries(), &y, &h, compact);   /* where an item after the last one would start */
    return y - dp(4) + dp(4);
}

static void rail_bring(St *st, int snap)
{
    Geo g = geo(st);
    float y, h;
    rail_item_geo(st, st->rail_focus, &y, &h, g.compact);
    st->rail_sc.viewport = SCREEN_H - g.rail_list_y;
    st->rail_sc.content = rail_content_h(st, g.compact);
    float target = scroll_pivot_target(y, h, st->rail_sc.viewport, st->rail_sc.content, PIVOT_DEFAULT);
    if (snap) scroller_snap(&st->rail_sc, target);
    else scroller_focus(&st->rail_sc, y, h, PIVOT_DEFAULT);
}

/* ---------------------------------------------------------------- selection, aim, paths */

static void select_entry(St *st, int i)
{
    if (i == st->sel) return;
    st->sel = i;
    /* LaunchedEffect(selected): path = [groups[selected]]; inList = false; focusKey = null */
    snap_reset(st);
    st->depth = 0;
    int g[MAX_RAIL], n = groups(g, MAX_RAIL);
    if (i >= 0 && i < n) {
        snap_capture(st, g[i]);
        st->path[0] = g[i];
        st->depth = 1;
    }
    st->in_list = 0;
    st->focus_key_node = -1;
    st->focus = -1;
    st->info_focus = -1;
    scroller_snap(&st->info_sc, 0);
    st->rows_page = -2;
    build_rows(st);
    st->dirty_layout = 1;
}

static int first_key_row(St *st)
{
    for (int i = 0; i < st->nrows; i++)
        if (st->rows[i].kind == DR_ENTRY || st->rows[i].kind == DR_SKINS) return i;
    return -1;
}

/* the first focusable row that is on screen (the list takes the focus as a whole) */
static int first_visible_focusable(St *st)
{
    Scroller *sc = cur_sc(st);
    float off = sc ? scroller_offset(sc) : 0;
    for (int i = 0; i < st->nrows; i++)
        if (focusable(&st->rows[i]) && st->rows[i].y + st->rows[i].h > off) return i;
    for (int i = 0; i < st->nrows; i++) if (focusable(&st->rows[i])) return i;
    return -1;
}

/* Aim (SettingsScreen.kt Aimed): the row with that node takes the focus; none -> the list as a whole */
static void aim(St *st, int node)
{
    st->in_list = 1;
    st->focus = -1;
    for (int i = 0; i < st->nrows && node >= 0; i++)
        if ((st->rows[i].kind == DR_ENTRY || st->rows[i].kind == DR_SKINS) && st->rows[i].node == node) {
            st->focus = i;
            break;
        }
    if (st->focus < 0) st->focus = first_visible_focusable(st);
    st->tile = 0;
    if (st->focus >= 0 && st->rows[st->focus].kind == DR_SKINS) {
        const char *cur = pref_str(PREF_pref_skin);
        for (int k = 0; k < sc_skin_count(); k++) if (!strcmp(sc_skin_id(k), cur)) { st->tile = k; break; }
        st->tile = 0;                 /* LazyRow: the first tile takes the focus */
    }
    layout(st);
    bring_focus(st, 0);
    report_focus(st);
}

static void open_page(St *st, int row_node)
{
    int page = top_page(st);
    if (st->depth >= MAX_DEPTH || page < 0) return;
    st->opened_from[page] = (short)row_node;
    st->path[st->depth++] = row_node;
    build_rows(st);
    int first = first_key_row(st);
    aim(st, first >= 0 ? st->rows[first].node : -1);
}

static void go_up(St *st)
{
    if (st->depth <= 1) return;
    st->depth--;
    build_rows(st);
    aim(st, st->opened_from[top_page(st)]);
}

static void enter_list_from_rail(St *st)
{
    Scroller *sc = cur_sc(st);
    if (sc) scroller_snap(sc, 0);
    int first = first_key_row(st);
    aim(st, first >= 0 ? st->rows[first].node : -1);
}

static void enter_info(St *st)
{
    int info = info_of(st->sel);
    if (info < 0) return;
    layout(st);
    if (st->info_first >= st->info_n) return;           /* a page without a focusable card */
    st->in_list = 1;
    st->info_focus = st->info_first;
    scroller_focus(&st->info_sc, st->info_y[st->info_focus], st->info_h[st->info_focus], PIVOT_DEFAULT);
}

/* ---------------------------------------------------------------- dialogs of the rows */

static void choice_focus(int index, void *ud)
{
    Screen *s = ud;
    St *st = s->st;
    const SetNode *n = N(st->dlg_node);
    if (!n || n->pref < 0 || index < 0 || index >= tr_arr_len(n->values_arr)) return;
    pref_set_str(n->pref, tr_arr(n->values_arr, index));     /* tryIt */
}

static void choice_done(int choice, const char *text, void *ud)
{
    (void)text;
    Screen *s = ud;
    St *st = s->st;
    const SetNode *n = N(st->dlg_node);
    if (!n || n->pref < 0) return;
    if (choice >= 0 && choice < tr_arr_len(n->values_arr)) pref_set_str(n->pref, tr_arr(n->values_arr, choice));
    else if (choice == DLG_CANCEL && st->dlg_orig[0]) pref_set_str(n->pref, st->dlg_orig);   /* live: write back */
    st->dirty_layout = 1;
}

static void text_done(int choice, const char *text, void *ud)
{
    Screen *s = ud;
    St *st = s->st;
    const SetNode *n = N(st->dlg_node);
    if (choice == 1 && text && n && n->pref >= 0) pref_set_str(n->pref, text);
    st->dirty_layout = 1;
}

static void number_done(int choice, const char *text, void *ud)
{
    (void)text;
    Screen *s = ud;
    St *st = s->st;
    const SetNode *n = N(st->dlg_node);
    if (choice == DLG_CANCEL || !n || n->pref < 0) return;
    char v[16];
    snprintf(v, sizeof v, "%d", choice);
    pref_set_str(n->pref, v);                                 /* setString: stored as text (settings.md 6.7) */
    st->dirty_layout = 1;
}

static void reset_done(int choice, const char *text, void *ud)
{
    (void)text;
    Screen *s = ud;
    St *st = s->st;
    if (choice == 1 && top_page(st) >= 0) sm_reset_page(top_page(st));
    st->dirty_layout = 1;
}

static void open_entry(Screen *s, St *st, int node)
{
    const SetNode *n = N(node);
    if (!n || !sm_enabled(node)) return;                     /* a greyed row ignores OK */
    st->dlg_node = node;
    st->dlg_orig[0] = 0;
    switch (n->kind) {
    case SN_SCREEN:
        open_page(st, node);
        break;
    case SN_SWITCH:
        if (n->pref >= 0) pref_set_bool(n->pref, !pref_bool(n->pref));
        break;
    case SN_LIST: {
        int len = n->values_arr >= 0 ? tr_arr_len(n->values_arr) : 0;
        if (len <= 0 || n->pref < 0) break;
        if (len > 64) len = 64;
        const char *labels[64];
        const char *v = pref_str(n->pref);
        int sel = -1;
        for (int k = 0; k < len; k++) {
            labels[k] = n->entries_arr >= 0 && k < tr_arr_len(n->entries_arr) ? tr_arr(n->entries_arr, k)
                                                                              : tr_arr(n->values_arr, k);
            if (sel < 0 && !strcmp(tr_arr(n->values_arr, k), v)) sel = k;
        }
        int live = pinned_now(st) && !strncmp(n->key, "pref_theme_", 11);
        if (live) {
            snprintf(st->dlg_orig, sizeof st->dlg_orig, "%s", v);   /* original ?: standard ?: "skin" */
            if (!st->dlg_orig[0]) snprintf(st->dlg_orig, sizeof st->dlg_orig, "skin");
            dialog_choice_live(title_of(node), labels, len, sel, 1, choice_focus, choice_done, s);
        } else {
            dialog_choice(title_of(node), labels, len, sel, 0, choice_done, s);
        }
        break;
    }
    case SN_TEXT: {
        const PrefDef *d = n->pref >= 0 ? pref_def(n->pref) : NULL;
        int dt = gen_set_x[node].dialog_title;
        int layout_ = OSK_LETTERS | (d && (d->flags & PF_SECRET) ? DLG_TEXT_MASKED : 0);
        dialog_text(dt >= 0 ? tr(dt) : title_of(node), n->pref >= 0 ? pref_str(n->pref) : "", layout_, 0, text_done, s);
        break;
    }
    case SN_NUMBER: {
        char v[32];
        sm_value_label(node, v, sizeof v);
        const PrefDef *d = n->pref >= 0 ? pref_def(n->pref) : NULL;
        int standard = d && d->def ? atoi(d->def) : n->min;
        dialog_number_ex(title_of(node), atoi(v), n->min, n->max, n->step > 0 ? n->step : 1, standard, "%d",
                         number_done, s);
        break;
    }
    case SN_COLOR:
        sc_color_open(node, pinned_now(st));
        break;
    case SN_ACTION:
        sa_run(s, n->key);
        break;
    default:
        break;
    }
    st->dirty_layout = 1;
}

static void activate_row(Screen *s, St *st)
{
    if (st->focus < 0 || st->focus >= st->nrows) return;
    DRow *r = &st->rows[st->focus];
    switch (r->kind) {
    case DR_ENTRY: open_entry(s, st, r->node); break;
    case DR_HEADER:
        if (r->guide >= 0) dialog_info(title_of(r->node), guide_text(r->guide), NULL, NULL);
        break;
    case DR_GUIDE: dialog_info(tr(S_settings_guide), guide_text(r->node), NULL, NULL); break;
    case DR_RESET: dialog_ask(tr(S_settings_reset_page_ask), tr(S_settings_reset_page_text), tr(S_settings_reset_do),
                              reset_done, s);
        break;
    case DR_SKINS: sc_pick_skin(st->tile); break;
    default: break;
    }
}

/* ---------------------------------------------------------------- account */

/* SettingsActivity: the name shows only once the profile is loaded (AppState.userProfileLoaded), and OK asks to sign
 * out then; before that (signed out, or the profile not loaded yet) it opens the sign-in page */
static const char *account_name(void)
{
    const Account *a = acc_get();
    if (!a || !acc_profile_loaded()) return NULL;
    const char *n = a->display_name[0] ? a->display_name : a->login;
    return n[0] ? n : NULL;
}

/* On Android the home screen has always loaded the profile before the settings open (UserSession at start). The 0.6.x
 * home loads it only after a sign-in, so a signed-in start would show "Not signed in": load it here when it is
 * missing (a worker job of this screen's group; the row follows on EV_ACCOUNT / the next tick). */
static void profile_run(void *ud) { char e[160]; (void)ud; acc_load_profile(e, sizeof e); }
static void profile_done(void *ud, int dropped) { (void)ud; if (!dropped) app_dirty(); }

static void account_ok(void)
{
    nav_go(acc_profile_loaded() ? NAV_SIGNOUT : NAV_LOGIN, NULL);
}

/* ---------------------------------------------------------------- keys */

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }
static int ok_click(const KeyEv *k) { return (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK; }

static void rail_move(St *st, int to)
{
    int n = 1 + rail_entries();
    if (to < 0 || to >= n || to == st->rail_focus) return;
    st->rail_focus = to;
    if (to >= 1) select_entry(st, to - 1);
    rail_bring(st, 0);
    app_dirty();
}

static int key_rail(Screen *s, St *st, const KeyEv *k)
{
    (void)s;
    if (k->code == K_UP && arrow(k)) { rail_move(st, st->rail_focus - 1); return 1; }
    if (k->code == K_DOWN && arrow(k)) { rail_move(st, st->rail_focus + 1); return 1; }
    if (k->code == K_RIGHT) {
        if (info_of(st->sel) >= 0) {
            if (arrow(k)) enter_info(st);
            app_dirty();
            return 1;
        }
        if (top_page(st) < 0) return 1;
        if (k->act == KA_DOWN) enter_list_from_rail(st);
        app_dirty();
        return 1;
    }
    if (ok_click(k)) {
        if (st->rail_focus == 0) account_ok();
        else if (info_of(st->sel) >= 0) enter_info(st);   /* runCatching { right.requestFocus() } */
        app_dirty();
        return 1;
    }
    return 1;
}

/* Up/Down: the next focus stop. Compose's focus search prefers targets that overlap the source across the move
 * (the beam): the rows span the whole list, so from a row the (i) button of a header is a stop, but from a skin
 * tile (narrow, on the left) the search passes it and lands on the next row (ref 72: Down from the tiles = the first
 * colour row). */
static int next_focusable(St *st, int from, int dir)
{
    int from_tiles = from >= 0 && from < st->nrows && st->rows[from].kind == DR_SKINS;
    for (int i = from + dir; i >= 0 && i < st->nrows; i += dir) {
        if (!focusable(&st->rows[i])) continue;
        if (from_tiles && st->rows[i].kind == DR_HEADER) continue;
        return i;
    }
    return -1;
}

/* the tile nearest to x (screen px) among the tiles in view: where the focus enters the tiles row from (i) */
static int tile_near(St *st, float x)
{
    Geo g = geo(st);
    float row_x = g.list_x + LIST_PAD + dp(8), view = sc_tiles_view(g.list_w - 2 * LIST_PAD);
    float off = scroller_offset(&st->tiles_sc), best_d = 1e9f;
    int best = 0;
    for (int i = 0; i < sc_skin_count(); i++) {
        float tx = row_x + sc_tile_x(i) - off;
        if (tx + dp(132) <= row_x || tx >= row_x + view) continue;
        float d = fabsf(tx + dp(66) - x);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

static void list_focus(St *st, int i)
{
    if (i < 0 || i == st->focus) return;
    int from = st->focus;
    st->focus = i;
    st->tile = 0;
    if (st->rows[i].kind == DR_SKINS && from >= 0 && from < st->nrows) {
        Geo g = geo(st);
        float src = st->rows[from].kind == DR_HEADER ? g.list_x + g.list_w - LIST_PAD - dp(4) - dp(15)
                                                     : g.list_x + g.list_w / 2;
        st->tile = tile_near(st, src);
        scroller_focus(&st->tiles_sc, sc_tile_x(st->tile), dp(132), PIVOT_DEFAULT);
    }
    layout(st);
    bring_focus(st, 0);
    report_focus(st);
    app_dirty();
}

static void to_rail(St *st)
{
    st->in_list = 0;
    layout(st);
    app_dirty();
}

static int key_list(Screen *s, St *st, const KeyEv *k)
{
    DRow *r = st->focus >= 0 && st->focus < st->nrows ? &st->rows[st->focus] : NULL;
    if (k->code == K_UP && arrow(k)) { list_focus(st, next_focusable(st, st->focus, -1)); return 1; }
    if (k->code == K_DOWN && arrow(k)) { list_focus(st, next_focusable(st, st->focus, 1)); return 1; }
    if (k->code == K_LEFT && arrow(k)) {
        if (r && r->kind == DR_SKINS && st->tile > 0) {
            st->tile--;
            scroller_focus(&st->tiles_sc, sc_tile_x(st->tile), dp(132), PIVOT_DEFAULT);
            app_dirty();
            return 1;
        }
        if (k->act == KA_DOWN) to_rail(st);
        return 1;
    }
    if (k->code == K_RIGHT && arrow(k)) {
        if (r && r->kind == DR_SKINS && st->tile + 1 < sc_skin_count()) {
            st->tile++;
            scroller_focus(&st->tiles_sc, sc_tile_x(st->tile), dp(132), PIVOT_DEFAULT);
            app_dirty();
        }
        return 1;
    }
    if (ok_click(k)) { activate_row(s, st); app_dirty(); return 1; }
    return 1;
}

static int key_info(St *st, const KeyEv *k)
{
    if ((k->code == K_UP || k->code == K_DOWN) && arrow(k)) {
        int to = st->info_focus + (k->code == K_DOWN ? 1 : -1);
        if (to >= st->info_first && to < st->info_n) {
            st->info_focus = to;
            scroller_focus(&st->info_sc, st->info_y[to], st->info_h[to], PIVOT_DEFAULT);
            app_dirty();
        }
        return 1;
    }
    if (k->code == K_LEFT && k->act == KA_DOWN) { st->in_list = 0; st->info_focus = -1; app_dirty(); return 1; }
    /* About's card "Tour" */
    if (ok_click(k) && info_of(st->sel) == INFO_ABOUT && st->info_focus == 1) { tour_open(); return 1; }
    return 1;
}

static int ss_key(Screen *s, const KeyEv *k)
{
    St *st = s->st;
    if (st->dirty_layout) layout(st);
    if (k->code == K_BACK) {
        if (k->act != KA_DOWN) return 1;
        if (st->depth > 1 && info_of(st->sel) < 0) { go_up(st); app_dirty(); return 1; }
        nav_pop();
        return 1;
    }
    if (!st->in_list) return key_rail(s, st, k);
    if (info_of(st->sel) >= 0) return key_info(st, k);
    return key_list(s, st, k);
}

/* ---------------------------------------------------------------- lifecycle */

static void on_event(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data;
    St *st = ud;
    st->dirty_layout = 1;
    app_dirty();
}

static int listen_acc, listen_theme;

static void ss_enter(Screen *s, const void *arg)
{
    St *st = s->st;
    int n = sm_count() > 0 ? sm_count() : 1;
    st->snap_first = malloc(sizeof(int) * (size_t)n);
    st->snap_n = malloc(sizeof(int) * (size_t)n);
    st->pool = malloc(sizeof(int) * (size_t)n * 2);
    st->opened_from = malloc(sizeof(short) * (size_t)n);
    st->page_sc = calloc((size_t)n, sizeof(Scroller));
    st->page_sc_set = calloc((size_t)n, 1);
    if (!st->snap_first || !st->snap_n || !st->pool || !st->opened_from || !st->page_sc || !st->page_sc_set) abort();
    for (int i = 0; i < n; i++) st->opened_from[i] = -1;
    snap_reset(st);
    st->sel = -1;
    st->focus = -1;
    st->info_focus = -1;
    st->focus_key_node = -1;
    st->rows_page = -2;
    tween_set(&st->shrink, 0);
    select_entry(st, 0);                                       /* firstGroup.requestFocus(): "Home" */
    st->rail_focus = 1;
    the_screen = s;
    listen_acc = app_listen(EV_ACCOUNT, on_event, st);
    listen_theme = app_listen(EV_THEME, on_event, st);
    const NavArg *na = arg;
    if (na && na->key && na->key[0]) {
        int info = ip_by_id(na->key);
        if (info >= 0) {
            int g[MAX_RAIL], gn = groups(g, MAX_RAIL);
            select_entry(st, gn + info);
            st->rail_focus = 1 + gn + info;
        } else {
            /* NAV_SETTINGS_PAGE: open the page (its group first, then the pages below it) */
            int node = sm_find(na->key), chain[MAX_DEPTH], cn = 0;
            for (int p = node; p > 0 && cn < MAX_DEPTH; p = N(p)->parent) if (N(p)->kind == SN_SCREEN) chain[cn++] = p;
            int g[MAX_RAIL], gn = groups(g, MAX_RAIL);
            for (int k = 0; cn > 0 && k < gn; k++)
                if (g[k] == chain[cn - 1]) {
                    select_entry(st, k);
                    st->rail_focus = 1 + k;
                    for (int j = cn - 2; j >= 0; j--) open_page(st, chain[j]);
                    if (cn == 1) enter_list_from_rail(st);
                    break;
                }
        }
    }
    st->dirty_layout = 1;
    rail_bring(st, 1);
    if (acc_signed_in() && !acc_profile_loaded())
        jobs_submit(JP_BACKGROUND, s->gen, "settings_profile", profile_run, profile_done, NULL);
}

static void ss_leave(Screen *s)
{
    St *st = s->st;
    if (listen_acc) app_unlisten(listen_acc);
    if (listen_theme) app_unlisten(listen_theme);
    listen_acc = listen_theme = 0;
    free(st->snap_first); free(st->snap_n); free(st->pool); free(st->opened_from); free(st->page_sc);
    free(st->page_sc_set);
    if (the_screen == s) the_screen = NULL;
}

static void ss_resume(Screen *s)
{
    St *st = s->st;
    st->dirty_layout = 1;                                      /* onRestart: back from sign-in / sign-out */
    app_dirty();
}

static int ss_tick(Screen *s, Uint32 now)
{
    (void)now;
    St *st = s->st;
    int redraw = 0;
    int signed_in = acc_signed_in() * 2 + acc_profile_loaded();
    const char *name = account_name() ? account_name() : "";
    if (st->seen_prefs != prefs_version() || st->seen_theme != theme_gen() || st->seen_font != theme_font_gen() ||
        st->seen_sm != sm_version() || st->seen_lang != (int)tr_lang() || st->seen_signed != signed_in ||
        strcmp(st->seen_name, name)) {
        st->seen_prefs = prefs_version();
        st->seen_theme = theme_gen();
        st->seen_font = theme_font_gen();
        st->seen_sm = sm_version();
        st->seen_lang = (int)tr_lang();
        st->seen_signed = signed_in;
        snprintf(st->seen_name, sizeof st->seen_name, "%s", name);
        build_rows(st);
        st->dirty_layout = 1;
        redraw = 1;
    }
    int narrow = pinned_now(st) && st->in_list;
    if (narrow != st->shrink_to) {
        st->shrink_to = narrow;
        tween_to(&st->shrink, narrow ? 1.0f : 0.0f, 300, EASE_FAST_OUT_SLOW_IN);
        redraw = 1;
    }
    if (st->dirty_layout) {
        layout(st);
        if (st->in_list) bring_focus(st, 0);
        redraw = 1;
    }
    /* keep the rail index valid when the rail shrank (developer page switched off) */
    int n = 1 + rail_entries();
    if (st->rail_focus >= n) { st->rail_focus = n - 1; redraw = 1; }
    return redraw;
}

/* ---------------------------------------------------------------- drawing */

static void draw_rail(St *st, const Geo *g)
{
    TextStyle tt = ts_rail_title();
    if (!g->compact) text_draw(tr(S_pref_title_root_title), &tt, NULL, g->pad_s, dp(48), T.c.text);
    float top = g->rail_list_y;
    st->rail_sc.viewport = SCREEN_H - top;
    st->rail_sc.content = rail_content_h(st, g->compact);
    float off = scroller_offset(&st->rail_sc);
    gfx_push_clip(rectf(0, top, g->rail_w, SCREEN_H - top));
    TextStyle ls = st_font(13, FW_SEMIBOLD, 0.2f), ss = st_font(10, FW_MEDIUM, 0.2f), fl = st_font(14, FW_BOLD, 0.2f);
    int gl[MAX_RAIL], gn = groups(gl, MAX_RAIL);
    int total = 1 + gn + INFO__N;
    char sub[160];
    for (int idx = 0; idx < total; idx++) {
        float y, h;
        rail_item_geo(st, idx, &y, &h, g->compact);
        y += top - off;
        if (y > SCREEN_H || y + h < top) continue;
        int entry = idx - 1;
        int selected = entry >= 0 && entry == st->sel;
        int focused = !st->in_list && idx == st->rail_focus && !focus_covered();
        Rectf r = rectf(g->pad_s, y, g->item_w, h);
        /* mouse mode: the hovered entry is the lit one, like the list rows, so the rail and a hovered row are never
         * white at once; the hit rect also lets the pointer reach the rail */
        FocusId rid = fid(st, 10, idx);
        focus_hit_rect(rid, r, focused);
        focused = focus_lit(rid, focused);
        /* buttons B (O3): focused = ink fill; the open page while the list has the focus =
         * accentLight text with a short accent bar at the left, not a full accent fill that read as a second focus */
        Argb fg = focused ? T.c.background : selected ? T.c.accentLight : T.c.textMedium;
        /* O8: rows scrolled up under the title fade out by the position of their centre instead of a hard cut */
        float fade = off > 0.5f ? (y + h / 2 - top) / (h / 2 < dp(24) ? h / 2 : dp(24)) : 1;
        if (fade <= 0) continue;
        int faded = fade < 0.999f;
        if (faded) fade *= fade;  /* ease in: a row half under the title is nearly gone */
        if (faded) gfx_push_alpha(fade);
        if (focused) gfx_rrect(r, dp(8), T.c.ink);
        else if (selected) gfx_rrect(rectf(r.x, y + h / 2 - dp(10), dp(3), dp(20)), dp(1.5f), T.c.accentLight);
        IconId icon = IC_ic_baseline_info_24px;
        const char *title = "";
        int changed = 0;
        sub[0] = 0;
        if (idx == 0) {
            title = tr(S_settings_account);
            icon = IC_ic_baseline_person_24px;
            const char *nm = account_name();
            if (nm) TRF(sub, sizeof sub, S_settings_signed_in, TA_S(nm));
            else snprintf(sub, sizeof sub, "%s", tr(S_settings_not_signed_in));
        } else if (entry < gn) {
            title = title_of(gl[entry]);
            icon = N(gl[entry])->icon >= 0 ? N(gl[entry])->icon : IC_NONE;
            changed = sm_changed_count(gl[entry]) > 0;
        } else {
            /* the info pages get their own symbols: five identical "i" in the narrow rail could not be told apart
             *; existing icons only. Not the "i" for About either: the App group above already
             * wears it (Android's pref_app_info icon) */
            static const IconId INFO_IC[INFO__N] = {
                [INFO_ABOUT] = IC_home_star, [INFO_CHANGES] = IC_ic_clock_outline,
                [INFO_PRIVACY] = IC_save_vod, [INFO_LICENCES] = IC_vod_chapters,
                [INFO_IMPRINT] = IC_ic_baseline_language_24px,
            };
            title = ip_title(entry - gn);
            icon = INFO_IC[entry - gn];
        }
        float cx = r.x + dp(16);
        if (g->compact) {
            /* the 20 dp icon in a 16 dp slot (48 - 2 x 16): Compose coerces it to 16 x 20 dp, drawn 16 dp square */
            float isz = r.w - 2 * dp(16);
            if (isz > dp(20)) isz = dp(20);
            if (icon != IC_NONE) icon_draw(icon, cx, y + (h - isz) / 2, isz, fg);
            else {
                char first[8] = { 0 };
                int len = 1;
                while (title[len] && ((unsigned char)title[len] & 0xC0) == 0x80) len++;
                snprintf(first, sizeof first, "%.*s", len, title);
                text_draw(first, &fl, NULL, cx, y + (h - text_line_height(&fl)) / 2, fg);
            }
            if (faded) gfx_pop_alpha();
            continue;
        }
        /* "changed" is a dot after the title, not a "● " before it: the prefix moved those titles 32 px right and the
         * rail had two left edges */
        float dot = changed ? dp(14) : 0;
        TextBox tb = { r.w - 2 * dp(16) - dot, 1, TXT_LEFT };
        float lh = text_line_height(&ls), sh = sub[0] ? text_line_height(&ss) : 0;
        float ty = y + (h - lh - sh) / 2;
        text_draw(title, &ls, &tb, cx, ty, fg);
        if (changed) {
            float tw = text_measure(title, &ls, NULL).w;
            if (tw > tb.max_w) tw = tb.max_w;
            gfx_circle(cx + tw + dp(9), ty + lh / 2, dp(3.5f), fg);
        }
        tb.max_w = r.w - 2 * dp(16);
        if (sub[0]) text_draw(sub, &ss, &tb, cx, ty + lh, fg);
        if (faded) gfx_pop_alpha();
    }
    gfx_pop_clip();
}

static void draw_header(St *st, const DRow *r, Rectf box, int focused)
{
    TextStyle hs = ts_header();
    float cy = box.y + dp(10) + (r->h - dp(10)) / 2;
    text_draw(title_of(r->node), &hs, NULL, box.x + dp(12), cy - text_line_height(&hs) / 2, T.c.accentLight);
    if (r->guide < 0) return;
    float bx = box.x + box.w - dp(4) - dp(30), d = dp(30);
    focused = focused && !focus_covered();
    if (focused) gfx_circle(bx + d / 2, cy, d / 2, T.c.ink);
    icon_draw(IC_ic_baseline_info_24px, bx + (d - dp(18)) / 2, cy - dp(9), dp(18),
              focused ? T.c.background : T.c.accentLight);
    (void)st;
}

static void draw_guide_row(St *st, const DRow *r, Rectf box, int focused)
{
    Rectf rr = rectf(box.x, box.y, box.w, r->h);
    FocusLook f = focus_fx(fid(st, 3, r->node), FX_LIST, focused, 0);
    int lit = focus_lit(fid(st, 3, r->node), focused);          /* mouse mode: the hovered row */
    if (lit) gfx_rrect(rr, dp(8), T.c.ink);                     /* buttons B: white row, dark content (#644) */
    Argb c = lit ? T.c.background : T.c.textMedium;
    float cy = box.y + r->h / 2;
    icon_draw(IC_ic_baseline_info_24px, box.x + dp(16) + (dp(32) - dp(16)) / 2, cy - dp(8), dp(16), c);
    TextStyle gs = ts_guide();
    float tx = box.x + dp(16) + dp(32) + dp(8);
    TextBox tb = { box.x + box.w - dp(16) - tx, 1, TXT_LEFT };
    text_draw(guide_text(r->node), &gs, &tb, tx, cy - text_line_height(&gs) / 2, c);
    focus_ring(rr, rad(10), &f);
}

static void draw_reset_row(St *st, const DRow *r, Rectf box, int focused)
{
    Rectf rr = rectf(box.x, box.y, box.w, r->h);
    FocusLook f = focus_fx(fid(st, 4, 0), FX_LIST, focused, 0);
    int lit = focus_lit(fid(st, 4, 0), focused);
    if (lit) gfx_rrect(rr, dp(8), W_DANGER);                    /* resets the page: red */
    TextStyle a = ts_reset_t(), b = ts_reset_d();
    char d[160];
    TRF(d, sizeof d, S_settings_reset_page_count, TA_D(own_changes(st, top_page(st))));
    float lh = text_line_height(&a), dh = text_line_height(&b);
    float ty = box.y + (r->h - lh - dh) / 2;
    TextBox tb = { box.w - 2 * dp(16), 1, TXT_LEFT };
    text_draw(tr(S_settings_reset_page), &a, &tb, box.x + dp(16), ty, lit ? 0xFFFFFFFFu : W_DANGER);
    text_draw(d, &b, &tb, box.x + dp(16), ty + lh, lit ? 0xB3FFFFFFu : T.c.textMuted);
    focus_ring(rr, rad(10), &f);
}

static void draw_static_row(const DRow *r, Rectf box)
{
    TextStyle a = ts_static_t(), b = ts_static_d();
    char d[1024];
    sm_summary(r->node, d, sizeof d);
    float y = box.y + dp(10);
    y += st_block(title_of(r->node), &a, 0, box.w - dp(32), 0, box.x + dp(16), y, T.c.textMedium, 1);
    if (!blank(d)) st_block(d, &b, 0, box.w - dp(32), 0, box.x + dp(16), y, T.c.textMuted, 1);
}

/* width of a row's trailing content (widgets.c row_geo: switch, value capped at 170 dp, "● n" and chevron) */
static float trailing_w(const ListRow *lr)
{
    TextStyle vs = st_font(12, FW_MEDIUM, 0.1f), cs = st_font(10, FW_MEDIUM, 0.1f), ch = st_font(18, FW_MEDIUM, 0.1f);
    float w = 0;
    if (lr->toggle >= 0) w += dp(40) + dp(8);
    if (lr->value && *lr->value) {
        float vw = ceilf(text_measure(lr->value, &vs, NULL).w);
        w += (vw < dp(170) ? vw : dp(170)) + dp(8);
    }
    if (lr->changed_n > 0) {
        char b[24];
        snprintf(b, sizeof b, "\xE2\x97\x8F %d", lr->changed_n);
        w += ceilf(text_measure(b, &cs, NULL).w) + dp(8);
    }
    if (lr->chevron) w += ceilf(text_measure("\xE2\x80\xBA", &ch, NULL).w) + dp(8);
    return w;
}

#define DISABLED_TRAIL_ALPHA 0.4f

static void draw_entry(St *st, const DRow *r, Rectf box, int focused)
{
    ListRow lr;
    static RowText t;
    fill_row(r->node, &lr, &t);
    FocusId id = fid(st, 2, r->node);
    if (N(r->node)->kind == SN_COLOR) { w_color_row(id, &lr, t.own_hex, sc_token_color(N(r->node)->key), box, focused); return; }
    float tw = lr.disabled ? trailing_w(&lr) : 0;
    if (tw <= 0) { w_list_row(id, &lr, box, focused); return; }
    /* A disabled tv ListItem greys its trailing content too (ref 64: the switch and "Knapp" of the rows that depend on
     * "Live-Benachrichtigungen verwenden"); widgets.c greys only the texts (cr_P29.md 1). Until then: the trailing part
     * is drawn a second time under an alpha, the focus frame over it unchanged. */
    float split = box.x + box.w - dp(16) - tw + dp(4);
    gfx_push_clip(rectf(box.x - dp(8), box.y - dp(8), split - box.x + dp(8), r->h + dp(16)));
    w_list_row(id, &lr, box, focused);
    gfx_pop_clip();
    Rectf right = rectf(split, box.y - dp(8), box.x + box.w + dp(8) - split, r->h + dp(16));
    gfx_push_clip(right);
    if (focus_lit(id, focused)) {
        /* the row's dim focus fill (w_row_dim_fill, buttons B) is drawn again under the alpha below: top it up here so
         * both halves show the same fill, 1 - (1 - k)(1 - 0.4 a) = a */
        Argb fill = w_row_dim_fill();
        float a = ARGB_A(fill) / 255.0f, k = (a - DISABLED_TRAIL_ALPHA * a) / (1 - DISABLED_TRAIL_ALPHA * a);
        gfx_rrect(rectf(box.x, box.y, box.w, r->h), dp(8), argb_fade(fill | 0xFF000000u, k));
    }
    gfx_push_alpha(DISABLED_TRAIL_ALPHA);
    w_list_row(id, &lr, box, focused);
    gfx_pop_alpha();
    gfx_pop_clip();
}

static void draw_list(St *st, const Geo *g)
{
    int page = top_page(st);
    if (page < 0) return;
    /* Android's LazyColumn has no height modifier: the panel wraps its rows and ends below the last one */
    float ph = SCREEN_H - g->panel_y;
    if (st->content_h > 0 && st->content_h < ph) ph = st->content_h;
    Rectf panel = rectf(g->list_x, g->panel_y, g->list_w, ph);
    gfx_rrect(panel, rad(12), T.c.surface);
    Scroller *sc = &st->page_sc[page];
    float off = scroller_offset(sc);
    gfx_push_clip(panel);
    float w = g->list_w - 2 * LIST_PAD, x = g->list_x + LIST_PAD;
    for (int i = 0; i < st->nrows; i++) {
        const DRow *r = &st->rows[i];
        float y = g->panel_y + r->y - off;
        if (y > SCREEN_H || y + r->h < g->panel_y) continue;
        int focused = st->in_list && i == st->focus;
        Rectf box = rectf(x, y, w, r->h);
        switch (r->kind) {
        case DR_HEADER: draw_header(st, r, box, focused); break;
        case DR_GUIDE: draw_guide_row(st, r, box, focused); break;
        case DR_ENTRY: draw_entry(st, r, box, focused); break;
        case DR_STATIC: draw_static_row(r, box); break;
        case DR_SKINS:
            st->tiles_sc.viewport = sc_tiles_view(w);
            sc_skin_row_draw(r->node, box, focused ? st->tile : -1, &st->tiles_sc);
            break;
        case DR_RESET: draw_reset_row(st, r, box, focused); break;
        }
    }
    gfx_pop_clip();
}

static void draw_breadcrumb(St *st, const Geo *g)
{
    TextStyle bt = ts_breadcrumb();
    char bc[512];
    size_t o = 0;
    bc[0] = 0;
    int info = info_of(st->sel);
    if (info >= 0) snprintf(bc, sizeof bc, "%s", ip_title(info));
    else
        for (int i = 0; i < st->depth && o + 1 < sizeof bc; i++)
            o += (size_t)snprintf(bc + o, sizeof bc - o, "%s%s", i ? "  \xE2\x80\xBA  " : "", title_of(st->path[i]));
    float maxw = SCREEN_W - dp(60) - g->col_x;
    if (g->pinned) maxw = SCREEN_W - g->col_x;               /* the unbounded block: the title runs to the edge */
    TextBox tb = { maxw, 1, TXT_LEFT };
    text_draw(bc, &bt, &tb, g->col_x, g->bc_y, T.c.text);
}

static void ss_draw(Screen *s)
{
    St *st = s->st;
    Geo g = geo(st);
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    draw_rail(st, &g);
    draw_breadcrumb(st, &g);
    int info = info_of(st->sel);
    if (info >= 0) {
        ip_draw(info, g.col_x, g.panel_y, SCREEN_W - dp(60) - g.col_x, SCREEN_H - g.panel_y,
                scroller_offset(&st->info_sc), st->in_list ? st->info_focus : -1);
        return;
    }
    draw_list(st, &g);
    /* the preview belongs to the narrow rail: beside the wide one it ran 300 px off the right edge (ref 62,
     *). It fades in with the shrink and slides in with the list; nothing drawn while wide. */
    float pa = g.shrink * g.shrink;
    if (g.pinned && pa > 0.01f) {
        if (pa < 0.99f) gfx_push_alpha(pa);
        int page = top_page(st);
        int pv = preview_node(st, page);
        const char *key = st->focus_key_node >= 0 ? N(st->focus_key_node)->key : NULL;
        int scene = sp_scene_for(key, sp_page_scene(N(page)->key));
        sp_draw(scene, pv >= 0 ? title_of(pv) : tr(S_theme_preview), g.preview_x, g.panel_y);
        if (pa < 0.99f) gfx_pop_alpha();
    }
}

/* TRANS_FADE: the kernel's 160 ms page fade (scr.c) */
const ScreenDef settings_def = {
    "settings", sizeof(St), SCR_OPAQUE | SCR_OK_ON_DOWN, TRANS_FADE, TRANS_FADE,
    ss_enter, ss_leave, NULL, ss_resume, ss_key, NULL, ss_tick, ss_draw, NULL, NULL
};
REGISTER_SCREEN(settings_def);

/* ---------------------------------------------------------------- routes */

static void open_settings(const char *key)
{
    Screen *f = nav_find(&settings_def);
    if (f) nav_close(f);
    NavArg a;
    memset(&a, 0, sizeof a);
    a.key = key;
    nav_push(&settings_def, &a);
}

/* the "Settings" button of the home navigation (HomeActivity starts SettingsActivity) */
REGISTER_ROUTE(NAV_SETTINGS, settings_route, 10);
void settings_route(const struct NavArg *a)
{
    (void)a;
    Screen *f = nav_find(&settings_def);
    if (f && nav_top() == f) return;
    open_settings(NULL);
}

/* a settings page by key (deep links, the companion, testdrive) */
REGISTER_ROUTE(NAV_SETTINGS_PAGE, settings_page_route, 10);
void settings_page_route(const struct NavArg *a) { open_settings(a ? a->key : NULL); }

/* an info page by id ("about", "changes", "privacy", "licences") */
REGISTER_ROUTE(NAV_INFO_PAGE, settings_info_route, 10);
void settings_info_route(const struct NavArg *a) { open_settings(a && a->key ? a->key : "about"); }

/* ---------------------------------------------------------------- testdrive state */

int ss_state(char *out, size_t n)
{
    if (!the_screen) { snprintf(out, n, "closed"); return 0; }
    St *st = the_screen->st;
    const char *page = top_page(st) >= 0 ? N(top_page(st))->key : "";
    const char *focus = "";
    char ft[96] = "";
    if (st->in_list && info_of(st->sel) < 0 && st->focus >= 0 && st->focus < st->nrows) {
        const DRow *r = &st->rows[st->focus];
        if (r->kind == DR_RESET) focus = "reset";
        else if (r->kind == DR_HEADER) { snprintf(ft, sizeof ft, "info:%s", N(r->node)->key); focus = ft; }
        else if (r->kind == DR_SKINS) { snprintf(ft, sizeof ft, "skin:%d", st->tile); focus = ft; }
        else focus = N(r->node)->key && N(r->node)->key[0] ? N(r->node)->key : title_of(r->node);
    } else if (st->in_list) {
        snprintf(ft, sizeof ft, "card:%d", st->info_focus);
        focus = ft;
    }
    snprintf(out, n, "sel=%d rail=%d list=%d depth=%d page=%s focus=%s shrink=%.2f", st->sel, st->rail_focus,
             st->in_list, st->depth, page && page[0] ? page : "-", focus[0] ? focus : "-",
             (double)tween_value(&st->shrink));
    return 1;
}

#ifdef SHRUG_DESKTOP
/* testdrive: put the list focus on the row with that key ("reset" = the reset row), as an aim does */
int ss_focus_key(const char *key)
{
    if (!the_screen || !key) return 1;
    St *st = the_screen->st;
    for (int i = 0; i < st->nrows; i++) {
        const DRow *r = &st->rows[i];
        int hit = !strcmp(key, "reset") ? r->kind == DR_RESET
                : r->node >= 0 && focusable(r) && N(r->node)->key && !strcmp(N(r->node)->key, key);
        if (!hit) continue;
        st->in_list = 1;
        st->focus = i;
        st->tile = 0;
        layout(st);
        bring_focus(st, 0);
        report_focus(st);
        app_dirty();
        return 0;
    }
    return 1;
}
#endif
