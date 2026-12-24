/*
 * Basic widgets (widgets.h) with the Android geometry. Sources, read in the Android app and in tv-material 1.1.0
 * (javap of the Gradle cache jar, 2026-12-01):
 *  - ShrugButton / ShrugChip (components/ShrugButton.kt) for the geometry; the look is the author's "buttons B"
 * instead of Android's: unfocused dark glass with a 1.5 dp edge and text-coloured content
 *    for every kind (primary too: it stands out by its icon, bold label and 150 dp minimum width), selected =
 *    accentLight text, focused and pressed ink + background at 1.10 with a soft baked shadow, no frame and no
 *    accent ring; BTN_DANGER has a red edge and a red focused fill.
 *    tv-material Button: BaseButtonDefaults.MinWidth 58 dp, MinHeight 40 dp (bipush 58/40), ContentPadding 16 x 10 dp,
 *    content Row centred, label style labelLarge (14 sp, letter spacing 0.1 sp, Medium -> Regular with Inter).
 *    ShrugChip: padding 12 x 5 dp, 12 sp, Bold when selected.
 *  - glassButton / whiteButton (Widgets.kt L55-L65) and the plain tv-material Buttons of the settings dialogs: library
 *    scale 1.1 without a frame (focus.h FX_LIB_BUTTON).
 *  - StatusNote (components/StatusNote.kt): a start-aligned Column, gap 10 dp; text 13 sp (text for ERROR, textMuted
 *    otherwise); "Try again" = a plain ShrugButton with 12 sp text.
 *  - LiveBadge (Widgets.kt L67-L72): 8 sp Bold white on live, r 4 dp, padding 6 x 2 dp; the player's grey one uses
 *    #5C5C66 (PlayerStreamInfo.kt L133). Card pills (Widgets.kt L165-L172): 8 sp SemiBold white on #A6000000, r 3 dp,
 *    padding 5 x 2 dp.
 *  - Settings rows (settings/SettingsScreen.kt EntryRow): tv-material ListItem: ContentPadding 16 x 12 dp, no leading
 *    slot (the icon is left out so mixed lists share one text start), TrailingContentStartPadding
 *    8 dp, min height 48 dp,
 *    56 dp with a leading icon, 64 dp with supporting text (ListItemDefaults <clinit>, listItemMinHeight); headline
 *    titleMedium, supporting bodySmall, trailing labelLarge (tv-material TypeScaleTokens: letter spacing 0.2, 0.2 and
 *    0.1 sp, not Material 3's 0.15 / 0.4); fill shape 8 dp fixed; no scale. Disabled: content textMuted at 0.65
 *    (Android 0.5, disabled_text).
 *    Focus (buttons B): an ink fill with background-coloured content instead of Android's
 *    surfaceHigh fill and theme frame; a disabled row shows ink at 0.3 (w_row_dim_fill) and keeps its grey content.
 *  - tv Switch (settings.md 0.4): track 40 x 24 dp, 1.5 dp outline, handle 12 dp off / 18 dp on, centred 12 dp from
 *    its end of the track.
 *  - Colour swatch of the picker (DesignSettings.kt L167-L189): 62 x 38 dp, r 8 dp, current: a 16 sp check in onColor
 *    (Android's 2 dp ink ring left out: a ring is no longer a state); Swatch dot (L120-L123): circle with a 1 dp glass(0.35) ring inside.
 *  - Player bar round buttons (player/PlayerControlsOverlay.kt L560-L611): circle dark glass with a 1.5 dp edge /
 *    white at 1.08 with a soft shadow (buttons B: no focus ring, like the bar's pills), icon text / background,
 *    disabled alpha 0.35.
 *  - QR (util/QrCode.kt): ZXing renderResult (integer module size, centred, MARGIN quiet modules) into a bitmap of
 *    bitmap_px, shown scaled with FilterQuality.None (nearest).
 * Fonts: every text here is the theme's family (TvHomeTheme.kt L62: `Inter` is LocalShrugTheme's font, not the Inter file).
 * Text lines: one line is the font's natural height (Compose LineHeightStyle trim: P04 calibration); several lines are
 * lineHeight apart, the outer extra space trimmed (block()).
 */
#include "widgets.h"
#include "accent.h"
#include "app.h"
#include "chatcolor.h"
#include "events.h"
#include "gfx.h"
#include "icons_ids.h"
#include "keys.h"
#include "log.h"
#include "netstat.h"
#include "scale.h"
#include "scr.h"
#include "qr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- helpers ---- */

#define TEXT_CONTRAST 4.5f              /* WCAG AA for a text on its panel */

/* letter spacing of a Material 3 type-scale style in px (sp scale with textScale) */
static float trk(float sp) { return sp * 2.0f * T.s.textScale; }

static TextStyle style(float sp, int weight, int family, float tracking_sp)
{
    TextStyle s = text_style(sp, weight);
    s.family = family;
    s.tracking = trk(tracking_sp);
    return s;
}

/* a single-line Text's layout width: Compose rounds it up to whole px (ceil of the paragraph width) */
static float tw1(const char *s, const TextStyle *st) { return s && *s ? ceilf(text_measure(s, st, NULL).w) : 0; }

/* A Compose text block: max_lines 0 = any (wrapping at max_w), 1 = one line with an ellipsis. One line is the
 * natural line box; n lines are n * line_h_sp apart with the extra space above the first and below the last line
 * trimmed (LineHeightStyle.Trim.Both), so the block is (n - 1) * lh + natural. Returns the block height. */
static float block(const char *s, const TextStyle *st0, float line_h_sp, float max_w, int max_lines, TextAlign al,
                   float x, float y, Argb c, int draw)
{
    if (!s || !*s) return 0;
    TextStyle st = *st0;
    TextBox box = { max_w, max_w > 0 ? max_lines : 0, al };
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

/* ---- ShrugButton / ShrugChip ---- */

typedef struct {
    float w, h, pad_h, content_w, icon_px, gap;
    TextStyle ts;
} BtnGeo;

static int lib_kind(BtnKind k) { return k == BTN_GLASS || k == BTN_WHITE || k == BTN_DIALOG; }

/* ---- buttons B surfaces ---- */

Argb w_glass_fill(int video) { return !video && T.light ? 0x99FFFFFFu : 0x73000000u; }
Argb w_glass_edge(int video) { return !video && T.light ? 0x1F000000u : 0x2EFFFFFFu; }

void w_glass(Rectf r, float radius_px, int video)
{
    gfx_rrect(r, radius_px, w_glass_fill(video));
    gfx_rrect_stroke(r, radius_px, dp(1.5f), w_glass_edge(video));
}

static void btn_geo(const ButtonSpec *b, BtnGeo *g)
{
    float sp = b->sp > 0 ? b->sp : 14;                          /* labelLarge */
    g->pad_h = dp(b->pad_h_dp > 0 ? b->pad_h_dp : 16);
    float pad_v = dp(b->pad_v_dp > 0 ? b->pad_v_dp : 10);
    g->ts = style(sp, b->bold ? FW_BOLD : FW_MEDIUM, FAMILY_THEME, 0.1f);
    g->icon_px = b->icon != IC_NONE ? dp(14) : 0;               /* HomeIcons.Play 14 dp + Spacer 6 dp (hero, channel) */
    g->gap = b->icon != IC_NONE && b->label && *b->label ? dp(6) : 0;
    float tw = tw1(b->label, &g->ts);
    g->content_w = g->icon_px + g->gap + tw;
    float lh = b->label && *b->label ? text_line_height(&g->ts) : 0;
    float ch = lh > g->icon_px ? lh : g->icon_px;
    float min_w = dp(b->min_w_dp > 0 ? b->min_w_dp : b->kind == BTN_PRIMARY ? 150 : 58);
    float min_h = dp(b->min_h_dp > 0 ? b->min_h_dp : 40);
    g->w = g->content_w + 2 * g->pad_h;
    if (g->w < min_w) g->w = min_w;
    g->h = ch + 2 * pad_v;
    if (g->h < min_h) g->h = min_h;
}

float w_button_width(const ButtonSpec *b)
{
    BtnGeo g;
    btn_geo(b, &g);
    return g.w;
}

float w_button(FocusId id, const ButtonSpec *b, float x, float y, int focused, int pressed)
{
    BtnGeo g;
    btn_geo(b, &g);
    Rectf r = rectf(x, y, g.w, g.h);
    float radius = g.h / 2;                                     /* CircleShape: not scaled by cornerScale */
    FocusLook f = focus_fx(id, lib_kind(b->kind) ? FX_LIB_BUTTON : FX_BUTTON, focused, pressed);
    int hot = focus_lit(id, focused) || (pressed && !focus_covered());   /* mouse mode: the hovered one (#630) */
    int video = b->kind == BTN_GLASS;
    Argb fill = 0, edge = 0, fg;
    if (b->kind == BTN_WHITE) {
        fill = TV.c.ink;
        fg = TV.c.background;
    } else if (hot) {
        fill = b->kind == BTN_DANGER ? W_DANGER : video ? TV.c.ink : T.c.ink;
        fg = b->kind == BTN_DANGER ? 0xFFFFFFFFu : video ? TV.c.background : T.c.background;
    } else {
        fill = w_glass_fill(video);
        edge = b->kind == BTN_DANGER ? W_DANGER : w_glass_edge(video);
        fg = video ? TV.c.text : b->kind == BTN_SELECTED ? T.c.accentLight : T.c.text;
    }
    gfx_tag("w_button");
    if (b->disabled) gfx_push_alpha(0.4f);
    gfx_push_scale(x + g.w / 2, y + g.h / 2, f.scale);
    focus_glow(r, radius, &f);                                  /* the lit pill's shadow */
    gfx_rrect(r, radius, fill);
    if (edge) gfx_rrect_stroke(r, radius, dp(1.5f), edge);
    float cx = b->start ? x + g.pad_h : x + (g.w - g.content_w) / 2;   /* centred, or at the start (ref 39) */
    if (b->icon != IC_NONE) {
        icon_draw(b->icon, cx, y + (g.h - g.icon_px) / 2, g.icon_px, fg);
        cx += g.icon_px + g.gap;
    }
    if (b->label && *b->label)
        text_draw(b->label, &g.ts, NULL, cx, y + (g.h - text_line_height(&g.ts)) / 2, fg);
    focus_ring(r, radius, &f);
    gfx_pop_scale();
    if (b->disabled) gfx_pop_alpha();
    gfx_tag(NULL);
    return g.w;
}

float w_chip(FocusId id, const char *label, int selected, float x, float y, int focused)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = label;
    b.icon = IC_NONE;
    b.kind = selected ? BTN_SELECTED : BTN_PLAIN;
    b.sp = 12;
    b.pad_h_dp = 12;
    b.pad_v_dp = 5;
    b.bold = selected;
    return w_button(id, &b, x, y, focused, 0);
}

float w_round_button(FocusId id, IconId icon, float x, float y, float diameter_px, int focused, int active,
                     int disabled)
{
    (void)active;                 /* the Android bar has no toggled look: a toggle changes the icon or the label */
    float rr = diameter_px / 2, icon_px = diameter_px / 2;   /* 40 dp circle / 20 dp icon, 44 dp / 22 dp */
    focus_hit_rect(id, rectf(x, y, diameter_px, diameter_px), focused);   /* pointer hit list */
    focused = focus_lit(id, focused);                           /* mouse mode: the hovered one is white (#630) */
    gfx_tag("w_round_button");
    if (disabled) gfx_push_alpha(0.35f);
    /* buttons B: dark glass with the 1.5 dp edge; focused white at 1.08 with the soft shadow
     * of the bar's pills (pl_bar.c pill_draw), no ring */
    if (focused) {
        gfx_push_scale(x + rr, y + rr, 1.08f);
        gfx_glow(rectf(x, y + dp(2), diameter_px, diameter_px), rr, dp(8), 0x8C000000);
        gfx_circle(x + rr, y + rr, rr, ARGB(0xFF, TV.c.ink));
    } else {
        gfx_circle(x + rr, y + rr, rr, w_glass_fill(1));
        gfx_circle_stroke(x + rr, y + rr, rr, dp(1.5f), w_glass_edge(1));
    }
    if (icon != IC_NONE)
        icon_draw(icon, x + rr - icon_px / 2, y + rr - icon_px / 2, icon_px, focused ? TV.c.background : TV.c.text);
    if (focused) gfx_pop_scale();
    if (disabled) gfx_pop_alpha();
    gfx_tag(NULL);
    return diameter_px;
}

/* ---- badges, pills, progress, status ---- */

static TextStyle st_live(void) { return style(FS_LABEL, FW_BOLD, FAMILY_THEME, 0.5f); }

float w_live_badge_h(void)
{
    TextStyle ts = st_live();
    return text_line_height(&ts) + dp(4);
}

float w_live_badge(float x, float y, int grey)
{
    TextStyle ts = st_live();
    const char *s = tr(S_home_live_badge);
    float w = tw1(s, &ts) + dp(12), h = w_live_badge_h();
    gfx_tag("w_live_badge");
    gfx_rrect(rectf(x, y, w, h), rad(RAD_XS), grey ? 0xFF5C5C66 : T.c.live);
    text_draw(s, &ts, NULL, x + dp(6), y + dp(2), grey ? 0xFFFFFFFF : T.on_live);
    gfx_tag(NULL);
    return w;
}

float w_pill(const char *text, IconId icon, float x, float y)
{
    if ((!text || !*text) && icon == IC_NONE) return 0;      /* Android skips empty texts */
    TextStyle ts = style(FS_LABEL, FW_SEMIBOLD, FAMILY_THEME, 0.5f);
    float lh = text_line_height(&ts);
    float tw = tw1(text, &ts);
    float iw = icon != IC_NONE ? lh : 0, gap = icon != IC_NONE && tw > 0 ? dp(2) : 0;
    float w = iw + gap + tw + dp(10), h = lh + dp(4);
    gfx_tag("w_pill");
    gfx_rrect(rectf(x, y, w, h), rad(RAD_XS), 0xA6000000);
    float tx = x + dp(5);
    if (icon != IC_NONE) { icon_draw(icon, tx, y + dp(2), iw, 0xFFFFFFFF); tx += iw + gap; }
    if (tw > 0) text_draw(text, &ts, NULL, tx, y + dp(2), 0xFFFFFFFF);
    gfx_tag(NULL);
    return w;
}

void w_progress(Rectf r, float frac, Argb track, Argb fill)
{
    frac = frac < 0 ? 0 : frac > 1 ? 1 : frac;
    gfx_tag("w_progress");
    gfx_fill(r, track);
    if (frac > 0) gfx_fill(rectf(r.x, r.y, r.w * frac, r.h), fill);
    gfx_tag(NULL);
}

/* v1 append request (cr_P10.md 2): the note with Android's errorText and optional retry, in a box (box.w 0 = one
 * line without a limit). box.x/y is the top-left: StatusNote is a start-aligned Column at every Android call site. */
float w_status_note_ex(FocusId retry_id, NoteKind kind, const char *empty_text, const char *error_text, int has_retry,
                       Rectf box, int retry_focused, int retry_pressed)
{
    const char *s = kind == NOTE_LOADING ? tr(S_status_loading)
                  : kind == NOTE_ERROR ? (error_text && *error_text ? error_text : tr(S_status_error))
                  : empty_text ? empty_text : "";
    TextStyle ts = style(13, FW_REGULAR, FAMILY_THEME, 0.5f);     /* bodyLarge: 24 sp line height, 0.5 sp */
    gfx_tag("w_status_note");
    float h = block(s, &ts, 24, box.w, 0, TXT_LEFT, box.x, box.y, kind == NOTE_ERROR ? T.c.text : T.c.textMuted, 1);
    if (kind == NOTE_ERROR && has_retry) {
        ButtonSpec b;
        memset(&b, 0, sizeof b);
        b.label = tr(S_status_retry);
        b.icon = IC_NONE;
        b.kind = BTN_PLAIN;
        b.sp = 12;
        float by = box.y + h + dp(10);
        w_button(retry_id, &b, box.x, by, retry_focused, retry_pressed);
        BtnGeo g;
        btn_geo(&b, &g);
        h += dp(10) + g.h;
    }
    gfx_tag(NULL);
    return h;
}

/* widgets.h v1: cx is the note's left edge (cr_P10.md 1); ERROR shows status_error and "Try again". */
float w_status_note(FocusId retry_id, NoteKind kind, const char *empty_text, float cx, float y, int retry_focused)
{
    return w_status_note_ex(retry_id, kind, empty_text, NULL, 1, rectf(cx, y, 0, 0), retry_focused, 0);
}

/* ---- settings list rows ---- */

#define ROW_PAD_H dp(16)
#define ROW_PAD_V dp(12)
#define TRAIL_GAP dp(8)
#define VALUE_MAX dp(170)         /* TrailingValue widthIn(max = 170.dp); more where title and description leave it */
#define SWITCH_W dp(40)
#define SWITCH_H dp(24)
#define DOT_D dp(22)              /* Swatch(current) of a colour row */

typedef struct {
    TextStyle title, desc, value, changed, chevron, check;
    float text_x, text_w, trail_w, h, title_h, desc_h;
    char changed_s[24];
    const char *value_t;          /* the value as shown: r->value or, without its brackets, value_s */
    float value_w;
    char value_s[128];
} RowGeo;

/* A value wider than its room loses the explanation in brackets at its end first, "Automatic (matches the picture)" ->
 * "Automatic"; the picker shows it whole. What is still too long gets the ellipsis. */
static void value_fit(const char *v, float room, RowGeo *g)
{
    g->value_t = v;
    g->value_w = tw1(v, &g->value);
    if (g->value_w <= room) return;
    size_t n = strlen(v);
    const char *open = n && v[n - 1] == ')' ? strrchr(v, '(') : NULL;
    size_t k = open ? (size_t)(open - v) : 0;
    while (k && v[k - 1] == ' ') k--;
    if (k && k < sizeof g->value_s) {
        memcpy(g->value_s, v, k);
        g->value_s[k] = 0;
        g->value_t = g->value_s;
        g->value_w = tw1(g->value_s, &g->value);
    }
    if (g->value_w > room) g->value_w = room;
}

/* trailing items right to left: chevron, "● n", switch, value (or the colour row's text + dot), check */
static void row_geo(const ListRow *r, float w, int focused, int desc_lines, const char *value2, int dot, RowGeo *g)
{
    g->title = style(13, FW_SEMIBOLD, FAMILY_THEME, 0.2f);
    g->desc = style(FS_NOTE, FW_REGULAR, FAMILY_THEME, 0.2f);
    g->value = style(12, FW_MEDIUM, FAMILY_THEME, 0.1f);
    g->changed = style(10, FW_MEDIUM, FAMILY_THEME, 0.1f);
    g->chevron = style(18, FW_MEDIUM, FAMILY_THEME, 0.1f);
    g->check = style(14, FW_MEDIUM, FAMILY_THEME, 0.1f);
    g->changed_s[0] = 0;
    if (r->changed_n > 0) snprintf(g->changed_s, sizeof g->changed_s, "\xE2\x97\x8F %d", r->changed_n);

    float tw = 0, n = 0;
#define ADD(wd) do { float w_ = (wd); if (w_ > 0) { tw += (n > 0 ? TRAIL_GAP : 0) + w_; n++; } } while (0)
    if (r->chevron) ADD(tw1("\xE2\x80\xBA", &g->chevron));
    if (g->changed_s[0]) ADD(tw1(g->changed_s, &g->changed));
    if (r->toggle >= 0) ADD(SWITCH_W);
    if (value2) {
        if (dot) ADD(DOT_D);
        ADD(tw1(value2, &g->value));
    } else if (r->value && *r->value) {
        float room = VALUE_MAX;
        if (tw1(r->value, &g->value) > room) {      /* the row's free width, */
            float need = tw1(r->title ? r->title : "", &g->title), dw = r->desc && *r->desc ? tw1(r->desc, &g->desc) : 0;
            if (dw > need) need = dw;
            float rest = w - 2 * ROW_PAD_H - need - TRAIL_GAP - (n > 0 ? tw + TRAIL_GAP : 0);
            if (r->selected) rest -= tw1("\xE2\x9C\x93", &g->check) + TRAIL_GAP;
            if (r->room > 0) rest -= r->room + TRAIL_GAP;
            if (rest > room) room = rest;
        }
        value_fit(r->value, room, g);
        ADD(g->value_w);
    }
    if (r->selected) ADD(tw1("\xE2\x9C\x93", &g->check));
    ADD(r->room);
#undef ADD
    g->trail_w = n > 0 ? tw + TRAIL_GAP : 0;

    /* the leading icon is not drawn: a list mixes rows with and without one, and their texts
     * started 40 dp apart; every title now starts at the padding, the chevron still marks a page. The 56 dp minimum
     * height stays, so no list moves. */
    int lead = r->icon != IC_NONE;
    g->text_x = ROW_PAD_H;
    g->text_w = w - g->text_x - ROW_PAD_H - g->trail_w;
    if (g->text_w < dp(20)) g->text_w = dp(20);
    g->title_h = block(r->title ? r->title : "", &g->title, 24, g->text_w, 0, TXT_LEFT, 0, 0, 0, 0);
    int has_desc = r->desc && *r->desc;
    g->desc_h = has_desc ? block(r->desc, &g->desc, 16, g->text_w, focused ? desc_lines : 1, TXT_LEFT, 0, 0, 0, 0) : 0;
    float content = g->title_h + g->desc_h;
    if (r->toggle >= 0 && content < SWITCH_H) content = SWITCH_H;
    if (dot && content < DOT_D) content = DOT_D;
    float min_h = dp(has_desc ? 64 : lead ? 56 : 48);
    g->h = content + 2 * ROW_PAD_V;
    if (g->h < min_h) g->h = min_h;
}

/* tv Switch (settings.md 0.4) */
void w_switch(float x, float y, int on, int focused, int disabled)
{
    /* off: a glass edge (ink at 0.18) and a textMuted handle instead of the strong focus-coloured outline
     *; focused = the row around it is lit (white): outline and handle take the background
     * colour, which the white fill would otherwise swallow (buttons B) */
    Argb line = focused ? T.c.background : argb_fade(T.c.ink, 0.18f);
    Argb knob = focused ? T.c.background : T.c.textMuted;
    gfx_tag("w_switch");
    if (disabled) gfx_push_alpha(0.38f);   /* [assumption] Material 3 disabled alpha; no Android row shows it */
    Rectf t = rectf(x, y, SWITCH_W, SWITCH_H);
    float cy = y + SWITCH_H / 2;
    if (on) {
        /* an accent like the lit row's fill (Retro, an own white accent) would swallow the track: background and ink
         * then */
        int own = focused && theme_contrast(T.c.accent, T.c.ink) < 1.5f;
        gfx_rrect(t, SWITCH_H / 2, own ? T.c.background : T.c.accent);
        gfx_circle(x + SWITCH_W - SWITCH_H / 2, cy, dp(9), own ? ARGB(0xFF, T.c.ink) : T.c.onAccent);
    } else {
        gfx_rrect(t, SWITCH_H / 2, focused ? argb_fade(T.c.background, 0.12f) : T.c.surfaceHigh);
        gfx_rrect_stroke(t, SWITCH_H / 2, dp(1.5f), line);
        gfx_circle(x + SWITCH_H / 2, cy, dp(6), knob);
    }
    if (disabled) gfx_pop_alpha();
    gfx_tag(NULL);
}

Argb w_danger_text(void)
{
    static unsigned gen;
    static Argb c;
    if (!c || gen != theme_gen()) {
        /* page_top: the surface without the stream's tint, so the red does not follow the channel */
        Argb page = T.c.background & 0xFFFFFFu, panel = (T.page_top ? T.page_top : T.c.surface) & 0xFFFFFFu;
        gen = theme_gen();
        c = 0xFF000000u | chat_readable_on(chat_readable_on(W_DANGER & 0xFFFFFFu, page, TEXT_CONTRAST), panel, TEXT_CONTRAST);
    }
    return c;
}

Argb w_text_on(Argb c, Argb fill)
{
    if (!strcmp(T.id, "shrugtv")) return c;
    return 0xFF000000u | chat_readable_on(c & 0xFFFFFFu, fill & 0xFFFFFFu, TEXT_CONTRAST);
}

/* A disabled row's title: textMuted at 0.65; at Android's 0.5 it had 2.3 : 1 on the light skin and 2.6 on Nord
 *. The default skin keeps 0.5 (3.0 : 1), its look stays. */
static Argb disabled_text(void) { return argb_fade(T.c.textMuted, strcmp(T.id, "shrugtv") ? 0.65f : 0.5f); }

/* Draws a ListItem row: focus fill and frame, leading icon, title, description, trailing items. */
static float draw_row(FocusId id, const ListRow *r, Rectf box, int focused, int desc_lines, const char *value2,
                      Argb value2_c, int dot, Argb dot_c)
{
    RowGeo g;
    row_geo(r, box.w, focused, desc_lines, value2, dot, &g);
    Rectf rr = rectf(box.x, box.y, box.w, g.h);
    FocusLook f = focus_fx(id, FX_LIST, focused, 0);
    int lit = focus_lit(id, focused), inv = lit && !r->disabled;   /* inv: white row, dark content (#644) */
    gfx_tag("w_list_row");
    int red = r->danger && !r->disabled;
    if (lit) gfx_rrect(rr, dp(8), r->disabled ? w_row_dim_fill() : red ? W_DANGER : T.c.ink);   /* ListItem shape: 8 dp */
    Argb inv_c = red ? 0xFFFFFFFFu : T.c.background;   /* white on the red fill, not faded: 2.6 : 1 at 0.7 (#668) */
    Argb content = r->disabled ? disabled_text() : inv ? inv_c : red ? w_danger_text() : T.c.text;
    Argb muted = inv ? argb_fade(inv_c, red ? 1.0f : 0.7f) : T.c.textMuted;
    Argb medium = inv ? argb_fade(inv_c, red ? 1.0f : 0.8f) : T.c.textMedium;
    float cy = box.y + g.h / 2;
    float ty = cy - (g.title_h + g.desc_h) / 2, tx = box.x + g.text_x;
    block(r->title ? r->title : "", &g.title, 24, g.text_w, 0, TXT_LEFT, tx, ty, content, 1);
    if (g.desc_h > 0)
        block(r->desc, &g.desc, 16, g.text_w, focused ? desc_lines : 1, TXT_LEFT, tx, ty + g.title_h,
              r->disabled ? content : muted, 1);          /* not brighter than its greyed title */

    float right = box.x + box.w - ROW_PAD_H;
#define PLACE(wd) (right -= (wd), right)
#define NEXT() (right -= TRAIL_GAP)
    if (r->chevron) {
        float w = tw1("\xE2\x80\xBA", &g.chevron);
        text_draw("\xE2\x80\xBA", &g.chevron, NULL, PLACE(w), cy - text_line_height(&g.chevron) / 2, muted);
        NEXT();
    }
    if (g.changed_s[0]) {
        float w = tw1(g.changed_s, &g.changed);
        text_draw(g.changed_s, &g.changed, NULL, PLACE(w), cy - text_line_height(&g.changed) / 2,
                  inv ? T.c.accent : T.c.accentLight);
        NEXT();
    }
    if (r->toggle >= 0) {
        w_switch(PLACE(SWITCH_W), cy - SWITCH_H / 2, r->toggle, inv, 0);
        gfx_tag("w_list_row");
        NEXT();
    }
    if (value2) {
        if (dot) {
            w_color_dot(PLACE(DOT_D) + DOT_D / 2, cy, DOT_D / 2, dot_c);
            gfx_tag("w_list_row");
            NEXT();
        }
        float w = tw1(value2, &g.value);
        text_draw(value2, &g.value, NULL, PLACE(w), cy - text_line_height(&g.value) / 2,
                  inv ? (value2_c == T.c.accentLight ? T.c.accent : medium) : value2_c);
        NEXT();
    } else if (r->value && *r->value) {
        TextBox vb = { g.value_w, 1, TXT_RIGHT };
        text_draw(g.value_t, &g.value, &vb, PLACE(g.value_w), cy - text_line_height(&g.value) / 2, medium);
        NEXT();
    }
    if (r->selected) {
        float w = tw1("\xE2\x9C\x93", &g.check);
        text_draw("\xE2\x9C\x93", &g.check, NULL, PLACE(w), cy - text_line_height(&g.check) / 2, content);
        NEXT();
    }
#undef PLACE
#undef NEXT
    focus_ring(rr, rad(10), &f);  /* no frame (FX_LIST, buttons B); reports the row to the pointer hit list */
    gfx_tag(NULL);
    return g.h;
}

float w_list_row(FocusId id, const ListRow *r, Rectf box, int focused)
{
    return draw_row(id, r, box, focused, 8, NULL, 0, 0, 0);
}

/* the fill of a focused disabled row: ink at 0.3 (tv-material's focusedDisabledBorder gave way to buttons B) */
Argb w_row_dim_fill(void) { return argb_fade(T.c.ink, 0.3f); }

/* v1 append request (cr_P10.md 2): the height w_list_row will use, for list layout before drawing */
float w_list_row_height(const ListRow *r, float w, int focused)
{
    RowGeo g;
    row_geo(r, w, focused, 8, NULL, 0, &g);
    return g.h;
}

float w_list_row_trail(const ListRow *r, float w)
{
    RowGeo g;
    row_geo(r, w, 0, 8, NULL, 0, &g);
    return g.trail_w;
}

/* v1 append request (cr_P10.md 2): the colour row of Settings -> Appearance (settings.md 3.5): trailing "● #RRGGBB"
 * in accentLight when an own colour is set (own_hex, upper case), else "From the skin" in textMedium, then the dot
 * in the colour the token has now; the focused description shows up to 6 lines, an unfocused one a line with an
 * ellipsis (the port's own: Android cut it mid-sentence). */
float w_color_row(FocusId id, const ListRow *r, const char *own_hex, Argb current, Rectf box, int focused)
{
    char v[32];
    if (own_hex && *own_hex) snprintf(v, sizeof v, "\xE2\x97\x8F %s", own_hex);
    else snprintf(v, sizeof v, "%s", tr(S_theme_from_skin));
    return draw_row(id, r, box, focused, 6, v, own_hex && *own_hex ? T.c.accentLight : T.c.textMedium, 1, current);
}

void w_color_dot(float cx, float cy, float r, Argb c)
{
    gfx_circle(cx, cy, r, c);
    gfx_circle_stroke(cx, cy, r, dp(1), glass(0.35f));         /* Modifier.border: inside the circle */
}

/* Colour picker cell (DesignSettings.kt L167-L189): size_px is the width, the cell is 62 x 38 dp. */
float w_swatch(FocusId id, Argb c, float x, float y, float size_px, int selected, int focused)
{
    float w = size_px, h = size_px * 38.0f / 62.0f, radius = rad(8);
    Rectf r = rectf(x, y, w, h);
    FocusLook f = focus_fx(id, FX_SWATCH, focused, 0);
    gfx_tag("w_swatch");
    gfx_push_scale(x + w / 2, y + h / 2, f.scale);
    gfx_rrect(r, radius, c);
    if (selected) {
        TextStyle ts = style(16, FW_REGULAR, FAMILY_THEME, 0.5f);
        const char *check = "\xE2\x9C\x93";
        float tw = tw1(check, &ts);
        text_draw(check, &ts, NULL, x + (w - tw) / 2, y + (h - text_line_height(&ts)) / 2, on_color(c));
    }
    focus_ring(r, radius, &f);
    gfx_pop_scale();
    gfx_tag(NULL);
    return w;
}

/* ---- QR ---- */

typedef struct {
    uint64_t key;
    SDL_Texture *t;
    int px;
    unsigned used;
} QrTex;

static QrTex qr_cache[4];
static unsigned qr_clock;

static uint64_t qr_key(const char *text, int px, int margin)
{
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = text; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    h = (h ^ (uint64_t)px) * 1099511628211ULL;
    return (h ^ (uint64_t)margin) * 1099511628211ULL;
}

/* ZXing QRCodeWriter.renderResult: integer module size, the code centred, white elsewhere. */
static SDL_Texture *qr_texture(const char *text, int px, int margin)
{
    static unsigned char m[177 * 177];
    int n = 0;
    if (qr_encode(text, QR_ECC_LOW, m, (int)sizeof m, &n) != 0 || n <= 0) return NULL;
    int qw = n + 2 * margin;
    int out = px > qw ? px : qw;
    int mult = out / qw;
    int pad = (out - n * mult) / 2;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, out, out, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillRect(s, NULL, 0xFFFFFFFF);
    for (int r = 0; r < n; r++)
        for (int c = 0; c < n; c++)
            if (m[r * n + c]) {
                SDL_Rect d = { pad + c * mult, pad + r * mult, mult, mult };
                SDL_FillRect(s, &d, 0xFF000000);
            }
    const char *old = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    char keep[16];
    snprintf(keep, sizeof keep, "%s", old ? old : "nearest");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");     /* FilterQuality.None */
    SDL_Texture *t = gfx_create_texture(s);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, keep);
    SDL_FreeSurface(s);
    return t;
}

/* v1 append request (cr_P10.md 2): QrCode.generate(text, bitmap_px, margin) shown at size_px. */
void w_qr_ex(const char *text, float x, float y, float size_px, int bitmap_px, int margin)
{
    if (!text) return;
    uint64_t k = qr_key(text, bitmap_px, margin);
    QrTex *e = NULL, *lru = &qr_cache[0];
    for (int i = 0; i < COUNT_OF(qr_cache); i++) {
        if (qr_cache[i].t && qr_cache[i].key == k) { e = &qr_cache[i]; break; }
        if (!qr_cache[i].t || qr_cache[i].used < lru->used) lru = &qr_cache[i];
    }
    if (!e) {
        SDL_Texture *t = qr_texture(text, bitmap_px, margin);
        if (!t) return;
        if (lru->t) gfx_destroy_texture(lru->t, (size_t)lru->px * (size_t)lru->px * 4);
        int w = 0;
        SDL_QueryTexture(t, NULL, NULL, &w, NULL);
        lru->key = k;
        lru->t = t;
        lru->px = w;
        e = lru;
    }
    e->used = ++qr_clock;
    gfx_tag("w_qr");
    gfx_tex(e->t, NULL, rectf(x, y, size_px, size_px), 0xFFFFFFFF);
    gfx_tag(NULL);
}

/* widgets.h v1: the companion and dialog QR codes (QrCode.generate(text, 512, 1)). */
void w_qr(const char *text, float x, float y, float size_px)
{
    w_qr_ex(text, x, y, size_px, 512, 1);
}

/* ---- a page's error state and the network ---- */

void w_net_mark(NetMark *m)
{
    m->epoch = netstat_epoch();
    m->offline = netstat_state() == NS_OFFLINE;
    m->set = 1;
}

int w_net_retry(NetMark *m, const void *screen, int ev, int a, int in_error)
{
    if (ev != EV_NET || a != 1 || !in_error || !m->set) return 0;
    if ((const void *)nav_top() != screen || !app_foreground()) return 0;
    if (!m->offline && netstat_epoch() == m->epoch) return 0;   /* the network stayed while it loaded */
    LOGAI(LA_NAV, "%s: network back, the failed load runs again", ((const Screen *)screen)->def->name);
    w_net_mark(m);
    return 1;
}
