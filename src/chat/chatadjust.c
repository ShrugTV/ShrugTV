/*
 * "Adjust chat" (P28, chat-17): LayoutEditorOverlay.kt ChatAdjustOverlay 1:1 (chat.md 1.9, 2.2, 2.3).
 *
 * A box in the middle of the screen (360 dp, Panel fill, 1 dp border glass 0.15, radius 16 dp x cornerScale) with the
 * rows Chat layout, Width, Side, Background (overlay layout only), Text size, Emotes, Height and Placement (height
 * below 100 % only). Up/Down move (no wrap), Left/Right step on key down (repeats step on), OK steps +1 on release,
 * Back closes and goes back to the control bar (the player does that when this returns 0). Every step is applied live
 * and saved at once (ChatAppearance.save); text or emote size changes restart the chat when the box closes. Every
 * opening starts on the first row.
 */
#include "app.h"
#include "anim.h"
#include "chatcfg.h"
#include "gfx.h"
#include "keys.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#define CHATPANEL_DECLS_ONLY
#include "chatpanel.c"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { R_LAYOUT, R_WIDTH, R_SIDE, R_BACKGROUND, R_FONT, R_EMOTES, R_HEIGHT, R_VERTICAL, R__N };

static struct {
    int open;
    int focus;              /* index into the visible rows */
    Spring fade;
    int closing;
    int swallow;            /* OK release/click of the opening press still to come */
} A;

int ca_is_open(void) { return A.open; }

static int rows_visible(int *out)
{
    const ChatAppearance *a = cp_appearance();
    int n = 0;
    out[n++] = R_LAYOUT;
    out[n++] = R_WIDTH;
    out[n++] = R_SIDE;
    if (a->layout == CHAT_LAYOUT_OVERLAY) out[n++] = R_BACKGROUND;
    out[n++] = R_FONT;
    out[n++] = R_EMOTES;
    out[n++] = R_HEIGHT;
    if (a->height_percent < 100) out[n++] = R_VERTICAL;
    return n;
}

void ca_open(void)
{
    A.open = 1;
    A.closing = 0;
    A.focus = 0;
    A.swallow = 1;
    spring_snap(&A.fade, 0);
    spring_to(&A.fade, 1, 400);
    app_dirty();
}

void ca_close(void)
{
    if (!A.open) return;
    A.open = 0;
    A.closing = 0;
    app_dirty();
}

static void step(int row, int d)
{
    ChatAppearance *a = cp_appearance();
    switch (row) {
    case R_LAYOUT: chat_step_layout(a, d); break;
    case R_WIDTH: chat_step_width(a, d); break;
    case R_SIDE: chat_toggle_position(a); break;
    case R_BACKGROUND: chat_step_opacity(a, d); break;
    case R_FONT: chat_step_font(a, d); break;
    case R_EMOTES: chat_step_emote(a, d); break;
    case R_HEIGHT: chat_step_height(a, d); break;
    case R_VERTICAL: chat_step_vertical(a, d); break;
    default: return;
    }
    /* the focused row may move when a row before it appears or goes (Background) */
    cp_appearance_changed();
}

int ca_key(const KeyEv *k)
{
    if (!A.open) return 0;
    /* the release of the OK that opened the box (on the bar) must not step the first row */
    if (k->act == KA_DOWN) A.swallow = 0;
    else if (A.swallow && (k->code == K_OK || k->code == K_ENTER)) return 1;
    int rows[R__N], n = rows_visible(rows);
    if (A.focus >= n) A.focus = n - 1;
    int row = rows[A.focus];
    int down = k->act == KA_DOWN || k->act == KA_REPEAT;
    switch (k->code) {
    case K_UP:
        if (down && A.focus > 0) A.focus--;
        return 1;
    case K_DOWN:
        if (down && A.focus < n - 1) A.focus++;
        return 1;
    case K_LEFT:
        if (down) step(row, -1);
        return 1;
    case K_RIGHT:
        if (down) step(row, 1);
        return 1;
    case K_OK: case K_ENTER:
        if (k->act == KA_CLICK || k->act == KA_LONG) step(row, 1);
        return 1;
    case K_BACK:
        if (k->act == KA_DOWN) {
            ca_close();
            cp_adjust_closed();
            return 0;          /* the player goes back to the control bar */
        }
        return 1;
    default:
        return 0;
    }
}

int ca_tick(Uint32 now)
{
    (void)now;
    return !spring_done(&A.fade);
}

static void value_text(int row, char *out, size_t n)
{
    const ChatAppearance *a = cp_appearance();
    switch (row) {
    case R_LAYOUT: {
        int id = a->layout == CHAT_LAYOUT_OVERLAY ? S_chat_layout_overlay
               : a->layout == CHAT_LAYOUT_TRANSPARENT ? S_chat_layout_transparent : S_chat_layout_side_by_side;
        snprintf(out, n, "%s", tr(id));
        break;
    }
    case R_WIDTH: {
        int w = (int)chat_appearance_width_dp(a);
        if (a->width_value == 0) TRF(out, n, S_chat_adjust_width_auto, TA_D(w));
        else snprintf(out, n, "%d dp", w);
        break;
    }
    case R_SIDE: snprintf(out, n, "%s", tr(a->on_left ? S_chat_adjust_left : S_chat_adjust_right)); break;
    case R_BACKGROUND: snprintf(out, n, "%d %%", a->opacity_index * 10); break;
    case R_FONT: snprintf(out, n, "%d sp", (int)chat_appearance_text_sp(a)); break;
    case R_EMOTES:
        snprintf(out, n, "%s", tr(!strcmp(a->emote_value, "0") ? S_chat_adjust_emotes_normal : S_chat_adjust_emotes_bigger));
        break;
    case R_HEIGHT: snprintf(out, n, "%d %%", a->height_percent); break;
    case R_VERTICAL: {
        int id = a->vertical == CHAT_VERTICAL_TOP ? S_chat_adjust_top
               : a->vertical == CHAT_VERTICAL_MIDDLE ? S_chat_adjust_middle : S_chat_adjust_bottom;
        snprintf(out, n, "%s", tr(id));
        break;
    }
    default: out[0] = 0;
    }
}

static int label_of(int row)
{
    switch (row) {
    case R_LAYOUT: return S_settings_title_chat_layout;
    case R_WIDTH: return S_chat_adjust_width;
    case R_SIDE: return S_chat_adjust_position;
    case R_BACKGROUND: return S_chat_adjust_background;
    case R_FONT: return S_chat_adjust_font;
    case R_EMOTES: return S_chat_adjust_emotes;
    case R_HEIGHT: return S_chat_adjust_height;
    default: return S_chat_adjust_vertical;
    }
}

void ca_draw(void)
{
    if (!A.open) return;
    float alpha = spring_value(&A.fade);
    if (alpha <= 0.004f) return;
    int rows[R__N], n = rows_visible(rows);
    if (A.focus >= n) A.focus = n - 1;
    const float W = dp(360), PAD = dp(12), RP = dp(10);
    TextStyle title = text_style(15, FW_BOLD);
    TextStyle label = text_style(14, FW_REGULAR);
    TextStyle value = text_style(14, FW_SEMIBOLD);
    TextStyle hint = text_style(12, FW_REGULAR);
    float th = text_line_height(&title), lh = text_line_height(&label), vh = text_line_height(&value);
    float rh = (lh > vh ? lh : vh) + 2 * RP;
    float hh = text_line_height(&hint);
    float H = PAD + th + dp(8) + rh * (float)n + dp(8) + hh + PAD;
    float x = roundf((SCREEN_W - W) / 2), y = roundf((SCREEN_H - H) / 2);
    gfx_push_alpha(alpha);
    gfx_tag("chat_adjust");
    Rectf box = rectf(x, y, W, H);
    gfx_rrect(box, rad(16), ARGB(0xF0, TV.c.surface));
    gfx_rrect_stroke(box, rad(16), dp(1), glass(0.15f));
    float cy = y + PAD;
    text_draw(tr(S_player_more_chat_position), &title, NULL, x + PAD + dp(8), cy, TV.c.textMuted);
    cy += th + dp(8);
    float cw = W - 2 * PAD;
    for (int i = 0; i < n; i++) {
        int f = i == A.focus;
        Rectf r = rectf(x + PAD, cy, cw, rh);
        if (f) gfx_rrect(r, rad(8), 0xFFFFFFFFu);
        Argb col = f ? TV.c.background : TV.c.text;
        text_draw(tr(label_of(rows[i])), &label, NULL, r.x + RP, cy + (rh - lh) / 2, col);
        char v[96], s[128];
        value_text(rows[i], v, sizeof v);
        snprintf(s, sizeof s, "\xE2\x97\x80  %s  \xE2\x96\xB6", v);
        float vw = text_measure(s, &value, NULL).w;
        text_draw(s, &value, NULL, r.x + r.w - RP - vw, cy + (rh - vh) / 2, col);
        cy += rh;
    }
    cy += dp(8);
    text_draw(tr(S_chat_adjust_hint), &hint, NULL, x + PAD + dp(8), cy, TV.c.textMuted);
    gfx_tag(NULL);
    gfx_pop_alpha();
}
