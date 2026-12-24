/* CONTRACT v1 - owner: P00b (kernel, real in wave 0). Destination: src/app/keys.h.
 * Key layer: LG remote / PC keyboard / phone / script -> KeyEv with DOWN, REPEAT, UP, LONG, CLICK (player_live.md 2.1,
 * theme.md 4.6, home.md 8.4.16). Conventions for every screen:
 *   - arrows act on KA_DOWN and KA_REPEAT;
 *   - OK acts on KA_CLICK (= UP of a press that did not go LONG); KA_LONG fires once after 500 ms (OK, Menu);
 *   - Menu acts on KA_CLICK (theme-14: element context menu or page option, never "open settings");
 *   - Back acts on KA_DOWN; screens that need Android's double-tap / guard rules keep their own clock.
 * Repeat filter: REPEATs arrive at most every keys_repeat_ms() (default 110 ms); for codes where Android drops
 * repeats (OK, Enter, Menu, Info, Captions, CH+/-, Prev/Next, Play/Pause: player_vod-v3) none are delivered unless a
 * screen enables them with keys_allow_repeat(). */
#ifndef SHRUG_KEYS_H
#define SHRUG_KEYS_H

#include "types.h"

typedef enum {
    K_NONE, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_MENU,
    K_PLAYPAUSE, K_PLAY, K_PAUSE, K_STOP, K_FF, K_RW, K_NEXT, K_PREV, K_CH_UP, K_CH_DOWN,
    K_INFO, K_CAPTIONS, K_RED, K_GREEN, K_YELLOW, K_BLUE,
    K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9,
    K_DEL,          /* backspace (phone "del"): never Back (companion-9) */
    K_ENTER,        /* keyboard/phone enter: submits text fields, else like OK */
    K_CHAR,         /* a printable character from a PC keyboard (ch = code point); text comes via ScreenDef.text */
    K_VOL_UP,       /* PC keyboard: + and - (main and number block), Ctrl+Up/Down; the player's */
    K_VOL_DOWN,     /* volume of the Windows app (volume.h). Never while a text field has the focus */
    K_LAST,         /* back to the channel before (pl_last.c): Tab on the keyboard; a remote's 0 */
    K__N
} KeyCode;

typedef enum { KA_DOWN, KA_REPEAT, KA_UP, KA_LONG, KA_CLICK } KeyAction;
typedef enum { KS_REMOTE, KS_KEYBOARD, KS_COMPANION, KS_SCRIPT, KS_MQTT } KeySource;

typedef struct KeyEv {
    KeyCode code;
    KeyAction act;
    Uint32 t;           /* app_now() of this event */
    Uint32 down_t;      /* first DOWN of this press */
    int repeat;         /* REPEATs delivered so far in this press */
    KeySource src;
    int ch;             /* K_CHAR: Unicode code point */
    int sym, scancode;  /* raw SDL values (diagnostics, key-code measurement P37) */
} KeyEv;

void keys_feed_sdl(const SDL_Event *e);          /* app.c: maps the LG remote (Back = scancode 482 etc.) and PC keys */
/* v1 append: Android TV / Fire TV remote keys that SDL 2.32 reports as SDL_SCANCODE_UNKNOWN
 * (AKEYCODE_PROG_RED..BLUE, CHANNEL_UP/DOWN, MEDIA_PLAY, MEDIA_PAUSE; MEDIA_PLAY_PAUSE for one path). ShrugActivity
 * catches them in dispatchKeyEvent and hands them over through JNI on Java's UI thread. keys_android_event turns one
 * into the SDL key event the LG remote sends for the same key (sym 0 with the webOS scancode; Play and Pause with
 * scancodes of their own) - 0 = not one of them; keys_feed_android queues it with SDL_PushEvent (thread-safe), so the
 * main thread's keys_feed_sdl takes it with the webOS rules (repeats, lost releases). Returns 1 = taken. */
int  keys_android_event(int akeycode, int down, int repeat, SDL_Event *out);
int  keys_feed_android(int akeycode, int down, int repeat);
void keys_tick(Uint32 now);                      /* app.c: emits KA_LONG at 500 ms */
/* Phone/MQTT/script: DOWN, then UP + CLICK at once, like Android's key injector. The three inject functions are
 * thread-safe (httpd/mqtt threads call them): they queue to the main thread; everything else here is main-thread only. */
void keys_inject(KeyCode c, KeySource src);
/* key-layer/testdrive names of key_name() ("ok", "back", "del", "playpause", ...); 0 = known. The companion page's
 * names (KeyInjector.KEYS, e.g. "play_pause") are mapped by remote.c itself (P16). */
int  keys_inject_name(const char *name, KeySource src);
void keys_inject_text(const char *utf8, KeySource src);   /* delivered to the top screen's text() */
int  keys_down(KeyCode c);
int  keys_ok_down(void);   /* v1 append: K_OK or K_ENTER held; gates a pressed look, which a
                            * press ended by keys_reset_all() leaves behind without an UP */
/* v1 append: ends every held press without an event (no UP, CLICK or LONG; its late UP and
 * auto-repeats are dropped) and stops the pointer's steering. app.c: focus lost, window hidden, app in the background. */
void keys_reset_all(void);
Uint32 keys_last_interaction(void);              /* app_now() of the last real key (bar auto-hide, rest screen) */
void keys_allow_repeat(KeyCode c, int allow);    /* per screen: call in enter/resume; reset to defaults on nav change */
void keys_set_repeat_ms(int ms);
int  keys_repeat_ms(void);
void keys_text_mode(int on);                     /* PC: SDL_StartTextInput for a physical keyboard */
/* PC: whether a text field has the focus where keys_text_mode cannot say it. The modal probe answers for a modal
 * screen with a text callback (the dialogs: only a text or number field counts); the overlay probe for a field drawn
 * over a screen that has none (the player's chat send). Each module registers its probe when it opens. */
void keys_text_modal_probe(int (*probe)(void));
void keys_text_overlay_probe(int (*probe)(void));
const char *key_name(KeyCode c);                 /* "ok", "back", ... (testdrive, log, companion names) */
KeyCode key_from_name(const char *name);         /* K_NONE when unknown */

/* Input profile: which keys the screens name in their texts (key legend, tour, mini player).
 *   KP_REMOTE      the LG remote: OK, Back and the four colour keys (webOS, and the PC test build that stands in for it)
 *   KP_NO_COLOURS  Android TV / Fire TV: colour keys only on some Android TV remotes (Fire TV's have none); the texts
 *                  name them once one of them arrived (keys_has_colour_keys)
 *   KP_KEYBOARD    the Windows app: keyboard and mouse, F2-F5 stand in for red, green, yellow and blue (keys.c);
 *                  the PC test build takes it with SHRUG_INPUT=keyboard or the testdrive word "input_profile keyboard"
 * The key mapping itself does not depend on it: every PC build maps the PC keys. */
typedef enum { KP_REMOTE, KP_NO_COLOURS, KP_KEYBOARD } KeyProfile;
KeyProfile keys_profile(void);
int keys_has_colour_keys(void);                  /* the colour keys (or their stand-ins) reach the app; Android: once
                                                  * one arrived on this device (remembered in priv/input.json) */
const char *keys_colour_cap(KeyCode c);          /* KP_KEYBOARD: "F2".."F5" for K_RED..K_BLUE; else NULL (a dot) */
/* A text field takes the PC keyboard's characters now (the top screen has a text() and turned text input on, or is a
 * modal dialog): Space, Backspace and M are then text, Tab does nothing; with the keyboard profile Enter
 * is K_ENTER there (submit), not OK. PC: SDL's text input runs then, also for a dialog's field (keys_tick). */
int keys_text_focus(void);
/* v1 append: 1 while the arrow being delivered is a step of the pointer's steering, not a key: a
 * row whose Left/Right change something (the "Rows" page) must not change it because the pointer passes. */
int keys_steering(void);
/* Desktop mouse mode: 1 while the mouse drives a PC build with the keyboard profile (the Windows
 * app, SHRUG_INPUT=keyboard). A pointer motion, click or wheel turns it on, any key (keyboard, phone, script) off.
 * Then the pointer only highlights (focus_lit), a click opens the element under it, the right button opens its
 * context menu (Back beside the elements), the wheel scrolls the list under it (focus_wheel) and the focus frame
 * stays hidden until a key. Always 0 on the TV, on Android and with KP_REMOTE: there the pointer steers the focus
 * with arrows (the Magic Remote). */
int keys_mouse_mode(void);
/* v1 append: where the key being delivered now comes from: 0 = a key, 1 = an arrow with which the
 * pointer pulls the focus under it, 2 = a click (its OK or Menu, or an arrow on the way to the element clicked). x, y
 * (may be NULL): the pointer, frame px. For what acts by itself on arrows or has parts: a value row must not step on
 * the pointer's arrows and learns from x which of its sides was clicked. */
int keys_from_pointer(float *x, float *y);
#ifdef SHRUG_DESKTOP
void keys_set_profile(KeyProfile p);             /* testdrive "input_profile remote|keyboard" */
/* PC mouse: a hook that sees every mouse event (button, motion, wheel; frame px) before the key
 * layer turns it into keys or pointer steering; 1 = taken. One at a time (the player's volume control), NULL = none. */
void keys_mouse_hook(int (*hook)(const SDL_Event *e));
#endif

#endif
