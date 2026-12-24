/* NEEDS-CONTRACT: keys.h scr.h app.h focus.h */
/*
 * Unit test of the key layer (src/app/keys.c, P00b): phases, LONG at 500 ms with the CLICK suppressed after it, the
 * repeat filter (player_vod-v3), allow_repeat reset on a stack change, injections, the LG Back scancode and names,
 * lost releases, the Android TV remote keys.
 * The kernel functions keys.c calls are faked here; so are the few SDL calls (the test links no SDL).
 */
#define SDL_MAIN_HANDLED   /* a plain main(), not SDL_main */
#include "keys.h"
#include "app.h"
#include "scr.h"
#include "focus.h"

#include <stdio.h>
#include <string.h>
#include "log_stub.h"   /* the area log as no-ops */

/* ---- fakes ---- */
static Uint32 now;
static unsigned nav_ver = 1;
static int bump_on_up;      /* the UP handler opens a page (the player bar) */
static KeyEv evs[64];
static int ev_ptr[64];      /* keys_from_pointer() while evs[i] was delivered, and its x */
static float ev_x[64];
static int n_evs;
static char last_text[64];

Uint32 app_now(void) { return now; }
AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud) { (void)delay_ms; (void)fn; (void)ud; return 1; }
void app_post(void (*fn)(void *ud), void *ud) { (void)fn; (void)ud; }
int app_is_main_thread(void) { return 1; }
void preview_user_key(void) {}
int mini_key(const KeyEv *k) { (void)k; return 0; }
int mini_pointer(const SDL_Event *e) { (void)e; return 0; }
int colorkey(const KeyEv *k) { (void)k; return 0; }
void nav_key(const KeyEv *k)
{
    if (n_evs < 64) {
        ev_ptr[n_evs] = keys_from_pointer(&ev_x[n_evs], NULL);
        evs[n_evs++] = *k;
    }
    if (bump_on_up && k->act == KA_UP) nav_ver++;
}
void nav_text(const char *utf8) { snprintf(last_text, sizeof last_text, "%s", utf8); }
unsigned nav_version(void) { return nav_ver; }
static Screen *fake_top;    /* keys_text_focus */
Screen *nav_top(void) { return fake_top; }
static int fake_overlay;    /* a player overlay is open */
int player_overlay_open(void) { return fake_overlay; }
void app_dirty(void) {}

static int dummy_mutex;
SDL_mutex *SDL_CreateMutex(void) { return (SDL_mutex *)&dummy_mutex; }
int SDL_LockMutex(SDL_mutex *m) { (void)m; return 0; }
int SDL_UnlockMutex(SDL_mutex *m) { (void)m; return 0; }
void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
static int text_starts, text_stops, text_active = 1;      /* SDL starts with it on */
void SDL_StartTextInput(void) { text_starts++; text_active = 1; }
void SDL_StopTextInput(void) { text_stops++; text_active = 0; }
SDL_bool SDL_IsTextInputActive(void) { return text_active ? SDL_TRUE : SDL_FALSE; }
/* keys_feed_android: the pushed event goes straight to the key layer, as the main loop would */
static int pushed;
int SDL_PushEvent(SDL_Event *e) { pushed++; keys_feed_sdl(e); return 1; }

/* the pointer hit list: a row of three 100 px elements at y 0..50; RIGHT/LEFT move the focus,
 * and a key is seen in the list only after the next frame (fake_frame). fake_menu: the rows of a menu instead, one
 * under the other without a gap, moved by UP/DOWN; fake_shift: the row scrolled that far */
static int fake_focus, fake_n = 3, fake_frame = 1, fake_animating, fake_menu;
static float fake_shift;
static Rectf fake_r(int i)
{
    return fake_menu ? rectf(0, 50.0f * (float)i, 100, 50) : rectf(200.0f * (float)i - fake_shift, 0, 100, 50);
}
void app_animating(void) { fake_animating++; }
int focus_hit_at(float x, float y, FocusId *id, Rectf *r)
{
    for (int i = 0; i < fake_n; i++) {
        Rectf e = fake_r(i);
        if (x >= e.x && x < e.x + e.w && y >= e.y && y < e.y + e.h) {
            if (id) *id = (FocusId)(i + 1);
            if (r) *r = e;
            return 1;
        }
    }
    return 0;
}
int focus_hit_focused(FocusId *id, Rectf *r)
{
    if (!fake_n) return 0;
    if (id) *id = (FocusId)(fake_focus + 1);
    if (r) *r = fake_r(fake_focus);
    return 1;
}
Uint32 focus_hit_frame(void) { return (Uint32)fake_frame; }
int focus_hit_find(FocusId id, Rectf *r)
{
    int i = (int)id - 1;
    if (i < 0 || i >= fake_n) return 0;
    if (r) *r = fake_r(i);
    return 1;
}
/* desktop mouse mode: what keys.c hands to focus.c */
static int fake_hover_moves, fake_leaves, fake_wheels;
static float fake_wheel_dx, fake_wheel_dy;
void focus_pointer_at(float x, float y) { (void)x; (void)y; fake_hover_moves++; }
void focus_pointer_leave(void) { fake_leaves++; }
static SDL_Keymod fake_mod;
SDL_Keymod SDL_GetModState(void) { return fake_mod; }
int focus_wheel(float x, float y, float dx, float dy)
{
    (void)x; (void)y;
    fake_wheels++;
    fake_wheel_dx += dx;
    fake_wheel_dy += dy;
    return 1;
}

/* ---- helpers ---- */
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int probe_yes(void) { return 1; }
static int probe_no(void) { return 0; }

static void sdl_key(int down, SDL_Keycode sym, int scancode, int repeat)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.sym = sym;
    e.key.keysym.scancode = (SDL_Scancode)scancode;
    e.key.repeat = (Uint8)repeat;
    keys_feed_sdl(&e);
}

/* with SDL's event timestamp (sdl_key leaves it 0 = unknown) */
static void sdl_key_ts(int down, SDL_Keycode sym, int repeat, Uint32 ts)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.timestamp = ts;
    e.key.keysym.sym = sym;
    e.key.repeat = (Uint8)repeat;
    keys_feed_sdl(&e);
}

static void sdl_key_mod(int down, SDL_Keycode sym, int scancode, Uint16 mod)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.sym = sym;
    e.key.keysym.scancode = (SDL_Scancode)scancode;
    e.key.keysym.mod = mod;
    keys_feed_sdl(&e);
}

#ifdef SHRUG_DESKTOP
static int hook_calls, hook_take;
static Uint32 hook_last_type;
static int fake_hook(const SDL_Event *e) { hook_calls++; hook_last_type = e->type; return hook_take; }
#endif

static void sdl_mouse(Uint32 type, int x, int y, int wheel_y)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    if (type == SDL_MOUSEMOTION) { e.motion.x = x; e.motion.y = y; }
    else if (type == SDL_MOUSEWHEEL) e.wheel.y = wheel_y;
    else { e.button.button = SDL_BUTTON_LEFT; e.button.x = x; e.button.y = y; }
    keys_feed_sdl(&e);
}

static int count(KeyCode c, KeyAction a);
static void fake_text(Screen *s, const char *utf8) { (void)s; (void)utf8; }

/* a frame: the screen took the keys delivered so far, then keys_tick runs */
static void frame(void)
{
    for (int i = 0; i < n_evs; i++) {
        if (evs[i].act != KA_DOWN) continue;
        if (evs[i].code == (fake_menu ? K_DOWN : K_RIGHT) && fake_focus < fake_n - 1) fake_focus++;
        if (evs[i].code == (fake_menu ? K_UP : K_LEFT) && fake_focus > 0) fake_focus--;
    }
    fake_frame++;
    keys_tick(now);
}

static void test_pointer(void)
{
    /* pointing at the third element: RIGHT, a frame, RIGHT, a frame, then nothing more */
    n_evs = 0;
    fake_focus = 0;
    sdl_mouse(SDL_MOUSEMOTION, 450, 20, 0);
    keys_tick(now);
    CHECK(count(K_RIGHT, KA_DOWN) == 1);
    keys_tick(now);                             /* no frame drawn yet: no second key */
    CHECK(count(K_RIGHT, KA_DOWN) == 1);
    frame();
    CHECK(count(K_RIGHT, KA_DOWN) == 2 && fake_focus == 1);
    frame();
    frame();
    CHECK(fake_focus == 2 && count(K_RIGHT, KA_DOWN) == 2 && count(K_OK, KA_CLICK) == 0);

    /* a click on the first one: LEFT twice, then OK */
    n_evs = 0;
    int f0 = fake_focus;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 50, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 50, 20, 0);
    CHECK(f0 == 2 && count(K_LEFT, KA_DOWN) == 1 && count(K_OK, KA_DOWN) == 0);
    for (int i = 0; i < 4; i++) frame();
    CHECK(fake_focus == 0 && count(K_LEFT, KA_DOWN) == 2 && count(K_OK, KA_CLICK) == 1);

    /* a click on the focused one: OK at once; beside all elements: nothing */
    n_evs = 0;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 50, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 50, 20, 0);
    CHECK(count(K_OK, KA_CLICK) == 1);
    n_evs = 0;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 150, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 150, 20, 0);
    frame();
    CHECK(n_evs == 0);

    /* no element on screen: OK only over the player's bare picture, not on a page (the on-screen
     * keyboard typed a "q") and not while a player overlay is open ("Adjust chat" changed the layout) */
    {
        static ScreenDef video, page;
        static Screen scr;
        video.flags = SCR_OPAQUE | SCR_VIDEO;
        page.flags = SCR_OPAQUE;
        fake_n = 0;
        for (int i = 0; i < 3; i++) {
            n_evs = 0;
            scr.def = i == 0 ? &page : &video;
            fake_top = &scr;
            fake_overlay = i == 1;
            sdl_mouse(SDL_MOUSEBUTTONDOWN, 150, 20, 0);
            sdl_mouse(SDL_MOUSEBUTTONUP, 150, 20, 0);
            CHECK(count(K_OK, KA_CLICK) == (i == 2) && n_evs == (i == 2 ? 3 : 0));
        }
        CHECK(ev_ptr[0] == 2 && ev_ptr[2] == 2 && ev_x[2] == 150.0f);   /* a click, and where */
        fake_overlay = 0;
        fake_top = NULL;
        fake_n = 3;
    }

    /* where a key came from: the hover's arrow 1, a click's arrow and OK 2, a real key 0 */
    n_evs = 0;
    fake_focus = 0;
    sdl_mouse(SDL_MOUSEMOTION, 250, 20, 0);
    keys_tick(now);
    CHECK(count(K_RIGHT, KA_DOWN) == 1 && ev_ptr[0] == 1);
    frame();
    n_evs = 0;
    fake_focus = 0;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 230, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 230, 20, 0);
    CHECK(count(K_RIGHT, KA_DOWN) == 1 && ev_ptr[0] == 2);
    sdl_mouse(SDL_MOUSEMOTION, 40, 20, 0);          /* the hand moves on: the click still goes where it was made */
    frame();
    CHECK(fake_focus == 1 && count(K_OK, KA_CLICK) == 1 && ev_ptr[n_evs - 1] == 2 && ev_x[n_evs - 1] == 230.0f);
    n_evs = 0;
    sdl_key(1, SDLK_DOWN, 0, 0);
    sdl_key(0, SDLK_DOWN, 0, 0);
    CHECK(ev_ptr[0] == 0);

    /* a click follows its element while the row scrolls under it */
    n_evs = 0;
    fake_focus = 0;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 450, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 450, 20, 0);
    fake_shift = 200;                               /* now the second element is where the third was */
    for (int i = 0; i < 4; i++) frame();
    CHECK(fake_focus == 2 && count(K_OK, KA_CLICK) == 1);
    fake_shift = 0;

    /* the rows of a menu touch each other: Down, not Left */
    n_evs = 0;
    fake_focus = 0;
    fake_menu = 1;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 60, 110, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 60, 110, 0);
    for (int i = 0; i < 4; i++) frame();
    CHECK(fake_focus == 2 && count(K_DOWN, KA_DOWN) == 2 && count(K_LEFT, KA_DOWN) == 0 && count(K_OK, KA_CLICK) == 1);
    fake_menu = 0;

    /* a target the keys cannot reach (no progress): it gives up after one step */
    n_evs = 0;
    fake_focus = 0;
    fake_n = 3;
    sdl_mouse(SDL_MOUSEMOTION, 450, 20, 0);
    keys_tick(now);
    fake_frame++;                               /* the screen ignored the key */
    n_evs = 0;
    for (int i = 0; i < 3; i++) { fake_frame++; keys_tick(now); }
    CHECK(n_evs == 0);

    /* a real key stops the steering */
    n_evs = 0;
    fake_focus = 0;
    sdl_mouse(SDL_MOUSEMOTION, 450, 20, 0);
    keys_tick(now);
    sdl_key(1, SDLK_DOWN, 0, 0);
    sdl_key(0, SDLK_DOWN, 0, 0);
    int before = count(K_RIGHT, KA_DOWN);
    frame();
    frame();
    CHECK(before == 1 && count(K_RIGHT, KA_DOWN) == 1);

    /* the wheel: one notch up = Up, down = Down */
    n_evs = 0;
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, 1);
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, -2);
    CHECK(count(K_UP, KA_DOWN) == 1 && count(K_DOWN, KA_DOWN) == 2);
}

#ifdef SHRUG_DESKTOP
static void sdl_button(int button, int x, int y)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.button.button = (Uint8)button;
    e.button.x = x;
    e.button.y = y;
    e.type = SDL_MOUSEBUTTONDOWN;
    keys_feed_sdl(&e);
    e.type = SDL_MOUSEBUTTONUP;
    keys_feed_sdl(&e);
}
#endif

/* desktop mouse mode: with the keyboard profile the pointer only hovers, the wheel scrolls
 * through focus_wheel, a click still steers and fires, the right button opens the menu of the element under it */
static void test_mouse_mode(void)
{
#ifdef SHRUG_DESKTOP
    keys_set_profile(KP_KEYBOARD);
    n_evs = 0;
    fake_focus = 0;
    fake_n = 3;
    CHECK(!keys_mouse_mode());
    sdl_mouse(SDL_MOUSEMOTION, 450, 20, 0);
    CHECK(keys_mouse_mode() && fake_hover_moves == 1);
    frame();
    frame();
    CHECK(n_evs == 0 && fake_focus == 0);          /* hover moves no focus */
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, -2);
    CHECK(n_evs == 0 && fake_wheels == 1 && fake_wheel_dy > 0 && fake_wheel_dx == 0);
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, 1);
    CHECK(fake_wheels == 2 && fake_wheel_dy > 0 && fake_wheel_dy < 200);   /* 2 down, 1 up */
    fake_mod = KMOD_LSHIFT;                        /* Shift: sideways, down = to the right */
    float dy0 = fake_wheel_dy;
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, -1);
    fake_mod = 0;
    CHECK(fake_wheels == 3 && fake_wheel_dx > 0 && fake_wheel_dy == dy0 && n_evs == 0);
    /* a left click on the third: steered there, then OK */
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 450, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 450, 20, 0);
    for (int i = 0; i < 4; i++) frame();
    CHECK(fake_focus == 2 && count(K_OK, KA_CLICK) == 1);
    /* the right button on the first: steered there, then Menu, no Back */
    n_evs = 0;
    sdl_button(SDL_BUTTON_RIGHT, 50, 20);
    for (int i = 0; i < 4; i++) frame();
    CHECK(fake_focus == 0 && count(K_MENU, KA_CLICK) == 1 && count(K_BACK, KA_DOWN) == 0);
    /* on the focused one: Menu at once */
    n_evs = 0;
    sdl_button(SDL_BUTTON_RIGHT, 50, 20);
    CHECK(count(K_MENU, KA_CLICK) == 1);
    /* beside the elements: Back; the back button (X1) always */
    n_evs = 0;
    sdl_button(SDL_BUTTON_RIGHT, 150, 20);
    CHECK(count(K_BACK, KA_DOWN) == 1 && count(K_MENU, KA_CLICK) == 0);
    n_evs = 0;
    sdl_button(SDL_BUTTON_X1, 50, 20);
    CHECK(count(K_BACK, KA_DOWN) == 1 && count(K_MENU, KA_CLICK) == 0);
    /* Shift alone keeps it (Shift+wheel) */
    sdl_key(1, SDLK_LSHIFT, SDL_SCANCODE_LSHIFT, 0);
    sdl_key(0, SDLK_LSHIFT, SDL_SCANCODE_LSHIFT, 0);
    CHECK(keys_mouse_mode());
    /* a key ends it (the focus frame comes back) */
    int leaves = fake_leaves;
    sdl_key(1, SDLK_DOWN, 0, 0);
    sdl_key(0, SDLK_DOWN, 0, 0);
    CHECK(!keys_mouse_mode() && fake_leaves == leaves + 1);
    /* the remote profile never has it: the pointer steers as before */
    keys_set_profile(KP_REMOTE);
    n_evs = 0;
    sdl_mouse(SDL_MOUSEMOTION, 450, 20, 0);
    keys_tick(now);
    CHECK(!keys_mouse_mode() && count(K_RIGHT, KA_DOWN) == 1);
    sdl_key(1, SDLK_DOWN, 0, 0);
    sdl_key(0, SDLK_DOWN, 0, 0);
#endif
}

static int count(KeyCode c, KeyAction a)
{
    int n = 0;
    for (int i = 0; i < n_evs; i++) n += evs[i].code == c && evs[i].act == a;
    return n;
}

/*: a lost release never leaves a key held */
/* Android TV / Fire TV remote keys: AKEYCODE -> the LG remote's SDL event -> the same KeyCode */
static void test_android_keys(void)
{
    static const struct { int akey; KeyCode code; } MAP[] = {
        { 183, K_RED }, { 184, K_GREEN }, { 185, K_YELLOW }, { 186, K_BLUE }, { 166, K_CH_UP }, { 167, K_CH_DOWN },
        { 126, K_PLAY }, { 127, K_PAUSE }, { 85, K_PLAYPAUSE },
    };
    for (size_t i = 0; i < sizeof MAP / sizeof MAP[0]; i++) {
        SDL_Event e;
        CHECK(keys_android_event(MAP[i].akey, 1, 0, &e) == 1);
        CHECK(e.type == SDL_KEYDOWN && e.key.repeat == 0);
        n_evs = 0;
        pushed = 0;
        now += 1000;
        CHECK(keys_feed_android(MAP[i].akey, 1, 0) == 1);
        now += 50;
        CHECK(keys_feed_android(MAP[i].akey, 0, 0) == 1);
        CHECK(pushed == 2);
        CHECK(count(MAP[i].code, KA_DOWN) == 1 && count(MAP[i].code, KA_UP) == 1 && count(MAP[i].code, KA_CLICK) == 1);
        CHECK(n_evs == 3);
    }
    /* the colour keys use the webOS scancodes: an LG remote's event and an Android one are the same */
    SDL_Event e;
    CHECK(keys_android_event(183, 1, 0, &e) && e.key.keysym.sym == 0 && e.key.keysym.scancode == 486);
    CHECK(keys_android_event(166, 1, 0, &e) && e.key.keysym.scancode == 480);
    /* a held key: Android's repeat count becomes SDL's repeat flag, the UP carries none */
    CHECK(keys_android_event(184, 1, 3, &e) && e.key.repeat == 1);
    CHECK(keys_android_event(184, 0, 3, &e) && e.type == SDL_KEYUP && e.key.repeat == 0);
    /* every other key stays SDL's: nothing pushed, not taken */
    pushed = 0;
    CHECK(keys_android_event(19, 1, 0, &e) == 0);     /* DPAD_UP */
    CHECK(keys_android_event(4, 1, 0, NULL) == 0);    /* BACK */
    CHECK(keys_feed_android(23, 1, 0) == 0);          /* DPAD_CENTER */
    CHECK(pushed == 0);
    CHECK(keys_android_event(183, 1, 0, NULL) == 1);  /* the question alone, no event */
}

static void test_lost_release(void)
{
    /* OK's UP lost, the next press (no repeat flag; the platform flagged repeats earlier in main) is a CLICK */
    n_evs = 0;
    now = 50000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 50100;
    keys_tick(now);
    sdl_key(1, SDLK_RETURN, 0, 0);       /* pressed again: the release in between went missing */
    CHECK(count(K_OK, KA_UP) == 1 && count(K_OK, KA_CLICK) == 1 && count(K_OK, KA_DOWN) == 2);
    now = 50200;
    keys_tick(now);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_CLICK) == 2 && count(K_OK, KA_LONG) == 0 && !keys_down(K_OK));
    /* after a LONG the lost release ends the press without a CLICK, and the next one clicks again */
    n_evs = 0;
    now = 51000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 51600;
    keys_tick(now);
    CHECK(count(K_OK, KA_LONG) == 1);
    now = 52000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 52100;
    keys_tick(now);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_CLICK) == 1 && count(K_OK, KA_LONG) == 1);

    /* focus lost while OK is held: no LONG, no CLICK, the late UP and repeats are dropped */
    n_evs = 0;
    now = 53000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 53100;
    keys_reset_all();
    CHECK(!keys_down(K_OK));
    now = 53700;
    keys_tick(now);
    sdl_key(1, SDLK_RETURN, 0, 1);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_DOWN) == 1 && count(K_OK, KA_LONG) == 0 && count(K_OK, KA_UP) == 0 &&
          count(K_OK, KA_CLICK) == 0);
    /* and the next press works as always */
    n_evs = 0;
    now = 54000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_CLICK) == 1);

    /* an arrow whose auto-repeat stops without an UP: ended after LOST_MS, no endless repeat, the late UP dropped */
    n_evs = 0;
    now = 60000;
    sdl_key(1, SDLK_RIGHT, 0, 0);
    for (now = 60300; now <= 61000; now += 50) { sdl_key(1, SDLK_RIGHT, 0, 1); keys_tick(now); }
    int reps = count(K_RIGHT, KA_REPEAT);
    CHECK(reps >= 6 && keys_down(K_RIGHT));
    now = 61500;
    keys_tick(now);
    CHECK(keys_down(K_RIGHT));           /* 500 ms quiet: still held (a slow repeat rate) */
    now = 61600;
    keys_tick(now);
    CHECK(!keys_down(K_RIGHT));
    sdl_key(1, SDLK_RIGHT, 0, 1);        /* a straggling repeat of the ended press */
    sdl_key(0, SDLK_RIGHT, 0, 0);
    CHECK(count(K_RIGHT, KA_REPEAT) == reps && count(K_RIGHT, KA_UP) == 0 && count(K_RIGHT, KA_DOWN) == 1);
    /* a key held without auto-repeat (a mouse button, a platform without repeats) is never ended by the quiet */
    n_evs = 0;
    now = 62000;
    sdl_key(1, SDLK_LEFT, 0, 0);
    now = 65000;
    keys_tick(now);
    CHECK(keys_down(K_LEFT));
    sdl_key(0, SDLK_LEFT, 0, 0);
    CHECK(count(K_LEFT, KA_UP) == 1 && !keys_down(K_LEFT));

    /* the release lost below SDL: SDL still holds OK and flags the next real press as a repeat. After a pause no
     * auto-repeat makes it is a new press: the old one ends (no CLICK after its LONG), the new one clicks */
    n_evs = 0;
    now = 70000;
    sdl_key_ts(1, SDLK_RETURN, 0, now);
    now = 70600;
    keys_tick(now);
    CHECK(count(K_OK, KA_LONG) == 1 && keys_down(K_OK));
    now = 73000;
    sdl_key_ts(1, SDLK_RETURN, 1, now);
    CHECK(count(K_OK, KA_DOWN) == 2 && count(K_OK, KA_UP) == 1 && count(K_OK, KA_CLICK) == 0);
    now = 73100;
    keys_tick(now);
    sdl_key_ts(0, SDLK_RETURN, 0, now);
    CHECK(count(K_OK, KA_CLICK) == 1 && count(K_OK, KA_LONG) == 1 && !keys_down(K_OK));
    /* a long hold whose auto-repeat starts late (1 s delay) stays one press */
    n_evs = 0;
    now = 75000;
    sdl_key_ts(1, SDLK_RETURN, 0, now);
    for (now = 76000; now <= 76500; now += 50) { sdl_key_ts(1, SDLK_RETURN, 1, now); keys_tick(now); }
    sdl_key_ts(0, SDLK_RETURN, 0, now);
    CHECK(count(K_OK, KA_DOWN) == 1 && count(K_OK, KA_UP) == 1 && count(K_OK, KA_LONG) == 1 &&
          count(K_OK, KA_CLICK) == 0);
    /* an arrow ended by its stopped repeat: a flagged DOWN stamped inside the old beat is a straggler, one after the
     * pause is the next press */
    n_evs = 0;
    now = 80000;
    sdl_key_ts(1, SDLK_RIGHT, 0, now);
    for (now = 80300; now <= 80600; now += 50) { sdl_key_ts(1, SDLK_RIGHT, 1, now); keys_tick(now); }
    now = 81300;
    keys_tick(now);
    CHECK(!keys_down(K_RIGHT));
    sdl_key_ts(1, SDLK_RIGHT, 1, 80650);  /* queued before the pause */
    CHECK(count(K_RIGHT, KA_DOWN) == 1 && !keys_down(K_RIGHT));
    sdl_key_ts(1, SDLK_RIGHT, 1, now);
    CHECK(count(K_RIGHT, KA_DOWN) == 2 && keys_down(K_RIGHT));
    sdl_key_ts(0, SDLK_RIGHT, 0, now);
    CHECK(count(K_RIGHT, KA_UP) == 1 && !keys_down(K_RIGHT));
}

int main(void)
{
    /* short OK: DOWN, UP, CLICK */
    now = 1000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 1100;
    keys_tick(now);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(n_evs == 3);
    CHECK(evs[0].code == K_OK && evs[0].act == KA_DOWN && evs[0].src == KS_KEYBOARD && evs[0].down_t == 1000);
    CHECK(evs[1].act == KA_UP && evs[2].act == KA_CLICK);

    /* long OK: LONG at exactly 500 ms, once, and no CLICK after it */
    n_evs = 0;
    now = 2000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 2499;
    keys_tick(now);
    CHECK(count(K_OK, KA_LONG) == 0);
    CHECK(keys_down(K_OK));
    now = 2500;
    keys_tick(now);
    now = 2800;
    keys_tick(now);
    CHECK(count(K_OK, KA_LONG) == 1);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_UP) == 1);
    CHECK(count(K_OK, KA_CLICK) == 0);
    CHECK(!keys_down(K_OK));

    /* the press changed the stack (a click on the press closed a dialog, point 6): no LONG on the
     * screen below, no CLICK on the release either */
    n_evs = 0;
    now = 2900;
    sdl_key(1, SDLK_RETURN, 0, 0);
    nav_ver++;
    now = 3400;
    keys_tick(now);
    CHECK(count(K_OK, KA_LONG) == 0);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_UP) == 1);
    CHECK(count(K_OK, KA_CLICK) == 0);
    /* a short press over the change still clicks (the release CLICK is the scr.c layer's to swallow) */
    n_evs = 0;
    now = 3500;
    sdl_key(1, SDLK_RETURN, 0, 0);
    nav_ver++;
    now = 3600;
    keys_tick(now);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_CLICK) == 1);
    /* the next long press on the new screen goes LONG again */
    n_evs = 0;
    now = 4000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 4500;
    keys_tick(now);
    CHECK(count(K_OK, KA_LONG) == 1);
    sdl_key(0, SDLK_RETURN, 0, 0);

    /* Menu goes LONG too; arrows never do */
    n_evs = 0;
    now = 3000;
    sdl_key(1, SDLK_F1, 0, 0);
    sdl_key(1, SDLK_DOWN, 0, 0);
    now = 3600;
    keys_tick(now);
    CHECK(count(K_MENU, KA_LONG) == 1);
    CHECK(count(K_DOWN, KA_LONG) == 0);
    sdl_key(0, SDLK_F1, 0, 0);
    sdl_key(0, SDLK_DOWN, 0, 0);

    /* repeat filter: arrows at most every 110 ms, counted per press */
    n_evs = 0;
    now = 4000;
    sdl_key(1, SDLK_DOWN, 0, 0);
    Uint32 at[] = { 4010, 4050, 4120, 4130, 4240 };
    for (int i = 0; i < 5; i++) { now = at[i]; sdl_key(1, SDLK_DOWN, 0, 1); }
    sdl_key(0, SDLK_DOWN, 0, 0);
    CHECK(count(K_DOWN, KA_REPEAT) == 2);
    int seen = 0;
    for (int i = 0; i < n_evs; i++)
        if (evs[i].act == KA_REPEAT) { seen++; CHECK(evs[i].repeat == seen); CHECK(evs[i].t == (seen == 1 ? 4120u : 4240u)); }

    /* The C3 repeats every 50 ms (#493): 2 s held give about 2000/110 = 18 steps, not 13 (every 150 ms) */
    n_evs = 0;
    now = 6000;
    sdl_key(1, SDLK_DOWN, 0, 0);
    for (now = 6050; now <= 8000; now += 50) sdl_key(1, SDLK_DOWN, 0, 1);
    sdl_key(0, SDLK_DOWN, 0, 0);
    CHECK(count(K_DOWN, KA_REPEAT) >= 17 && count(K_DOWN, KA_REPEAT) <= 18);

    /* OK, Enter, Menu, Info, CH+/- ...: no repeats unless the screen allows them */
    n_evs = 0;
    now = 5000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    for (int i = 1; i <= 5; i++) { now = 5000 + 200 * i; sdl_key(1, SDLK_RETURN, 0, 1); }
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_REPEAT) == 0);
    n_evs = 0;
    keys_allow_repeat(K_OK, 1);
    now = 7000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 7200;
    sdl_key(1, SDLK_RETURN, 0, 1);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_REPEAT) == 1);
    /* a stack change brings the default back */
    n_evs = 0;
    nav_ver++;
    now = 8000;
    sdl_key(1, SDLK_RETURN, 0, 0);
    now = 8300;
    sdl_key(1, SDLK_RETURN, 0, 1);
    sdl_key(0, SDLK_RETURN, 0, 0);
    CHECK(count(K_OK, KA_REPEAT) == 0);

    /* keys_set_repeat_ms */
    keys_set_repeat_ms(300);
    CHECK(keys_repeat_ms() == 300);
    n_evs = 0;
    now = 9000;
    sdl_key(1, SDLK_LEFT, 0, 0);
    now = 9200;
    sdl_key(1, SDLK_LEFT, 0, 1);
    now = 9300;
    sdl_key(1, SDLK_LEFT, 0, 1);
    sdl_key(0, SDLK_LEFT, 0, 0);
    CHECK(count(K_LEFT, KA_REPEAT) == 1);
    keys_set_repeat_ms(110);

    /* LG remote Back: keycode 0, scancode 482 */
    n_evs = 0;
    sdl_key(1, 0, 482, 0);
    sdl_key(0, 0, 482, 0);
    CHECK(count(K_BACK, KA_DOWN) == 1);
    CHECK(evs[0].scancode == 482);

    /* LG P+/P- and colour keys: keycode 0, scancodes measured on the C3 */
    {
        static const int sc[] = { 480, 481, 486, 487, 488, 489 };
        static const KeyCode kc[] = { K_CH_UP, K_CH_DOWN, K_RED, K_GREEN, K_YELLOW, K_BLUE };
        for (int i = 0; i < 6; i++) {
            n_evs = 0;
            sdl_key(1, 0, sc[i], 0);
            sdl_key(0, 0, sc[i], 0);
            CHECK(count(kc[i], KA_DOWN) == 1);
        }
    }

    /* in a text field (a screen with text() that turned text input on) Backspace is DEL, never Back; a letter is
     * K_CHAR with its code point */
    {
        static ScreenDef text_def;
        static Screen text_scr;
        text_def.name = "search";
        text_def.text = fake_text;
        text_scr.def = &text_def;
        fake_top = &text_scr;
    }
    keys_text_mode(1);
    n_evs = 0;
    sdl_key(1, SDLK_BACKSPACE, 42, 0);
    sdl_key(1, SDLK_a, 4, 0);
    CHECK(evs[0].code == K_DEL);
    CHECK(evs[1].code == K_CHAR && evs[1].ch == 'a' && evs[1].sym == SDLK_a);
    sdl_key(0, SDLK_BACKSPACE, 42, 0);
    sdl_key(0, SDLK_a, 4, 0);
#ifdef SHRUG_DESKTOP
    /* PC: Space and M stay text in the field too */
    n_evs = 0;
    sdl_key(1, SDLK_SPACE, 44, 0);
    sdl_key(0, SDLK_SPACE, 44, 0);
    sdl_key(1, SDLK_m, 16, 0);
    sdl_key(0, SDLK_m, 16, 0);
    CHECK(count(K_CHAR, KA_DOWN) == 2 && count(K_PLAYPAUSE, KA_DOWN) == 0 && count(K_MENU, KA_DOWN) == 0);
    /* Enter submits the field with the keyboard profile; the TV's stand-in keeps OK (the on-screen keyboard's key) */
    n_evs = 0;
    sdl_key(1, SDLK_RETURN, 40, 0);
    sdl_key(0, SDLK_RETURN, 40, 0);
    CHECK(count(K_OK, KA_CLICK) == 1 && count(K_ENTER, KA_CLICK) == 0);
    keys_set_profile(KP_KEYBOARD);
    n_evs = 0;
    sdl_key(1, SDLK_RETURN, 40, 0);
    sdl_key(0, SDLK_RETURN, 40, 0);
    sdl_key(1, SDLK_KP_ENTER, 88, 0);
    sdl_key(0, SDLK_KP_ENTER, 88, 0);
    CHECK(count(K_OK, KA_DOWN) == 0 && count(K_ENTER, KA_CLICK) == 2);
    /* the press keeps its code when it closes the field */
    n_evs = 0;
    sdl_key(1, SDLK_RETURN, 40, 0);
    fake_top = NULL;
    sdl_key(0, SDLK_RETURN, 40, 0);
    CHECK(count(K_ENTER, KA_CLICK) == 1 && count(K_OK, KA_UP) == 0 && !keys_ok_down());
    n_evs = 0;
    sdl_key(1, SDLK_RETURN, 40, 0);
    sdl_key(0, SDLK_RETURN, 40, 0);
    CHECK(count(K_OK, KA_CLICK) == 1);
    keys_set_profile(KP_REMOTE);
    /* no text field: Backspace is Back, Space Play/Pause, M Menu, F2-F5 the colour keys */
    keys_text_mode(0);
    {
        static const SDL_Keycode sym[] = { SDLK_BACKSPACE, SDLK_SPACE, SDLK_m, SDLK_F2, SDLK_F3, SDLK_F4, SDLK_F5 };
        static const int sc[] = { 42, 44, 16, 59, 60, 61, 62 };
        static const KeyCode kc[] = { K_BACK, K_PLAYPAUSE, K_MENU, K_RED, K_GREEN, K_YELLOW, K_BLUE };
        for (int i = 0; i < 7; i++) {
            n_evs = 0;
            sdl_key(1, sym[i], sc[i], 0);
            sdl_key(0, sym[i], sc[i], 0);
            CHECK(count(kc[i], KA_DOWN) == 1 && count(kc[i], KA_UP) == 1);
        }
    }
    fake_top = NULL;
    n_evs = 0;
    sdl_key(1, SDLK_SPACE, 44, 0);
    sdl_key(0, SDLK_SPACE, 44, 0);
    CHECK(count(K_PLAYPAUSE, KA_DOWN) == 1);
    /* the release ends the press's code: Backspace went Back, the search came up before the release */
    {
        static ScreenDef text_def2;
        static Screen text_scr2;
        text_def2.name = "search";
        text_def2.text = fake_text;
        text_scr2.def = &text_def2;
        n_evs = 0;
        sdl_key(1, SDLK_BACKSPACE, 42, 0);
        fake_top = &text_scr2;
        keys_text_mode(1);
        sdl_key(0, SDLK_BACKSPACE, 42, 0);
        CHECK(count(K_BACK, KA_DOWN) == 1 && count(K_BACK, KA_UP) == 1 && count(K_DEL, KA_UP) == 0);
        CHECK(!keys_down(K_BACK));
        keys_text_mode(0);
        fake_top = NULL;
    }
    /* the auto-repeats keep the press's code too: held Backspace went Back, a text field came up, no K_DEL */
    {
        static ScreenDef text_def3;
        static Screen text_scr3;
        text_def3.name = "search";
        text_def3.text = fake_text;
        text_scr3.def = &text_def3;
        n_evs = 0;
        sdl_key(1, SDLK_BACKSPACE, 42, 0);
        fake_top = &text_scr3;
        keys_text_mode(1);
        sdl_key(1, SDLK_BACKSPACE, 42, 1);
        sdl_key(0, SDLK_BACKSPACE, 42, 0);
        CHECK(count(K_DEL, KA_DOWN) == 0 && count(K_BACK, KA_DOWN) == 1 && !keys_down(K_BACK));
        keys_text_mode(0);
        fake_top = NULL;
    }
    /* a modal screen with a text callback asks its probe: a confirm dialog lets Backspace be Back, a text field not;
     * the overlay probe (chat send over the player) makes Backspace text on a screen without one */
    {
        static ScreenDef modal_def;
        static Screen modal_scr;
        modal_def.name = "dialog";
        modal_def.text = fake_text;
        modal_def.flags = SCR_MODAL;
        modal_scr.def = &modal_def;
        fake_top = &modal_scr;
        keys_text_modal_probe(probe_no);
        n_evs = 0;
        sdl_key(1, SDLK_BACKSPACE, 42, 0);
        sdl_key(0, SDLK_BACKSPACE, 42, 0);
        CHECK(count(K_BACK, KA_DOWN) == 1);
        /* SDL's text input follows the field: off with the search, on again for the dialog's field; off again on a
         * page without text, but a screen that takes text keeps it as it set it (#669) */
        {
            static ScreenDef page_def, typing_def;
            static Screen page_scr, typing_scr;
            page_def.name = "home";
            page_scr.def = &page_def;
            typing_def.name = "settings";
            typing_def.text = fake_text;
            typing_scr.def = &typing_def;
            keys_text_mode(0);
            text_starts = text_stops = 0;
            keys_tick(now);
            CHECK(text_starts == 0 && text_stops == 0);
            keys_text_modal_probe(probe_yes);
            keys_tick(now);
            keys_tick(now);
            CHECK(text_starts == 1 && text_stops == 0);
            fake_top = &typing_scr;
            keys_tick(now);
            CHECK(text_starts == 1 && text_stops == 0);
            fake_top = &page_scr;
            keys_tick(now);
            keys_tick(now);
            CHECK(text_starts == 1 && text_stops == 1);
            fake_top = &modal_scr;
        }
        n_evs = 0;
        sdl_key(1, SDLK_BACKSPACE, 42, 0);
        sdl_key(0, SDLK_BACKSPACE, 42, 0);
        CHECK(count(K_DEL, KA_DOWN) == 1 && count(K_BACK, KA_DOWN) == 0);
        keys_text_modal_probe(NULL);
        fake_top = NULL;
        keys_text_overlay_probe(probe_yes);
        n_evs = 0;
        sdl_key(1, SDLK_BACKSPACE, 42, 0);
        sdl_key(0, SDLK_BACKSPACE, 42, 0);
        CHECK(count(K_DEL, KA_DOWN) == 1 && count(K_BACK, KA_DOWN) == 0);
        keys_text_overlay_probe(probe_no);
        n_evs = 0;
        sdl_key(1, SDLK_BACKSPACE, 42, 0);
        sdl_key(0, SDLK_BACKSPACE, 42, 0);
        CHECK(count(K_BACK, KA_DOWN) == 1);
        keys_text_overlay_probe(NULL);
    }
    /* Alt+F4 closes the window: no yellow */
    {
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = SDL_KEYDOWN;
        e.key.keysym.sym = SDLK_F4;
        e.key.keysym.scancode = (SDL_Scancode)61;
        e.key.keysym.mod = KMOD_LALT;
        n_evs = 0;
        keys_feed_sdl(&e);
        e.type = SDL_KEYUP;
        keys_feed_sdl(&e);
        CHECK(count(K_YELLOW, KA_DOWN) == 0);
    }
    /* the mouse: right button and X1 are Back, the horizontal wheel Left/Right */
    {
        SDL_Event e;
        memset(&e, 0, sizeof e);
        static const Uint8 btn[] = { SDL_BUTTON_RIGHT, SDL_BUTTON_X1 };
        for (int i = 0; i < 2; i++) {
            n_evs = 0;
            e.type = SDL_MOUSEBUTTONDOWN;
            e.button.button = btn[i];
            keys_feed_sdl(&e);
            e.type = SDL_MOUSEBUTTONUP;
            keys_feed_sdl(&e);
            CHECK(count(K_BACK, KA_DOWN) == 1 && count(K_BACK, KA_UP) == 1);
        }
        memset(&e, 0, sizeof e);
        e.type = SDL_MOUSEWHEEL;
        e.wheel.x = -2;
        n_evs = 0;
        keys_feed_sdl(&e);
        CHECK(count(K_LEFT, KA_DOWN) == 2 && count(K_UP, KA_DOWN) == 0 && count(K_DOWN, KA_DOWN) == 0);
    }
#endif
    keys_text_mode(0);
    fake_top = NULL;

    /* injections arrive in keys_tick as DOWN, UP, CLICK with their source; text goes to nav_text */
    n_evs = 0;
    keys_inject(K_BACK, KS_SCRIPT);
    CHECK(keys_inject_name("menu", KS_COMPANION) == 0);
    CHECK(keys_inject_name("nonsense", KS_COMPANION) != 0);
    keys_inject_text("fps", KS_COMPANION);
    CHECK(n_evs == 0);
    now = 10000;
    keys_tick(now);
    CHECK(n_evs == 6);
    CHECK(evs[0].code == K_BACK && evs[0].act == KA_DOWN && evs[0].src == KS_SCRIPT);
    CHECK(evs[2].act == KA_CLICK);
    CHECK(evs[3].code == K_MENU && evs[3].src == KS_COMPANION && evs[5].act == KA_CLICK);
    CHECK(!strcmp(last_text, "fps"));
    CHECK(keys_last_interaction() == 10000);

    /* an UP that changes the stack: its CLICK does not reach the new page */
    n_evs = 0;
    bump_on_up = 1;
    keys_inject(K_OK, KS_SCRIPT);
    keys_tick(now);
    CHECK(count(K_OK, KA_UP) == 1);
    CHECK(count(K_OK, KA_CLICK) == 0);
    bump_on_up = 0;
    n_evs = 0;
    keys_inject(K_OK, KS_SCRIPT);
    keys_tick(now);
    CHECK(count(K_OK, KA_CLICK) == 1);

    /* names */
    for (int c = 1; c < K__N; c++) CHECK(key_from_name(key_name((KeyCode)c)) == (KeyCode)c);
    CHECK(key_from_name("ok") == K_OK && key_from_name("del") == K_DEL && key_from_name("x") == K_NONE);

#ifdef SHRUG_DESKTOP
    /* volume: + and - on both blocks, "=" (US "+"), Shift allowed, Ctrl+Up/Down; not with Ctrl
     * on +/-, not with Alt on the arrows, and never while a text field has the focus */
    {
        static const SDL_Keycode sym[] = { SDLK_PLUS, SDLK_KP_PLUS, SDLK_EQUALS, SDLK_MINUS, SDLK_KP_MINUS };
        static const int sc[] = { 48, 87, 46, 56, 86 };
        static const KeyCode kc[] = { K_VOL_UP, K_VOL_UP, K_VOL_UP, K_VOL_DOWN, K_VOL_DOWN };
        for (int i = 0; i < 5; i++) {
            n_evs = 0;
            sdl_key_mod(1, sym[i], sc[i], i == 2 ? KMOD_LSHIFT : 0);
            sdl_key_mod(0, sym[i], sc[i], i == 2 ? KMOD_LSHIFT : 0);
            CHECK(count(kc[i], KA_DOWN) == 1 && count(kc[i], KA_UP) == 1);
        }
        n_evs = 0;
        sdl_key_mod(1, SDLK_UP, 82, KMOD_LCTRL);
        sdl_key_mod(0, SDLK_UP, 82, KMOD_LCTRL);
        sdl_key_mod(1, SDLK_DOWN, 81, KMOD_RCTRL);
        sdl_key_mod(0, SDLK_DOWN, 81, KMOD_RCTRL);
        CHECK(count(K_VOL_UP, KA_DOWN) == 1 && count(K_VOL_DOWN, KA_DOWN) == 1 && count(K_UP, KA_DOWN) == 0);
        n_evs = 0;
        sdl_key_mod(1, SDLK_UP, 82, KMOD_LCTRL | KMOD_LALT);
        sdl_key_mod(0, SDLK_UP, 82, KMOD_LCTRL | KMOD_LALT);
        sdl_key_mod(1, SDLK_PLUS, 48, KMOD_LCTRL);
        sdl_key_mod(0, SDLK_PLUS, 48, KMOD_LCTRL);
        CHECK(count(K_VOL_UP, KA_DOWN) == 0);
        /* Tab: back to the channel before; not Alt+Tab, not in a text field (below) */
        n_evs = 0;
        sdl_key_mod(1, SDLK_TAB, 43, 0);
        sdl_key_mod(0, SDLK_TAB, 43, 0);
        sdl_key_mod(1, SDLK_TAB, 43, KMOD_LALT);
        sdl_key_mod(0, SDLK_TAB, 43, KMOD_LALT);
        CHECK(count(K_LAST, KA_DOWN) == 1);
        /* in a text field "+" and "-" are text, Ctrl+Up does nothing for the volume */
        static ScreenDef vt_def;
        static Screen vt_scr;
        vt_def.name = "search";
        vt_def.text = fake_text;
        vt_scr.def = &vt_def;
        fake_top = &vt_scr;
        keys_text_mode(1);
        n_evs = 0;
        sdl_key_mod(1, SDLK_PLUS, 48, 0);
        sdl_key_mod(0, SDLK_PLUS, 48, 0);
        sdl_key_mod(1, SDLK_MINUS, 56, 0);
        sdl_key_mod(0, SDLK_MINUS, 56, 0);
        sdl_key_mod(1, SDLK_UP, 82, KMOD_LCTRL);
        sdl_key_mod(0, SDLK_UP, 82, KMOD_LCTRL);
        sdl_key_mod(1, SDLK_TAB, 43, 0);
        sdl_key_mod(0, SDLK_TAB, 43, 0);
        CHECK(count(K_VOL_UP, KA_DOWN) == 0 && count(K_VOL_DOWN, KA_DOWN) == 0 && count(K_CHAR, KA_DOWN) == 3);
        CHECK(count(K_LAST, KA_DOWN) == 0);      /* Tab is a character there */
        keys_text_mode(0);
        fake_top = NULL;
        CHECK(key_from_name("vol_up") == K_VOL_UP && key_from_name("vol_down") == K_VOL_DOWN);
    }
    /* the mouse hook sees the wheel first: taken, no Up/Down; declined, the wheel is Up/Down as before */
    keys_mouse_hook(fake_hook);
    hook_take = 1;
    hook_calls = 0;
    n_evs = 0;
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, 1);
    CHECK(hook_calls == 1 && hook_last_type == SDL_MOUSEWHEEL && count(K_UP, KA_DOWN) == 0);
    hook_take = 0;
    n_evs = 0;
    sdl_mouse(SDL_MOUSEWHEEL, 0, 0, -1);
    CHECK(hook_calls == 2 && count(K_DOWN, KA_DOWN) == 1);
    keys_mouse_hook(NULL);
#endif

    test_pointer();
    test_mouse_mode();
    test_lost_release();
    test_android_keys();

    if (fails) { printf("test_keys: %d failure(s)\n", fails); return 1; }
    printf("test_keys: ok\n");
    return 0;
}
