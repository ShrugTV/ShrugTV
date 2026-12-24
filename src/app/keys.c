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
 * Android TV / Fire TV: the colour keys, P+/P-, Play and Pause, which SDL 2.32 drops as
 * SDL_SCANCODE_UNKNOWN, come from ShrugActivity through keys_feed_android as the LG remote's SDL events (sym 0 with
 * its scancodes), so one path serves both; the first colour key makes keys_has_colour_keys() true on that device.
 * PC keyboard and mouse (every PC build): F2-F5 are red, green, yellow and blue, Space is
 * Play/Pause, Backspace is Back and M is Menu - those three only while no text field has the focus (keys_text_focus),
 * else they stay text (K_CHAR, K_DEL), and with the keyboard profile Enter is K_ENTER there (submit; as K_OK it pressed
 * the focused key of the on-screen keyboard); with Ctrl, Alt or the Windows key held none of the
 * PC-only keys fire (Alt+F4 closes the window). SDL's text input runs while a field has the focus and is off on a
 * screen that takes no text (text_input_follow). F, K, M and C over the player are the player's (player.c pc_letter).
 * A KEYUP always ends the code its KEYDOWN started, even when the focus changed in between. The
 * right mouse button and the back button (X1) are Back, the horizontal wheel is Left/Right. Esc stays Back: the
 * Windows app's full screen is F11 or Alt+Enter (app.c). Volume: + and - on the main and the
 * number block (Shift allowed, US "=" too) and Ctrl+Up/Down are K_VOL_UP/K_VOL_DOWN, also only without text focus;
 * keys_mouse_hook lets the player's volume control take the wheel and its slider's clicks and drags first.
 * Desktop mouse mode (keys_mouse_mode,, keyboard profile only): the pointer does not steer, it
 * only names the element under it (focus_pointer_at: hover, hand pointer, tooltip); a left click steers there and
 * fires OK as before, the right button steers there and fires Menu (Back beside the elements), the wheel scrolls the
 * list or row under the pointer (focus_wheel; Shift turns it horizontal) and never moves the focus.
 * A click beside every element does nothing; where no element has the focus it is OK only over the player's bare
 * picture (overlays without hit rects took it for their focused entry). keys_from_pointer() tells
 * a screen that a key came from the pointer, and where it clicked.
 * A lost release must not leave a key held: keys_reset_all() ends every press without an event
 * when the window loses the focus or the app goes to the background (app.c); a held key whose auto-repeat stopped for
 * LOST_MS without an UP is ended the same way (keys_tick); a new DOWN without the repeat flag on a held key - once the
 * platform has shown that it flags its repeats - is the release that went missing: the old press ends as if released
 * (UP, CLICK unless LONG), then the new one begins; so is a DOWN flagged as a repeat after a pause no auto-repeat
 * makes (a release lost below SDL: SDL still holds the key and flags the next real press). The UP and auto-repeats
 * of an ended press are dropped, so a press never comes back from its own late events. No event tells a screen of
 * an ended press: a pressed look checks keys_ok_down().
 */
#include "keys.h"
#include "preview.h"
#include "player.h"
#include "focus.h"
#include "app.h"
#include "scr.h"
#include "log.h"
#ifdef SHRUG_ANDROID
#include "store.h"
#endif

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define LONG_MS 500
#define LOST_MS 600     /* a held key repeating no more for this long lost its UP (Windows' slowest repeat: 400 ms) */
#define FIRST_MS 1500   /* no auto-repeat starts later than this after the press (Windows' longest delay: 1 s) */
#define SCANCODE_WEBOS_BACK 482     /* LG's SDL reports the remote's Back as keycode 0 with this scancode (C3) */
/* the same for P+/P- and the colour keys, measured on the C3 2026-12-15: Linux KEY_CHANNELUP 402
 * and KEY_RED..KEY_BLUE 398-401 sent through networkinput arrive as sym 0 with these scancodes */
#define SCANCODE_WEBOS_CH_UP 480
#define SCANCODE_WEBOS_CH_DOWN 481
#define SCANCODE_WEBOS_RED 486
#define SCANCODE_WEBOS_GREEN 487
#define SCANCODE_WEBOS_YELLOW 488
#define SCANCODE_WEBOS_BLUE 489
/* Android TV / Fire TV: Play and Pause have no webOS scancode; keys_android_event gives them
 * these two from the same unused range (webOS builds leave them unmapped) */
#define SCANCODE_ANDROID_PLAY 490
#define SCANCODE_ANDROID_PAUSE 491
/* Android KeyEvent codes (android/view/KeyEvent.java) */
#define AKEYCODE_MEDIA_PLAY_PAUSE 85
#define AKEYCODE_MEDIA_PLAY 126
#define AKEYCODE_MEDIA_PAUSE 127
#define AKEYCODE_CHANNEL_UP 166
#define AKEYCODE_CHANNEL_DOWN 167
#define AKEYCODE_PROG_RED 183
#define AKEYCODE_PROG_GREEN 184
#define AKEYCODE_PROG_YELLOW 185
#define AKEYCODE_PROG_BLUE 186
#define QUEUE 64

static const char *const NAMES[K__N] = {
    "none", "up", "down", "left", "right", "ok", "back", "menu",
    "playpause", "play", "pause", "stop", "ff", "rw", "next", "prev", "ch_up", "ch_down",
    "info", "captions", "red", "green", "yellow", "blue",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "del", "enter", "char", "vol_up", "vol_down", "last"
};

static int repeat_ms = 110;
static signed char allow[K__N];     /* -1 = default rule, 0/1 = set by the screen */
static unsigned allow_nav_version = (unsigned)-1;   /* the first look resets the table to the defaults */
static Uint32 last_interaction;

static int repeat_flag_seen;        /* an SDL_KEYDOWN with repeat != 0 came: this platform flags its repeats */
static AppTimer lost_timer;         /* wakes keys_tick to look for a repeat that stopped */

static struct {
    int held, long_fired, repeat, sym, scancode, ch;
    int beating;            /* auto-repeat arrived during this press: its stop without an UP is a lost release */
    int ended;              /* ended without its UP (keys_reset_all, stopped repeat): drop its late UP and repeats */
    Uint32 down_t, last_rep, last_beat;
    Uint32 last_ts;         /* SDL timestamp of the last SDL_KEYDOWN of this press (0 = none or unknown) */
    unsigned down_ver;      /* nav_version() when the press began */
    KeySource src;
    int ptr;                /* keys_from_pointer() of this press (a held click's LONG and CLICK too) */
} st[K__N];
static int ptr_press;       /* what the pointer code is pressing now: 1 the hover's arrow, 2 a click or its way */
static int from_ptr;        /* st[].ptr of the event being delivered */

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

/* Log of a key (area input, debug; repeats at trace): name, phase, source, page and who took it.
 * Never what is typed: characters, digits and Del in a text field show only as "text key". */
static void log_key(KeyCode c, KeyAction a, const char *taker)
{
    static const char *const ACT[] = { "down", "repeat", "up", "long", "click" };
    static const char *const SRC[] = { "remote", "keyboard", "companion", "script", "mqtt" };
    if (!LOG_ON(LA_INPUT, a == KA_REPEAT || a == KA_UP ? LOG_TRACE : LOG_DEBUG)) return;
    int typed = c == K_CHAR || (((c >= K_0 && c <= K_9) || c == K_DEL) && keys_text_focus());
    Screen *t = nav_top();
    KeySource src = st[c].src;
    log_area(LA_INPUT, a == KA_REPEAT || a == KA_UP ? LOG_TRACE : LOG_DEBUG, "key %s %s from %s on %s -> %s",
             typed ? "text key" : key_name(c), a >= 0 && a <= KA_CLICK ? ACT[a] : "?",
             src >= 0 && src <= KS_MQTT ? SRC[src] : "?", t && t->def ? t->def->name : "-", taker);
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
    from_ptr = st[c].ptr;
    preview_user_key();
    if (mini_key(&ev)) log_key(c, a, "mini player");
    else if (colorkey(&ev)) log_key(c, a, "colour key");
    else {
        log_key(c, a, "page");
        nav_key(&ev);
    }
    from_ptr = 0;
}

/* ---- input profile and text focus (keys.h) ---- */

#ifdef SHRUG_DESKTOP
static int profile = -1;     /* -1 = not chosen yet */
void keys_set_profile(KeyProfile p) { profile = (int)p; app_dirty(); }
#endif

KeyProfile keys_profile(void)
{
#if defined(SHRUG_ANDROID)
    return KP_NO_COLOURS;
#elif defined(SHRUG_DESKTOP)
    if (profile < 0) {
#ifdef SHRUG_WINDOWS
        profile = KP_KEYBOARD;
#else
        /* the PC test build stands in for the TV unless asked otherwise */
        const char *e = getenv("SHRUG_INPUT");
        profile = e && !strcmp(e, "keyboard") ? KP_KEYBOARD : KP_REMOTE;
#endif
    }
    return (KeyProfile)profile;
#else
    return KP_REMOTE;
#endif
}

#ifdef SHRUG_ANDROID
/* Android: whether a colour key ever arrived on this device. Fire TV remotes have none, some
 * Android TV remotes do; until one is pressed the texts name no colour keys (the mini player shows its Play chip).
 * Remembered in priv/input.json, read once on the first question. */
#define INPUT_PRIV "input"
static int colour_seen = -1;     /* -1 = not read yet */

static void colour_key_seen(void)
{
    if (colour_seen == 1) return;
    colour_seen = 1;
    if (priv_write(INPUT_PRIV, "{\"colour_keys\":1}") != 0) fprintf(stderr, "keys: could not save the colour keys\n");
    LOGAI(LA_INPUT, "colour keys arrive on this device: the texts name them from now on");
    app_dirty();
}
#endif

int keys_has_colour_keys(void)
{
#ifdef SHRUG_ANDROID
    if (colour_seen < 0) {
        char *json = NULL;
        colour_seen = priv_read(INPUT_PRIV, &json) == 0 && json && strstr(json, "\"colour_keys\":1") ? 1 : 0;
        free(json);
    }
    return colour_seen;
#else
    return keys_profile() != KP_NO_COLOURS;
#endif
}

const char *keys_colour_cap(KeyCode c)
{
    if (keys_profile() != KP_KEYBOARD) return NULL;
    switch (c) {
    case K_RED: return "F2";
    case K_GREEN: return "F3";
    case K_YELLOW: return "F4";
    case K_BLUE: return "F5";
    default: return NULL;
    }
}

static int text_on;          /* keys_text_mode(): a screen's text field has the focus */
#ifdef SHRUG_DESKTOP
static int (*mouse_hook)(const SDL_Event *e);
void keys_mouse_hook(int (*hook)(const SDL_Event *e)) { mouse_hook = hook; }
#endif

/* desktop mouse mode (keys.h) */
static int mouse_mode;
int keys_mouse_mode(void) { return mouse_mode; }

static void mouse_mode_set(int on)
{
#ifdef SHRUG_DESKTOP
    on = on && keys_profile() == KP_KEYBOARD;
#else
    on = 0;
#endif
    if (on == mouse_mode) return;
    mouse_mode = on;
    if (!on) focus_pointer_leave();
    app_dirty();                 /* the focus frame comes or goes */
}
static int (*modal_probe)(void), (*overlay_probe)(void);

void keys_text_modal_probe(int (*probe)(void)) { modal_probe = probe; }
void keys_text_overlay_probe(int (*probe)(void)) { overlay_probe = probe; }

int keys_text_focus(void)
{
    if (overlay_probe && overlay_probe()) return 1;     /* the chat send's keyboard over the player (no text callback) */
    Screen *t = nav_top();
    if (!t || !t->def || !t->def->text) return 0;
    if (text_on) return 1;
    if (!(t->def->flags & SCR_MODAL)) return 0;
    return modal_probe ? modal_probe() : 1;             /* a dialog: only while its text or number field has the focus */
}

static KeyCode map_sdl(SDL_Keycode sym, int scancode, Uint16 mod, int *ch)
{
    *ch = 0;
    (void)mod;     /* the TV build has no PC-only keys */
    if (sym == 0) {
        switch (scancode) {
        case SCANCODE_WEBOS_BACK: return K_BACK;
        case SCANCODE_WEBOS_CH_UP: return K_CH_UP;
        case SCANCODE_WEBOS_CH_DOWN: return K_CH_DOWN;
        case SCANCODE_WEBOS_RED: return K_RED;
        case SCANCODE_WEBOS_GREEN: return K_GREEN;
        case SCANCODE_WEBOS_YELLOW: return K_YELLOW;
        case SCANCODE_WEBOS_BLUE: return K_BLUE;
#if defined(SHRUG_ANDROID) || defined(SHRUG_DESKTOP)
        case SCANCODE_ANDROID_PLAY: return K_PLAY;
        case SCANCODE_ANDROID_PAUSE: return K_PAUSE;
#endif
        default: break;
        }
    }
#ifdef SHRUG_DESKTOP
    /* before the common table: Backspace is K_DEL there */
    if (!(mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI))) {
        switch (sym) {
        case SDLK_F2: return K_RED;
        case SDLK_F3: return K_GREEN;
        case SDLK_F4: return K_YELLOW;
        case SDLK_F5: return K_BLUE;
        default: break;
        }
        if (!keys_text_focus()) {
            if (sym == SDLK_SPACE) return K_PLAYPAUSE;
            if (sym == SDLK_BACKSPACE) return K_BACK;
            if (sym == SDLK_m) return K_MENU;
            if (sym == SDLK_TAB) return K_LAST;
            /* volume: "+" is Shift+"=" on a US layout, its own key on a German one */
            if (sym == SDLK_PLUS || sym == SDLK_KP_PLUS || sym == SDLK_EQUALS) return K_VOL_UP;
            if (sym == SDLK_MINUS || sym == SDLK_KP_MINUS) return K_VOL_DOWN;
        } else if (sym == SDLK_TAB) {
            *ch = '\t';            /* takes the chat field's suggestion, not the channel before */
            return K_CHAR;
        }
    } else if ((mod & KMOD_CTRL) && !(mod & (KMOD_ALT | KMOD_GUI)) && !keys_text_focus()) {
        if (sym == SDLK_UP) return K_VOL_UP;
        if (sym == SDLK_DOWN) return K_VOL_DOWN;
    }
#endif
    switch (sym) {
    case SDLK_UP: return K_UP;
    case SDLK_DOWN: return K_DOWN;
    case SDLK_LEFT: return K_LEFT;
    case SDLK_RIGHT: return K_RIGHT;
    case SDLK_RETURN: case SDLK_KP_ENTER:
#ifdef SHRUG_DESKTOP
        if (keys_profile() == KP_KEYBOARD && keys_text_focus()) return K_ENTER;   /* submits the field (#669) */
#endif
        return K_OK;
    case SDLK_SELECT: return K_OK;   /* Android's D-pad centre */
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

static unsigned char down_code[SDL_NUM_SCANCODES];   /* the KeyCode a held key's KEYDOWN produced, 0 = none */

static void press_down(KeyCode c, KeySource src, int sym, int scancode, int ch)
{
    Uint32 now = app_now();
    st[c].held = 1;
    st[c].long_fired = 0;
    st[c].repeat = 0;
    st[c].beating = 0;
    st[c].ended = 0;
    st[c].down_t = st[c].last_rep = st[c].last_beat = now;
    st[c].last_ts = 0;
    st[c].down_ver = nav_version();
    st[c].src = src;
    st[c].ptr = ptr_press;
    st[c].sym = sym;
    st[c].scancode = scancode;
    st[c].ch = ch;
    last_interaction = now;
    deliver(c, KA_DOWN);
    /* wake the loop when LONG is due (it sleeps while nothing else happens) */
    if (has_long(c) && src != KS_COMPANION && src != KS_MQTT && src != KS_SCRIPT && app_is_main_thread())
        app_timer(LONG_MS, noop, NULL);
}

static void lost_cb(void *ud) { (void)ud; lost_timer = 0; }

/* the press ends without an event: no UP, no CLICK, no LONG (keys.h keys_reset_all) */
static void press_end(KeyCode c, const char *why)
{
    LOGAD(LA_INPUT, "key %s: press ended without its release (%s)", key_name(c), why);
    st[c].held = 0;
    st[c].long_fired = 0;
    st[c].ended = 1;             /* beating stays: it picks the pause that marks a new press (keys_feed_sdl) */
    app_dirty();                 /* a pressed look (keys_down) goes */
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
 * first steers there (to that element, by its id, wherever it moves meanwhile); a click elsewhere is OK over the
 * player's bare picture and nothing else. Each notch is Up/Down. Any key stops it. */
#define PTR_STEPS 24
#define PTR_WAITS 30         /* frames a click waits for the focus to show up again */
#define WHEEL_Y_PX 140.0f    /* mouse mode: frame px per notch, down a list (about half a row of cards) */
#define WHEEL_X_PX 240.0f    /* along a row (about one card) */

static struct {
    float x, y;
    float cx, cy;            /* where the button went down (keys_from_pointer) */
    int steering;
    KeyCode click;           /* fired once the target has the focus: OK (left button), Menu (right, mouse mode) */
    FocusId target;          /* a click: its element, followed by its id while rows scroll; 0 = the point (hover) */
    int waits;               /* frames a click waited for a focused element */
    int steps;
    Uint32 frame;            /* focus_hit_frame() of the last step: wait for a frame drawn after it */
    FocusId last_focus;
    float last_dist;
} ptr;

int keys_steering(void) { return ptr.steering; }

static void ptr_stop(void)
{
    ptr.steering = 0;
    ptr.click = K_NONE;
}

int keys_from_pointer(float *x, float *y)
{
    if (x) *x = from_ptr == 2 ? ptr.cx : ptr.x;
    if (y) *y = from_ptr == 2 ? ptr.cy : ptr.y;
    return from_ptr;
}

/* a key the pointer makes, pressed and released at once; what: ptr_press */
static void ptr_send(KeyCode c, int what)
{
    ptr_press = what;
    press_down(c, KS_REMOTE, 0, 0, 0);
    ptr_press = 0;
    press_up(c);
}

/* the player's picture with nothing open on it: the one place where a click that hits no element is OK */
static int bare_picture(void)
{
    Screen *t = nav_top();
    return t && t->def && (t->def->flags & SCR_VIDEO) && !player_overlay_open();
}

void keys_reset_all(void)
{
    ptr_stop();
    for (int c = 0; c < K__N; c++)
        if (st[c].held) press_end((KeyCode)c, "focus lost or background");
}

static void ptr_steer(KeyCode click)
{
    ptr.steering = 1;
    ptr.click = click;
    ptr.target = 0;
    ptr.waits = 0;
    if (click != K_NONE) focus_hit_at(ptr.x, ptr.y, &ptr.target, NULL);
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
    FocusId tid = ptr.target, fid_;
    Rectf t, f;
    int found = tid ? focus_hit_find(tid, &t) : focus_hit_at(ptr.x, ptr.y, &tid, &t);
    int have_focus = found && focus_hit_focused(&fid_, &f);
    /* a click: the focus went to an element that is still scrolling in (a row's remembered card); wait a few frames
     * for it instead of dropping the click */
    if (found && !have_focus && ptr.target && ptr.steps && ++ptr.waits < PTR_WAITS) {
        ptr.frame = fr;
        app_animating();
        return;
    }
    if (!have_focus) {
        ptr_stop();
        return;
    }
    if (fid_ == tid) {
        KeyCode click = ptr.click;
        ptr_stop();
        if (click != K_NONE) ptr_send(click, 2);
        return;
    }
    float fcx = f.x + f.w / 2, fcy = f.y + f.h / 2, tcx = t.x + t.w / 2, tcy = t.y + t.h / 2;
    float dist = (tcx - fcx) * (tcx - fcx) + (tcy - fcy) * (tcy - fcy);
    /* no progress: the focus stayed, or the step led away (another panel, a wrap): give up, click dropped. A click
     * follows its element, which a row's scrolling may carry further off: only a focus that stayed stops it */
    if (ptr.steps && (fid_ == ptr.last_focus || (!ptr.target && dist >= ptr.last_dist))) {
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
    if (gx <= 0 && gy <= 0) {    /* touching elements (menu rows, the on-screen keyboard's keys): by their centres */
        gx = fabsf(tcx - fcx) / (f.w > 1 ? f.w : 1);
        gy = fabsf(tcy - fcy) / (f.h > 1 ? f.h : 1);
    }
    KeyCode c = gx >= gy ? (tcx > fcx ? K_RIGHT : K_LEFT) : (tcy > fcy ? K_DOWN : K_UP);
    ptr.steps++;
    ptr.frame = fr;
    ptr.last_focus = fid_;
    ptr.last_dist = dist;
    ptr_send(c, ptr.click != K_NONE ? 2 : 1);
    app_animating();
}

static int feed_pointer(const SDL_Event *e)
{
#ifdef SHRUG_DESKTOP
    /* before the hook: the player's hook asks for mouse mode on the first motion */
    if ((e->type == SDL_MOUSEMOTION && e->motion.which != SDL_TOUCH_MOUSEID) ||
        ((e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) && e->button.which != SDL_TOUCH_MOUSEID) ||
        e->type == SDL_MOUSEWHEEL)
        mouse_mode_set(1);
#endif
    /* the mini player over the page shields it: a click on it opens the player */
    if (mini_pointer(e)) {
        ptr_stop();
        last_interaction = app_now();
        if (e->type == SDL_MOUSEMOTION) { ptr.x = (float)e->motion.x; ptr.y = (float)e->motion.y; }
        return 1;
    }
#ifdef SHRUG_DESKTOP
    if (e->type == SDL_MOUSEMOTION || e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP ||
        e->type == SDL_MOUSEWHEEL) {
        if (mouse_hook && mouse_hook(e)) {
            ptr_stop();
            last_interaction = app_now();
            return 1;
        }
    }
#endif
    if (e->type == SDL_MOUSEMOTION) {
        if (e->motion.which == SDL_TOUCH_MOUSEID) return 1;
        ptr.x = (float)e->motion.x;
        ptr.y = (float)e->motion.y;
        last_interaction = app_now();   /* keeps the player's bar up while the pointer moves */
        if (mouse_mode) focus_pointer_at(ptr.x, ptr.y);   /* hover only: the focus stays where it is */
        else if (!st[K_OK].held && ptr.click == K_NONE) ptr_steer(K_NONE);   /* a click on its way ends first */
        return 1;
    }
    if (e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) {
        if (e->button.which == SDL_TOUCH_MOUSEID) return 1;
#ifdef SHRUG_DESKTOP
        /* PC mouse: the right button and the back button are Back, as a press and release */
        if (e->button.button == SDL_BUTTON_RIGHT || e->button.button == SDL_BUTTON_X1) {
            /* mouse mode: the right button on an element is its context menu (steer there, then Menu) */
            if (mouse_mode && e->button.button == SDL_BUTTON_RIGHT && !st[K_BACK].held) {
                FocusId tid, fid_;
                if (focus_hit_at((float)e->button.x, (float)e->button.y, &tid, NULL)) {
                    if (e->type == SDL_MOUSEBUTTONUP) return 1;    /* the steering of the press goes on */
                    ptr_stop();
                    ptr.x = ptr.cx = (float)e->button.x;
                    ptr.y = ptr.cy = (float)e->button.y;
                    if (focus_hit_focused(&fid_, NULL) && fid_ == tid) {
                        ptr_send(K_MENU, 2);
                    } else {
                        ptr_steer(K_MENU);
                        ptr_step();
                    }
                    return 1;
                }
            }
            ptr_stop();
            if (e->type == SDL_MOUSEBUTTONDOWN) { if (!st[K_BACK].held) press_down(K_BACK, KS_KEYBOARD, 0, 0, 0); }
            else if (st[K_BACK].held) press_up(K_BACK);
            return 1;
        }
#endif
        if (e->button.button != SDL_BUTTON_LEFT) return 1;
        if (e->type == SDL_MOUSEBUTTONUP) {
            if (st[K_OK].held) press_up(K_OK);
            return 1;
        }
        ptr.x = ptr.cx = (float)e->button.x;
        ptr.y = ptr.cy = (float)e->button.y;
        FocusId tid, fid_;
        int on = focus_hit_at(ptr.x, ptr.y, &tid, NULL);
        if (on && !(focus_hit_focused(&fid_, NULL) && fid_ == tid)) {
            ptr_steer(K_OK);     /* steer there first, OK when it has the focus */
            ptr_step();
            return 1;
        }
        ptr_stop();
        /* beside the elements: nothing, or a click on empty space would fire the focused one; over the player's bare
         * picture, where nothing has the focus, it is OK */
        if (!on && (focus_hit_focused(NULL, NULL) || !bare_picture())) return 1;
        if (!st[K_OK].held) {
            ptr_press = 2;
            press_down(K_OK, KS_REMOTE, 0, 0, 0);   /* held: a long press works too */
            ptr_press = 0;
        }
        return 1;
    }
    if (e->type == SDL_MOUSEWHEEL) {
        ptr_stop();
        int y = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
#ifdef SHRUG_DESKTOP
        if (mouse_mode) {
            /* scrolls the list or row under the pointer, never the focus; with Shift (or the tilt wheel) sideways.
             * Nothing to scroll there: the notch goes nowhere (no Up/Down, which would open the player's lists) */
            /* the precise amounts: a touchpad sends fractions of a notch, whose whole numbers stay 0 */
            float fy = e->wheel.preciseY, fx = e->wheel.preciseX;
            if (fy == 0 && fx == 0) { fy = (float)e->wheel.y; fx = (float)e->wheel.x; }
            if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) { fy = -fy; fx = -fx; }
            if (SDL_GetModState() & KMOD_SHIFT) { fx -= fy; fy = 0; }
            last_interaction = app_now();
            focus_wheel(ptr.x, ptr.y, fx * WHEEL_X_PX, -fy * WHEEL_Y_PX);
            return 1;
        }
#endif
        KeyCode c = y > 0 ? K_UP : K_DOWN;
        for (int n = y < 0 ? -y : y; n > 0 && n <= 5; n--) {
            press_down(c, KS_REMOTE, 0, 0, 0);
            press_up(c);
        }
#ifdef SHRUG_DESKTOP
        /* the horizontal wheel (tilt wheel, touchpad): Left/Right */
        int x = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.x : e->wheel.x;
        c = x > 0 ? K_RIGHT : K_LEFT;
        for (int n = x < 0 ? -x : x; n > 0 && n <= 5; n--) {
            press_down(c, KS_REMOTE, 0, 0, 0);
            press_up(c);
        }
#endif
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
    KeyCode c = map_sdl(e->key.keysym.sym, e->key.keysym.scancode, e->key.keysym.mod, &ch);
    /* and brings the focus frame back; Shift, Ctrl and Alt alone do not (Shift+wheel, Alt+Tab) */
    if (e->type == SDL_KEYDOWN && c != K_NONE) mouse_mode_set(0);
    /* the release ends what the press started: Backspace that went Back may land on the search, where it is K_DEL */
    int sc = (int)e->key.keysym.scancode;
    int sc_ok = sc > 0 && sc < SDL_NUM_SCANCODES;   /* 0 = SDL_SCANCODE_UNKNOWN, shared by several keys */
    /* so do its auto-repeats: a held Backspace that went Back stays Back when a pop lands on a text field */
    if (sc_ok && (e->type == SDL_KEYUP || e->key.repeat) && down_code[sc]) c = (KeyCode)down_code[sc];
    else if (sc_ok && e->type == SDL_KEYDOWN) down_code[sc] = (unsigned char)c;
    if (sc_ok && e->type == SDL_KEYUP) down_code[sc] = 0;
#ifdef SHRUG_ANDROID
    if (e->type == SDL_KEYDOWN && c >= K_RED && c <= K_BLUE) colour_key_seen();
#endif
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
        if (!st[c].held) {           /* the release of a press that ended without it */
            if (st[c].ended) LOGAT(LA_INPUT, "key %s: late release of an ended press dropped", key_name(c));
            st[c].ended = 0;
            return;
        }
        st[c].sym = e->key.keysym.sym;
        st[c].scancode = e->key.keysym.scancode;
        press_up(c);
        return;
    }
    if (e->key.repeat) repeat_flag_seen = 1;
    /* a new press on a key still held: its release went missing (SDL flags every DOWN on a key it holds as a repeat,
     * so this is only trusted once the platform has shown such a flag) */
    if (!e->key.repeat && st[c].held && repeat_flag_seen) {
        LOGAD(LA_INPUT, "key %s: pressed again without a release, the lost release ends the old press", key_name(c));
        press_up(c);
    }
    /* a release lost below SDL: SDL still holds the key and flags the next real press as a repeat. A flagged DOWN
     * after a pause no auto-repeat makes (LOST_MS between repeats, FIRST_MS before the first one) is that new press.
     * Measured on SDL's timestamps, so a stalled loop does not fake a pause; 0 = unknown, the rule stays off */
    Uint32 ts = e->key.timestamp;
    if (e->key.repeat && ts && st[c].last_ts && (st[c].held || st[c].ended) &&
        ts - st[c].last_ts >= (Uint32)(st[c].beating ? LOST_MS : FIRST_MS)) {
        LOGAD(LA_INPUT, "key %s: a repeat after %u ms is a new press, the old one lost its release", key_name(c),
              (unsigned)(ts - st[c].last_ts));
        if (st[c].held) press_up(c);
        press_down(c, src, (int)e->key.keysym.sym, (int)e->key.keysym.scancode, ch);
        st[c].last_ts = ts;
        return;
    }
    if (!e->key.repeat && !st[c].held) {
        press_down(c, src, (int)e->key.keysym.sym, (int)e->key.keysym.scancode, ch);
        st[c].last_ts = ts;
        return;
    }
    if (ts) st[c].last_ts = ts;
    if (st[c].ended) return;         /* the auto-repeat of a press that ended without its release */
    /* auto-repeat (or a second DOWN without UP) */
    Uint32 now = app_now();
    last_interaction = now;
    if (!st[c].held) press_down(c, src, (int)e->key.keysym.sym, (int)e->key.keysym.scancode, ch);
    st[c].beating = 1;
    st[c].last_beat = now;
    if (!lost_timer && app_is_main_thread()) lost_timer = app_timer(LOST_MS + 10, lost_cb, NULL);
    if (!repeat_allowed(c)) return;
    if ((Sint32)(now - st[c].last_rep) < repeat_ms) return;
    /* Keep the beat, not the arrival: the C3 repeats every 50 ms, and "last = now" let only every third one
     * through (150 ms instead of 110, measured 2026-12-15). Stepping the due time by
     * repeat_ms alternates 100/150 ms, 110 ms on average; after a gap of two periods it starts again from now. */
    st[c].last_rep = (Sint32)(now - st[c].last_rep) < 2 * repeat_ms ? st[c].last_rep + (Uint32)repeat_ms : now;
    st[c].repeat++;
    deliver(c, KA_REPEAT);
}

/* ---- Android TV / Fire TV remote keys (keys.h) ---- */

int keys_android_event(int akeycode, int down, int repeat, SDL_Event *out)
{
    int sym = 0, sc;
    switch (akeycode) {
    case AKEYCODE_PROG_RED: sc = SCANCODE_WEBOS_RED; break;
    case AKEYCODE_PROG_GREEN: sc = SCANCODE_WEBOS_GREEN; break;
    case AKEYCODE_PROG_YELLOW: sc = SCANCODE_WEBOS_YELLOW; break;
    case AKEYCODE_PROG_BLUE: sc = SCANCODE_WEBOS_BLUE; break;
    case AKEYCODE_CHANNEL_UP: sc = SCANCODE_WEBOS_CH_UP; break;
    case AKEYCODE_CHANNEL_DOWN: sc = SCANCODE_WEBOS_CH_DOWN; break;
    case AKEYCODE_MEDIA_PLAY: sc = SCANCODE_ANDROID_PLAY; break;
    case AKEYCODE_MEDIA_PAUSE: sc = SCANCODE_ANDROID_PAUSE; break;
    case AKEYCODE_MEDIA_PLAY_PAUSE: sym = SDLK_AUDIOPLAY; sc = SDL_SCANCODE_AUDIOPLAY; break;   /* what SDL makes of it */
    default: return 0;
    }
    if (!out) return 1;
    memset(out, 0, sizeof *out);
    out->type = down ? SDL_KEYDOWN : SDL_KEYUP;
    out->key.state = down ? SDL_PRESSED : SDL_RELEASED;
    out->key.repeat = down && repeat > 0;
    out->key.keysym.sym = sym;
    out->key.keysym.scancode = (SDL_Scancode)sc;
    return 1;
}

int keys_feed_android(int akeycode, int down, int repeat)
{
    SDL_Event ev;
    if (!keys_android_event(akeycode, down, repeat, &ev)) return 0;
    /* SDL_PushEvent stamps the time and wakes the loop; a full queue drops the key like any other SDL event */
    SDL_PushEvent(&ev);
    return 1;
}

#ifdef SHRUG_DESKTOP
/* A dialog's field never turned SDL's text input on: once the search had turned it off, nothing typed arrived (#669).
 * Off where the top screen takes no text (an input method would keep the player's letters); a screen that takes text
 * without a focused field keeps what it set itself. */
static void text_input_follow(void)
{
    Screen *t = nav_top();
    int on = SDL_IsTextInputActive() != SDL_FALSE;
    if (keys_text_focus()) { if (!on) SDL_StartTextInput(); }
    else if (on && !(t && t->def && t->def->text)) SDL_StopTextInput();
}
#endif

void keys_tick(Uint32 now)
{
#ifdef SHRUG_DESKTOP
    text_input_follow();
#endif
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
            mouse_mode_set(0);
            press_down(codes[i], srcs[i], 0, 0, 0);
            press_up(codes[i]);
        }
    }
    /* a held key whose auto-repeat stopped without an UP: the release went missing */
    int beating = 0;
    for (int c = 0; c < K__N; c++) {
        if (!st[c].held || !st[c].beating) continue;
        if ((Sint32)(now - st[c].last_beat) >= LOST_MS) press_end((KeyCode)c, "auto-repeat stopped");
        else beating = 1;
    }
    if (beating && !lost_timer && app_is_main_thread()) lost_timer = app_timer(LOST_MS + 10, lost_cb, NULL);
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
int keys_ok_down(void) { return st[K_OK].held || st[K_ENTER].held; }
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
    text_on = on;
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

