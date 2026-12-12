/*
 * Multiview (P35,; Android MultiviewController.kt, PlayerLayers.kt): a second live stream beside the
 * one that plays, only one of them is heard. It starts from the home hero's Multiview button (NAVF_MULTIVIEW), Menu or
 * a long OK on a card of the channel switcher. Left/Right or the bar button change who is heard, Back ends it; the
 * switcher's OK replaces the first stream only. Zapping is off meanwhile. Channel and chat stay the first stream's.
 * The stream itself is playstart.c's ps_second; media_set_window places the two pictures.
 */
#include "player_int.h"

#include "gfx.h"
#include "icons_ids.h"
#include "img.h"
#include "log.h"
#include "media.h"
#include "playstart.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <string.h>

static struct {
    int on, second_heard, covered, state;
    Item item;
} mv;

int pl_multi_on(void) { return mv.on; }

/* the 16:9 picture of one half of the video area (w, x: the area beside the chat) */
static Rectf half(float x, float w, int second)
{
    float pw = w / 2, ph = pw * 9 / 16;
    return rectf(x + (second ? pw : 0), (SCREEN_H - ph) / 2, pw, ph);
}

static int heard(int second) { return mv.second_heard == second; }

/* the pictures' places for the video area x..x+w (player.c calls it when the chat moves the video) */
void pl_multi_place(float x, float w)
{
    if (!mv.on) { media_set_window(rectf(x, 0, w, SCREEN_H)); return; }
    media_set_window(half(x, w, 0));
    ps_second_window(half(x, w, 1));
}

void pl_set_volume(int pct)
{
    media_set_volume(mv.on && !heard(0) ? 0 : pct);
    if (mv.on) ps_second_volume(heard(1) ? pct : 0);
}

void pl_multi_start(const Item *it)
{
    if (!media2_supported() || !pl.open || pl.builtin != 1 || pl.mode || !it->login[0] || !strcmp(it->login, pl.cur.login))
        return;
    mv.on = 1;
    mv.second_heard = 0;
    mv.state = -1;
    mv.item = *it;
    Rectf va = pl_video_target();
    pl_set_volume(100);
    pl_multi_place(va.x, va.w);
    ps_second(it, half(va.x, va.w, 1), 0);
    LOGI("player", "multiview: %s beside %s", it->login, pl.cur.login);
    pl_publish();
    app_dirty();
}

void pl_multi_stop(void)
{
    if (!mv.on) return;
    mv.on = 0;
    mv.covered = 0;
    ps_second_stop();
    Rectf va = pl_video_target();
    pl_multi_place(va.x, va.w);
    media_set_volume(100);
    pl_publish();
    app_dirty();
}

/* a page over the player: the first stream pauses (pl_pause_scr), the second ends and comes back with the player */
void pl_multi_cover(int covered)
{
    if (!mv.on || mv.covered == covered) return;
    mv.covered = covered;
    Rectf va = pl_video_target();
    if (covered) ps_second_stop();
    else ps_second(&mv.item, half(va.x, va.w, 1), heard(1) ? 100 : 0);
}

static void swap_audio(void)
{
    if (!mv.on) return;
    mv.second_heard = !mv.second_heard;
    pl_set_volume(100);
    app_dirty();
}

static int mv_key(const KeyEv *k)
{
    if (!mv.on || pl.ov != OV_NONE) return 0;
    switch (k->code) {
    case K_LEFT: case K_RIGHT:
        if (k->act == KA_DOWN) swap_audio();
        return 1;
    case K_CH_UP: case K_CH_DOWN: case K_NEXT: case K_PREV:
        return 1;
    default:
        return 0;
    }
}

static int mv_tick(Uint32 now)
{
    (void)now;
    if (!mv.on) return 0;
    int st = ps_second_state();
    if (st == mv.state) return 0;
    mv.state = st;
    return 1;
}

#ifdef SHRUG_DESKTOP
static void pc_picture(const Item *it, Rectf r)      /* no video here: the stream's preview picture */
{
    char url[400];
    if (!it->thumb[0]) return;
    item_pic_url(it->thumb, 960, 540, url, sizeof url);
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    rq.w = (int)r.w;
    rq.h = (int)r.h;
    rq.group = pl.gen;
    rq.visible = 1;
    img_draw(url, &rq, r, 0xFF000000u, 1.0f);
}
#endif

/* under the cards, the chat and the bar: player.c calls it instead of the single picture */
void pl_multi_draw(Rectf va)
{
    Rectf a = half(va.x, va.w, 0), b = half(va.x, va.w, 1);
    gfx_fill(rectf(va.x, 0, va.w, a.y), 0xFF000000u);
    gfx_fill(rectf(va.x, a.y + a.h, va.w, SCREEN_H - a.y - a.h), 0xFF000000u);
#ifdef SHRUG_DESKTOP
    pc_picture(&pl.cur, a);
    if (mv.state == MEDIA_PLAYING) pc_picture(&mv.item, b);
#endif
    if (mv.state != MEDIA_PLAYING) {
        gfx_fill(b, 0xFF000000u);
        const char *name = mv.item.name[0] ? mv.item.name : mv.item.login;
        const char *t = mv.state == MEDIA_ERROR || mv.state == MEDIA_ENDED ? tr(S_player_playback_error) : name;
        TextStyle ts = text_style(14, FW_SEMIBOLD);
        TextBox box = { b.w - dp(40), 2, TXT_CENTER };
        text_draw(t, &ts, &box, b.x + dp(20), b.y + (b.h - text_line_height(&ts)) / 2, T.c.textMuted);
    }
    gfx_rrect_stroke(heard(0) ? a : b, 0, dp(3), T.c.focus);
}

static void mv_event(int pev, const Item *it)
{
    if (pev == PEV_CLOSED) { memset(&mv, 0, sizeof mv); return; }
    if (!mv.on || pev != PEV_ITEM_CHANGED) return;
    /* a recording, a clip, or the second stream itself as the first one */
    if (pl.builtin != 1 || pl.mode || (it && !strcmp(it->login, mv.item.login))) pl_multi_stop();
}

/* Android has two buttons that do the same ("Volume" and "Multiview"); one is enough here */
static int volume_button(PlayerBarButton *out, int max, int *slot)
{
    *slot = 13;
    if (!mv.on || max < 1) return 0;
    memset(&out[0], 0, sizeof out[0]);
    out[0].icon = IC_speaker_wireless;
    out[0].label = S_player_more_volume;
    out[0].run = swap_audio;
    return 1;
}

static const PlayerExt mv_ext = {
    .name = "multiview", .order = 10, .key = mv_key, .tick = mv_tick, .event = mv_event, .bar_buttons = volume_button,
};

REGISTER_INIT(multiview_init, INIT_SERVICES + 64);
int multiview_init(void)
{
    memset(&mv, 0, sizeof mv);
    player_register_ext(&mv_ext);
    return 0;
}

int player_multiview(void) { return mv.on; }
