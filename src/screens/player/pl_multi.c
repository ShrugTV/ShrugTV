/*
 * Multiview (P35,; Android MultiviewController.kt, PlayerLayers.kt): a second live stream beside the
 * one that plays, only one of them is heard. It starts from the home hero's Multiview button (NAVF_MULTIVIEW), Menu or
 * a long OK on a card of the channel switcher. Left/Right or the bar button change who is heard, Back ends it; the
 * switcher's OK replaces the first stream only. Zapping is off meanwhile. Channel and chat stay the first stream's.
 * Two arrangements, changed with a bar button and remembered: two halves, or one large picture
 * on the left and a small one at its lower right, where OK swaps the two (Down and Menu still open the bar). The
 * pictures never overlap: whether the LG's second video plane can lie over the first is not measured.
 * The stream itself is playstart.c's ps_second; media_set_window places the two pictures.
 */
#include "player_int.h"

#include "gfx.h"
#include "icons_ids.h"
#include "img.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "volume.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
    int on, second_heard, covered, state;
    int large_small, second_large;      /* the arrangement, and which stream has the large picture in it */
    Item item;
} mv;

int pl_multi_on(void) { return mv.on; }

/* The edge of the pictures: the control bar's one left and right edge (pl_bar.c BAR_MARGIN), and
 * a gap between them; before, the first picture touched the screen edge. */
#define MV_EDGE dp(48)
#define MV_GAP dp(16)

/* The left and the right 16:9 picture in the video area (w, x: the area beside the chat). Large and small: three
 * quarters and one quarter of the width, their lower edges in line. */
static void places(float x, float w, Rectf *left, Rectf *right)
{
    float all = w - 2 * MV_EDGE - MV_GAP, lw = floorf(mv.large_small ? all * 3 / 4 : all / 2), rw = all - lw;
    float lh = roundf(lw * 9 / 16), rh = roundf(rw * 9 / 16), top = floorf((SCREEN_H - lh) / 2);   /* whole pixels */
    *left = rectf(x + MV_EDGE, top, lw, lh);
    *right = rectf(x + MV_EDGE + lw + MV_GAP, top + lh - rh, rw, rh);
}

static int second_left(void) { return mv.large_small && mv.second_large; }

static Rectf picture(float x, float w, int second)
{
    Rectf l, r;
    places(x, w, &l, &r);
    return second == second_left() ? l : r;
}

static int heard(int second) { return mv.second_heard == second; }

/* the pictures' places for the video area x..x+w (player.c calls it when the chat moves the video) */
void pl_multi_place(float x, float w)
{
    if (!mv.on) { media_set_window(rectf(x, 0, w, SCREEN_H)); return; }
    Rectf a = picture(x, w, 0), b = picture(x, w, 1);
    /* the smaller one first: the one that grows takes the place the other has left */
    if (b.w < a.w) ps_second_window(b);
    media_set_window(a);
    if (b.w >= a.w) ps_second_window(b);
}

static void rearrange(void)
{
    Rectf va = pl_video_area();
    pl_set_volume(100);
    pl_multi_place(va.x, va.w);
    Rectf a = picture(va.x, va.w, 0), b = picture(va.x, va.w, 1);
    LOGI("player", "multiview: %s, first %.0f,%.0f %.0fx%.0f, second %.0f,%.0f %.0fx%.0f, heard %d",
         mv.large_small ? "large and small" : "same size", a.x, a.y, a.w, a.h, b.x, b.y, b.w, b.h, mv.second_heard + 1);
    app_dirty();
}

void pl_set_volume(int pct)
{
    vol_main(mv.on && !heard(0) ? 0 : pct);
    if (mv.on) ps_second_volume(heard(1) ? pct : 0);
}

void pl_multi_start(const Item *it)
{
    if (!media2_supported() || !pl.open || pl.builtin != 1 || pl.mode || !it->login[0] || !strcmp(it->login, pl.cur.login))
        return;
    mv.on = 1;
    mv.second_heard = 0;
    mv.large_small = pref_bool(PREF_pref_multiview_large_small);
    mv.second_large = 0;
    mv.state = -1;
    mv.item = *it;
    Rectf va = pl_video_target();
    pl_set_volume(100);
    pl_multi_place(va.x, va.w);
    ps_second(it, picture(va.x, va.w, 1), 0);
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
    vol_main(100);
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
    else ps_second(&mv.item, picture(va.x, va.w, 1), heard(1) ? 100 : 0);
}

static void swap_audio(void)
{
    if (!mv.on) return;
    mv.second_heard = !mv.second_heard;
    pl_set_volume(100);
    app_dirty();
}

/* the button of the bar: the other arrangement. The stream that is heard gets the large picture */
static void swap_arrangement(void)
{
    if (!mv.on) return;
    mv.large_small = !mv.large_small;
    mv.second_large = mv.second_heard;
    pref_set_bool(PREF_pref_multiview_large_small, mv.large_small);
    rearrange();
    if (!mv.large_small) return;
    char hint[160];
    TRF(hint, sizeof hint, S_webos_multi_swap_hint,
        TA_S(tr(keys_profile() == KP_KEYBOARD ? S_webos_keyhint_enter : S_webos_keyhint_ok)));
    pl_hud(hint, PL_HUD_NOTE_MS);
}

/* OK over the pictures, large and small: the other stream becomes the large one and is heard. After the other
 * extensions (the live card's OK), and the raid and status cards keep theirs. */
static int swap_key(const KeyEv *k)
{
    if (!mv.on || !mv.large_small || pl.ov != OV_NONE || (k->code != K_OK && k->code != K_ENTER)) return 0;
    if ((pl.raid_until && pl.raid_target_id[0] && pl_raid_ready()) || pl.sugg_state == 2 || pl_status_card_shown()) return 0;
    if (k->act == KA_DOWN) {
        mv.second_large = !mv.second_large;
        mv.second_heard = mv.second_large;
        rearrange();
    }
    return 1;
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

#if defined(SHRUG_DESKTOP) && !defined(SHRUG_WINDOWS)   /* the Windows app shows the real videos (#620) */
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

/* The picture's rounded corners: the video plane is square and shows through a punched screen, so the corners are
 * covered in black instead. A ring around the picture, as wide as the radius and clipped to the picture, leaves
 * exactly the four corner pieces outside the rounded inner edge; the ring is baked once per radius (gfx), so this is
 * 8 corner copies and no fill per frame. */
static void round_corners(Rectf r, float radius)
{
    if (radius < 1) return;
    gfx_push_clip(r);
    gfx_rrect_stroke(rectf(r.x - radius, r.y - radius, r.w + 2 * radius, r.h + 2 * radius), 2 * radius, radius,
                     0xFF000000u);
    gfx_pop_clip();
}

/* under the cards, the chat and the bar: player.c calls it instead of the single picture */
void pl_multi_draw(Rectf va)
{
    Rectf l, r;
    places(va.x, va.w, &l, &r);
    Rectf a = second_left() ? r : l, b = second_left() ? l : r;
    gfx_fill(rectf(va.x, 0, va.w, l.y), 0xFF000000u);
    gfx_fill(rectf(va.x, l.y + l.h, va.w, SCREEN_H - l.y - l.h), 0xFF000000u);
    gfx_fill(rectf(va.x, l.y, l.x - va.x, l.h), 0xFF000000u);                    /* the edges and the gap */
    gfx_fill(rectf(l.x + l.w, l.y, r.x - l.x - l.w, l.h), 0xFF000000u);
    gfx_fill(rectf(r.x + r.w, l.y, va.x + va.w - r.x - r.w, l.h), 0xFF000000u);
    if (r.y > l.y) gfx_fill(rectf(r.x, l.y, r.w, r.y - l.y), 0xFF000000u);       /* above the small one */
#if defined(SHRUG_DESKTOP) && !defined(SHRUG_WINDOWS)
    pc_picture(&pl.cur, a);
    if (mv.state == MEDIA_PLAYING) pc_picture(&mv.item, b);
#endif
    if (mv.state != MEDIA_PLAYING) {
        gfx_fill(b, 0xFF000000u);
        const char *name = mv.item.name[0] ? mv.item.name : mv.item.login;
        const char *t = mv.state == MEDIA_ERROR || mv.state == MEDIA_ENDED ? tr(S_player_playback_error) : name;
        TextStyle ts = text_style(14, FW_SEMIBOLD);
        TextBox box = { b.w - dp(40), 2, TXT_CENTER };
        text_draw(t, &ts, &box, b.x + dp(20), b.y + (b.h - text_line_height(&ts)) / 2, TV.c.textMuted);
    }
    /* the pictures with the radius of a card; which one is heard is a state, not a focus: a
     * narrow accent bar under it ("selected" of buttons B), no white ring */
    float radius = rad(10);
    round_corners(a, radius);
    round_corners(b, radius);
    Rectf h = heard(0) ? a : b;
    float bw = h.w / 4, bh = dp(4);
    gfx_tag("mv_heard");
    gfx_rrect(rectf(h.x + (h.w - bw) / 2, h.y + h.h + dp(12), bw, bh), bh / 2, T.c.accent);
    gfx_tag(NULL);
}

static void mv_event(int pev, const Item *it)
{
    if (pev == PEV_CLOSED) { memset(&mv, 0, sizeof mv); return; }
    if (!mv.on || pev != PEV_ITEM_CHANGED) return;
    /* a recording, a clip, or the second stream itself as the first one */
    if (pl.builtin != 1 || pl.mode || (it && !strcmp(it->login, mv.item.login))) pl_multi_stop();
}

/* who is heard, and the arrangement (Android's second button did the same as the first) */
static int mv_buttons(PlayerBarButton *out, int max, int *slot)
{
    *slot = 13;
    if (!mv.on || max < 2) return 0;
    memset(out, 0, 2 * sizeof out[0]);
    out[0].icon = IC_speaker_wireless;
    out[0].label = S_player_more_volume;
    out[0].run = swap_audio;
    out[1].icon = IC_ic_resize_multiview;
    out[1].label = mv.large_small ? S_webos_multi_same_size : S_webos_multi_large_small;
    out[1].run = swap_arrangement;
    return 2;
}

static const PlayerExt mv_ext = {
    .name = "multiview", .order = 10, .key = mv_key, .tick = mv_tick, .event = mv_event, .bar_buttons = mv_buttons,
};
static const PlayerExt swap_ext = { .name = "multiview_swap", .order = 95, .key = swap_key };

REGISTER_INIT(multiview_init, INIT_SERVICES + 64);
int multiview_init(void)
{
    memset(&mv, 0, sizeof mv);
    player_register_ext(&mv_ext);
    player_register_ext(&swap_ext);
    return 0;
}

int player_multiview(void) { return mv.on; }

#ifdef SHRUG_DESKTOP
/* testdrive: "<x>,<y>,<w>x<h>" of a stream's picture */
void pl_multi_window(int second, char *out, size_t n)
{
    Rectf va = pl_video_area(), p = picture(va.x, va.w, second);
    snprintf(out, n, "%.0f,%.0f,%.0fx%.0f", p.x, p.y, p.w, p.h);
}
#endif
