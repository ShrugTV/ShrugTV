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
void keys_tick(Uint32 now);                      /* app.c: emits KA_LONG at 500 ms */
/* Phone/MQTT/script: DOWN, then UP + CLICK at once, like Android's key injector. The three inject functions are
 * thread-safe (httpd/mqtt threads call them): they queue to the main thread; everything else here is main-thread only. */
void keys_inject(KeyCode c, KeySource src);
/* key-layer/testdrive names of key_name() ("ok", "back", "del", "playpause", ...); 0 = known. The companion page's
 * names (KeyInjector.KEYS, e.g. "play_pause") are mapped by remote.c itself (P16). */
int  keys_inject_name(const char *name, KeySource src);
void keys_inject_text(const char *utf8, KeySource src);   /* delivered to the top screen's text() */
int  keys_down(KeyCode c);
Uint32 keys_last_interaction(void);              /* app_now() of the last real key (bar auto-hide, rest screen) */
void keys_allow_repeat(KeyCode c, int allow);    /* per screen: call in enter/resume; reset to defaults on nav change */
void keys_set_repeat_ms(int ms);
int  keys_repeat_ms(void);
void keys_text_mode(int on);                     /* PC: SDL_StartTextInput for a physical keyboard */
const char *key_name(KeyCode c);                 /* "ok", "back", ... (testdrive, log, companion names) */
KeyCode key_from_name(const char *name);         /* K_NONE when unknown */

#endif
