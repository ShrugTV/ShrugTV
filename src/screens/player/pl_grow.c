/*
 * A live stream started from its card: the card's picture grows from its place on the page to the
 * full picture and stands there until the stream's own picture is there, instead of black for 0.3 to 2 s.
 *
 * The start goes first: the player starts the stream and only then asks for the picture (pl_grow_start). It takes what
 * the page had on the screen in its last frame (card_focused_pic); nothing is loaded for it, a card without a picture
 * starts as before. A stream that goes on from a preview or the mini player has its picture at once and gets none;
 * neither do the hero's button (its still is cut to a strip), a zap and the channel switcher.
 *
 * It lies opaque over the video plane, so it has to be gone when there is a video (was a still
 * picture that stayed): the first picture of the stream starts its way out, so does every other end of the loading, and
 * after STAND_MAX_MS the loading ring (pl_cards.c) takes over in any case. A page over the player ends it at once.
 *
 * Cost: the card's picture is copied once into a small layer (the TV's picture textures are not filtered, scaled up
 * they would show their pixels), then one scaled copy per frame. While it only stands it asks for no frames. With
 * "Animations" off there is none of it.
 */
#include "player_int.h"

#include "anim.h"
#include "cards.h"
#include "gfx.h"
#include "img.h"
#include "log.h"
#include "media.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LAYER_KEY 0x67726F7700000000ull   /* "grow" */
#define STAND_MAX_MS 3900                 /* the loading ring comes at 4 s (pl_cards.c SLOW_MS) and draws that frame */
#define PICTURE_LATE_MS 300               /* it plays, but no first picture was reported: waited long enough */
#define POLL_MS 33

static struct {
    int state;                            /* 0 none, 1 grows or stands, 2 goes */
    char url[400];
    ImgReq rq;
    Rectf from;                           /* the card's picture in the page's last frame */
    Uint32 at, gone_at;                   /* app_now() of its first frame, and when it started to go */
    unsigned gen;                         /* the layer's content */
} g;

int pl_grow_state(void) { return g.state; }

void pl_grow_stop(void) { g.state = 0; }

void pl_grow_start(void)
{
    Argb tone;
    g.state = 0;
    if (!anim_enabled() || !pl_is_live() || pl.wait_login || pl_multi_on()) return;
    if (media_has_picture() || media_state() == MEDIA_PLAYING) return;     /* it goes on, the picture is there */
    if (!card_focused_pic(pl.cur.login, g.url, sizeof g.url, &g.rq, &g.from) || !img_tone(g.url, &g.rq, &tone)) return;
    g.rq.group = pl.gen;
    g.at = 0;
    g.gen++;
    g.state = 1;
}

/* 1 = the stream's own picture is there, 2 = none will come (an error, the end), 0 = wait */
static int picture_there(Uint32 now)
{
    if (media_has_picture()) return 1;
    if (pl.status != PS_PLAYING) return pl.status != PS_BUFFERING && pl.status != PS_IDLE ? 2 : 0;
    if (now - pl.playing_since >= PICTURE_LATE_MS) return 1;
    app_dirty_at(now + POLL_MS);
    return 0;
}

/* the card's picture without its round corners, as a texture that is filtered when it is scaled. The corners are cut
 * out of the picture itself: the part inside them, stretched to the edge, lies under it and fills them */
static Layer *picture(void)
{
    char old[16];
    const char *hint = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    snprintf(old, sizeof old, "%s", hint ? hint : "");
    if (!g.at) SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    Layer *l = gfx_cached_layer(LAYER_KEY, g.rq.w, g.rq.h);
    if (!g.at) SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, old[0] ? old : "nearest");   /* unset means nearest */
    if (l && gfx_cached_begin(l, g.gen)) {
        ImgView v = img_get(g.url, &g.rq);
        Rectf all = rectf(0, 0, (float)g.rq.w, (float)g.rq.h);
        int k = (int)ceilf(g.rq.radius * 0.293f);          /* 1 - 1/sqrt(2) */
        SDL_Rect in = { k, k, v.w - 2 * k, v.h - 2 * k };
        if (v.tex && k) gfx_tex(v.tex, &in, all, 0xFFFFFFFFu);
        if (v.tex) gfx_tex(v.tex, NULL, all, 0xFFFFFFFFu);
        gfx_cached_end();
        if (!v.tex) return NULL;
    }
    return l;
}

/* where the stream's picture will be: 16:9 in the video area (it moves while the chat slides in) */
static Rectf full(Rectf va)
{
    float w = va.w, h = w * 9 / 16;
    if (h > va.h) { h = va.h; w = h * 16 / 9; }
    return rectf(va.x + (va.w - w) / 2, va.y + (va.h - h) / 2, w, h);
}

void pl_grow_draw(Rectf va)
{
    if (!g.state) return;
    Layer *l = pl_multi_on() ? NULL : picture();
    if (!l) { pl_grow_stop(); return; }
    Uint32 now = app_now();
    if (!g.at) g.at = now ? now : 1;
    if (g.state == 1) {
        int there = picture_there(now);
        if (there || now - g.at >= STAND_MAX_MS) {
            g.state = 2;
            g.gone_at = now;
            LOGI("player", "card picture: from %.0f,%.0f %.0fx%.0f, %s after %u ms", g.from.x, g.from.y, g.from.w,
                 g.from.h, there == 1 ? "the stream's own" : there ? "no stream" : "still none", now - g.at);
        }
    }
    float a = 1, t = 1;
    Uint32 el = now - g.at + 16;                          /* its first frame already moves */
    if (el < ANIM_LARGE) { t = ease(EASE_COME, (float)el / ANIM_LARGE); app_animating(); }
    if (g.state == 2) {
        el = now - g.gone_at + 16;
        if (el >= ANIM_NORMAL) { pl_grow_stop(); return; }
        a = 1 - ease(EASE_COME, (float)el / ANIM_NORMAL);  /* the stream's picture comes in */
        app_animating();
    }
    Rectf c = g.from, f = full(va);
    gfx_tag("grow");
    gfx_cached_draw(l, rectf(c.x + (f.x - c.x) * t, c.y + (f.y - c.y) * t, c.w + (f.w - c.w) * t, c.h + (f.h - c.h) * t), a);
    gfx_tag(NULL);
}
