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
 * A pointer click on the window (Magic Remote, mouse in the Windows app) opens the player too; the window shields the
 * page under it from the pointer.
 *
 * At rest (for the OLED): MINI_CHROME_MS after the last key or pointer move the frame, the accent
 * edge and the key chips fade out (only the picture stays), after MINI_DIM_MS the page under it darkens, after the
 * rest time (pref_player_rest_after, at least MINI_REST_MIN_MS) it closes. Any key brings everything back at once.
 *
 * Robust: a failure or a stall gets one new start of the same stream at the live edge, then it
 * closes with a toast; the end of the stream closes it with a toast. The app going to the background stops it; back
 * within MINI_BG_KEEP_MS it starts again at the live edge, later it stays closed. Another start ends it. Main thread
 * only. */

#include "player_int.h"
#include "anim.h"
#include "app.h"
#include "clock.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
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
/* at rest (the values of the ticket) */
#define MINI_CHROME_MS 3000           /* frame, edge and chips stay this long after the last key ... */
#define MINI_CHROME_FADE_MS 400       /* ... then fade out */
#define MINI_DIM_MS 30000             /* the page under it darkens after this long ... */
#define MINI_DIM_FADE_MS 600
#define MINI_DIM_ALPHA 0.55f          /* ... to this */
#define MINI_REST_MIN_MS (10 * 60000) /* closes after pref_player_rest_after, but not before the previews' 10 min */
/* robust */
#define MINI_WATCH_MS 500             /* the watch: stall, the new start, the rest time; a timer, it draws nothing */
#define MINI_STALL_MS 10000           /* no picture moving this long: a stall */
#define MINI_RESTART_MS 20000         /* the new start has this long to reach the pipeline */
#define MINI_RETRY_RESET_MS 30000     /* playing this long after a new start: the next failure gets its retry again */
#define MINI_BG_KEEP_MS (5 * 60000)   /* back from the background within this: start again, else stay closed */

static struct {
    int on;
    int cover;                        /* the player's own stream over a page (Channel button), not a handed-over one */
    Item item;
    Tween glide;                      /* 0 -> 1 while the picture glides between from and to */
    Rectf from, to;
    int gliding;                      /* 1 into the window, 2 out of it (the frame fades out, keys wait) */
    void (*glide_done)(void);
    Rectf placed;                     /* the last window given to the media pipe */
    KeyCode swallow;                  /* the press that opened or closed it: its UP/CLICK/LONG go nowhere (the OK that
                                         chose the mini player clicked the focused card of home, 2026-12-15 on the LG) */
    /* the pointer */
    Rectf hit;                        /* what the last frame drew of it (frame px); w 0 = nothing */
    int ptr_in;                       /* the pointer is over it: the page under it has no hover */
    int ptr_down;                     /* the left button went down on it: its release opens the player */
    /* robust */
    AppTimer watch;
    int restarting;                   /* a new start of the same stream is on its way into the window */
    Uint32 restart_at;
    int retried;                      /* the one retry is used */
    Uint32 restarted_at;              /* the new start reached the window (MINI_RETRY_RESET_MS) */
    int bg;                           /* stopped in the background, may start again */
    int64_t bg_wall;
    long stall_pos;
    Uint32 stall_since;               /* 0 = the picture moves */
    /* at rest, on the wall clock so a test can move it */
    Uint32 seen_key;
    int64_t key_wall;
    int faded;                        /* the last frame drew it faded or the page darkened */
    float drawn_chrome, drawn_dim;    /* testdrive mini_is */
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
    app_timer(anim_still() ? 1 : MINI_GLIDE_MS + 10, glide_finish, NULL);
    app_dirty();
}

static void place(Rectf r)
{
    if (r.x == mini.placed.x && r.y == mini.placed.y && r.w == mini.placed.w && r.h == mini.placed.h) return;
    media_set_window(r);
    mini.placed = r;
}

/* the picture's rect this frame and the frame's opacity; places the picture where it changed */
static Rectf glide_frame(float *alpha)
{
    *alpha = 1.0f;
    if (!mini.gliding) {
        /* the Windows app's pages are wider than the player (their title bar) and its window changes size: the place
         * moves then, and the picture with it */
        Rectf w = mini_window();
        place(w);
        return w;
    }
    float t = tween_value(&mini.glide);
    Rectf r = lerp_rect(mini.from, mini.to, t);
    *alpha = mini.gliding == 2 ? 1.0f - t : t;
    place(r);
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

/* Back asks only where it would leave the player: a raid card or the next-channel card takes it first (player.c
 * back_key), else the prompt took Back and OK on the raid card went into the mini player */
static int can_go_mini(void)
{
    return pl.has_item && pl.builtin == 1 && !pl.mode && pl_is_live() && !pl.leaving && !pl.wait_login &&
           !pl.forced_error && !pl.rest && !pl.raid_until && pl.sugg_state != 2 && !player_overlay_open() &&
           !player_multiview();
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

static void watch_start(void);

/* closes it; toast: a string id for a toast that says why (0 = none) */
static void end_toast(const char *why, int toast)
{
    if (!mini.on) return;
    mini.on = 0;
    mini.gliding = 0;
    mini.glide_done = NULL;
    mini.bg = 0;
    mini.hit.w = 0;
    if (mini.restarting) { mini.restarting = 0; ps_stop(); }   /* not in the window yet: the player's start */
    else ps_mini_stop();
    fprintf(stderr, "mini: closed (%s)\n", why);
    LOGI("mini", "closed (%s)", why);
    if (toast) toast_system(tr(toast));
    app_dirty();
}

static void end(const char *why) { end_toast(why, 0); }

static void mark_key(void)
{
    mini.seen_key = keys_last_interaction();
    mini.key_wall = wall_ms();
}

void mini_begin(const Item *it)
{
    mini.on = 1;
    mini.item = *it;
    mini.retried = 0;
    mini.restarting = 0;
    mini.bg = 0;
    mini.stall_since = 0;
    mini.stall_pos = -1;
    mark_key();
    watch_start();
    fprintf(stderr, "mini: %s\n", it->login);
    app_dirty();
}

/* ---- robust: one new start of the same stream at the live edge ----
 * playstart.c belongs to P18, so the mini player starts it again from here: ps_play_live as the player would (the
 * start path's own retries and stall watch apply while it is not in the window), then ps_to_mini once the pipeline
 * loads. The page stays opaque around the window, so the picture is not seen before. */
static void restart(const char *why)
{
    Item it = mini.item;
    ItemList one;
    memset(&one, 0, sizeof one);
    one.v = &it;
    one.n = 1;
    ps_mini_stop();                    /* not taken over: a new start */
    ps_play_live(&one, 0);
    media_set_window(mini_window());
    mini.restarting = 1;
    mini.restart_at = app_now();
    mini.stall_since = 0;
    mini.stall_pos = -1;
    fprintf(stderr, "mini: %s starts again (%s)\n", mini.item.login, why);
    LOGI("mini", "%s starts again at the live edge (%s)", mini.item.login, why);
    app_dirty();
}

/* a failure or a stall: the one retry, then closed with a toast */
static void failed(const char *why)
{
    if (!mini.retried) {
        mini.retried = 1;
        ps_forget_token(mini.item.login);   /* a new token: the kept one (< 50 s) may be what failed */
        restart(why);
        return;
    }
    const char *err = ps_error();
    int offline = err && !strcmp(err, "Channel offline");
    end_toast(why, offline ? S_player_stream_ended : S_player_playback_error);
}

/* the new start: into the window once the pipeline loads */
static void restart_poll(Uint32 now)
{
    int st = media_state();
    if ((st == MEDIA_LOADING || st == MEDIA_PLAYING) && ps_to_mini(mini_window())) {
        mini.restarting = 0;
        mini.restarted_at = now ? now : 1;
        fprintf(stderr, "mini: %s back in the window after %u ms\n", mini.item.login, now - mini.restart_at);
        app_dirty();
        return;
    }
    if (st == MEDIA_ERROR || now - mini.restart_at > MINI_RESTART_MS) {
        mini.retried = 1;              /* that was the retry */
        failed(st == MEDIA_ERROR ? "the new start failed" : "the new start timed out");
    }
}

/* a stall: the state loads, or plays while its position stands still, for MINI_STALL_MS */
static void stall_check(Uint32 now)
{
    int st = media_state();
    long pos = media_position_ms();
    int moves = pos < 0 || pos != mini.stall_pos;
    mini.stall_pos = pos;
    if (st == MEDIA_PLAYING && moves) { mini.stall_since = 0; return; }
    if (st != MEDIA_PLAYING && st != MEDIA_LOADING) { mini.stall_since = 0; return; }
    if (!mini.stall_since) { mini.stall_since = now ? now : 1; return; }
    if (now - mini.stall_since >= MINI_STALL_MS) {
        mini.stall_since = 0;
        failed(st == MEDIA_LOADING ? "stall (loading)" : "stall (frozen)");
    }
}

static long rest_ms(void)
{
    long mins = pref_int(PREF_pref_player_rest_after);
    if (mins <= 0) return 0;           /* never */
    long ms = mins * 60000L;
    return ms < MINI_REST_MIN_MS ? MINI_REST_MIN_MS : ms;
}

static void watch_tick(void *ud)
{
    (void)ud;
    if (!mini.on && !mini.cover) {
        app_timer_cancel(mini.watch);
        mini.watch = 0;
        return;
    }
    Uint32 now = app_now();
    if (keys_last_interaction() != mini.seen_key) mark_key();
    long rest = rest_ms();
    /* in cover mode the player screen stays on the stack under the pages (player_is_open() is 1), so only its being on
     * top counts there */
    int covered = mini.cover ? !player_top() : !player_top() && !player_is_open();
    if (rest > 0 && !mini.bg && covered && wall_ms() - mini.key_wall >= rest) {
        fprintf(stderr, "mini: rest after %ld min without a key\n", rest / 60000);
        if (mini.cover) pl_cover_mini_off();
        else end("rest");
        return;
    }
    if (mini.cover || mini.bg || player_is_open()) return;
    if (mini.restarting) { restart_poll(now); return; }
    if (!ps_mini_on()) return;
    int pst = ps_preview_state();
    if (pst == PREVIEW_FAILED || pst == PREVIEW_ENDED) { app_dirty(); return; }   /* mini_draw handles it */
    if (mini.restarted_at && now - mini.restarted_at >= MINI_RETRY_RESET_MS && media_has_picture()) {
        mini.restarted_at = 0;
        mini.retried = 0;
    }
    stall_check(now);
}

static void watch_start(void)
{
    if (!mini.watch) mini.watch = app_every(MINI_WATCH_MS, watch_tick, NULL);
}

int mini_on(void) { return mini.on || mini.cover; }
int mini_current(Item *out)
{
    if (!mini.on || mini.bg) return 0;
    *out = mini.item;
    return 1;
}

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
    mark_key();
    watch_start();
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
    mini.hit.w = 0;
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
    mini.restarting = 0;               /* a new start on its way: the player's ps_play_live starts it itself */
    mini.hit.w = 0;
    nav_go(NAV_PLAYER, &a);
}

/* the picture grows to the full frame over the page, then the player opens on it */
static void back_to_player(void)
{
    if (mini.gliding == 2) return;
    glide_start(mini_window(), rectf(0, 0, SCREEN_W, SCREEN_H), 1, open_player);
}

/* ---- at rest ---- */

static float fade_t(float t) { return ease(EASE_FAST_OUT_SLOW_IN, t <= 0 ? 0 : t >= 1 ? 1 : t); }

/* the frame's opacity and the page's darkening for this frame; asks for the frames of a fade, else for the frame at
 * the next step (a resting mini player draws nothing in between) */
static void rest_look(float *chrome, float *dim)
{
    Uint32 now = app_now(), idle = now - keys_last_interaction();
    *chrome = 1.0f;
    *dim = 0.0f;
    if (idle < MINI_CHROME_MS) {
        app_dirty_at(now + (MINI_CHROME_MS - idle));
        return;
    }
    if (idle < MINI_CHROME_MS + MINI_CHROME_FADE_MS) {
        *chrome = 1.0f - fade_t((float)(idle - MINI_CHROME_MS) / MINI_CHROME_FADE_MS);
        app_dirty();
        return;
    }
    *chrome = 0.0f;
    if (idle < MINI_DIM_MS) {
        app_dirty_at(now + (MINI_DIM_MS - idle));
        return;
    }
    if (idle < MINI_DIM_MS + MINI_DIM_FADE_MS) {
        *dim = MINI_DIM_ALPHA * fade_t((float)(idle - MINI_DIM_MS) / MINI_DIM_FADE_MS);
        app_dirty();
        return;
    }
    *dim = MINI_DIM_ALPHA;
}

/* a key or a pointer move: everything back at once, also when the page does not draw for it */
static void rest_wake(void)
{
    if (mini.faded) app_dirty();
}

/* ---- the pointer ---- */

static int over(float x, float y)
{
    Rectf r = mini.hit;
    return r.w > 0 && x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static int shown(void)
{
    if (mini.cover) return !player_top();
    return mini.on && !player_is_open();
}

static void ptr_open(void)
{
    if (mini.cover) cover_back_to_player();
    else back_to_player();
}

int mini_pointer(const SDL_Event *e)
{
    if (!shown() || mini.hit.w <= 0) {
        mini.ptr_in = mini.ptr_down = 0;
        return 0;
    }
    if (e->type == SDL_MOUSEMOTION) {
        if (e->motion.which == SDL_TOUCH_MOUSEID) return 0;
        int in = over((float)e->motion.x, (float)e->motion.y);
        if (in) {
            rest_wake();
            if (!mini.ptr_in) focus_pointer_leave();   /* the card under it loses its hover */
            mini.ptr_in = 1;
            return 1;
        }
        mini.ptr_in = 0;
        return 0;                      /* off it: the page's pointer as before */
    }
    if (e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) {
        if (e->button.which == SDL_TOUCH_MOUSEID) return 0;
        int in = over((float)e->button.x, (float)e->button.y);
        if (e->type == SDL_MOUSEBUTTONUP) {
            if (e->button.button != SDL_BUTTON_LEFT || !mini.ptr_down) return in && e->button.button == SDL_BUTTON_RIGHT;
            mini.ptr_down = 0;
            if (in && mini.gliding != 2) {
                fprintf(stderr, "mini: pointer click, back to the player\n");
                ptr_open();
            }
            return 1;                  /* a press that began on it ends there, wherever it is released */
        }
        if (!in) return 0;
        rest_wake();
        if (e->button.button == SDL_BUTTON_LEFT) mini.ptr_down = 1;
        return e->button.button == SDL_BUTTON_LEFT || e->button.button == SDL_BUTTON_RIGHT;   /* no menu of the card under it */
    }
    if (e->type == SDL_MOUSEWHEEL) return mini.ptr_in;   /* the page under it does not scroll */
    return 0;
}

int mini_key(const KeyEv *k)
{
    if (k->act == KA_DOWN && (mini.on || mini.cover)) {
        rest_wake();
        mark_key();                    /* the rest time counts from here (the watch would see it only later) */
    }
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
static void panel_draw_at(Rectf v, float alpha, float chrome, int picture);

/* app.c, after the pages: the hole for the video and its frame */
void mini_draw(void)
{
    mini.hit.w = 0;
    mini.faded = 0;
    if (mini.cover) {
        if (!player_top()) panel_draw(ps_preview_state() == PREVIEW_NONE && media_has_picture());
        return;
    }
    if (!mini.on) return;
    if (player_is_open()) return;      /* the player took it over and draws the video itself */
    if (mini.bg) return;
    if (mini.restarting) { panel_draw(0); return; }   /* black until the new start is in the window */
    switch (ps_preview_state()) {
    case PREVIEW_FAILED: failed("failed"); if (mini.on) panel_draw(0); return;
    case PREVIEW_ENDED: end_toast("ended", S_player_stream_ended); return;
    case PREVIEW_NONE: mini.on = 0; return;   /* another start took the player */
    default: break;
    }
    if (!ps_mini_on()) { mini.on = 0; return; }
    panel_draw(ps_preview_state() == PREVIEW_PICTURE);
}

static void panel_draw(int picture)
{
    float a, chrome, dim;
    Rectf v = glide_frame(&a);
    rest_look(&chrome, &dim);
    if (mini.gliding) chrome = 1.0f, dim = 0.0f;   /* the glide fades the frame itself */
    mini.faded = chrome < 1.0f || dim > 0.0f;
    mini.drawn_chrome = chrome;
    mini.drawn_dim = dim;
    if (dim > 0.004f) {                /* the page darkens around the window, not the picture */
        gfx_tag("mini_dim");
        gfx_scrim(argb_fade(0xFF000000u, dim));
        gfx_tag(NULL);
    }
    panel_draw_at(v, a, chrome, picture);
}

static void panel_draw_at(Rectf v, float a, float chrome, int picture)
{
    float sc = v.w / MINI_W;           /* the frame grows and shrinks with the picture */
    float pad = MINI_PAD * sc, foot = MINI_FOOT * sc;
    Rectf panel = rectf(v.x - pad, v.y - pad, v.w + 2 * pad, v.h + pad + foot);
    float fa = a * chrome;             /* the frame: the glide's fade and the rest's */
    /* the pointer: what is drawn of it shields the page under it; last drawn, so it lies on top */
    Rectf hit = fa < 0.02f ? v : panel;
    mini.hit = gfx_frame_rect(hit);
    focus_hit_rect(fid_str(&mini, "mini"), hit, 0);
    if (fa < 0.02f) {                  /* only the picture: the frame is gone */
        gfx_rrect(v, 8, 0xFF000000u);
        if (picture) gfx_punch(v);
        return;
    }
    gfx_tag("mini");
    /* set off from the page: a deep shadow, a dark surface and the glass edge of buttons B (1.5 dp white at 18 %); the
     * window has no keyboard focus, so a permanent accent ring read as one. Under the pointer
     * (Windows) a white edge, as a hovered card has. */
    int lit = focus_lit(fid_str(&mini, "mini"), 0);
    gfx_glow(panel, 16, 56, argb_fade(0xE6000000u, fa));
    gfx_rrect(panel, 16, argb_fade(0xFA141418u, fa));
    if (lit) gfx_rrect_stroke(panel, 16, dp(2), argb_fade(0xFFFFFFFFu, fa));
    else gfx_rrect_stroke(panel, 16, dp(1.5f), argb_fade(0x2EFFFFFFu, fa));
    gfx_rrect(v, 8, 0xFF000000u);
    if (picture) gfx_punch(v);
    if (a < 0.6f || sc < 0.97f || sc > 1.03f || chrome < 0.02f) { gfx_tag(NULL); return; }   /* the line comes once it sits */
    a = chrome;                        /* the line fades with the rest */
    /* live dot and channel on the left, key chips on the right: red close, green full screen */
    TextStyle s = style(15, FW_SEMIBOLD), c = style(11, FW_SEMIBOLD);
    float lh = text_line_height(&s), ch = text_line_height(&c) + 12;
    float ty = v.y + v.h + (MINI_FOOT - lh) / 2;
    float cy = v.y + v.h + (MINI_FOOT - ch) / 2;
    /* red before green, as on the LG remote (the author, 2026-12-15); the keyboard (Windows app) names F2 and F3, its
     * stand-ins, as caps (keys.h input profile); Android TV and Fire TV: one chip, Play/Pause
     * brings the player back, until a colour key has arrived on the device */
    int colours = keys_has_colour_keys();
    const char *k[2] = { tr(S_player_mini_close), tr(S_player_mini_full) };
    const char *cap[2] = { keys_colour_cap(K_RED), keys_colour_cap(K_GREEN) };
    int nk = 2;
    if (!colours) { k[0] = tr(S_player_mini_full); k[1] = NULL; nk = 1; }
    TextStyle cs = style(10, FW_BOLD);
    float capw[2] = { 0, 0 };
    for (int n = 0; n < nk && colours; n++)
        if (cap[n]) capw[n] = text_measure(cap[n], &cs, NULL).w + 2;   /* the cap's extra width over the 12 px dot */
    float kw[2] = { 0, 0 }, kx[2] = { 0, 0 }, x = v.x + v.w + 8;
    for (int n = nk - 1; n >= 0; n--) {
        kw[n] = text_measure(k[n], &c, NULL).w + 42 + capw[n];
        x -= 8 + kw[n];
        kx[n] = x;
    }
    gfx_rrect(rectf(v.x + 2, ty + (lh - 12) / 2, 12, 12), 6, argb_fade(0xFFE91916u, a));
    const char *name = mini.item.name[0] ? mini.item.name : mini.item.login;
    TextBox tb = { kx[0] - (v.x + 22) - 12, 1, TXT_LEFT };
    text_draw(name, &s, &tb, v.x + 22, ty, argb_fade(0xFFFFFFFFu, a));
    for (int n = 0; n < nk; n++) {
        Rectf r = rectf(kx[n], cy, kw[n], ch);
        gfx_rrect(r, ch / 2, argb_fade(0x26FFFFFFu, a));
        Argb dot = argb_fade(n ? 0xFF2EBD59u : 0xFFE91916u, a);
        if (!colours) {
            icon_draw(IC_exo_icon_play, r.x + 8, r.y + (ch - 16) / 2, 16, argb_fade(0xFFE6E6EAu, a));
        } else if (cap[n]) {
            /* the key cap, its colour as a bar under the letters */
            float cw = 12 + capw[n], chh = text_line_height(&cs) + 3, cy0 = r.y + (ch - chh) / 2 - 1;
            gfx_rrect_stroke(rectf(r.x + 10, cy0, cw, chh), 4, 1.5f, argb_fade(0xB3FFFFFFu, a));
            text_draw(cap[n], &cs, NULL, r.x + 17, cy0 + 1.5f, argb_fade(0xFFFFFFFFu, a));
            gfx_rrect(rectf(r.x + 13, cy0 + chh + 1, cw - 6, 2.5f), 1.25f, dot);
        } else {
            gfx_rrect(rectf(r.x + 10, r.y + (ch - 12) / 2, 12, 12), 6, dot);
        }
        text_draw(k[n], &c, NULL, r.x + 28 + capw[n], r.y + 6, argb_fade(0xFFE6E6EAu, a));
    }
    gfx_tag(NULL);
}

/* back in front after a short time away: the stream starts again at the live edge; the event
 * reaches playstart maybe after this listener, so the start waits for the next loop pass */
static void bg_return(void *ud)
{
    (void)ud;
    if (!mini.on || !mini.bg) return;
    mini.bg = 0;
    if (player_is_open() || !app_foreground()) { end("background"); return; }
    mini.retried = 0;
    mark_key();
    restart("back in front");
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (!a && mini.cover) pl_cover_mini_off();
    if (!mini.on) return;
    if (!a) {
        if (mini.bg) return;
        /* stopped (playstart halts it too): nothing plays for nobody, no sound comes back on its own */
        if (mini.restarting) { mini.restarting = 0; ps_stop(); }
        else ps_mini_stop();
        mini.bg = 1;
        mini.bg_wall = wall_ms();
        mini.gliding = 0;
        mini.glide_done = NULL;
        fprintf(stderr, "mini: stopped in the background\n");
        return;
    }
    if (!mini.bg) return;
    int64_t away = wall_ms() - mini.bg_wall;
    if (away >= MINI_BG_KEEP_MS) {
        mini.bg = 0;
        end("background, too long away");
        return;
    }
    fprintf(stderr, "mini: back in front after %lld ms\n", (long long)away);
    app_timer(1, bg_return, NULL);
}

int mini_init(void)
{
    player_register_ext(&ask_ext);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    return 0;
}
REGISTER_INIT(mini_init, INIT_SERVICES + 62);

#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#include <stdlib.h>
/* mini_is <what> <n>: on (open over the pages), restarting, retried, bg (stopped in the background), chrome (1 full,
 * 0 gone, as last drawn, rounded), dim (1 = the page darkened in the last frame), hit (1 = the window shields the
 * pointer) */
REGISTER_TD("mini_is", td_mini_is);
int td_mini_is(const char *td_args_)
{
    char *av[2], buf[64];
    if (td_args(td_args_, av, 2, buf, sizeof buf) != 2) { td_fail("mini_is <what> <n>"); return 1; }
    int want = atoi(av[1]), have;
    if (!strcmp(av[0], "on")) have = mini.on;
    else if (!strcmp(av[0], "restarting")) have = mini.restarting;
    else if (!strcmp(av[0], "retried")) have = mini.retried;
    else if (!strcmp(av[0], "bg")) have = mini.bg;
    else if (!strcmp(av[0], "chrome")) have = mini.drawn_chrome >= 0.5f;
    else if (!strcmp(av[0], "dim")) have = mini.drawn_dim > 0.004f;
    else if (!strcmp(av[0], "hit")) have = mini.hit.w > 0;
    else { td_fail("mini_is: on|restarting|retried|bg|chrome|dim|hit, not %s", av[0]); return 1; }
    if (have != want) { td_fail("mini_is %s: %d, expected %d", av[0], have, want); return 1; }
    return 0;
}
#endif
