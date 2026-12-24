/*
 * Unit test of src/ui/osk.c (P12): the key walk over the IME layout of ref shot 19 (rows of 10, 10, 10 and 7 keys,
 * span-aware Up/Down), typing, shift (one-shot), symbols, cursor keys, delete, the UTF-16 limit, the remote's digits,
 * leaving the keyboard at the edges, osk_text filtering (control characters; digits only on OSK_NUMBERS), Ctrl+V, the
 * pointer hits of the keys and the panel height (480 px for four rows). Drawing is faked: only
 * geometry and logic are tested here; the look is compared with ref 19 by tests/drive/P12/overlays.td.
 */
#define SDL_MAIN_HANDLED
#include "types.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "keys.h"
#include "osk.h"
#include "text.h"
#include "theme.h"
#include "widgets.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s line %d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* ---- fakes of what osk.c draws with ---- */
static int keys_drawn;
void gfx_tag(const char *tag) { (void)tag; }
void gfx_rrect(Rectf r, float radius_px, Argb c) { (void)r; (void)radius_px; (void)c; keys_drawn++; }
void gfx_rrect_corners(Rectf r, float tl, float tr, float br, float bl, Argb c)
{ (void)r; (void)tl; (void)tr; (void)br; (void)bl; (void)c; }
void gfx_poly(const SDL_FPoint *pts, int n, Argb c) { (void)pts; (void)n; (void)c; }
void gfx_line(float x0, float y0, float x1, float y1, float w, int rc, Argb c)
{ (void)x0; (void)y0; (void)x1; (void)y1; (void)w; (void)rc; (void)c; }
void gfx_fill(Rectf r, Argb c) { (void)r; (void)c; }
void gfx_push_scale(float cx, float cy, float s) { (void)cx; (void)cy; (void)s; }
void gfx_pop_scale(void) {}
void gfx_glow(Rectf r, float radius_px, float blur_px, Argb c) { (void)r; (void)radius_px; (void)blur_px; (void)c; }
void w_glass(Rectf r, float radius_px, int video) { (void)r; (void)radius_px; (void)video; keys_drawn++; }
Theme T;
void icon_draw(IconId id, float x, float y, float s, Argb tint) { (void)id; (void)x; (void)y; (void)s; (void)tint; }
TextMetrics text_measure(const char *s, const TextStyle *st, const TextBox *b)
{
    (void)st; (void)b;
    TextMetrics m;
    memset(&m, 0, sizeof m);
    m.w = 10.0f * (float)strlen(s);
    m.h = 20;
    m.lines = 1;
    return m;
}
TextMetrics text_draw(const char *s, const TextStyle *st, const TextBox *b, float x, float y, Argb c)
{
    (void)x; (void)y; (void)c;
    return text_measure(s, st, b);
}

/* the pointer hits, and where the fake pointer is */
static struct { FocusId id; Rectf r; int focused; } hit[64];
static int n_hit, from_pointer;
static float ptr_x, ptr_y;
FocusId fid(const void *scope, int a, int b) { (void)scope; return (FocusId)(a * 100 + b); }
void focus_hit_rect(FocusId id, Rectf r, int focused)
{
    if (n_hit >= 64) return;
    hit[n_hit].id = id;
    hit[n_hit].r = r;
    hit[n_hit++].focused = focused;
}
int focus_lit(FocusId id, int focused) { (void)id; return focused; }
int keys_from_pointer(float *x, float *y) { if (x) *x = ptr_x; if (y) *y = ptr_y; return from_pointer; }

/* the keyboard's modifiers and the clipboard: the test programs link no SDL, and nothing touches the real one */
static SDL_Keymod mods;
SDL_Keymod SDL_GetModState(void) { return mods; }
SDL_bool SDL_HasClipboardText(void) { return SDL_FALSE; }
char *SDL_GetClipboardText(void) { return NULL; }
void SDL_free(void *p) { (void)p; }

const char *osk_focused_name(const Osk *o);
extern const char *osk_test_clip;

static KeyEv key(KeyCode c, KeyAction a)
{
    KeyEv k;
    memset(&k, 0, sizeof k);
    k.code = c;
    k.act = a;
    return k;
}

static int down(Osk *o, KeyCode c) { KeyEv k = key(c, KA_DOWN); return osk_key(o, &k); }
static int click(Osk *o, KeyCode c) { KeyEv k = key(c, KA_CLICK); return osk_key(o, &k); }
static int ok(Osk *o) { return click(o, K_OK); }

static void test_walk(void)
{
    Osk o;
    osk_init(&o, OSK_SEARCH, "", 0);
    CHECK(!strcmp(osk_focused_name(&o), "q"));                       /* ref 19: "q" focused */
    CHECK(down(&o, K_LEFT) == OSK_NONE);                              /* no wrap */
    CHECK(down(&o, K_UP) == OSK_LEAVE_UP);                            /* Up from the top row: to the field */
    CHECK(down(&o, K_RIGHT) == OSK_MOVED && !strcmp(osk_focused_name(&o), "w"));
    for (int i = 0; i < 8; i++) down(&o, K_RIGHT);
    CHECK(!strcmp(osk_focused_name(&o), "p"));
    CHECK(down(&o, K_RIGHT) == OSK_NONE);
    CHECK(down(&o, K_DOWN) == OSK_MOVED && !strcmp(osk_focused_name(&o), ","));
    CHECK(down(&o, K_DOWN) == OSK_MOVED && !strcmp(osk_focused_name(&o), "del"));
    CHECK(down(&o, K_DOWN) == OSK_MOVED && !strcmp(osk_focused_name(&o), "done"));   /* the 2-wide action key */
    CHECK(down(&o, K_DOWN) == OSK_LEAVE_DOWN);
    CHECK(down(&o, K_LEFT) == OSK_MOVED && !strcmp(osk_focused_name(&o), "_"));
    CHECK(down(&o, K_LEFT) == OSK_MOVED && !strcmp(osk_focused_name(&o), "-"));
    CHECK(down(&o, K_LEFT) == OSK_MOVED && !strcmp(osk_focused_name(&o), "space"));  /* 3 wide: units 3..5 */
    CHECK(down(&o, K_UP) == OSK_MOVED && !strcmp(osk_focused_name(&o), "v"));        /* centre 4.5 -> unit 4 */
    CHECK(down(&o, K_DOWN) == OSK_MOVED && !strcmp(osk_focused_name(&o), "space"));
    /* repeats move too, other phases not */
    KeyEv r = key(K_RIGHT, KA_REPEAT), u = key(K_RIGHT, KA_UP);
    CHECK(osk_key(&o, &r) == OSK_MOVED && !strcmp(osk_focused_name(&o), "-"));
    CHECK(osk_key(&o, &u) == OSK_NONE && !strcmp(osk_focused_name(&o), "-"));
}

static void test_typing(void)
{
    Osk o;
    osk_init(&o, OSK_LETTERS, "", 0);
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "q"));
    KeyEv kd = key(K_OK, KA_DOWN);
    CHECK(osk_key(&o, &kd) == OSK_NONE && !strcmp(o.text, "q"));      /* OK acts on the click only */
    /* shift is one-shot */
    o.row = 2; o.col = 0;
    CHECK(!strcmp(osk_focused_name(&o), "shift"));
    CHECK(ok(&o) == OSK_MOVED && o.shift == 1);
    o.col = 1;                                                       /* z */
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "qZ") && o.shift == 0);
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "qZz"));
    /* space, delete, cursor keys */
    o.row = 3; o.col = 3;
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "qZz "));
    o.col = 1;                                                       /* left */
    CHECK(ok(&o) == OSK_MOVED && o.cursor == 3);
    CHECK(ok(&o) == OSK_MOVED && o.cursor == 2);
    o.row = 0; o.col = 2;                                            /* e at the cursor */
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "qZez ") && o.cursor == 3);
    o.row = 2; o.col = 9;                                            /* delete before the cursor */
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "qZz ") && o.cursor == 2);
    KeyEv del = key(K_DEL, KA_DOWN);
    CHECK(osk_key(&o, &del) == OSK_CHANGED && !strcmp(o.text, "qz "));
    o.cursor = 0;
    CHECK(osk_key(&o, &del) == OSK_NONE);                            /* nothing before the cursor */
    o.cursor = (int)strlen(o.text);
    /* symbols page and back */
    o.row = 3; o.col = 0;
    CHECK(!strcmp(osk_focused_name(&o), "?123"));
    CHECK(ok(&o) == OSK_MOVED && o.symbols == 1);
    CHECK(!strcmp(osk_focused_name(&o), "ABC"));
    o.row = 1; o.col = 0;
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "qz @"));
    o.row = 3; o.col = 0;
    CHECK(ok(&o) == OSK_MOVED && o.symbols == 0);
    /* action, Enter, the remote's digits */
    o.row = 3; o.col = 6;
    CHECK(ok(&o) == OSK_SUBMIT);
    CHECK(click(&o, K_ENTER) == OSK_SUBMIT);
    CHECK(click(&o, K_7) == OSK_CHANGED && !strcmp(o.text, "qz @7"));
    /* the digit of a PC keyboard arrives as text as well: once, not twice */
    KeyEv seven = key(K_7, KA_CLICK);
    seven.src = KS_KEYBOARD;
    CHECK(osk_key(&o, &seven) == OSK_NONE && !strcmp(o.text, "qz @7"));
    /* UTF-8 delete removes a whole code point */
    osk_init(&o, OSK_LETTERS, "a\xC3\xA4", 0);
    CHECK(osk_key(&o, &del) == OSK_CHANGED && !strcmp(o.text, "a"));
}

static void test_limits(void)
{
    Osk o;
    /* max_u16 counts UTF-16 units: an emoji (4 UTF-8 bytes) is 2 */
    osk_init(&o, OSK_LETTERS, "", 3);
    CHECK(osk_text(&o, "ab") == OSK_CHANGED);
    CHECK(osk_text(&o, "\xF0\x9F\x98\x80") == OSK_NONE && !strcmp(o.text, "ab"));
    CHECK(osk_text(&o, "c") == OSK_CHANGED && !strcmp(o.text, "abc"));
    CHECK(ok(&o) == OSK_NONE && !strcmp(o.text, "abc"));            /* full */
    /* as much as fits of a longer paste */
    osk_init(&o, OSK_LETTERS, "", 4);
    CHECK(osk_text(&o, "hello") == OSK_CHANGED && !strcmp(o.text, "hell"));
    /* control characters are dropped */
    osk_init(&o, OSK_LETTERS, "", 0);
    CHECK(osk_text(&o, "a\nb\tc") == OSK_CHANGED && !strcmp(o.text, "abc"));
    CHECK(osk_text(&o, "\n") == OSK_NONE);
    /* OSK_NUMBERS: NumberInput.digits (digits only, at most max_u16) */
    osk_init(&o, OSK_NUMBERS, "", 3);
    CHECK(osk_text(&o, "1a2-34") == OSK_CHANGED && !strcmp(o.text, "123"));
    CHECK(o.cursor == 3);
}

/* Ctrl+V, with a stand-in for the clipboard */
static void test_paste(void)
{
    Osk o;
    KeyEv v = key(K_CHAR, KA_DOWN), up = key(K_CHAR, KA_UP);
    v.ch = up.ch = 'v';
    osk_init(&o, OSK_SEARCH, "ab", 0);
    o.cursor = 1;
    osk_test_clip = "x\ty\r\n";
    mods = KMOD_NONE;
    CHECK(osk_paste(&o, &v) == OSK_NONE && !strcmp(o.text, "ab"));
    mods = KMOD_LCTRL;
    CHECK(osk_paste(&o, &v) == OSK_CHANGED && !strcmp(o.text, "ax yb") && o.cursor == 4);
    CHECK(osk_paste(&o, &up) == OSK_NONE);
    v.ch = 'c';
    CHECK(osk_paste(&o, &v) == OSK_NONE);
    v.ch = 'v';
    mods = (SDL_Keymod)(KMOD_LCTRL | KMOD_RALT);           /* AltGr */
    CHECK(osk_paste(&o, &v) == OSK_NONE);
    mods = KMOD_LCTRL;
    osk_init(&o, OSK_NUMBERS, "", 3);
    osk_test_clip = "12 345";
    CHECK(osk_paste(&o, &v) == OSK_CHANGED && !strcmp(o.text, "123"));
    osk_test_clip = "";
    CHECK(osk_paste(&o, &v) == OSK_NONE);
    mods = KMOD_NONE;
}

/* the topmost hit under a point, -1 = none */
static int at(float x, float y)
{
    for (int i = n_hit - 1; i >= 0; i--)
        if (x >= hit[i].r.x && y >= hit[i].r.y && x < hit[i].r.x + hit[i].r.w && y < hit[i].r.y + hit[i].r.h) return i;
    return -1;
}

/* every key is a hit of its own over the whole cell, the panel hides what lies beneath */
static void test_pointer(void)
{
    Osk o;
    osk_init(&o, OSK_SEARCH, "", 0);
    n_hit = 0;
    osk_draw(&o, 540, 600, 1);
    CHECK(n_hit == 38 && hit[0].id == 0);                            /* the panel, 37 keys */
    int g = at(917, 841);                                            /* the click of #477: "g", it typed "q" */
    CHECK(g > 0 && hit[g].id == fid(&o, 901, 4) && !hit[g].focused);
    CHECK(at(959, 841) == g && at(960, 841) == g + 1);               /* no gap to the next key */
    CHECK(at(900, 620) == 0);                                        /* the header: the panel */
    int foc = 0;
    for (int i = 0; i < n_hit; i++) foc += hit[i].focused;
    CHECK(foc == 1 && hit[1].focused);
    n_hit = 0;
    osk_draw(&o, 540, 600, 0);
    for (int i = 0; i < n_hit; i++) CHECK(!hit[i].focused);
    /* a click beside the keyboard: its first arrow, not the hover's and no real key */
    KeyEv up = key(K_UP, KA_DOWN), okk = key(K_OK, KA_DOWN), rel = key(K_UP, KA_UP);
    ptr_x = 900;
    ptr_y = 300;
    from_pointer = 2;
    CHECK(osk_click_beside(&o, &up) && !osk_click_beside(&o, &okk) && !osk_click_beside(&o, &rel));
    ptr_y = 700;
    CHECK(!osk_click_beside(&o, &up));
    ptr_x = 500;
    CHECK(osk_click_beside(&o, &up));
    from_pointer = 1;
    CHECK(!osk_click_beside(&o, &up));
    from_pointer = 0;
    CHECK(!osk_click_beside(&o, &up));
}

static void test_layouts(void)
{
    Osk o;
    osk_init(&o, OSK_SEARCH, "", 0);
    CHECK(osk_height(&o) == 480.0f);                                 /* ref 19: 600..1080 */
    keys_drawn = 0;
    CHECK(osk_draw(&o, 540, 600, 1) == 480.0f);
    /* 10 + 10 + 10 + 7 keys (36 glass, the focused one an ink rrect), plus the tint of shift, ?123, delete and the
     * action key */
    CHECK(keys_drawn == 41);
    osk_init(&o, OSK_NUMBERS, "", 3);
    CHECK(osk_height(&o) < 480.0f);
    CHECK(!strcmp(osk_focused_name(&o), "1"));
    CHECK(down(&o, K_DOWN) == OSK_MOVED && !strcmp(osk_focused_name(&o), "left"));
    for (int i = 0; i < 3; i++) down(&o, K_RIGHT);
    CHECK(!strcmp(osk_focused_name(&o), "done"));
    CHECK(down(&o, K_UP) == OSK_MOVED && !strcmp(osk_focused_name(&o), "9"));   /* centre 8.5 -> unit 8 */
    osk_init(&o, OSK_HEX, "#9147FF", 9);
    o.row = 1; o.col = 6;
    CHECK(!strcmp(osk_focused_name(&o), "#"));
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "#9147FF#"));
    CHECK(ok(&o) == OSK_CHANGED && !strcmp(o.text, "#9147FF##"));
    CHECK(ok(&o) == OSK_NONE);                                       /* 9 characters */
    o.row = 0; o.col = 0;
    CHECK(o.shift == 0 && !strcmp(osk_focused_name(&o), "1"));
}

int main(void)
{
    test_walk();
    test_typing();
    test_limits();
    test_paste();
    test_pointer();
    test_layouts();
    if (failures) printf("test_osk: %d failure(s)\n", failures);
    else printf("test_osk: ok\n");
    return failures != 0;
}
