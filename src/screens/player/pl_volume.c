/*
 * The volume of the Windows app in the player (the level itself: src/play/volume.c).
 * Only with the keyboard profile (vol_ui(): the Windows app, or the PC build with "input_profile keyboard"); the TV and
 * Android never see any of it.
 *  - Keys (keys.c maps them): + and - on the main and the number block and Ctrl+Up/Down are K_VOL_UP/K_VOL_DOWN, a
 *    step of VOL_STEP each, held they repeat; 0 mutes and unmutes. Not while a text field has the focus (the chat's
 *    send field: keys_text_focus()), and 0 only over the picture or the bar.
 *  - The wheel over the video (no overlay, or the bar without "More") is the volume, one step per notch, through
 *    keys_mouse_hook before the key layer makes Up/Down of it. Over the chat it scrolls the chat (chat_panel_mouse).
 *  - The same hook gives the chat field of the side chat the first look at a click (chat_panel_mouse); while it
 *    has the focus a motion over the picture does not open the bar.
 *  - The bar's volume control (pl_bar.c): a click or a drag on its slider sets the level directly, the round button
 *    mutes (OK on it, or a click), Up/Down on the focused button step.
 *  - Every change shows the volume sign: a pill at the top centre of the video with the speaker, a bar and the value,
 *    1.2 s, fading in 120 ms and out 250 ms; not while the bar is open (its slider shows the level, and the info
 *    corner and the clock are where the sign would be).
 */
#include "player_int.h"

#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "volume.h"

#include <stdio.h>
#include <string.h>

#define SIGN_MS 1200

static struct {
    Uint32 until;            /* the sign hides then, 0 = hidden or hiding */
    Tween fade;
    int drag;                /* a drag on the bar's slider runs */
    float mx, my;            /* the pointer's last place (frame px) */
    int have_pos;
} pv;

int pl_volume_icon(void)
{
    if (vol_silent()) return IC_volume_off;
    return vol_level() < 50 ? IC_volume_down : IC_volume_up;
}

int pl_volume_dragging(void) { return pv.drag; }
int pl_volume_sign_shown(void) { return pv.until != 0; }

void pl_volume_sign(void)
{
    pv.until = app_now() + SIGN_MS;
    if (!pv.until) pv.until = 1;
    tween_to(&pv.fade, 1.0f, ANIM_FAST, EASE_COME);
    app_dirty_at(pv.until);
    app_dirty();
}

static void step(int dir)
{
    vol_step(dir);
    pl_volume_sign();
}

static int vk_key(const KeyEv *k)
{
    if (!vol_ui() || keys_text_focus()) return 0;
    if (k->code == K_VOL_UP || k->code == K_VOL_DOWN) {
        if (k->act == KA_DOWN || k->act == KA_REPEAT) step(k->code == K_VOL_UP ? 1 : -1);
        return 1;
    }
    if (k->code == K_0 && (pl.ov == OV_NONE || pl.ov == OV_CONTROLS) && !pl.more_open) {
        if (k->act == KA_DOWN) {
            vol_toggle_mute();
            pl_volume_sign();
        }
        return 1;
    }
    return 0;
}

#ifdef SHRUG_DESKTOP
/* the player is what the user sees and works with: not a page over it, not leaving, not the rest screen */
static int seen(void)
{
    if (!pl.open || pl.leaving || pl.covered || pl.rest || !pl.scr) return 0;
    return nav_top() == pl.scr;
}

static void drag_to(float x)
{
    Rectf t;
    if (!pl_bar_volume_hit(-1, -1, &t) || t.w <= 0) return;
    float f = (x - t.x) / t.w;
    int lvl = (int)(f * 100.0f + 0.5f);
    lvl = lvl < 0 ? 0 : lvl > 100 ? 100 : lvl;
    if (lvl != vol_level() || vol_muted()) vol_set_level(lvl);
    pl_volume_sign();
}

static int wheel_here(void)
{
    if (pl.ov != OV_NONE && !(pl.ov == OV_CONTROLS && !pl.more_open)) return 0;
    if (!pv.have_pos) return 1;          /* the pointer has not moved yet: it rests over the picture */
    Rectf va = pl_video_area();
    return pv.mx >= va.x && pv.mx < va.x + va.w && pv.my >= 0 && pv.my < SCREEN_H;
}

/* keys_mouse_hook: 1 = taken */
static int mouse(const SDL_Event *e)
{
    if (e->type == SDL_MOUSEMOTION) {
        pv.mx = (float)e->motion.x;
        pv.my = (float)e->motion.y;
        pv.have_pos = 1;
    } else if (e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) {
        pv.mx = (float)e->button.x;
        pv.my = (float)e->button.y;
        pv.have_pos = 1;
    }
    if (!vol_ui() || !seen()) { pv.drag = 0; return 0; }
    /* a click into the chat field or beside it while it has the focus */
    /* the wheel over the chat scrolls its lines, unless a list of the player is open */
    int list = pl.ov != OV_NONE && pl.ov != OV_CHAT && !(pl.ov == OV_CONTROLS && !pl.more_open);
    if (!pv.drag && !(e->type == SDL_MOUSEWHEEL && list) && chat_panel_mouse(e)) return 1;
    /* desktop mouse mode: the pointer no longer steers the focus (which opened the bar), so a
     * motion over the picture shows the bar and keeps it up like a desktop player; the hover goes on in keys.c */
    if (e->type == SDL_MOUSEMOTION && !pv.drag && keys_mouse_mode() && wheel_here() && !chat_panel_field_focused()) {
        /* a card over the plain picture that holds the focus (the status card's pills, live or recording) keeps the
         * keys: the pointer hovers and clicks its pills instead of opening the bar, whose open state takes the pills'
         * hit rects away */
        if (pl.ov == OV_NONE && !focus_hit_focused(NULL, NULL)) pl_bar_open(1, 0);
        if (pl.ov == OV_CONTROLS) pl.last_key = app_now();
    }
    switch (e->type) {
    case SDL_MOUSEWHEEL: {
        if (!wheel_here()) return 0;
        int y = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
        if (!y) return 0;                /* the horizontal wheel stays Left/Right */
        for (int n = y < 0 ? -y : y; n > 0 && n <= 5; n--) step(y > 0 ? 1 : -1);
        pl.last_key = app_now();
        return 1;
    }
    case SDL_MOUSEBUTTONDOWN:
        if (e->button.button != SDL_BUTTON_LEFT || pl.ov != OV_CONTROLS || pl.more_open) return 0;
        if (!pl_bar_volume_hit(pv.mx, pv.my, NULL)) return 0;
        pv.drag = 1;
        pl_bar_volume_focus();
        drag_to(pv.mx);
        pl.last_key = app_now();
        return 1;
    case SDL_MOUSEMOTION:
        if (!pv.drag) return 0;
        drag_to(pv.mx);
        pl.last_key = app_now();
        return 1;
    case SDL_MOUSEBUTTONUP:
        if (!pv.drag || e->button.button != SDL_BUTTON_LEFT) return 0;
        pv.drag = 0;
        app_dirty();
        return 1;
    default:
        return 0;
    }
}
#endif

static int vk_tick(Uint32 now)
{
    if (pv.until && (Sint32)(now - pv.until) >= 0) {
        pv.until = 0;
        tween_to(&pv.fade, 0.0f, ANIM_FAST, EASE_GO);
        return 1;
    }
    return !tween_done(&pv.fade);
}

/* the sign: speaker, bar, value, in a pill at the top centre of the video */
static void vk_draw(void)
{
    /* with the bar open its slider shows the level, and the info corner and the clock take the top: no sign then */
    float a = tween_value(&pv.fade) * (1.0f - tween_value(&pl.bar_fade));
    if (a <= 0.003f) return;
    Rectf va = pl_video_area();
    int silent = vol_silent(), lvl = vol_level();
    char val[16];
    const char *txt = val;
    if (silent) txt = tr(S_webos_volume_muted);
    else snprintf(val, sizeof val, "%d", lvl);
    TextStyle ts = text_style(16, FW_SEMIBOLD);
    float tw = text_measure(txt, &ts, NULL).w, numw = text_measure("100", &ts, NULL).w;
    if (tw < numw) tw = numw;
    float h = dp(52), ic = dp(24), track = dp(160);
    float w = dp(20) + ic + dp(16) + track + dp(16) + tw + dp(22);
    float x = va.x + (va.w - w) / 2, y = dp(36);
    if (pl.ov == OV_STATS) {      /* beside the statistics card, below it where a side chat leaves no room (#649) */
        Rectf b = pl_stats_box();
        float left = b.x + b.w + dp(16);
        if (x < left && left + w <= va.x + va.w - dp(16)) x = left;
        else if (x < left) y = b.y + b.h + dp(12);
    }
    y -= (1.0f - a) * dp(12);
    gfx_tag("volume_sign");
    gfx_push_alpha(a);
    gfx_rrect(rectf(x, y, w, h), h / 2, 0xCC000000);
    gfx_rrect_stroke(rectf(x, y, w, h), h / 2, 2, glass_tv(0.2f));
    float cx = x + dp(20);
    icon_draw(pl_volume_icon(), cx, y + (h - ic) / 2, ic, 0xFFFFFFFF);
    cx += ic + dp(16);
    float th = dp(6), ty = y + (h - th) / 2;
    gfx_rrect(rectf(cx, ty, track, th), th / 2, 0x40FFFFFF);
    float fw = track * (float)lvl / 100.0f;
    if (fw > 0) gfx_rrect(rectf(cx, ty, fw, th), th / 2, silent ? 0x80FFFFFF : TV.c.focus);
    cx += track + dp(16);
    text_draw(txt, &ts, NULL, cx, y + (h - text_line_height(&ts)) / 2, silent ? TV.c.textMuted : 0xFFFFFFFF);
    gfx_pop_alpha();
    gfx_tag(NULL);
}

static void vk_event(int pev, const Item *it)
{
    (void)it;
    if (pev != PEV_CLOSED) return;
    pv.until = 0;
    pv.drag = 0;
    tween_set(&pv.fade, 0);
}

static const PlayerExt vol_ext = {
    .name = "volume", .order = 5, .key = vk_key, .tick = vk_tick, .draw = vk_draw, .event = vk_event,
};

REGISTER_INIT(player_volume_init, INIT_SERVICES + 67);
int player_volume_init(void)
{
    memset(&pv, 0, sizeof pv);
    player_register_ext(&vol_ext);
#ifdef SHRUG_DESKTOP
    keys_mouse_hook(mouse);
#endif
    return 0;
}
