/* NEEDS-CONTRACT: keys.h scr.h app.h focus.h */
/*
 * Unit test of the key layer (src/app/keys.c, P00b): phases, LONG at 500 ms with the CLICK suppressed after it, the
 * repeat filter (player_vod-v3), allow_repeat reset on a stack change, injections, the LG Back scancode and names.
 * The kernel functions keys.c calls are faked here; so are the few SDL calls (the test links no SDL).
 */
#define SDL_MAIN_HANDLED   /* a plain main(), not SDL_main */
#include "keys.h"
#include "app.h"
#include "scr.h"
#include "focus.h"

#include <stdio.h>
#include <string.h>

/* ---- fakes ---- */
static Uint32 now;
static unsigned nav_ver = 1;
static int bump_on_up;      /* the UP handler opens a page (the player bar) */
static KeyEv evs[64];
static int n_evs;
static char last_text[64];

Uint32 app_now(void) { return now; }
AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud) { (void)delay_ms; (void)fn; (void)ud; return 1; }
void app_post(void (*fn)(void *ud), void *ud) { (void)fn; (void)ud; }
int app_is_main_thread(void) { return 1; }
void preview_user_key(void) {}
int mini_key(const KeyEv *k) { (void)k; return 0; }
int colorkey(const KeyEv *k) { (void)k; return 0; }
void nav_key(const KeyEv *k)
{
    if (n_evs < 64) evs[n_evs++] = *k;
    if (bump_on_up && k->act == KA_UP) nav_ver++;
}
void nav_text(const char *utf8) { snprintf(last_text, sizeof last_text, "%s", utf8); }
unsigned nav_version(void) { return nav_ver; }

static int dummy_mutex;
SDL_mutex *SDL_CreateMutex(void) { return (SDL_mutex *)&dummy_mutex; }
int SDL_LockMutex(SDL_mutex *m) { (void)m; return 0; }
int SDL_UnlockMutex(SDL_mutex *m) { (void)m; return 0; }
void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
void SDL_StartTextInput(void) { }
void SDL_StopTextInput(void) { }

/* the pointer hit list: a row of three 100 px elements at y 0..50; RIGHT/LEFT move the focus,
 * and a key is seen in the list only after the next frame (fake_frame) */
static int fake_focus, fake_n = 3, fake_frame = 1, fake_animating;
static float fake_x(int i) { return 200.0f * (float)i; }
void app_animating(void) { fake_animating++; }
int focus_hit_at(float x, float y, FocusId *id, Rectf *r)
{
    for (int i = 0; i < fake_n; i++)
        if (x >= fake_x(i) && x < fake_x(i) + 100 && y >= 0 && y < 50) {
            if (id) *id = (FocusId)(i + 1);
            if (r) *r = rectf(fake_x(i), 0, 100, 50);
            return 1;
        }
    return 0;
}
int focus_hit_focused(FocusId *id, Rectf *r)
{
    if (!fake_n) return 0;
    if (id) *id = (FocusId)(fake_focus + 1);
    if (r) *r = rectf(fake_x(fake_focus), 0, 100, 50);
    return 1;
}
Uint32 focus_hit_frame(void) { return (Uint32)fake_frame; }

/* ---- helpers ---- */
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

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

/* a frame: the screen took the keys delivered so far, then keys_tick runs */
static void frame(void)
{
    for (int i = 0; i < n_evs; i++) {
        if (evs[i].act != KA_DOWN) continue;
        if (evs[i].code == K_RIGHT && fake_focus < fake_n - 1) fake_focus++;
        if (evs[i].code == K_LEFT && fake_focus > 0) fake_focus--;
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

    /* no element on screen (the player's video): the click is OK */
    fake_n = 0;
    sdl_mouse(SDL_MOUSEBUTTONDOWN, 150, 20, 0);
    sdl_mouse(SDL_MOUSEBUTTONUP, 150, 20, 0);
    CHECK(count(K_OK, KA_CLICK) == 1);
    fake_n = 3;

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

static int count(KeyCode c, KeyAction a)
{
    int n = 0;
    for (int i = 0; i < n_evs; i++) n += evs[i].code == c && evs[i].act == a;
    return n;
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

    /* Backspace is DEL, never Back; a letter is K_CHAR with its code point */
    n_evs = 0;
    sdl_key(1, SDLK_BACKSPACE, 0, 0);
    sdl_key(1, SDLK_a, 0, 0);
    CHECK(evs[0].code == K_DEL);
    CHECK(evs[1].code == K_CHAR && evs[1].ch == 'a' && evs[1].sym == SDLK_a);
    sdl_key(0, SDLK_BACKSPACE, 0, 0);
    sdl_key(0, SDLK_a, 0, 0);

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

    test_pointer();

    if (fails) { printf("test_keys: %d failure(s)\n", fails); return 1; }
    printf("test_keys: ok\n");
    return 0;
}
