/*
 * Widget gallery of P10 (PC build only; testdrive "gallery widgets <page>"). Pages 0-4 put the widgets of a
 * reference shot of the Android app at the positions measured in that shot (ref/shots, 1920 x 1080), so
 * tools/shotcmp.py compares them through the region files of tests/regions/P10; run them with "lang de" like the shots.
 *   0  ref 27: the category header buttons (Follow focused, All languages selected, Clips) and the card LIVE badges
 *   1  ref 05: the hero buttons (primary with the play icon, two plain ones) and the hero LIVE badge
 *   2  ref 59: settings rows on the list panel (switch off/on, list value, page rows with icon, "● 1" and "›")
 *   3  the list to pick from (picklist.h): a long one that scrolls (Deutsch checked and focused), one over the video
 *      with icons and a disabled entry, a short one without a title
 *   4  ref 52: the statistics chips (selected and focused week tab, plain tabs, view chip, delete chip)
 *   5  everything else, no reference: button kinds and states, status notes, pills, progress, switches, swatches,
 *      colour dots, round buttons, row variants (focused description, disabled, check, colour row), QR codes.
 *      Left/Right/Up/Down walk the focus over its focusable widgets, OK presses.
 *   6  ref 22 (the same card overlays as ref 06): LIVE badges and viewer / uptime pills of four search cards
 * Every visible text comes from tr(); the only literals are the QR payloads (data, never shown as text).
 */
#include "app.h"
#include "gfx.h"
#include "icons_ids.h"
#include "keys.h"
#include "log.h"
#include "picklist.h"
#include "reg.h"
#include "scale.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <math.h>
#include <string.h>

#define N_FOCUS5 22

/* widgets.c functions whose declarations are requested for widgets.h (cr_P10.md 2) */
float w_status_note_ex(FocusId retry_id, NoteKind kind, const char *empty_text, const char *error_text, int has_retry,
                       Rectf box, int retry_focused, int retry_pressed);
float w_list_row_height(const ListRow *r, float w, int focused);
float w_color_row(FocusId id, const ListRow *r, const char *own_hex, Argb current, Rectf box, int focused);
void  w_qr_ex(const char *text, float x, float y, float size_px, int bitmap_px, int margin);

typedef struct {
    int page, focus, pressed;
    PickState pick[3];
} WGallery;

static int row_mismatch;          /* w_list_row_height disagreed with w_list_row (widgets_check fails) */

/* ---- page 0: ref 27, category header (CategoryActivity.kt L163-L185) ---- */
static void page_category(WGallery *st)
{
    /* Column(padding start 80 dp, top 36 dp); box art 54 dp + 16 dp gap; title 24 sp ExtraBold, 4 dp, row padding top
     * 6 dp, buttons 8 dp apart. Each button starts where the shot has it (299, 473, 742; Follow measured from its
     * ring at scale 1.06), so a text-width difference of one button does not shift the next (docs/arch/P10.md). */
    static const float bx[3] = { 299, 473, 742 };
    float y = 150;
    int f = st->focus < 0 ? 0 : st->focus % 3;
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.icon = IC_NONE;
    for (int i = 0; i < 3; i++) {
        b.label = tr(i == 0 ? S_category_follow : i == 1 ? S_category_all_languages : S_category_clips);
        b.kind = i == 1 ? BTN_SELECTED : BTN_PLAIN;
        w_button(fid(st, 0, i), &b, bx[i], y, f == i, f == i && st->pressed);
    }
    /* grid cards: 5 columns from x 160, pitch 338.5 px, rows at y 282 and 544; badge 6 dp inside the card */
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 5; c++) {
            float cx = 160 + c * 338.5f, cy = r == 0 ? 282 : 544;
            gfx_rrect(rectf(cx, cy, 300, 169), rad(RAD_M), T.c.placeholder);
            w_live_badge(cx + dp(6), cy + dp(6), 0);
        }
}

/* ---- page 1: ref 05, hero buttons (HomeScreen.kt L314-L320) ---- */
static void page_hero(WGallery *st)
{
    w_live_badge(160, 72, 0);
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    float x = 160, y = 267;
    b.label = tr(S_home_watch);
    b.icon = IC_home_play;
    b.kind = BTN_PRIMARY;
    b.bold = 1;
    x += w_button(fid(st, 1, 0), &b, x, y, st->focus == 0, 0) + dp(8);
    memset(&b, 0, sizeof b);
    b.icon = IC_NONE;
    b.label = tr(S_home_to_channel);
    x += w_button(fid(st, 1, 1), &b, x, y, st->focus == 1, 0) + dp(8);
    b.label = tr(S_home_multiview);
    w_button(fid(st, 1, 2), &b, x, y, st->focus == 2, 0);
}

/* ---- page 2: ref 59, settings rows (preview page: list panel x 668, rows 728 px wide from x 684, 2 dp apart). Rows
 * 1-3 start at y 233, rows 4-6 at 713 (below the "Startseite" category header, not a P10 widget); a focused row that
 * grows pushes the rows below it down, as the LazyColumn does. ---- */
static void page_rows(WGallery *st)
{
    gfx_rrect(rectf(668, 163, 760, 1000), rad(16), T.c.surface);
    ListRow rows[6];
    memset(rows, 0, sizeof rows);
    for (int i = 0; i < 6; i++) { rows[i].icon = IC_NONE; rows[i].toggle = -1; }
    rows[0].title = tr(S_settings_pref_start_last_channel);
    rows[0].desc = tr(S_settings_pref_start_last_channel_summary);
    rows[0].toggle = 0;
    rows[1].title = tr(S_settings_pref_splash_style);
    rows[1].desc = tr(S_settings_pref_splash_style_summary);
    rows[1].value = tr_arr(A_display_splash_style, 0);
    rows[2].title = tr(S_settings_pref_splash_greeting);
    rows[2].desc = tr(S_settings_pref_splash_greeting_summary);
    rows[2].toggle = 1;
    rows[3].icon = IC_ic_row_visibility;
    rows[3].title = tr(S_pref_title_row_visibility);
    rows[3].chevron = 1;
    rows[3].changed_n = 1;
    rows[4].title = tr(S_settings_vods_seen);
    rows[4].desc = tr(S_settings_vods_seen_summary);
    rows[4].value = tr_arr(A_display_clips_seen, 1);
    rows[5].icon = IC_ic_row_visibility;
    rows[5].title = tr(S_settings_clips_screen);
    rows[5].desc = tr(S_settings_clips_screen_summary);
    rows[5].chevron = 1;
    rows[5].changed_n = 1;
    float y = 233;
    for (int i = 0; i < 6; i++) {
        if (i == 3) y = 713 + (y - (233 + 3 * 132));
        float h = w_list_row_height(&rows[i], 728, st->focus == i);
        float used = w_list_row(fid(st, 2, i), &rows[i], rectf(684, y, 728, 0), st->focus == i);
        if (used != h) { row_mismatch++; LOGW("widgets", "row %d height %.1f, predicted %.1f", i, (double)used, (double)h); }
        y += used + dp(2);
    }
}

/* ---- page 3: the list to pick from (picklist.h) ---- */
static void page_list(WGallery *st)
{
    static const IconId icons[4] = { IC_home_heart, IC_home_search, IC_ic_baseline_chat_24px, IC_NONE };
    static const unsigned char off[4] = { 0, 1, 0, 0 };
    const char *names[32];
    int n = tr_arr_len(A_app_language_names);
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) names[i] = tr_arr(A_app_language_names, i);
    PickList p;
    memset(&p, 0, sizeof p);
    p.title = tr(S_pref_title_app_language);
    p.labels = names;
    p.n = n;
    p.selected = 2;
    p.focus = st->focus;
    p.scope = &st->pick[0];
    p.w = picklist_w(&p, dp(420), dp(640));
    picklist_draw(&p, &st->pick[0], 100, 100);
    p.icons = icons;
    p.disabled = off;
    p.n = 4;
    p.focus = st->focus < 4 ? st->focus : 3;
    p.video = 1;
    p.scope = &st->pick[1];
    p.w = picklist_w(&p, dp(240), dp(420));
    picklist_draw(&p, &st->pick[1], 1040, 100);
    p.title = NULL;
    p.icons = NULL;
    p.disabled = NULL;
    p.n = 3;
    p.focus = st->focus < 3 ? st->focus : 2;
    p.video = 0;
    p.edge = 1;
    p.scope = &st->pick[2];
    p.w = picklist_w(&p, dp(240), dp(420));
    picklist_draw(&p, &st->pick[2], 1040, 700);
}

/* ---- page 4: ref 52, statistics header chips (StatsActivity.kt: right-aligned at x 1824, 6 dp apart) and the delete
 * chip ---- */
static void page_stats(WGallery *st)
{
    char view[96];
    TRF(view, sizeof view, S_stats_style_button, TA_S(tr(S_stats_style_arcade)));
    const char *lab[5] = { tr(S_stats_tab_week), tr(S_stats_tab_30_days), tr(S_stats_tab_year), tr(S_stats_tab_month), view };
    /* each chip where the shot has it (the week tab from its ring at scale 1.06), see page 0 */
    static const float cx[5] = { 757, 981, 1215, 1420, 1554 };
    int f = st->focus < 0 ? 0 : st->focus;
    for (int i = 0; i < 5; i++) w_chip(fid(st, 4, i), lab[i], i == 0, cx[i], 52, i == f);
    w_chip(fid(st, 4, 9), tr(S_stats_delete), 0, 96, 964, f == 9);
}

/* ---- page 6: ref 22 (and 06), the LIVE badge and the two pills of a WideCard (Widgets.kt L144-L172) on the cards 2-5
 * of the search's live row: cards 320 x 180 px from y 218, x 508 + n * 348; badge 6 dp inside the top-left corner,
 * pills 6 dp inside the bottom-left one, 4 dp apart (Row spacedBy, aligned BottomStart). The card picture is a
 * placeholder, so only the opaque badges are shot regions; the pills are checked by their text positions. ---- */
static void page_cards(WGallery *st)
{
    (void)st;
    static const char *const pill[4][2] = { { "8.665", "3:58 h" }, { "7.970", "2:56 h" }, { "1.021", "6:06 h" },
                                            { "439", "43:29 h" } };
    for (int i = 0; i < 4; i++) {
        float cx = 508 + i * 348.0f, cy = 218, ch = 180;
        gfx_rrect(rectf(cx, cy, 320, ch), rad(RAD_M), T.c.placeholder);
        w_live_badge(cx + dp(6), cy + dp(6), 0);
        /* bottom-aligned: the pill's own height decides its top */
        TextStyle ts = text_style(FS_LABEL, FW_SEMIBOLD);
        float ph = text_line_height(&ts) + dp(4), px = cx + dp(6), py = cy + ch - dp(6) - ph;
        px += w_pill(pill[i][0], IC_NONE, px, py) + dp(4);
        w_pill(pill[i][1], IC_NONE, px, py);
    }
}

/* ---- page 5: everything else ---- */
static void page_misc(WGallery *st)
{
    int f = st->focus, k = 0;
#define FOC() (f == k++)
    /* buttons: the six kinds, then disabled and two chips; focus 0..8 */
    static const BtnKind kinds[] = { BTN_PLAIN, BTN_SELECTED, BTN_PRIMARY, BTN_GLASS, BTN_WHITE, BTN_DIALOG };
    float x = 60, y = 30;
    for (int i = 0; i < COUNT_OF(kinds); i++) {
        ButtonSpec b;
        memset(&b, 0, sizeof b);
        b.label = tr(S_category_clips);
        b.icon = i == 2 ? IC_home_play : IC_NONE;
        b.kind = kinds[i];
        b.bold = i == 2;
        int fo = FOC();
        x += w_button(fid(st, 5, i), &b, x, y, fo, fo && st->pressed) + dp(10);
    }
    {
        ButtonSpec b;
        memset(&b, 0, sizeof b);
        b.label = tr(S_category_clips);
        b.icon = IC_NONE;
        b.disabled = 1;
        x = 60;
        y = 130;
        int fo = FOC();
        x += w_button(fid(st, 5, 6), &b, x, y, fo, 0) + dp(10);
        x += w_chip(fid(st, 5, 7), tr(S_stats_tab_week), 1, x, y, FOC()) + dp(10);
        w_chip(fid(st, 5, 8), tr(S_stats_tab_month), 0, x, y, FOC());
    }
    /* status notes: loading, empty, error with "Try again" (focus 9) wrapped at 700 px */
    y = 240;
    float h0 = w_status_note(fid(st, 5, 20), NOTE_LOADING, NULL, 60, y, 0);
    w_status_note(fid(st, 5, 21), NOTE_EMPTY, tr(S_category_empty), 60, y + h0 + dp(10), 0);
    w_status_note_ex(fid(st, 5, 22), NOTE_ERROR, NULL, NULL, 1, rectf(60, y + 2 * (h0 + dp(10)), 700, 0), FOC(), 0);
    /* badges, pills (an empty one draws nothing), a card with progress */
    y = 560;
    float bx = 60;
    bx += w_live_badge(bx, y, 0) + dp(8);
    bx += w_live_badge(bx, y, 1) + dp(8);
    bx += w_pill("17.693", IC_NONE, bx, y) + dp(4);
    bx += w_pill("3:51 h", IC_NONE, bx, y) + dp(4);
    w_pill("", IC_NONE, bx, y);
    gfx_rrect(rectf(60, 610, 320, 180), rad(10), T.c.placeholder);
    w_progress(rectf(60, 784, 320, dp(3)), 0.37f, glass(0.25f), T.c.accent);
    /* switches off / on / on + disabled, colour dots */
    w_switch(420, 610, 0, 0, 0);
    w_switch(520, 610, 1, 0, 0);
    w_switch(620, 610, 1, 0, 1);
    w_color_dot(760, 634, dp(11), T.c.accent);
    w_color_dot(820, 634, dp(13), 0xFFFFC34D);
    /* picker swatches 62 x 38 dp, two selected (one dark, one light: the check in onColor); focus 10..15 */
    static const Argb sw[6] = { 0xFF9147FF, 0xFFE91916, 0xFF00B5AD, 0xFFFFC34D, 0xFFFFFFFF, 0xFF111111 };
    for (int i = 0; i < 6; i++) {
        int fo = FOC();
        w_swatch(fid(st, 5, 30 + i), sw[i], 420 + (i % 3) * dp(70), 700 + (i / 3) * dp(48), dp(62), i == 1 || i == 4, fo);
    }
    /* QR codes: the companion size (512 px bitmap, margin 1) and the login one (150 dp bitmap, margin 4) */
    w_qr("http://192.168.0.2:8765/?pair=123456", 60, 880, dp(100));
    w_qr_ex("https://www.twitch.tv/activate", 300, 880, dp(100), dp(150), 4);
    /* round buttons over a video-coloured panel: compact 40 dp and full 44 dp; plain, highlighted, disabled */
    static const IconId ri[4] = { IC_exo_icon_play, IC_ic_baseline_chat_24px, IC_ic_more, IC_ic_baseline_high_quality_24px };
    gfx_fill(rectf(1000, 20, 880, 230), 0xFF202833);
    for (int i = 0; i < 4; i++) {
        w_round_button(fid(st, 5, 40 + i), ri[i], 1040 + i * dp(50), 40, dp(40), i == 1, 0, i == 3);
        w_round_button(fid(st, 5, 50 + i), ri[i], 1040 + i * dp(50), 140, dp(44), i == 2, 0, i == 0);
    }
    /* rows (focus 16..21): long description, disabled, check, colour row, choice rows */
    gfx_rrect(rectf(980, 270, 900, 800), rad(16), T.c.surface);
    ListRow r;
    memset(&r, 0, sizeof r);
    r.icon = IC_NONE;
    r.title = tr(S_settings_pref_splash_style);
    r.desc = tr(S_settings_pref_splash_style_summary);
    r.toggle = -1;
    r.value = tr_arr(A_display_splash_style, 0);
    float ry = 286;
    ry += w_list_row(fid(st, 5, 60), &r, rectf(996, ry, 868, 0), FOC()) + dp(2);
    r.disabled = 1;
    r.toggle = 1;
    r.value = NULL;
    ry += w_list_row(fid(st, 5, 61), &r, rectf(996, ry, 868, 0), FOC()) + dp(2);
    memset(&r, 0, sizeof r);
    r.icon = IC_NONE;
    r.title = tr_arr(A_display_splash_style, 1);
    r.toggle = -1;
    r.selected = 1;
    ry += w_list_row(fid(st, 5, 62), &r, rectf(996, ry, 868, 0), FOC()) + dp(2);
    memset(&r, 0, sizeof r);
    r.icon = IC_NONE;
    r.title = tr(S_theme_focus);
    r.desc = tr(S_theme_focus_summary);
    r.toggle = -1;
    int own = f == k;             /* focused: an own colour is set */
    ry += w_color_row(fid(st, 5, 63), &r, own ? "#9147FF" : NULL, T.c.accent, rectf(996, ry, 868, 0), FOC()) + dp(2);
    pick_row(fid(st, 5, 64), tr_arr(A_display_splash_style, 0), IC_NONE, 1, 0, rectf(996, ry, 868, dp(48)), FOC(), 0);
    ry += dp(50);
    pick_row(fid(st, 5, 65), tr_arr(A_display_splash_style, 2), IC_NONE, 0, 0, rectf(996, ry, 868, dp(48)), FOC(), 0);
#undef FOC
    (void)k;
}

static int focus_count(int page)
{
    switch (page) {
    case 0: case 1: return 3;
    case 2: return 6;
    case 3: return tr_arr_len(A_app_language_names);
    case 4: return 10;
    case 6: return 0;
    default: return N_FOCUS5;
    }
}

static void wg_enter(Screen *s, const void *arg)
{
    WGallery *st = s->st;
    st->page = arg ? *(const int *)arg : 0;
    st->focus = st->page == 1 || st->page == 2 ? -1 : st->page == 3 ? 2 : 0;
}

static int wg_key(Screen *s, const KeyEv *k)
{
    WGallery *st = s->st;
    if (k->code == K_BACK && k->act == KA_DOWN) { nav_pop(); return 1; }
    if (k->code == K_OK) {
        int p = k->act == KA_DOWN || k->act == KA_REPEAT || k->act == KA_LONG;
        if (p != st->pressed) { st->pressed = p; app_dirty(); }
        return 1;
    }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    int n = focus_count(st->page), d = 0;
    if (k->code == K_RIGHT || k->code == K_DOWN) d = 1;
    if (k->code == K_LEFT || k->code == K_UP) d = -1;
    if (d) {
        int nf = st->focus + d;
        if (nf < -1) nf = -1;
        if (nf >= n) nf = n - 1;
        if (nf != st->focus) { st->focus = nf; app_dirty(); }
    }
    return 1;
}

static void wg_draw(Screen *s)
{
    WGallery *st = s->st;
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    switch (st->page) {
    case 0: page_category(st); break;
    case 1: page_hero(st); break;
    case 2: page_rows(st); break;
    case 3: page_list(st); break;
    case 4: page_stats(st); break;
    case 6: page_cards(st); break;
    default: page_misc(st); break;
    }
}

const ScreenDef widgets_gallery_def = {
    "gallery_widgets", sizeof(WGallery), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    wg_enter, NULL, NULL, NULL, wg_key, NULL, NULL, wg_draw, NULL, NULL
};
REGISTER_SCREEN(widgets_gallery_def);

REGISTER_GALLERY("widgets", gallery_widgets);
void gallery_widgets(int page)
{
    nav_push(&widgets_gallery_def, &page);
}

/* testdrive "widgets_check": the spec numbers of docs/arch/P10.md that need no frame (sizes from the layout functions).
 * Fails with the number of mismatches; each is logged. */
static int check(const char *what, float got, float want, int *bad)
{
    if (fabsf(got - want) > 0.01f) {
        LOGW("widgets", "check %s: %.2f, expected %.2f", what, (double)got, (double)want);
        (*bad)++;
    }
    return 0;
}

REGISTER_TD("widgets_check", td_widgets_check);
int td_widgets_check(const char *args)
{
    (void)args;
    int bad = 0;
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.icon = IC_NONE;
    /* tv-material Button minimum 58 x 40 dp: an empty pill */
    b.label = "";
    check("button min width", w_button_width(&b), dp(58), &bad);
    /* label + 2 x 16 dp; chip: + 2 x 12 dp */
    b.label = tr(S_category_all_languages);
    TextStyle ls = text_style(14, FW_MEDIUM);
    ls.tracking = 0.1f * 2 * T.s.textScale;
    check("button width", w_button_width(&b), ceilf(text_measure(b.label, &ls, NULL).w) + dp(32), &bad);
    b.sp = 12;
    b.pad_h_dp = 12;
    b.pad_v_dp = 5;
    ls.sp = 12;
    ls.tracking = 0.1f * 2 * T.s.textScale;
    check("chip width", w_button_width(&b), ceilf(text_measure(b.label, &ls, NULL).w) + dp(24), &bad);
    /* icon 14 dp + 6 dp before the label */
    b.icon = IC_home_play;
    check("chip width with icon", w_button_width(&b), ceilf(text_measure(b.label, &ls, NULL).w) + dp(24 + 14 + 6), &bad);
    /* ListItem minimum heights: 48 dp, 56 dp with a leading icon, 64 dp with a description */
    ListRow r;
    memset(&r, 0, sizeof r);
    r.icon = IC_NONE;
    r.toggle = -1;
    r.title = tr(S_category_clips);
    check("row one line", w_list_row_height(&r, 728, 0), dp(48), &bad);
    r.icon = IC_ic_row_visibility;
    check("row with icon", w_list_row_height(&r, 728, 0), dp(56), &bad);
    r.desc = tr(S_settings_clips_screen_summary);
    check("row with description", w_list_row_height(&r, 728, 0), dp(64), &bad);
    /* a focused row shows its description on up to 8 lines, 16 sp apart: title + natural line + (n - 1) x 32 px +
     * 2 x 12 dp padding; the text column is the row minus 2 x 16 dp */
    r.icon = IC_NONE;
    r.desc = tr(S_settings_pref_start_last_channel_summary);
    TextStyle ts = text_style(13, FW_SEMIBOLD), ds = text_style(FS_NOTE, FW_REGULAR);
    ts.tracking = ds.tracking = 0.2f * 2 * T.s.textScale;
    TextBox db = { 728 - dp(32), 8, TXT_LEFT };
    int n = text_measure(r.desc, &ds, &db).lines;
    if (n < 2) { LOGW("widgets", "check: the description should wrap, %d line", n); bad++; }
    float want = text_line_height(&ts) + text_line_height(&ds) + (n - 1) * 16 * 2 * T.s.textScale + dp(24);
    check("focused row, 8 description lines", w_list_row_height(&r, 728, 1), want, &bad);
    if (row_mismatch) { LOGW("widgets", "%d drawn rows disagreed with w_list_row_height", row_mismatch); bad += row_mismatch; }
    return bad;
}
