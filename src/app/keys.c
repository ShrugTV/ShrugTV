/*
 * Key layer (keys.h; player_live.md 2.1, player_vod-v3, theme.md 4.6, home.md long press): SDL key events, phone and
 * script injections become KeyEv with the phases DOWN, REPEAT, UP, LONG and CLICK, and go to nav_key().
 *  - LONG fires once when OK or Menu is held 500 ms; the CLICK of that press is then suppressed. When the screen stack
 *    changed since the DOWN (a click on the press closed a dialog or opened a page, SCR_OK_ON_DOWN), the LONG belongs
 *    to a screen that is gone: it is dropped, and so is the CLICK (point 6). An UP that changes
 *    the stack (a screen acting on the release) also drops the CLICK.
 *  - REPEATs come at most every keys_repeat_ms() (110 ms); none for the codes where Android drops repeats, unless the
 *    top screen allows them with keys_allow_repeat() (reset on every stack change).
 *  - Injections (phone, MQTT, script) are DOWN, UP and CLICK at once, like Android's key injector; they are queued
 *    from any thread and delivered in keys_tick() on the main thread.
 * The mapping is today's (0.6.x) one; the LG remote's colour and media codes are measured on the TV by P37.
 */
#include "keys.h"
#include "preview.h"
#include "player.h"
#include "focus.h"
#include "app.h"
#include "scr.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define LONG_MS 500
#define SCANCODE_WEBOS_BACK 482     /* LG's SDL reports the remote's Back as keycode 0 with this scancode (C3) */
/* the same for P+/P- and the colour keys, measured on the C3 2026-12-15: Linux KEY_CHANNELUP 402
 * and KEY_RED..KEY_BLUE 398-401 sent through networkinput arrive as sym 0 with these scancodes */
#define SCANCODE_WEBOS_CH_UP 480
#define SCANCODE_WEBOS_CH_DOWN 481
#define SCANCODE_WEBOS_RED 486
#define SCANCODE_WEBOS_GREEN 487
#define SCANCODE_WEBOS_YELLOW 488
#define SCANCODE_WEBOS_BLUE 489
#define QUEUE 64

static const char *const NAMES[K__N] = {
    "none", "up", "down", "left", "right", "ok", "back", "menu",
    "playpause", "play", "pause", "stop", "ff", "rw", "next", "prev", "ch_up", "ch_down",
    "info", "captions", "red", "green", "yellow", "blue",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "del", "enter", "char"
};

static int repeat_ms = 110;
static signed char allow[K__N];     /* -1 = default rule, 0/1 = set by the screen */
static unsigned allow_nav_version = (unsigned)-1;   /* the first look resets the table to the defaults */
static Uint32 last_interaction;

static struct {
    int held, long_fired, repeat, sym, scancode, ch;
    Uint32 down_t, last_rep;
    unsigned down_ver;      /* nav_version() when the press began */
    KeySource src;
} st[K__N];

/* injection queue (any thread) */
static SDL_mutex *q_lock;
static struct { KeyCode code; KeySource src; char *text; } q[QUEUE];
static int q_n;

static int default_no_repeat(KeyCode c)
{
    switch (c) {
    case K_OK: case K_ENTER: case K_MENU: case K_INFO: case K_CAPTIONS: case K_CH_UP: case K_CH_DOWN:
    case K_NEXT: case K_PREV: case K_PLAYPAUSE:
        return 1;
    default:
        return 0;
    }
}

static int has_long(KeyCode c) { return c == K_OK || c == K_MENU; }

static void sync_allow(void)
{
    /* keys_allow_repeat is per screen: a stack change brings the defaults back */
    unsigned v = nav_version();
    if (v == allow_nav_version) return;
    allow_nav_version = v;
    memset(allow, -1, sizeof allow);
}

static int repeat_allowed(KeyCode c)
{
    sync_allow();
    if (allow[c] >= 0) return allow[c];
    return !default_no_repeat(c);
}

static void deliver(KeyCode c, KeyAction a)
{
    KeyEv ev;
    memset(&ev, 0, sizeof ev);
    ev.code = c;
    ev.act = a;
    ev.t = app_now();
    ev.down_t = st[c].down_t;
    ev.repeat = st[c].repeat;
    ev.src = st[c].src;
    ev.ch = st[c].ch;
    ev.sym = st[c].sym;
    ev.scancode = st[c].scancode;
    preview_user_key();
    if (mini_key(&ev)) return;
    if (colorkey(&ev)) return;
    nav_key(&ev);
}

static KeyCode map_sdl(SDL_Keycode sym, int scancode, int *ch)
{
    *ch = 0;
    if (sym == 0) {
        switch (scancode) {
        case SCANCODE_WEBOS_BACK: return K_BACK;
        case SCANCODE_WEBOS_CH_UP: return K_CH_UP;
        case SCANCODE_WEBOS_CH_DOWN: return K_CH_DOWN;
        case SCANCODE_WEBOS_RED: return K_RED;
        case SCANCODE_WEBOS_GREEN: return K_GREEN;
        case SCANCODE_WEBOS_YELLOW: return K_YELLOW;
        case SCANCODE_WEBOS_BLUE: return K_BLUE;
        default: break;
        }
    }
    switch (sym) {
    case SDLK_UP: return K_UP;
    case SDLK_DOWN: return K_DOWN;
    case SDLK_LEFT: return K_LEFT;
    case SDLK_RIGHT: return K_RIGHT;
    case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SELECT: return K_OK;   /* SELECT: Android's D-pad centre */
    case SDLK_ESCAPE: case SDLK_AC_BACK: return K_BACK;
    case SDLK_BACKSPACE: case SDLK_DELETE: return K_DEL;
    case SDLK_MENU: case SDLK_APPLICATION: case SDLK_F1: return K_MENU;
    case SDLK_AUDIOPLAY: return K_PLAYPAUSE;
    case SDLK_AUDIOSTOP: return K_STOP;
    case SDLK_AUDIONEXT: return K_NEXT;
    case SDLK_AUDIOPREV: return K_PREV;
    case SDLK_AUDIOFASTFORWARD: return K_FF;
    case SDLK_AUDIOREWIND: return K_RW;
    case SDLK_PAGEUP: return K_CH_UP;
    case SDLK_PAGEDOWN: return K_CH_DOWN;
    default: break;
    }
    if (sym >= SDLK_0 && sym <= SDLK_9) { *ch = (int)sym; return (KeyCode)(K_0 + (sym - SDLK_0)); }
    if (sym >= SDLK_KP_1 && sym <= SDLK_KP_9) return (KeyCode)(K_1 + (sym - SDLK_KP_1));
    if (sym == SDLK_KP_0) return K_0;
    if (sym >= 32 && sym < 127) { *ch = (int)sym; return K_CHAR; }
    return K_NONE;
}

static void noop(void *ud) { (void)ud; }

static void press_down(KeyCode c, KeySource src, int sym, int scancode, int ch)
{
    Uint32 now = app_now();
    st[c].held = 1;
    st[c].long_fired = 0;
    st[c].repeat = 0;
    st[c].down_t = st[c].last_rep = now;
    st[c].down_ver = nav_version();
    st[c].src = src;
    st[c].sym = sym;
    st[c].scancode = scancode;
    st[c].ch = ch;
    last_interaction = now;
    deliver(c, KA_DOWN);
    /* wake the loop when LONG is due (it sleeps while nothing else happens) */
    if (has_long(c) && src != KS_COMPANION && src != KS_MQTT && src != KS_SCRIPT && app_is_main_thread())
        app_timer(LONG_MS, noop, NULL);
}

static void press_up(KeyCode c)
{
    last_interaction = app_now();
    st[c].held = 0;
    unsigned v = nav_version();
    deliver(c, KA_UP);
    /* a screen that acts on the release (the player bar) may open a page with it: the CLICK of that press is not
     * the new page's (the channel page's "Watch" started the stream again) */
    if (!st[c].long_fired && nav_version() == v) deliver(c, KA_CLICK);
    st[c].long_fired = 0;
}

/* Magic Remote with the pointer showing. Measured on the C3: the pointer arrives as
 * SDL_MOUSEMOTION in frame px, the wheel press as mouse button 1 instead of OK, the wheel as SDL_MOUSEWHEEL (one notch
 * = 1). The screens keep their focus as their own indices, so the pointer moves it the way the remote does: it sends
 * arrows toward the element under it (focus_hit_at, the last frame's rects), one per drawn frame, and stops when the
 * element has the focus, when a step brings it no closer, or after PTR_STEPS. It steers only after the pointer moved:
 * a row that scrolls under a resting pointer does not pull the focus along. A click on an element without the focus
 * first steers there; a click elsewhere is OK (the video in the player). Each notch is Up/Down. Any key stops it. */
#define PTR_STEPS 24

static struct {
    float x, y;
    int steering, click;     /* click: OK once the target has the focus */
    int steps;
    Uint32 frame;            /* focus_hit_frame() of the last step: wait for a frame drawn after it */
    FocusId last_focus;
    float last_dist;
} ptr;

static void ptr_stop(void)
{
    ptr.steering = 0;
    ptr.click = 0;
}

static void ptr_steer(int click)
{
    ptr.steering = 1;
    ptr.click = click;
    ptr.steps = 0;
    ptr.frame = 0;
    ptr.last_focus = 0;
    ptr.last_dist = 1e9f;
    app_animating();
}

static float gap(float a0, float a1, float b0, float b1) { return b0 >= a1 ? b0 - a1 : a0 >= b1 ? a0 - b1 : 0; }

/* keys_tick: one step per drawn frame */
static void ptr_step(void)
{
    if (!ptr.steering) return;
    Uint32 fr = focus_hit_frame();
    if (ptr.steps && fr == ptr.frame) { app_animating(); return; }
    FocusId tid, fid_;
    Rectf t, f;
    if (!focus_hit_at(ptr.x, ptr.y, &tid, &t) || !focus_hit_focused(&fid_, &f)) {
        ptr_stop();
        return;
    }
    if (fid_ == tid) {
        int click = ptr.click;
        ptr_stop();
        if (click) {
            press_down(K_OK, KS_REMOTE, 0, 0, 0);
            press_up(K_OK);
        }
        return;
    }
    float fcx = f.x + f.w / 2, fcy = f.y + f.h / 2, tcx = t.x + t.w / 2, tcy = t.y + t.h / 2;
    float dist = (tcx - fcx) * (tcx - fcx) + (tcy - fcy) * (tcy - fcy);
    /* no progress: the focus stayed, or the step led away (another panel, a wrap): give up, click dropped */
    if (ptr.steps && (fid_ == ptr.last_focus || dist >= ptr.last_dist)) {
        ptr_stop();
        return;
    }
    if (ptr.steps >= PTR_STEPS) {
        ptr_stop();
        return;
    }
    /* the axis with more element steps to go */
    float gx = gap(f.x, f.x + f.w, t.x, t.x + t.w) / (f.w > 1 ? f.w : 1);
    float gy = gap(f.y, f.y + f.h, t.y, t.y + t.h) / (f.h > 1 ? f.h : 1);
    KeyCode c = gx >= gy ? (tcx > fcx ? K_RIGHT : K_LEFT) : (tcy > fcy ? K_DOWN : K_UP);
    ptr.steps++;
    ptr.frame = fr;
    ptr.last_focus = fid_;
    ptr.last_dist = dist;
    press_down(c, KS_REMOTE, 0, 0, 0);
    press_up(c);
    app_animating();
}

static int feed_pointer(const SDL_Event *e)
{
    if (e->type == SDL_MOUSEMOTION) {
        if (e->motion.which == SDL_TOUCH_MOUSEID) return 1;
        ptr.x = (float)e->motion.x;
        ptr.y = (float)e->motion.y;
        last_interaction = app_now();   /* keeps the player's bar up while the pointer moves */
        if (!st[K_OK].held) ptr_steer(ptr.click);
        return 1;
    }
    if (e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) {
        if (e->button.button != SDL_BUTTON_LEFT || e->button.which == SDL_TOUCH_MOUSEID) return 1;
        if (e->type == SDL_MOUSEBUTTONUP) {
            if (st[K_OK].held) press_up(K_OK);
            return 1;
        }
        ptr.x = (float)e->button.x;
        ptr.y = (float)e->button.y;
        FocusId tid, fid_;
        int on = focus_hit_at(ptr.x, ptr.y, &tid, NULL);
        if (on && !(focus_hit_focused(&fid_, NULL) && fid_ == tid)) {
            ptr_steer(1);        /* steer there first, OK when it has the focus */
            ptr_step();
            return 1;
        }
        ptr_stop();
        /* beside the elements: nothing, or a click on empty space would fire the focused one. With no element on
         * screen at all (the player's video) it is OK. */
        if (!on && focus_hit_focused(NULL, NULL)) return 1;
        if (!st[K_OK].held) press_down(K_OK, KS_REMOTE, 0, 0, 0);   /* held: a long press works too */
        return 1;
    }
    if (e->type == SDL_MOUSEWHEEL) {
        ptr_stop();
        int y = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
        KeyCode c = y > 0 ? K_UP : K_DOWN;
        for (int n = y < 0 ? -y : y; n > 0 && n <= 5; n--) {
            press_down(c, KS_REMOTE, 0, 0, 0);
            press_up(c);
        }
        return 1;
    }
    return 0;
}

void keys_feed_sdl(const SDL_Event *e)
{
    if (feed_pointer(e)) return;
    if (e->type != SDL_KEYDOWN && e->type != SDL_KEYUP) return;
    ptr_stop();                  /* a real key takes over from the pointer */
    int ch;
    KeyCode c = map_sdl(e->key.keysym.sym, e->key.keysym.scancode, &ch);
    if (c == K_NONE) {
        /* the LG remote's colour and channel keys have no mapping yet: log what arrives */
        if (e->type == SDL_KEYDOWN)
            fprintf(stderr, "key: unmapped sym %d scancode %d\n", (int)e->key.keysym.sym, (int)e->key.keysym.scancode);
        return;
    }
#ifdef SHRUG_DESKTOP
    KeySource src = KS_KEYBOARD;
#else
    KeySource src = KS_REMOTE;
#endif
    if (e->type == SDL_KEYUP) {
        st[c].sym = e->key.keysym.sym;
        st[c].scancode = e->key.keysym.scancode;
        press_up(c);
        return;
    }
    if (!e->key.repeat && !st[c].held) {
        press_down(c, src, (int)e->key.keysym.sym, (int)e->key.keysym.scancode, ch);
        return;
    }
    /* auto-repeat (or a second DOWN without UP) */
    Uint32 now = app_now();
    last_interaction = now;
    if (!st[c].held) press_down(c, src, (int)e->key.keysym.sym, (int)e->key.keysym.scancode, ch);
    if (!repeat_allowed(c)) return;
    if ((Sint32)(now - st[c].last_rep) < repeat_ms) return;
    /* Keep the beat, not the arrival: the C3 repeats every 50 ms, and "last = now" let only every third one
     * through (150 ms instead of 110, measured 2026-12-15). Stepping the due time by
     * repeat_ms alternates 100/150 ms, 110 ms on average; after a gap of two periods it starts again from now. */
    st[c].last_rep = (Sint32)(now - st[c].last_rep) < 2 * repeat_ms ? st[c].last_rep + (Uint32)repeat_ms : now;
    st[c].repeat++;
    deliver(c, KA_REPEAT);
}

void keys_tick(Uint32 now)
{
    ptr_step();
    /* injections queued since the last pass */
    if (q_lock) {
        SDL_LockMutex(q_lock);
        int m = q_n;
        KeyCode codes[QUEUE];
        KeySource srcs[QUEUE];
        char *texts[QUEUE];
        for (int i = 0; i < m; i++) { codes[i] = q[i].code; srcs[i] = q[i].src; texts[i] = q[i].text; }
        q_n = 0;
        SDL_UnlockMutex(q_lock);
        for (int i = 0; i < m; i++) {
            if (texts[i]) {
                last_interaction = app_now();
                nav_text(texts[i]);
                free(texts[i]);
                continue;
            }
            press_down(codes[i], srcs[i], 0, 0, 0);
            press_up(codes[i]);
        }
    }
    for (int c = 0; c < K__N; c++) {
        if (!st[c].held || st[c].long_fired || !has_long((KeyCode)c)) continue;
        if ((Sint32)(now - st[c].down_t) < LONG_MS) continue;
        st[c].long_fired = 1;
        if (nav_version() != st[c].down_ver) continue;   /* the press's screen is gone: no LONG on the one below */
        deliver((KeyCode)c, KA_LONG);
    }
}

static SDL_SpinLock q_create;

static void enqueue(KeyCode c, KeySource src, const char *text)
{
    SDL_AtomicLock(&q_create);
    if (!q_lock) q_lock = SDL_CreateMutex();
    SDL_AtomicUnlock(&q_create);
    if (!q_lock) return;
    char *copy = NULL;
    if (text) {
        size_t n = strlen(text);
        copy = malloc(n + 1);
        if (!copy) return;
        memcpy(copy, text, n + 1);
    }
    SDL_LockMutex(q_lock);
    if (q_n < QUEUE) {
        q[q_n].code = c;
        q[q_n].src = src;
        q[q_n].text = copy;
        q_n++;
        copy = NULL;
    }
    SDL_UnlockMutex(q_lock);
    free(copy);
    if (!app_is_main_thread()) app_post(noop, NULL);   /* wakes the loop */
}

void keys_inject(KeyCode c, KeySource src)
{
    if (c <= K_NONE || c >= K__N) return;
    enqueue(c, src, NULL);
}

int keys_inject_name(const char *name, KeySource src)
{
    KeyCode c = key_from_name(name);
    if (c == K_NONE) return -1;
    keys_inject(c, src);
    return 0;
}

void keys_inject_text(const char *utf8, KeySource src)
{
    if (utf8 && *utf8) enqueue(K_NONE, src, utf8);
}

int keys_down(KeyCode c) { return c > K_NONE && c < K__N && st[c].held; }
Uint32 keys_last_interaction(void) { return last_interaction; }

void keys_allow_repeat(KeyCode c, int allow_it)
{
    if (c <= K_NONE || c >= K__N) return;
    sync_allow();
    allow[c] = (signed char)(allow_it ? 1 : 0);
}

void keys_set_repeat_ms(int ms) { repeat_ms = ms > 0 ? ms : 110; }
int  keys_repeat_ms(void) { return repeat_ms; }

void keys_text_mode(int on)
{
    if (on) SDL_StartTextInput();
    else SDL_StopTextInput();
}

const char *key_name(KeyCode c) { return c >= 0 && c < K__N ? NAMES[c] : "none"; }

KeyCode key_from_name(const char *name)
{
    if (!name) return K_NONE;
    for (int i = 1; i < K__N; i++)
        if (!strcmp(name, NAMES[i])) return (KeyCode)i;
    return K_NONE;
}
