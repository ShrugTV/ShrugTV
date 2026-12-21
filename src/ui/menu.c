/*
 * In-place choice menu (menu.h). Two Android looks:
 *  glass = 1: the player's panels over video, video theme TV (player_live.md 3.7, 7.1; PlayerMoreMenu and
 *     PlayerQualityMenuOverlay.kt): Panel #F017171C, 1 dp glass(0.15) border, r 16 dp, padding 12 dp; title Bold
 *     TextMuted, 8 dp start / 8 dp bottom; rows r 8 dp, padding 10 x 8 dp, focused fill white.
 *       with icons  (More menu, 280 dp): title 14 sp; icon 20 dp tinted Text (focused Background), 12 dp gap, label
 *                   13 sp, Bold when focused.
 *       without     (quality menu, 260 dp): title 15 sp; a 16 dp box with "✓" Bold 14 sp Accent (focused Background)
 *                   on the checked row, 10 dp gap, label 13 sp, Bold when checked or focused; colour focused
 *                   Background, checked AccentLight, else Text.
 *  glass = 0: the clips ChoiceMenu popup (browse.md 4.3, ClipsCommon.kt ChoiceMenu): 230 dp column, r 14 dp, Panel,
 *     padding 6 dp, 2 dp apart, one ShrugChip per entry (12 sp, Bold + accent text when selected), inset so the
 *     lit chip at 1.10 stays inside the panel; the panel is opaque.
 * Keys (both): Up/Down move without wrap (consumed at the ends), Left/Right consumed, OK picks (click = key up),
 * Back (key down) leaves. A list taller than max_h scrolls with the focus (pivot scrolling of scroll.h).
 * The context menu's list (home.md 3.10) is a ListItem list with switches: the context menu screen (P22) draws it
 * with w_list_row, not with this menu.
 */
#include "menu.h"
#include "focus.h"
#include "gfx.h"
#include "keys.h"
#include "text.h"
#include "theme.h"
#include "widgets.h"

#include <string.h>

/* opaque: Android's #F017171C let the card text behind the popup show through */
#define PANEL_FILL 0xFF17171Cu
/* the chip's focus scale (focus.c FX_BUTTON): the popup's chips are inset so the lit one stays inside the panel */
#define CHIP_SCALE 1.10f

void menu_init(Menu *m, const char *title, int selected)
{
    memset(m, 0, sizeof *m);
    m->title = title;
    m->selected = selected;
    m->focus = selected >= 0 ? selected : 0;
    m->w_dp = 0;                      /* 0 = the look's Android width */
    for (int i = 0; i < MENU_MAX; i++) m->icons[i] = IC_NONE;
}

int menu_add(Menu *m, const char *label, IconId icon)
{
    if (m->n >= MENU_MAX) return -1;
    m->labels[m->n] = label;
    m->icons[m->n] = icon;
    m->disabled[m->n] = 0;
    return m->n++;
}

static int has_icons(const Menu *m)
{
    for (int i = 0; i < m->n; i++) if (m->icons[i] != IC_NONE) return 1;
    return 0;
}

static TextStyle lab(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    return s;
}

/* row heights and the panel geometry, shared by draw and the scroll target */
static float row_h(const Menu *m)
{
    if (!m->glass) return dp(40);                         /* ShrugChip: tv Button min height 40 dp */
    TextStyle ls = lab(13, FW_REGULAR);
    float content = text_line_height(&ls);
    if (has_icons(m) && content < dp(20)) content = dp(20);
    if (!has_icons(m)) {
        TextStyle cs = lab(14, FW_BOLD);
        float ch = text_line_height(&cs);
        if (ch > content) content = ch;
    }
    return content + dp(16);
}

static float gap(const Menu *m) { return m->glass ? 0 : dp(2); }

static float head_h(const Menu *m)
{
    if (!m->glass || !m->title) return 0;
    TextStyle ts = lab(has_icons(m) ? 14 : 15, FW_BOLD);
    return text_line_height(&ts) + dp(8);
}

static float pad(const Menu *m) { return m->glass ? dp(12) : dp(6); }

static float width(const Menu *m)
{
    if (m->w_dp > 0) return dp(m->w_dp);
    if (!m->glass) return dp(230);
    return dp(has_icons(m) ? 280 : 260);
}

float menu_draw(Menu *m, float x, float y, float max_h)
{
    float w = width(m), p = pad(m), rh = row_h(m), g = gap(m), hh = head_h(m);
    float list_h = m->n > 0 ? m->n * rh + (m->n - 1) * g : 0;
    float h = p + hh + list_h + p;
    float view = list_h;
    if (max_h > 0 && h > max_h) { view = max_h - 2 * p - hh; h = max_h; }
    if (m->focus >= m->n) m->focus = m->n > 0 ? m->n - 1 : 0;   /* selected beyond the list: the last entry */
    const Theme *th = m->glass ? &TV : &T;
    gfx_tag("menu");
    gfx_rrect(rectf(x, y, w, h), rad(m->glass ? 16 : 14), PANEL_FILL);
    if (m->glass) {
        Argb border = (Argb)((Uint32)glass_a(0.15f) << 24 | (th->c.ink & 0xFFFFFF));
        gfx_rrect_stroke(rectf(x, y, w, h), rad(16), dp(1), border);
    }
    if (hh > 0) {
        TextStyle ts = lab(has_icons(m) ? 14 : 15, FW_BOLD);
        text_draw(m->title, &ts, NULL, x + p + dp(8), y + p, th->c.textMuted);
    }
    float ly = y + p + hh;
    m->nav.vert.viewport = view;
    m->nav.vert.content = list_h;
    float off = view < list_h ? scroller_offset(&m->nav.vert) : 0;
    /* a list that does not scroll may draw the lit first / last chip's growth into the panel padding */
    float grow = !m->glass && view >= list_h ? rh * (CHIP_SCALE - 1) / 2 : 0;
    gfx_push_clip(rectf(x, ly - grow, w, view + 2 * grow));
    for (int i = 0; i < m->n; i++) {
        float ry = ly + i * (rh + g) - off;
        if (ry + rh < ly || ry > ly + view) continue;
        int f = i == m->focus, sel = i == m->selected;
        const char *label = m->labels[i] ? m->labels[i] : "";
        if (m->disabled[i]) gfx_push_alpha(0.4f);
        if (!m->glass) {
            ButtonSpec b;
            memset(&b, 0, sizeof b);
            b.label = label;
            b.icon = IC_NONE;
            b.kind = sel ? BTN_SELECTED : BTN_PLAIN;
            b.sp = 12;
            b.pad_h_dp = 12;
            b.pad_v_dp = 5;
            float cw = (w - 2 * p) / CHIP_SCALE;   /* lit at 1.10 it fills exactly the padded width */
            b.min_w_dp = cw / 2;
            b.bold = sel;
            b.disabled = m->disabled[i];
            b.start = 1;                          /* full-width chip, label at the start (ref 39) */
            w_button(fid(m, 1, i), &b, x + p + (w - 2 * p - cw) / 2, ry, f, 0);
        } else {
            float rx = x + p, rw = w - 2 * p;
            if (keys_profile() == KP_KEYBOARD) {   /* the Windows mouse: hit and hover */
                focus_hit_rect(fid(m, 1, i), rectf(rx, ry, rw, rh), f);
                f = focus_lit(fid(m, 1, i), f);
            }
            if (f) gfx_rrect(rectf(rx, ry, rw, rh), rad(8), 0xFFFFFFFFu);
            Argb fg;
            float cx = rx + dp(10);
            TextStyle ls = lab(13, FW_REGULAR);
            if (has_icons(m)) {
                fg = f ? th->c.background : th->c.text;
                if (m->icons[i] != IC_NONE) icon_draw(m->icons[i], cx, ry + (rh - dp(20)) / 2, dp(20), fg);
                cx += dp(20) + dp(12);
                if (f) ls.weight = FW_BOLD;
            } else {
                fg = f ? th->c.background : sel ? th->c.accentLight : th->c.text;
                if (sel) {
                    TextStyle cs = lab(14, FW_BOLD);
                    float cw = text_measure("\xE2\x9C\x93", &cs, NULL).w;
                    text_draw("\xE2\x9C\x93", &cs, NULL, cx + (dp(16) - cw) / 2, ry + (rh - text_line_height(&cs)) / 2,
                              f ? th->c.background : th->c.accent);
                }
                cx += dp(16) + dp(10);
                if (f || sel) ls.weight = FW_BOLD;
            }
            TextBox tb = { rx + rw - dp(10) - cx, 1, TXT_LEFT };
            text_draw(label, &ls, &tb, cx, ry + (rh - text_line_height(&ls)) / 2, fg);
        }
        if (m->disabled[i]) gfx_pop_alpha();
    }
    gfx_pop_clip();
    gfx_tag(NULL);
    return h;
}

int menu_key(Menu *m, const KeyEv *k)
{
    if (k->code == K_BACK) return k->act == KA_DOWN ? MENU_BACK : MENU_NONE;
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act != KA_CLICK) return MENU_NONE;
        if (m->focus >= 0 && m->focus < m->n && !m->disabled[m->focus]) { m->selected = m->focus; return MENU_PICKED; }
        return MENU_NONE;
    }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return MENU_NONE;
    if (k->code != K_UP && k->code != K_DOWN) return MENU_NONE;
    if (m->focus >= m->n) m->focus = m->n > 0 ? m->n - 1 : 0;
    int nf = m->focus + (k->code == K_DOWN ? 1 : -1);
    if (nf < 0 || nf >= m->n) return MENU_NONE;
    m->focus = nf;
    float rh = row_h(m), g = gap(m);
    if (m->nav.vert.viewport > 0 && m->nav.vert.content > m->nav.vert.viewport)
        scroller_focus(&m->nav.vert, nf * (rh + g), rh, PIVOT_DEFAULT);
    return MENU_MOVED;
}
