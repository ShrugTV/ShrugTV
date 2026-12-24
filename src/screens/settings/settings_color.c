/*
 * Settings -> Appearance: the skin tiles and the colour dialog (P29; settings.md 3.5, 3.6, 4.4; theme.md 6.2-6.4;
 * Android ui/tv/settings/DesignSettings.kt).
 *
 * Skin row: title, description, a horizontally scrolling row of tiles (the 10 built-ins in Android's order, then the own
 * skins of pref_custom_skins), each drawn in the skin's own colours; OK = ThemeSettings.pickSkin (overrides cleared,
 * pref_skin set), so the whole app re-themes at once.
 * Colour dialog (a SideDialog on the preview page: no dim, left, centred vertically): header swatch + title, then one
 * of three modes - 30 colours (focus previews live), fine-tune (hue/saturation/brightness rows, Left/Right step on
 * every key-down), code (#RRGGBB on the keyboard, live while it parses) - and the mode buttons (+ "From the skin" when
 * an own colour is stored). Save stores "#RRGGBB"; Back writes the stored string from before the dialog back.
 */
#include "settings_int.h"

#include "app.h"
#include "focus.h"
#include "gfx.h"
#include "keys.h"
#include "osk.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scale.h"
#include "scr.h"
#include "settings_model.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- skins */

static const char *const BUILTIN[] = {
    "shrugtv", "oled", "twitch", "nord", "dracula", "sunset", "ocean", "retro", "light", "contrast"
};

int sc_skin_count(void) { return theme_skin_count() + theme_custom_count(); }

static const Theme *skin_theme(int i)
{
    int b = theme_skin_count();
    return i < b ? theme_skin(i) : theme_custom(i - b);
}

const char *sc_skin_id(int i)
{
    const Theme *t = skin_theme(i);
    return t ? t->id : "shrugtv";
}

static const char *skin_name(int i)
{
    static const StrId NAMES[] = { S_skin_shrugtv, S_skin_oled, S_skin_twitch, S_skin_nord, S_skin_dracula,
                                   S_skin_sunset, S_skin_ocean, S_skin_retro, S_skin_light, S_skin_contrast };
    int b = theme_skin_count();
    if (i >= b) return theme_custom_name(i - b);
    const char *id = sc_skin_id(i);
    for (int k = 0; k < COUNT_OF(BUILTIN); k++) if (!strcmp(id, BUILTIN[k])) return tr(NAMES[k]);
    return id;
}

void sc_pick_skin(int i)
{
    if (i < 0 || i >= sc_skin_count()) return;
    theme_pick_skin(sc_skin_id(i));           /* the reset action, then pref_skin = id (DesignSettings.kt L317-L320) */
}

#define TILE_W dp(132)
#define TILE_H dp(78)
#define TILE_GAP dp(12)
#define TILES_PAD dp(8)

static TextStyle ts_title(void) { return st_font(13, FW_SEMIBOLD, 0.5f); }
static TextStyle ts_desc(void) { return st_font(10, FW_REGULAR, 0.5f); }
static TextStyle ts_label(void) { return st_font(11, FW_REGULAR, 0.5f); }

float sc_tile_x(int i) { return TILES_PAD + i * (TILE_W + TILE_GAP); }
float sc_tiles_view(float w) { return w - 2 * dp(8); }

static float tiles_content(void)
{
    int n = sc_skin_count();
    return 2 * TILES_PAD + n * TILE_W + (n > 0 ? (n - 1) * TILE_GAP : 0);
}

float sc_skin_row_height(int node, float w)
{
    const SetNode *n = sm_node(node);
    TextStyle a = ts_title(), b = ts_desc(), l = ts_label();
    float h = dp(6) + text_line_height(&a);
    if (n && n->summary >= 0) h += st_block(tr(n->summary), &b, 14, w - 2 * dp(8) - dp(8), 0, 0, 0, 0, 0) + dp(8);
    h += TILES_PAD + TILE_H + dp(6) + text_line_height(&l) + TILES_PAD;
    return h + dp(6);
}

static void tile_draw(int i, float x, float y, int focused, int selected)
{
    const Theme *sk = skin_theme(i);
    if (!sk) return;
    Rectf r = rectf(x, y, TILE_W, TILE_H);
    FocusLook f = focus_fx(fid(sk, 9, i), FX_CARD, focused, 0);
    gfx_push_scale(x + TILE_W / 2, y + TILE_H / 2, f.scale);
    focus_glow(r, rad(10), &f);
    gfx_rrect(r, rad(10), sk->c.background);
    float px = x + dp(8), py = y + dp(8);
    gfx_rrect(rectf(px, py, dp(44), dp(6)), dp(3), sk->c.text);
    py += dp(6) + dp(5);
    gfx_rrect(rectf(px, py, dp(30), dp(4)), dp(2), sk->c.textMuted);
    py += dp(4) + dp(5);
    float br = dp(6) * sk->s.cornerScale * 2.0f / 2.0f;
    gfx_rrect(rectf(px, py, dp(34), dp(22)), br, sk->c.surface);
    gfx_rrect_stroke(rectf(px, py, dp(34), dp(22)), br, dp(1.5f), sk->c.focus);
    px += dp(34) + dp(5);
    gfx_rrect(rectf(px, py, dp(34), dp(22)), br, sk->c.surface);
    px += dp(34) + dp(5);
    gfx_rrect(rectf(px, py, dp(14), dp(22)), br, sk->c.accent);
    /* the chosen skin is told by its accent name with the dot below, never a ring (buttons B) */
    focus_ring(r, rad(10), &f);
    gfx_pop_scale();
    TextStyle l = ts_label();
    char name[160];
    snprintf(name, sizeof name, "%s%s", selected ? "\xE2\x97\x8F " : "", skin_name(i));
    float tw = text_measure(name, &l, NULL).w;
    float nx = x + (TILE_W - tw) / 2;
    gfx_push_clip(rectf(x, y + TILE_H, TILE_W, dp(40)));
    text_draw(name, &l, NULL, tw > TILE_W ? x : nx, y + TILE_H + dp(6), selected ? T.c.accentLight : T.c.textMedium);
    gfx_pop_clip();
}

void sc_skin_row_draw(int node, Rectf box, int tile, Scroller *sc)
{
    const SetNode *n = sm_node(node);
    TextStyle a = ts_title(), b = ts_desc();
    float x = box.x + dp(8), y = box.y + dp(6);
    text_draw(n && n->title >= 0 ? tr(n->title) : "", &a, NULL, x + dp(8), y, T.c.text);
    y += text_line_height(&a);
    if (n && n->summary >= 0)
        y += st_block(tr(n->summary), &b, 14, box.w - 2 * dp(8) - dp(8), 0, x + dp(8), y, T.c.textMuted, 1) + dp(8);
    float view = sc_tiles_view(box.w);
    sc->viewport = view;
    sc->content = tiles_content();
    float off = scroller_offset(sc);
    const char *cur = pref_str(PREF_pref_skin);
    TextStyle l = ts_label();
    float th = TILES_PAD + TILE_H + dp(6) + text_line_height(&l) + TILES_PAD;
    gfx_push_clip(rectf(x, y, view, th));
    for (int i = 0; i < sc_skin_count(); i++) {
        float tx = x + sc_tile_x(i) - off;
        if (tx > x + view || tx + TILE_W < x) continue;
        int sel = !strcmp(sc_skin_id(i), cur);
        if (i == tile) continue;                       /* the focused tile last (drawn over its neighbours) */
        tile_draw(i, tx, y + TILES_PAD, 0, sel);
    }
    if (tile >= 0 && tile < sc_skin_count())
        tile_draw(tile, x + sc_tile_x(tile) - off, y + TILES_PAD, 1, !strcmp(sc_skin_id(tile), cur));
    /* soft edges where more tiles hide: a tile cut hard at the clip read as a broken name
     * ("Twitc"); a baked 24 dp fade into the panel colour says "more this way". One cached shade each. */
    float fw = dp(24);
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 1; sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[1].pos = 1;
    if (off + view < sc->content - 0.5f) {
        sh.s[0].c = T.c.surface & 0x00FFFFFFu; sh.s[1].c = T.c.surface;
        gfx_shade(rectf(x + view - fw, y, fw, th), &sh);
    }
    if (off > 0.5f) {
        sh.s[0].c = T.c.surface; sh.s[1].c = T.c.surface & 0x00FFFFFFu;
        gfx_shade(rectf(x, y, fw, th), &sh);
    }
    gfx_pop_clip();
}

/* ---------------------------------------------------------------- colour rows */

Argb sc_token_color(const char *key)
{
    if (!key) return T.c.accent;
    if (!strcmp(key, "pref_theme_background")) return T.c.background;
    if (!strcmp(key, "pref_theme_surface")) return T.c.surface;
    if (!strcmp(key, "pref_theme_text")) return T.c.text;
    if (!strcmp(key, "pref_theme_text_muted")) return T.c.textMuted;
    if (!strcmp(key, "pref_theme_live")) return T.c.live;
    if (!strcmp(key, "pref_theme_focus")) return T.c.focus;
    return T.c.accent;
}

int sc_own_hex(const char *key, char *out, size_t n)
{
    PrefId id = key ? pref_id(key) : PREF_NONE;
    out[0] = 0;
    if (id == PREF_NONE) return 0;
    const char *v = pref_str(id);
    Argb c;
    if (!strcmp(v, "skin") || parse_hex(v, &c) != 0) return 0;
    size_t o = 0;
    for (const char *p = v; *p && o + 1 < n; p++) out[o++] = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
    out[o] = 0;
    return 1;
}

/* ---------------------------------------------------------------- HSV (android.graphics.Color) */

static void to_hsv(Argb c, float *h, float *s, float *v)
{
    float r = ARGB_R(c) / 255.0f, g = ARGB_G(c) / 255.0f, b = ARGB_B(c) / 255.0f;
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    *v = mx;
    *s = mx > 0 ? d / mx : 0;
    if (d <= 0) { *h = 0; return; }
    float hh;
    if (mx == r) hh = (g - b) / d;
    else if (mx == g) hh = 2 + (b - r) / d;
    else hh = 4 + (r - g) / d;
    hh *= 60;
    if (hh < 0) hh += 360;
    *h = hh;
}

static Argb from_hsv(float h, float s, float v)
{
    h = fmodf(h, 360.0f);
    if (h < 0) h += 360;
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2.0f) - 1)), m = v - c, r, g, b;
    int sec = (int)(h / 60.0f);
    switch (sec) {
    case 0: r = c; g = x; b = 0; break;
    case 1: r = x; g = c; b = 0; break;
    case 2: r = 0; g = c; b = x; break;
    case 3: r = 0; g = x; b = c; break;
    case 4: r = x; g = 0; b = c; break;
    default: r = c; g = 0; b = x; break;
    }
    int R = (int)lroundf((r + m) * 255), G = (int)lroundf((g + m) * 255), B = (int)lroundf((b + m) * 255);
    return 0xFF000000u | ((Uint32)R << 16) | ((Uint32)G << 8) | (Uint32)B;
}

/* ---------------------------------------------------------------- the colour dialog */

static const Uint32 PICKER[30] = {
    0x9147FF, 0x7B3FE4, 0xBF94FF, 0xFF79C6, 0xFF6B9D, 0xB3005F, 0xDB002C, 0xE91916, 0xFF5A5F, 0xDB5800,
    0xFF7A45, 0xFFB020, 0xFECF01, 0xFFD400, 0xF1FA8C, 0x0BDB00, 0x50FA7B, 0x6BCB77, 0x00B8A9, 0x1FC8B8,
    0x88C0D0, 0x005FDB, 0x4D96FF, 0x8BE9FD, 0xFFFFFF, 0xEFEFF1, 0xADADB8, 0x3B4252, 0x17171C, 0x000000,
};

typedef struct {
    int node;
    PrefId pref;
    char key[48], title[160];
    int live, has_own;
    char original[48];
    Argb start;
    float h0;                     /* hsv[0] of the start colour (FineTune's "h != hsv[0]") */
    int mode;                     /* 0 colours, 1 fine-tune, 2 code */
    int area;                     /* 0 the mode's controls, 1 the mode buttons */
    int idx;                      /* focus inside the area */
    float h, s, v;
    Osk osk;
    int kb;                       /* the keyboard is open (mode 2) */
    int closed;
} Cd;

static int cd_open;

typedef struct { int node, live; } CdArg;

static void cd_try(Cd *d, Argb c)
{
    if (!d->live) return;
    char hex[10];
    to_hex(c, hex);
    pref_set_str(d->pref, hex);
}

static void cd_save(Screen *s, Cd *d, const char *v)
{
    pref_set_str(d->pref, v);
    d->closed = 1;
    nav_pop();
    (void)s;
}

static void cd_close(Screen *s, Cd *d)
{
    pref_set_str(d->pref, d->original[0] ? d->original : "skin");   /* close: writes the original back */
    d->closed = 1;
    nav_pop();
    (void)s;
}

static int cd_buttons(Cd *d) { return d->has_own ? 4 : 3; }

static void cd_mode(Cd *d, int m)
{
    d->mode = m;
    d->area = 0;
    d->idx = 0;
    if (m == 1) {                     /* FineTune: remember { colorToHSV(start) } when the mode opens */
        d->start = sc_token_color(d->key);
        to_hsv(d->start, &d->h, &d->s, &d->v);
        d->h0 = d->h;
    }
    if (m == 2) {
        char hex[10];
        d->start = sc_token_color(d->key);
        to_hex(d->start, hex);
        osk_init(&d->osk, OSK_HEX, hex, 9);
        d->kb = keys_profile() != KP_KEYBOARD;       /* the PC types with its own keyboard */
    } else d->kb = 0;
    app_dirty();
}

/* no focus under this overlay (like dialog.c since): while it is on top the
 * page beneath draws no focus and no hover. focus.c keeps one probe; a dialog above replaces it, so tick (runs before
 * every draw) names ours again while we are on top: two stores, no draw. */
extern const ScreenDef cd_side_def, cd_dim_def;
static int cd_covers(void)
{
    Screen *t = nav_top();
    return t && ((t->def == &cd_side_def || t->def == &cd_dim_def) && !((const Cd *)t->st)->closed);
}

static int cd_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(cd_covers);
    return 0;
}

static void cd_enter(Screen *s, const void *arg)
{
    const CdArg *a = arg;
    Cd *d = s->st;
    const SetNode *n = sm_node(a->node);
    d->node = a->node;
    d->live = a->live;
    snprintf(d->key, sizeof d->key, "%s", n ? n->key : "");
    snprintf(d->title, sizeof d->title, "%s", n && n->title >= 0 ? tr(n->title) : "");
    d->pref = pref_id(d->key);
    char own[24];
    d->has_own = sc_own_hex(d->key, own, sizeof own);
    snprintf(d->original, sizeof d->original, "%s", d->pref != PREF_NONE && pref_is_set(d->pref) ? pref_str(d->pref)
                                                                                                : "skin");
    d->start = sc_token_color(d->key);
    cd_mode(d, 0);
    /* mode 0 starts on the first swatch: it previews at once (onFocusChanged of the first colour) */
    cd_try(d, 0xFF000000u | PICKER[0]);
    cd_open = 1;
    focus_cover(cd_covers);
}

static void cd_leave(Screen *s)
{
    (void)s;
    cd_open = 0;
}

static Argb cd_current(const Cd *d) { return sc_token_color(d->key); }

static Argb cd_fine(const Cd *d) { return from_hsv(d->h, d->s, d->v); }

static void cd_fine_changed(Cd *d)
{
    Argb c = cd_fine(d);
    if ((c & 0xFFFFFF) != (d->start & 0xFFFFFF) || d->h != d->h0) cd_try(d, c);
}

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }
static int ok_click(const KeyEv *k) { return (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK; }

static void cd_code_changed(Cd *d)
{
    Argb c;
    if (parse_hex(d->osk.text, &c) == 0 && (c & 0xFFFFFF) != (d->start & 0xFFFFFF)) cd_try(d, c | 0xFF000000u);
}

/* the typed code, when it is a colour */
static int cd_save_code(Screen *s, Cd *d)
{
    Argb c;
    char hex[10];
    if (parse_hex(d->osk.text, &c) != 0) return 0;
    to_hex(c, hex);
    cd_save(s, d, hex);
    return 1;
}

static int cd_key(Screen *s, const KeyEv *k)
{
    Cd *d = s->st;
    if (d->closed) return 1;
    if (d->mode == 2 && d->area == 0 && d->idx == 0 && osk_paste(&d->osk, k) == OSK_CHANGED) {
        cd_code_changed(d);
        app_dirty();
        return 1;
    }
    if (d->mode == 2 && d->kb && d->area == 0 && d->idx == 0) {
        if (k->code == K_BACK || osk_click_beside(&d->osk, k)) {
            if (k->act == KA_DOWN) { d->kb = 0; app_dirty(); }
            return 1;
        }
        int r = osk_key(&d->osk, k);
        if (r == OSK_LEAVE_DOWN && keys_from_pointer(NULL, NULL)) r = OSK_NONE;
        if (r == OSK_SUBMIT) {
            if (cd_save_code(s, d)) return 1;             /* Done saves when the text is a colour */
            d->kb = 0;
        }
        if (r == OSK_CHANGED) cd_code_changed(d);
        if (r == OSK_LEAVE_DOWN) { d->kb = 0; d->area = 1; d->idx = 0; }
        if (r != OSK_NONE) app_dirty();
        return 1;
    }
    if (k->code == K_BACK) { if (k->act == KA_DOWN) cd_close(s, d); return 1; }
    int nb = cd_buttons(d);
    if (d->area == 1) {
        if (k->code == K_LEFT && arrow(k) && d->idx > 0) { d->idx--; app_dirty(); }
        else if (k->code == K_RIGHT && arrow(k) && d->idx + 1 < nb) { d->idx++; app_dirty(); }
        else if (k->code == K_UP && arrow(k)) {
            d->area = 0;
            d->idx = d->mode == 0 ? 24 + (d->idx * 2 < 6 ? d->idx * 2 : 5) : d->mode == 1 ? 3 : 1;
            if (d->mode == 0) cd_try(d, 0xFF000000u | PICKER[d->idx]);
            app_dirty();
        } else if (ok_click(k)) {
            if (d->idx < 3) cd_mode(d, d->idx);
            else cd_save(s, d, "skin");
            if (!d->closed && d->mode == 0) cd_try(d, 0xFF000000u | PICKER[0]);
        }
        return 1;
    }
    switch (d->mode) {
    case 0: {
        int r = d->idx / 6, c = d->idx % 6, to = d->idx;
        if (k->code == K_LEFT && arrow(k) && c > 0) to--;
        if (k->code == K_RIGHT && arrow(k) && c < 5) to++;
        if (k->code == K_UP && arrow(k) && r > 0) to -= 6;
        if (k->code == K_DOWN && arrow(k)) {
            if (r < 4) to += 6;
            else { d->area = 1; d->idx = c / 2 < nb ? c / 2 : nb - 1; app_dirty(); return 1; }
        }
        if (to != d->idx) { d->idx = to; cd_try(d, 0xFF000000u | PICKER[to]); app_dirty(); }
        if (ok_click(k)) { char hex[10]; to_hex(PICKER[d->idx], hex); cd_save(s, d, hex); }
        return 1;
    }
    case 1:
        if (d->idx < 3 && (k->code == K_LEFT || k->code == K_RIGHT)) {
            if (k->act == KA_DOWN || k->act == KA_REPEAT) {
                int dir = k->code == K_RIGHT ? 1 : -1;
                if (d->idx == 0) d->h = fmodf(fmodf(d->h + dir * 6.0f, 360.0f) + 360.0f, 360.0f);
                else if (d->idx == 1) d->s = fminf(1, fmaxf(0, d->s + dir * 0.05f));
                else d->v = fminf(1, fmaxf(0, d->v + dir * 0.05f));
                cd_fine_changed(d);
                app_dirty();
            }
            return 1;                                       /* the row consumes Left/Right */
        }
        if (k->code == K_UP && arrow(k) && d->idx > 0) { d->idx--; app_dirty(); }
        else if (k->code == K_DOWN && arrow(k)) {
            if (d->idx < 3) d->idx++;
            else { d->area = 1; d->idx = 0; }
            app_dirty();
        } else if (ok_click(k) && d->idx == 3) {
            char hex[10];
            to_hex(cd_fine(d), hex);
            cd_save(s, d, hex);
        }
        return 1;
    case 2:
        if (d->idx == 0) {
            if (ok_click(k) && keys_profile() == KP_KEYBOARD) { if (!keys_from_pointer(NULL, NULL)) cd_save_code(s, d); }
            else if (ok_click(k)) { d->kb = 1; app_dirty(); }
            else if (k->code == K_DEL && osk_key(&d->osk, k) == OSK_CHANGED) { cd_code_changed(d); app_dirty(); }
            else if (k->code == K_RIGHT && arrow(k)) { d->idx = 1; app_dirty(); }
            else if (k->code == K_DOWN && arrow(k)) { d->area = 1; d->idx = 0; app_dirty(); }
            return 1;
        }
        if (k->code == K_LEFT && arrow(k)) { d->idx = 0; app_dirty(); }
        else if (k->code == K_DOWN && arrow(k)) { d->area = 1; d->idx = 0; app_dirty(); }
        else if (ok_click(k)) cd_save_code(s, d);
        return 1;
    }
    return 1;
}

static void cd_text(Screen *s, const char *utf8)
{
    Cd *d = s->st;
    if (d->mode == 2 && d->area == 0 && d->idx == 0 && osk_text(&d->osk, utf8) != OSK_NONE) {
        cd_code_changed(d);
        app_dirty();
    }
}

/* ---- drawing ---- */

typedef struct { float x, y, w, h, pad, gap; } Card;

static TextStyle ts_head(void) { return st_font(16, FW_BOLD, 0.5f); }
static TextStyle ts_btn(void) { return st_font(12, FW_SEMIBOLD, 0.1f); }
static TextStyle ts_small(float sp) { return st_font(sp, FW_REGULAR, 0.5f); }

/* the tv-material Button of the dialog: pill, padding 16 x 10 dp, library focus scale 1.1, no frame. Buttons B
 *: lit (focused, or hovered in mouse mode) a white pill with dark text and the soft shadow;
 * otherwise dark glass, the selected one (the active mode) with accent text - never a full accent fill. */
static float pill_w(const char *label, const TextStyle *ts)
{
    float w = ceilf(text_measure(label, ts, NULL).w) + 2 * dp(16);
    return w < dp(58) ? dp(58) : w;
}

static float pill_h(const TextStyle *ts)
{
    float h = text_line_height(ts) + 2 * dp(10);
    return h < dp(40) ? dp(40) : h;
}

static float pill(FocusId id, const char *label, const TextStyle *ts, float x, float y, int focused, int selected,
                  int disabled)
{
    float w = pill_w(label, ts), h = pill_h(ts);
    Rectf r = rectf(x, y, w, h);
    FocusLook f = focus_fx(id, FX_LIB_BUTTON, focused, 0);
    int lit = focus_lit(id, focused);
    gfx_push_scale(x + w / 2, y + h / 2, f.scale);
    if (disabled) gfx_push_alpha(0.4f);
    focus_glow(r, h / 2, &f);                 /* the lit pill's shadow; reports the pointer hit */
    Argb fg;
    if (lit) {
        gfx_rrect(r, h / 2, T.c.ink);
        fg = T.c.background;
    } else {
        w_glass(r, h / 2, 0);
        fg = selected ? T.c.accentLight : T.c.text;
    }
    float tw = text_measure(label, ts, NULL).w;
    text_draw(label, ts, NULL, x + (w - tw) / 2, y + (h - text_line_height(ts)) / 2, fg);
    if (disabled) gfx_pop_alpha();
    gfx_pop_scale();
    return w;
}

static const char *mode_label(int i)
{
    static const StrId L[] = { S_theme_picker_colors, S_theme_picker_fine, S_theme_picker_code, S_theme_from_skin };
    return tr(L[i]);
}

static float mode_h(const Cd *d)
{
    TextStyle sv = st_font(12, FW_REGULAR, 0.5f), hx = st_font(15, FW_BOLD, 0.5f), fs = st_font(15, FW_REGULAR, 0);
    TextStyle sb = st_font(14, FW_BOLD, 0.1f), hint = ts_small(11);
    switch (d->mode) {
    case 0: return 5 * dp(38) + 4 * dp(8);
    case 1: {
        float row = fmaxf(text_line_height(&sv), dp(14)) + 2 * dp(8);
        float top = fmaxf(dp(56), text_line_height(&hx));
        return top + dp(6) + 3 * row + 2 * dp(6) + dp(6) + pill_h(&sb);
    }
    default: {
        float field = text_line_height(&fs) + 2 * dp(12);
        float row = fmaxf(fmaxf(dp(40), field), pill_h(&sb));
        return row + dp(12) + text_line_height(&hint);
    }
    }
}

static Card cd_card(const Cd *d)
{
    Card c;
    TextStyle hs = ts_head(), bt = ts_btn();
    c.w = dp(480);
    c.pad = dp(20);
    c.gap = dp(12);
    float head = fmaxf(dp(26), text_line_height(&hs));
    c.h = c.pad + head + c.gap + mode_h(d) + c.gap + pill_h(&bt) + c.pad;
    float avail = SCREEN_H;
    if (d->mode == 2 && d->kb) avail = SCREEN_H - osk_height(&d->osk);
    c.x = d->live ? dp(16) : (SCREEN_W - c.w) / 2;
    c.y = (avail - c.h) / 2;
    if (c.y < 0) c.y = 0;
    return c;
}

static void track(Rectf r, Argb a, Argb b, int hue)
{
    float rr = r.h / 2;
    if (hue) {
        /* 7 stops at 0, 60 ... 360 degrees: six two-stop pieces between the round ends */
        gfx_circle(r.x + rr, r.y + rr, rr, from_hsv(0, 1, 1));
        gfx_circle(r.x + r.w - rr, r.y + rr, rr, from_hsv(0, 1, 1));
        float x0 = r.x + rr, span = r.w - 2 * rr;
        for (int k = 0; k < 6; k++) {
            Shade sh;
            memset(&sh, 0, sizeof sh);
            sh.horizontal = 1; sh.from = 0; sh.to = 1; sh.n = 2;
            sh.s[0].pos = 0; sh.s[0].c = from_hsv(k * 60.0f, 1, 1);
            sh.s[1].pos = 1; sh.s[1].c = from_hsv((k + 1) * 60.0f, 1, 1);
            /* the gradient covers the full width in Compose; inside the round ends the first/last piece is clipped */
            gfx_shade(rectf(x0 + span * k / 6.0f - (k ? 0.5f : 0), r.y, span / 6.0f + 1, r.h), &sh);
        }
        return;
    }
    gfx_circle(r.x + rr, r.y + rr, rr, a);
    gfx_circle(r.x + r.w - rr, r.y + rr, rr, b);
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 1; sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = a;
    sh.s[1].pos = 1; sh.s[1].c = b;
    gfx_shade(rectf(r.x + rr, r.y, r.w - 2 * rr, r.h), &sh);
}

static void slider(Screen *s, int i, const char *label, const char *value, float frac, Argb a, Argb b, int hue,
                   float x, float y, float w, int focused)
{
    TextStyle ls = st_font(12, FW_REGULAR, 0.5f);
    float lh = text_line_height(&ls), rowh = fmaxf(lh, dp(14)) + 2 * dp(8);
    Rectf row = rectf(x, y, w, rowh);
    /* buttons B: the focused slider is a white row with dark text, no frame */
    FocusId id = fid(s->st, 20, i);
    focus_fx(id, FX_LIST, focused, 0);
    focus_hit_rect(id, row, focused);
    int lit = focus_lit(id, focused);
    if (lit) gfx_rrect(row, rad(RAD_S), T.c.ink);
    float cy = y + rowh / 2, tx = x + dp(10);
    text_draw(label, &ls, NULL, tx, cy - lh / 2, lit ? T.c.background : T.c.textMedium);
    float trx = tx + dp(96) + dp(12), trw = w - dp(10) * 2 - dp(96) - dp(52) - 2 * dp(12);
    Rectf tr_ = rectf(trx, cy - dp(7), trw, dp(14));
    track(tr_, a, b, hue);
    float fr = frac < 0.001f ? 0.001f : frac > 1 ? 1 : frac;
    float box_w = trw * fr, kw = box_w < dp(14) ? box_w : dp(14);
    float kx = trx + box_w - kw;
    gfx_rrect(rectf(kx, cy - dp(7), kw, dp(14)), fminf(kw, dp(14)) / 2, 0xFFFFFFFFu);
    gfx_rrect_stroke(rectf(kx, cy - dp(7), kw, dp(14)), fminf(kw, dp(14)) / 2, dp(2), 0xFF000000u);
    text_draw(value, &ls, NULL, trx + trw + dp(12), cy - lh / 2, lit ? T.c.background : T.c.text);
}

static void cd_draw(Screen *s)
{
    Cd *d = s->st;
    if (d->closed) return;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    Card c = cd_card(d);
    TextStyle hs = ts_head(), bt = ts_btn(), sb = st_font(14, FW_BOLD, 0.1f);
    gfx_rrect(rectf(c.x, c.y, c.w, c.h), rad(RAD_L), T.c.surfaceHigh);
    float x = c.x + c.pad, y = c.y + c.pad, iw = c.w - 2 * c.pad;
    float head = fmaxf(dp(26), text_line_height(&hs));
    w_color_dot(x + dp(13), y + head / 2, dp(13), cd_current(d));
    text_draw(d->title, &hs, NULL, x + dp(26) + dp(10), y + (head - text_line_height(&hs)) / 2, T.c.text);
    y += head + c.gap;
    char buf[32];
    switch (d->mode) {
    case 0: {
        Argb cur = cd_current(d);
        int fi = d->area == 0 ? d->idx : -1;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < 30; i++) {
                if ((pass == 0) == (i == fi)) continue;   /* the focused swatch last */
                Argb col = 0xFF000000u | PICKER[i];
                float sx = x + (i % 6) * (dp(62) + dp(8)), sy = y + (i / 6) * (dp(38) + dp(8));
                w_swatch(fid(s->st, 21, i), col, sx, sy, dp(62), (col & 0xFFFFFF) == (cur & 0xFFFFFF), i == fi);
            }
        break;
    }
    case 1: {
        Argb col = cd_fine(d);
        to_hex(col, buf);
        TextStyle hx = st_font(15, FW_BOLD, 0.5f);
        float top = fmaxf(dp(56), text_line_height(&hx));
        gfx_rrect(rectf(x, y + (top - dp(56)) / 2, dp(120), dp(56)), rad(10), col);
        text_draw(buf, &hx, NULL, x + dp(120) + dp(12), y + (top - text_line_height(&hx)) / 2, T.c.text);
        y += top + dp(6);
        TextStyle ls = st_font(12, FW_REGULAR, 0.5f);
        float rowh = fmaxf(text_line_height(&ls), dp(14)) + 2 * dp(8);
        char v[16];
        snprintf(v, sizeof v, "%d\xC2\xB0", (int)d->h);
        slider(s, 0, tr(S_theme_picker_hue), v, d->h / 360.0f, 0, 0, 1, x, y, iw, d->area == 0 && d->idx == 0);
        y += rowh + dp(6);
        snprintf(v, sizeof v, "%d %%", (int)(d->s * 100));
        slider(s, 1, tr(S_theme_picker_saturation), v, d->s, from_hsv(d->h, 0, d->v), from_hsv(d->h, 1, d->v), 0, x, y,
               iw, d->area == 0 && d->idx == 1);
        y += rowh + dp(6);
        snprintf(v, sizeof v, "%d %%", (int)(d->v * 100));
        slider(s, 2, tr(S_theme_picker_brightness), v, d->v, 0xFF000000u, from_hsv(d->h, d->s, 1), 0, x, y, iw,
               d->area == 0 && d->idx == 2);
        y += rowh + dp(6);
        pill(fid(s->st, 22, 0), tr(S_settings_save), &sb, x, y, d->area == 0 && d->idx == 3, 0, 0);
        break;
    }
    default: {
        TextStyle fs = st_font(15, FW_REGULAR, 0), hint = ts_small(11);
        float field = text_line_height(&fs) + 2 * dp(12);
        float row = fmaxf(fmaxf(dp(40), field), pill_h(&sb));
        Argb pc;
        int ok = parse_hex(d->osk.text, &pc) == 0;
        Rectf sw = rectf(x, y + (row - dp(40)) / 2, dp(40), dp(40));
        if (ok) gfx_rrect(sw, rad(8), pc | 0xFF000000u);
        gfx_rrect_stroke(sw, rad(8), dp(1), T.c.textMuted);
        Rectf fb = rectf(x + dp(40) + dp(12), y + (row - field) / 2, dp(200), field);
        gfx_rrect_stroke(fb, rad(8), dp(1), T.c.textMuted);
        if (!d->kb) focus_hit_rect(fid(s->st, 24, 0), fb, d->area == 0 && d->idx == 0);
        float lh = text_line_height(&fs);
        gfx_push_clip(fb);
        float tw = text_measure(d->osk.text, &fs, NULL).w;
        char pre[OSK_TEXT_MAX];
        snprintf(pre, sizeof pre, "%.*s", d->osk.cursor, d->osk.text);
        float cx = text_measure(pre, &fs, NULL).w;
        text_draw(d->osk.text, &fs, NULL, fb.x + dp(12), fb.y + dp(12), T.c.text);
        if (d->area == 0 && d->idx == 0) gfx_fill(rectf(fb.x + dp(12) + cx, fb.y + dp(12), dp(1), lh), T.c.text);
        (void)tw;
        gfx_pop_clip();
        pill(fid(s->st, 22, 1), tr(S_settings_save), &sb, fb.x + fb.w + dp(12), y + (row - pill_h(&sb)) / 2,
             d->area == 0 && d->idx == 1, 0, !ok);
        y += row + dp(12);
        text_draw(tr(S_theme_picker_code_hint), &hint, NULL, x, y, T.c.textMuted);
        break;
    }
    }
    y = c.y + c.h - c.pad - pill_h(&bt);
    float bx = x;
    for (int i = 0; i < cd_buttons(d); i++) {
        int focused = d->area == 1 && d->idx == i;
        bx += pill(fid(s->st, 23, i), mode_label(i), &bt, bx, y, focused, i == d->mode, 0) + dp(8);
    }
    if (d->mode == 2 && d->kb) osk_draw(&d->osk, (SCREEN_W - 840) / 2, SCREEN_H - osk_height(&d->osk), 1);
}

REGISTER_SCREEN(cd_side_def);
const ScreenDef cd_side_def = {
    "settings_color", sizeof(Cd), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    cd_enter, cd_leave, NULL, NULL, cd_key, cd_text, cd_tick, cd_draw, NULL, NULL
};
REGISTER_SCREEN(cd_dim_def);
const ScreenDef cd_dim_def = {
    "settings_color_dim", sizeof(Cd), SCR_OVERLAY | SCR_MODAL | SCR_SCRIM | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    cd_enter, cd_leave, NULL, NULL, cd_key, cd_text, cd_tick, cd_draw, NULL, NULL
};

void sc_color_open(int node, int live)
{
    CdArg a = { node, live };
    nav_push(live ? &cd_side_def : &cd_dim_def, &a);
    app_dirty();
}
