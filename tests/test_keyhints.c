/* LINK: anim.c jw.c */
/* NEEDS-CONTRACT: keyhints.h scr.h cards.h player.h */
/*
 * Unit test of the key legend (src/app/keyhints.c, P00b): it shows 1 s after a page came up
 * and only with a card focused, hides while the arrows repeat and comes back 1 s after, counts the context menus a
 * long OK opened on a page into priv/hints.json and stays off for good after KEYHINTS_MAX_OPENS of them. The kernel,
 * the page stack and drawing are faked; the fakes count what was drawn.
 */
#define SDL_MAIN_HANDLED
#include "keyhints.h"
#include "app.h"
#include "cards.h"
#include "gfx.h"
#include "model.h"
#include "player.h"
#include "scr.h"
#include "store.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- fakes ---- */
static Uint32 now = 5000;
static unsigned ver = 1;
static int card_on = 1, mini = 0, texts, writes;
static char priv_json[128];
static Screen home_scr, menu_scr, other_scr, *top;
static const ScreenDef home_d = { "home" }, menu_d = { "ctxmenu" }, other_d = { "settings" };
static Item focused;
static PerfStats perf;
Theme T;

Uint32 app_now(void) { return now; }
static Uint32 idle_ms;                                   /* since the last key */
Uint32 keys_last_interaction(void) { return now - idle_ms; }
static int dirties;          /* app_dirty calls: the frames the legend asked for */
void app_dirty(void) { dirties++; }
/* one pending timer (keyhints keeps one), run by step() when due */
static void (*tm_fn)(void *);
static Uint32 tm_at;
AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud)
{
    (void)ud;
    tm_fn = fn;
    tm_at = now + delay_ms;
    return 1;
}
void app_timer_cancel(AppTimer t) { (void)t; tm_fn = NULL; }
void app_animating(void) {}
const PerfStats *app_perf(void) { return &perf; }
Screen *nav_top(void) { return top; }
KeyProfile keys_profile(void) { return KP_REMOTE; }      /* keys.c */
int keys_has_colour_keys(void) { return 1; }
const char *keys_colour_cap(KeyCode c) { (void)c; return NULL; }
unsigned nav_version(void) { return ver; }
int card_focused_now(Item *out) { if (card_on && out) *out = focused; return card_on; }
int mini_on(void) { return mini; }
static int last_on;
int last_channel(void) { return last_on; }               /* pl_last.c */
const char *tr(StrId id) { (void)id; return "x"; }
int priv_read(const char *name, char **json)
{
    if (strcmp(name, "hints") || !priv_json[0]) { *json = NULL; return -1; }
    *json = strdup(priv_json);
    return 0;
}
int priv_write(const char *name, const char *json)
{
    if (strcmp(name, "hints")) return -1;
    snprintf(priv_json, sizeof priv_json, "%s", json);
    writes++;
    return 0;
}
TextMetrics text_measure(const char *s, const TextStyle *st, const TextBox *b)
{
    (void)st; (void)b;
    TextMetrics m = { 0 };
    m.w = 10.0f * (float)strlen(s);
    m.h = 20;
    return m;
}
TextMetrics text_draw(const char *s, const TextStyle *st, const TextBox *b, float x, float y, Argb c)
{
    (void)x; (void)y; (void)c;
    texts++;
    return text_measure(s, st, b);
}
float text_line_height(const TextStyle *st) { (void)st; return 20; }
void gfx_tag(const char *t) { (void)t; }
void gfx_push_alpha(float a) { (void)a; }
void gfx_pop_alpha(void) {}
void gfx_rrect(Rectf r, float rad_px, Argb c) { (void)r; (void)rad_px; (void)c; }
void gfx_rrect_stroke(Rectf r, float rad_px, float w, Argb c) { (void)r; (void)rad_px; (void)w; (void)c; }
void gfx_circle(float cx, float cy, float r, Argb c) { (void)cx; (void)cy; (void)r; (void)c; }
float rad(float r) { return r * 2; }

/* ---- helpers ---- */
static int failed;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

static void go(Screen *s) { top = s; ver++; }
static void step(Uint32 ms)
{
    now += ms;
    if (tm_fn && (Sint32)(now - tm_at) >= 0) { void (*fn)(void *) = tm_fn; tm_fn = NULL; fn(NULL); }
    keyhints_tick(now);
}
static int frame(void) { texts = 0; keyhints_draw(); perf.frames++; return texts; }   /* texts drawn */
static void key(KeyCode c, KeyAction a) { KeyEv k; memset(&k, 0, sizeof k); k.code = c; k.act = a; keyhints_key(&k); }

/* a frame that starts a fade, then the frame after it: the texts drawn when the fade has settled */
static int settle(Uint32 ms) { frame(); step(ms); return frame(); }

static void long_ok_menu(void)
{
    key(K_OK, KA_LONG);
    go(&menu_scr);
    step(16);
    go(&home_scr);       /* Back closes the menu */
    step(16);
}

int main(void)
{
    home_scr.def = &home_d; home_scr.gen = 7;
    menu_scr.def = &menu_d; menu_scr.gen = 8;
    other_scr.def = &other_d; other_scr.gen = 9;
    focused.kind = IT_STREAM;
    snprintf(focused.user_id, sizeof focused.user_id, "123");

    /* pure parts */
    CHECK(keyhints_parse_opens(NULL) == 0);
    CHECK(keyhints_parse_opens("{\"menu_opens\":3}") == 3);
    CHECK(keyhints_parse_opens("{\"menu_opens\":-4}") == 0);
    CHECK(keyhints_parse_opens("not json") == 0);
    CHECK(keyhints_wanted(0, 1, 1, 0, 2000, 1000));
    CHECK(!keyhints_wanted(KEYHINTS_MAX_OPENS, 1, 1, 0, 2000, 1000));
    CHECK(!keyhints_wanted(0, 1, 1, 0, 999, 1000));
    CHECK(!keyhints_wanted(0, 0, 1, 0, 2000, 1000));
    CHECK(!keyhints_wanted(0, 1, 0, 0, 2000, 1000));
    CHECK(!keyhints_wanted(0, 1, 1, 1, 2000, 1000));
    CHECK(keyhints_wanted(0, 1, 1, 0, 0x00000010u, 0xFFFFFFF0u));   /* across the 32-bit wrap */

    /* a page comes up: nothing for 1 s, then the legend fades in (the counter file says 2) */
    snprintf(priv_json, sizeof priv_json, "{\"menu_opens\":2}");
    go(&home_scr);
    step(16);
    CHECK(frame() == 0);
    step(500);
    CHECK(frame() == 0);
    step(500);
    CHECK(settle(300) == 7);               /* OK + label, OK + label, red, yellow, blue labels */

    /* no card focused (hero button): none */
    card_on = 0;
    CHECK(settle(16) == 0);
    card_on = 1;
    CHECK(settle(300) == 7);

    /* a game card: no red chip */
    focused.kind = IT_GAME;
    CHECK(settle(16) == 6);
    focused.kind = IT_STREAM;

    /* a channel was watched before: its key too, cap and label */
    last_on = 1;
    CHECK(settle(16) == 9);
    last_on = 0;

    /* nobody there for 5 min: gone, back with the first key */
    idle_ms = 300000;
    CHECK(settle(300) == 0);
    idle_ms = 0;
    CHECK(settle(300) == 7);

    /* single arrow presses keep it, a held arrow hides it until 1 s after the last repeat */
    key(K_RIGHT, KA_DOWN);
    step(400);
    key(K_RIGHT, KA_DOWN);
    CHECK(settle(16) == 7);
    key(K_DOWN, KA_DOWN);
    step(50);
    key(K_DOWN, KA_REPEAT);
    step(110);
    key(K_DOWN, KA_REPEAT);
    CHECK(settle(200) == 0);               /* faded out */
    step(500);
    CHECK(settle(16) == 0);                /* still within the second */
    step(400);
    CHECK(settle(300) == 7);

    /* the mini player hides it */
    mini = 1;
    CHECK(settle(300) == 0);
    mini = 0;

    /* another screen on top: none, and back on the page it waits 1 s again */
    go(&other_scr);
    step(16);
    CHECK(settle(16) == 0);
    go(&home_scr);
    step(16);
    CHECK(settle(16) == 0);
    step(1000);
    CHECK(settle(300) == 7);

    /* the legend's moment asks for one frame only while the page is still on top: a page
     * covered within the second (a gallery, the player) or an arrow on another screen draws nothing at rest */
    go(&other_scr);
    step(16);
    go(&home_scr);
    step(16);
    dirties = 0;
    step(1000);
    CHECK(dirties == 1);
    go(&home_scr);
    home_scr.gen = 17;                     /* a new page instance (back from another screen) */
    step(16);
    go(&other_scr);
    step(16);
    dirties = 0;
    step(1100);
    CHECK(dirties == 0);
    key(K_RIGHT, KA_DOWN);                 /* a fast scroll on a screen without the legend */
    step(100);
    key(K_RIGHT, KA_DOWN);
    step(1100);
    CHECK(dirties == 0);
    go(&home_scr);
    step(16);
    step(1000);
    CHECK(settle(300) == 7);

    /* long OK opens the menu: counted and saved; Menu key (KA_CLICK) or a long OK that opens nothing is not */
    writes = 0;
    long_ok_menu();
    CHECK(writes == 1);
    CHECK(keyhints_parse_opens(priv_json) == 3);
    key(K_MENU, KA_CLICK);
    go(&menu_scr);
    step(16);
    go(&home_scr);
    step(16);
    key(K_OK, KA_LONG);
    step(16);
    CHECK(writes == 1);
    /* a long OK on another screen is not counted */
    go(&other_scr);
    step(16);
    key(K_OK, KA_LONG);
    go(&menu_scr);
    step(16);
    CHECK(writes == 1);
    go(&home_scr);
    step(16);

    /* two more: 5 reached, the legend is gone for good and the counter stays */
    long_ok_menu();
    long_ok_menu();
    CHECK(keyhints_parse_opens(priv_json) == KEYHINTS_MAX_OPENS);
    step(1500);
    CHECK(settle(300) == 0);
    long_ok_menu();
    CHECK(writes == 3);

    /* the channel switcher's multiview note: gone after two starts, both counters in the file */
    CHECK(keyhints_parse_multi(NULL) == 0);
    CHECK(keyhints_parse_multi("{\"menu_opens\":3}") == 0);
    CHECK(keyhints_multi_wanted());
    keyhints_multi_used();
    CHECK(writes == 4 && keyhints_parse_multi(priv_json) == 1 && keyhints_multi_wanted());
    keyhints_multi_used();
    CHECK(!keyhints_multi_wanted());
    CHECK(keyhints_parse_multi(priv_json) == KEYHINTS_MAX_MULTI);
    CHECK(keyhints_parse_opens(priv_json) == KEYHINTS_MAX_OPENS);
    keyhints_multi_used();
    CHECK(writes == 5);

    printf("%s\n", failed ? "test_keyhints: FAILED" : "test_keyhints: ok");
    return failed ? 1 : 0;
}
