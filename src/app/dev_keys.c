/* Testdrive words of the key layer (PC build only, a dev_ file: the unit tests link keys.c
 * without testdrive).
 *   input_profile remote|no_colours|keyboard   the texts of the LG remote, a remote without colour keys (Fire TV) or
 *                                   the Windows app's keyboard
 *   input_profile_is <name>         remote, no_colours or keyboard
 *   mouse right|x1|x2 [<x> <y>]     a press and release of that mouse button (at (x, y) frame px, else at 0, 0)
 *   mouse hwheel <n>                n notches of the horizontal wheel (negative = left)
 *   mouse wheel <n> [shift]         n notches of the wheel (negative = towards the user, down); shift: with Shift
 *                                   held (the desktop mouse mode scrolls sideways)
 *   mouse_mode_is 0|1               keys_mouse_mode()
 *   wheel_took 0|1                  whether the last wheel notch scrolled a list or row (focus_wheel_last, #630)
 *   mouse move <x> <y>              the pointer to (x, y) frame px
 *   mouse down|up <x> <y>           the left button pressed or released at (x, y) (a drag: down, move..., up)
 *   mouse click <x> <y>             the pointer there, then both of them
 *   mouse move|click "<text>"       the same on that text, wherever the last frame drew it
 *   paste "<text>"                  Ctrl+V with that text, never the real clipboard */
#include "focus.h"
#include "keys.h"
#include "reg.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const PROFILE_NAMES[] = { "remote", "no_colours", "keyboard" };

REGISTER_TD("input_profile", td_input_profile);
int td_input_profile(const char *args)
{
    char *av[1], buf[32];
    if (td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("input_profile: remote|no_colours|keyboard"); return 1; }
    if (!strcmp(av[0], "remote")) keys_set_profile(KP_REMOTE);
    else if (!strcmp(av[0], "no_colours")) keys_set_profile(KP_NO_COLOURS);
    else if (!strcmp(av[0], "keyboard")) keys_set_profile(KP_KEYBOARD);
    else { td_fail("input_profile: remote|no_colours|keyboard, not %s", av[0]); return 1; }
    return 0;
}

REGISTER_TD("input_profile_is", td_input_profile_is);
int td_input_profile_is(const char *args)
{
    char *av[1], buf[32];
    if (td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("input_profile_is: <name>"); return 1; }
    const char *have = PROFILE_NAMES[keys_profile()];
    if (strcmp(have, av[0])) { td_fail("input_profile_is: %s, expected %s", have, av[0]); return 1; }
    return 0;
}

REGISTER_TD("paste", td_paste);
int td_paste(const char *args)
{
    static char clip[1024];
    extern const char *osk_test_clip;    /* osk.c */
    char *av[1], buf[1024];
    if (td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("paste: \"<text>\""); return 1; }
    snprintf(clip, sizeof clip, "%s", av[0]);
    osk_test_clip = clip;
    SDL_Event e;
    memset(&e, 0, sizeof e);
    SDL_Keymod before = SDL_GetModState();
    SDL_SetModState(KMOD_LCTRL);
    e.type = SDL_KEYDOWN;
    e.key.keysym.sym = SDLK_v;
    e.key.keysym.scancode = SDL_SCANCODE_V;
    e.key.keysym.mod = KMOD_LCTRL;
    keys_feed_sdl(&e);
    e.type = SDL_KEYUP;
    keys_feed_sdl(&e);
    SDL_SetModState(before);
    return 0;
}

REGISTER_TD("mouse", td_mouse);
int td_mouse(const char *args)
{
    char *av[3], buf[256];
    int n = td_args(args, av, 3, buf, sizeof buf);
    if (n == 2 && (!strcmp(av[0], "click") || !strcmp(av[0], "move"))) {
        int x, y;
        char at[64];
        if (!td_text_at(av[1], &x, &y)) { td_fail("mouse: \"%s\" not drawn in the last frame", av[1]); return 1; }
        snprintf(at, sizeof at, "%s %d %d", av[0], x, y);
        return td_mouse(at);
    }
    if (n >= 3 && !strcmp(av[0], "click")) {
        char ev[64];
        int r = 0;
        for (int i = 0; i < 3; i++) {
            snprintf(ev, sizeof ev, "%s %s %s", i == 0 ? "move" : i == 1 ? "down" : "up", av[1], av[2]);
            r |= td_mouse(ev);
        }
        return r;
    }
    SDL_Event e;
    memset(&e, 0, sizeof e);
    if (n >= 1 && (!strcmp(av[0], "hwheel") || !strcmp(av[0], "wheel"))) {
        e.type = SDL_MOUSEWHEEL;
        if (av[0][0] == 'h') e.wheel.x = n > 1 ? atoi(av[1]) : 1;
        else e.wheel.y = n > 1 ? atoi(av[1]) : 1;
        e.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
        int shift = n > 2 && !strcmp(av[2], "shift");
        SDL_Keymod before = SDL_GetModState();
        if (shift) SDL_SetModState((SDL_Keymod)(before | KMOD_LSHIFT));
        keys_feed_sdl(&e);
        if (shift) SDL_SetModState(before);
        return 0;
    }
    if (n >= 3 && (!strcmp(av[0], "move") || !strcmp(av[0], "down") || !strcmp(av[0], "up"))) {
        int x = atoi(av[1]), y = atoi(av[2]);
        if (av[0][0] == 'm') {
            e.type = SDL_MOUSEMOTION;
            e.motion.x = x;
            e.motion.y = y;
        } else {
            e.type = av[0][0] == 'd' ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.state = av[0][0] == 'd' ? SDL_PRESSED : SDL_RELEASED;
            e.button.x = x;
            e.button.y = y;
        }
        keys_feed_sdl(&e);
        return 0;
    }
    int b = n < 1 ? 0 : !strcmp(av[0], "right") ? SDL_BUTTON_RIGHT : !strcmp(av[0], "x1") ? SDL_BUTTON_X1
          : !strcmp(av[0], "x2") ? SDL_BUTTON_X2 : 0;
    if (!b) { td_fail("mouse: right|x1|x2 [<x> <y>]|hwheel <n>|wheel <n> [shift]|move|down|up|click <x> <y>"); return 1; }
    e.type = SDL_MOUSEBUTTONDOWN;
    e.button.button = (Uint8)b;
    if (n >= 3) { e.button.x = atoi(av[1]); e.button.y = atoi(av[2]); }
    e.button.state = SDL_PRESSED;
    keys_feed_sdl(&e);
    e.type = SDL_MOUSEBUTTONUP;
    e.button.state = SDL_RELEASED;
    keys_feed_sdl(&e);
    return 0;
}

REGISTER_TD("mouse_mode_is", td_mouse_mode_is);
int td_mouse_mode_is(const char *args)
{
    int want = atoi(args);
    if (keys_mouse_mode() != want) { td_fail("mouse_mode_is: %d, expected %d", keys_mouse_mode(), want); return 1; }
    return 0;
}

REGISTER_TD("wheel_took", td_wheel_took);
int td_wheel_took(const char *args)
{
    int want = atoi(args);
    if (focus_wheel_last() != want) { td_fail("wheel_took: %d, expected %d", focus_wheel_last(), want); return 1; }
    return 0;
}
