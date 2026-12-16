/* The mini player: the live stream goes on in a window at the bottom right while the pages are
 * used. Not in the Android app; the author's wish of 2026-12-15.
 *
 * In the player, Back on a live stream with nothing else to close shows "go on in the mini player?" for MINI_ASK_MS:
 * OK there closes the player into the mini player, a second Back leaves as before (the prompt replaces the double-Back
 * hint). The stream is handed over in playstart (ps_to_mini) and taken back without a new start by ps_play_live of the
 * same stream: the card of that channel, Watch in the hero, or green, Play or P+/P- on the remote. Green in the player goes
 * into the mini player without asking.
 *
 * While it is open: red, or Back on the bottom page (home), closes it; green, Play, Play-pause, P+ or P- open the player
 * again. Every
 * page is drawn as usual, then the window is punched out of it (app.c draw_frame: mini_draw after nav_draw). Into the
 * window and back the picture glides: back to the player it grows first, then the player opens.
 * A failure,
 * the end of the stream, another start or the app going to the background end it. Main thread only. */

#include "player_int.h"
#include "anim.h"
#include "app.h"
#include "events.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "keys.h"
#include "media.h"
#include "playstart.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "toast.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

#define MINI_ASK_MS 4000
#define MINI_W 480.0f                 /* a quarter of the frame's width, 16:9 */
#define MINI_H 270.0f
#define MINI_MARGIN 48.0f             /* from the frame's top and right edge to the panel */
#define MINI_PAD 12.0f                /* panel around the video */
#define MINI_FOOT 64.0f               /* panel below the video: channel and keys */
#define MINI_GLIDE_MS 380             /* full picture <-> window, both ways */

static struct {
    int on;
    int cover;                        /* the player's own stream over a page (Channel button), not a handed-over one */
    Item item;
    Tween glide;                      /* 0 -> 1 while the picture glides between from and to */
    Rectf from, to;
    int gliding;                      /* 1 into the window, 2 out of it (the frame fades out, keys wait) */
    void (*glide_done)(void);
    Rectf placed;                     /* the last window given to the media pipe while gliding */
    KeyCode swallow;                  /* the press that opened or closed it: its UP/CLICK/LONG go nowhere (the OK that
                                         chose the mini player clicked the focused card of home, 2026-12-15 on the LG) */
} mini;

/* the video; the panel around it is MINI_PAD wider on each side and MINI_FOOT taller below (top right, the author) */
Rectf mini_window(void)
{
    return rectf(SCREEN_W - MINI_MARGIN - MINI_PAD - MINI_W, MINI_MARGIN + MINI_PAD, MINI_W, MINI_H);
}

static void swallow(KeyCode c) { mini.swallow = c; }

/* ---- the glide: the picture moves and scales between the full frame (or the player's video
 * area) and the window instead of jumping; the frame around it fades with it. One window call per frame (0.12-0.15 ms
 * on the C3, measured for #554). ---- */

static Rectf lerp_rect(Rectf a, Rectf b, float t)
{
    return rectf(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.w + (b.w - a.w) * t, a.h + (b.h - a.h) * t);
}

static void glide_finish(void *ud)
{
    (void)ud;
    if (!mini.gliding) return;
    void (*done)(void) = mini.glide_done;
    mini.gliding = 0;
    mini.glide_done = NULL;
    app_dirty();
    if (done) done();
}

static void glide_start(Rectf from, Rectf to, int out, void (*done)(void))
{
    mini.from = from;
    mini.to = to;
    mini.gliding = out ? 2 : 1;
    mini.glide_done = done;
    mini.placed = rectf(-1, -1, -1, -1);
    tween_set(&mini.glide, 0.0f);
    tween_to(&mini.glide, 1.0f, MINI_GLIDE_MS, EASE_FAST_OUT_SLOW_IN);
    app_timer(MINI_GLIDE_MS + 10, glide_finish, NULL);
    app_dirty();
}

/* the picture's rect this frame and the frame's opacity; places the picture while it glides */
static Rectf glide_frame(float *alpha)
{
    *alpha = 1.0f;
    if (!mini.gliding) return mini_window();
    float t = tween_value(&mini.glide);
    Rectf r = lerp_rect(mini.from, mini.to, t);
    *alpha = mini.gliding == 2 ? 1.0f - t : t;
    if (r.x != mini.placed.x || r.y != mini.placed.y || r.w != mini.placed.w || r.h != mini.placed.h) {
        media_set_window(r);
        mini.placed = r;
    }
    app_dirty();
    return r;
}

static int player_top(void)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, "player");
}

static TextStyle style(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    s.tracking = 0;
    return s;
}

/* ---- the prompt in the player (a PlayerExt) ---- */

static int asking(void)
{
    return pl.mini_ask_at && app_now() - pl.mini_ask_at < MINI_ASK_MS;
}

static int can_go_mini(void)
{
    return pl.has_item && pl.builtin == 1 && !pl.mode && pl_is_live() && !pl.leaving && !pl.wait_login &&
           !pl.forced_error && !pl.rest && !player_overlay_open() && !player_multiview();
}

static void wake(void *ud) { (void)ud; app_dirty(); }

static int ask_key(const KeyEv *k)
{
    if (asking()) {
        if (k->code == K_OK || k->code == K_ENTER || k->code == K_GREEN) {   /* green: the same shortcut as without the prompt */
            if (k->act == KA_DOWN) { swallow(k->code); pl_leave_to_mini(); }
            return 1;
        }
        if (k->code == K_BACK) {
            if (k->act == KA_DOWN) { pl.mini_ask_at = 0; pl_leave(); }
            return 1;
        }
        if (k->act == KA_DOWN) { pl.mini_ask_at = 0; app_dirty(); }   /* any other key: the prompt goes, the key works */
        return 0;
    }
    /* green: straight into the mini player, without asking */
    if (k->code == K_GREEN && k->act == KA_DOWN && can_go_mini()) { swallow(K_GREEN); pl_leave_to_mini(); return 1; }
    if (k->code != K_BACK || k->act != KA_DOWN || !can_go_mini()) return 0;
    pl.mini_ask_at = app_now();
    if (!pl.mini_ask_at) pl.mini_ask_at = 1;
    app_timer(MINI_ASK_MS + 20, wake, NULL);
    app_dirty();
    return 1;
}

static int ask_tick(Uint32 now)
{
    (void)now;
    if (pl.mini_ask_at && !asking()) { pl.mini_ask_at = 0; return 1; }
    return 0;
}

static void ask_draw(void)
{
    if (!asking()) return;
    TextStyle a = style(20, FW_BOLD), b = style(16, FW_REGULAR);
    const char *q = tr(S_player_mini_ask), *h = tr(S_player_mini_ask_keys);
    float w = text_measure(q, &a, NULL).w;
    float wh = text_measure(h, &b, NULL).w;
    if (wh > w) w = wh;
    w += dp(40);
    float hgt = dp(24) + text_line_height(&a) + dp(6) + text_line_height(&b);
    Rectf r = rectf(SCREEN_W - w - dp(32), SCREEN_H - hgt - dp(32), w, hgt);
    gfx_tag("mini_ask");
    gfx_rrect(r, dp(12), 0xF0202024u);
    gfx_rrect_stroke(r, dp(12), 2, 0x40FFFFFFu);
    text_draw(q, &a, NULL, r.x + dp(20), r.y + dp(12), 0xFFFFFFFFu);
    text_draw(h, &b, NULL, r.x + dp(20), r.y + dp(12) + text_line_height(&a) + dp(6), 0xFFB0B0B8u);
    gfx_tag(NULL);
}

/* last (90): the rewind panel, highlights, the live card and multiview take Back first */
static const PlayerExt ask_ext = { "mini", 90, ask_key, ask_tick, ask_draw, NULL, NULL, NULL, NULL };

/* ---- the mini player over the pages ---- */

static void end(const char *why)
{
    if (!mini.on) return;
    mini.on = 0;
    mini.gliding = 0;
    mini.glide_done = NULL;
    ps_mini_stop();
    fprintf(stderr, "mini: closed (%s)\n", why);
    app_dirty();
}

void mini_begin(const Item *it)
{
    mini.on = 1;
    mini.item = *it;
    fprintf(stderr, "mini: %s\n", it->login);
    app_dirty();
}

int mini_on(void) { return mini.on || mini.cover; }

/* pl_leave_scr, right after mini_begin: the picture glides from where it was in the player into the window */
void mini_glide_from(Rectf from)
{
    if (!mini.on) return;
    glide_start(from, mini_window(), 0, NULL);
}

void mini_cover_begin(const Item *it)
{
    mini.cover = 1;
    mini.item = *it;
    glide_start(pl_video_area(), mini_window(), 0, NULL);
    fprintf(stderr, "mini: %s over a page\n", it->login);
    app_dirty();
}

void mini_cover_end(void)
{
    if (!mini.cover) return;
    mini.cover = 0;
    mini.gliding = 0;
    mini.glide_done = NULL;
    app_dirty();
}

static void cover_pop(void)
{
    for (int i = 0; i < 16 && nav_top() && !player_top(); i++) nav_pop();
}

/* the picture grows back into the player's video area first, then the pages above the player go */
static void cover_back_to_player(void)
{
    if (mini.gliding == 2) return;
    glide_start(mini_window(), pl_video_area(), 1, cover_pop);
}

static void open_player(void)
{
    Item it = mini.item;
    ItemList one;
    memset(&one, 0, sizeof one);
    one.v = &it;
    one.n = 1;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &it;
    a.queue = &one;
    a.index = 0;
    a.start_ms = -1;
    mini.on = 0;                       /* the player takes the stream over (ps_play_live -> preview_promote) */
    nav_go(NAV_PLAYER, &a);
}

/* the picture grows to the full frame over the page, then the player opens on it */
static void back_to_player(void)
{
    if (mini.gliding == 2) return;
    glide_start(mini_window(), rectf(0, 0, SCREEN_W, SCREEN_H), 1, open_player);
}

int mini_key(const KeyEv *k)
{
    if (mini.swallow) {
        if (k->act == KA_DOWN) mini.swallow = 0;          /* a new press */
        else if (k->code == mini.swallow) return 1;
    }
    if (mini.gliding == 2 && (mini.on || mini.cover) && !player_top()) return 1;   /* growing back: keys wait */
    if (mini.cover) {
        if (k->act != KA_DOWN || player_top()) return 0;
        if (k->code == K_GREEN || k->code == K_PLAY || k->code == K_PLAYPAUSE || k->code == K_CH_UP || k->code == K_CH_DOWN) {
            swallow(k->code);
            cover_back_to_player();
            return 1;
        }
        if (k->code == K_RED) { swallow(K_RED); pl_cover_mini_off(); return 1; }
        return 0;
    }
    if (!mini.on || player_is_open()) return 0;
    if (k->act != KA_DOWN) return 0;
    /* the LG Magic Remote has no Play key, but P+/P-, which no page uses */
    if (k->code == K_GREEN || k->code == K_PLAY || k->code == K_PLAYPAUSE || k->code == K_CH_UP || k->code == K_CH_DOWN) {
        swallow(k->code);
        back_to_player();
        return 1;
    }
    if (k->code == K_RED || (k->code == K_BACK && nav_depth() <= 1)) {
        swallow(k->code);
        end(k->code == K_RED ? "red" : "Back");
        return 1;
    }
    return 0;
}

static void panel_draw(int picture);
static void panel_draw_at(Rectf v, float alpha, int picture);

/* app.c, after the pages: the hole for the video and its frame */
void mini_draw(void)
{
    if (mini.cover) {
        if (!player_top()) panel_draw(ps_preview_state() == PREVIEW_NONE && media_has_picture());
        return;
    }
    if (!mini.on) return;
    if (player_is_open()) return;      /* the player took it over and draws the video itself */
    switch (ps_preview_state()) {
    case PREVIEW_FAILED: end("failed"); return;
    case PREVIEW_ENDED: end("ended"); return;
    case PREVIEW_NONE: mini.on = 0; return;   /* another start took the player */
    default: break;
    }
    if (!ps_mini_on()) { mini.on = 0; return; }
    panel_draw(ps_preview_state() == PREVIEW_PICTURE);
}

static void panel_draw(int picture)
{
    float a;
    Rectf v = glide_frame(&a);
    panel_draw_at(v, a, picture);
}

static void panel_draw_at(Rectf v, float a, int picture)
{
    if (a < 0.02f) {                   /* only the picture: the frame is gone */
        if (picture) gfx_punch(v);
        return;
    }
    float sc = v.w / MINI_W;           /* the frame grows and shrinks with the picture */
    float pad = MINI_PAD * sc, foot = MINI_FOOT * sc;
    Rectf panel = rectf(v.x - pad, v.y - pad, v.w + 2 * pad, v.h + pad + foot);
    gfx_tag("mini");
    /* set off from the page: a deep shadow, a dark surface, the accent edge of the Watch button */
    gfx_glow(panel, 16, 56, argb_fade(0xE6000000u, a));
    gfx_rrect(panel, 16, argb_fade(0xFA141418u, a));
    gfx_rrect_stroke(panel, 16, 3, argb_fade(0xFF9146FFu, a));
    gfx_rrect(v, 8, 0xFF000000u);
    if (picture) gfx_punch(v);
    if (a < 0.6f || sc < 0.97f || sc > 1.03f) { gfx_tag(NULL); return; }   /* the line comes once it sits */
    /* live dot and channel on the left, key chips on the right: red close, green full screen */
    TextStyle s = style(15, FW_SEMIBOLD), c = style(11, FW_SEMIBOLD);
    float lh = text_line_height(&s), ch = text_line_height(&c) + 12;
    float ty = v.y + v.h + (MINI_FOOT - lh) / 2;
    float cy = v.y + v.h + (MINI_FOOT - ch) / 2;
#ifdef SHRUG_ANDROID
    /* Android TV and Fire TV pass no colour keys to the app: one chip, Play/Pause brings the player back */
    const char *k[2] = { tr(S_player_mini_full), NULL };
    int nk = 1;
#else
    /* red before green, as on the LG remote (the author, 2026-12-15) */
    const char *k[2] = { tr(S_player_mini_close), tr(S_player_mini_full) };
    int nk = 2;
#endif
    float kw[2] = { 0, 0 }, kx[2] = { 0, 0 }, x = v.x + v.w + 8;
    for (int n = nk - 1; n >= 0; n--) {
        kw[n] = text_measure(k[n], &c, NULL).w + 42;
        x -= 8 + kw[n];
        kx[n] = x;
    }
    gfx_rrect(rectf(v.x + 2, ty + (lh - 12) / 2, 12, 12), 6, 0xFFE91916u);
    const char *name = mini.item.name[0] ? mini.item.name : mini.item.login;
    TextBox tb = { kx[0] - (v.x + 22) - 12, 1, TXT_LEFT };
    text_draw(name, &s, &tb, v.x + 22, ty, 0xFFFFFFFFu);
    for (int n = 0; n < nk; n++) {
        Rectf r = rectf(kx[n], cy, kw[n], ch);
        gfx_rrect(r, ch / 2, 0x26FFFFFFu);
#ifdef SHRUG_ANDROID
        icon_draw(IC_exo_icon_play, r.x + 8, r.y + (ch - 16) / 2, 16, 0xFFE6E6EAu);
#else
        gfx_rrect(rectf(r.x + 10, r.y + (ch - 12) / 2, 12, 12), 6, n ? 0xFF2EBD59u : 0xFFE91916u);
#endif
        text_draw(k[n], &c, NULL, r.x + 28, r.y + 6, 0xFFE6E6EAu);
    }
    gfx_tag(NULL);
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (!a) end("background");
    if (!a && mini.cover) pl_cover_mini_off();
}

int mini_init(void)
{
    player_register_ext(&ask_ext);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    return 0;
}
REGISTER_INIT(mini_init, INIT_SERVICES + 62);
