/* LINK: anim.c */
/*
 * Unit test of src/ui/focus.c (P08): the focus timing curve of tv-material 1.1.0 (300 ms in, 500 ms out, 120 ms press,
 * 300 ms release, cubic-bezier(0, 0, 0.2, 1)), the look per kind and focus style (theme.md 4.2, home.md 3.7), ring
 * geometry (outward inset, centred stroke), draw order and forgetting undrawn ids.
 */
#define FAKE_THEME
#define FAKE_GFX
#include "fixtures/P08/fakes.h"
#include "focus.h"
#include "anim.h"

static void set_theme(FocusStyle st, float scale, float border)
{
    memset(&T, 0, sizeof T);
    T.c.focus = 0xFFFFFFFF;
    T.s.focusStyle = st;
    T.s.focusScale = scale;
    T.s.borderWidth = border;
    T.s.animations = 0;   /* the switch must not stop the focus scale */
}

static float expect(float from, float to, int ms, int dur)
{
    return from + (to - from) * ease(EASE_LINEAR_OUT_SLOW_IN, (float)ms / dur);
}

static void test_curve(void)
{
    set_theme(FOCUS_BORDER, 1.08f, 2.0f);
    FocusId id = fid(&T, 1, 2);
    fake_now = 1000;
    FocusLook f = focus_fx(id, FX_CARD, 0, 0);
    CHECK(f.scale == 1.0f && f.border_w == 0 && f.t == 0);
    focus_gc();
    /* focus in: 300 ms */
    int a0 = fake_animating;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(f.scale == 1.0f && f.t == 1 && f.border_w == 4.0f && fake_animating > a0);
    focus_gc();
    const int at[] = { 16, 50, 100, 150, 200, 299 };
    for (int i = 0; i < 6; i++) {
        fake_now = 1000 + at[i];
        f = focus_fx(id, FX_CARD, 1, 0);
        CHECK(near_f(f.scale, expect(1.0f, 1.08f, at[i], 300), 1e-4f));
        focus_gc();
    }
    fake_now = 1300;
    a0 = fake_animating;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(f.scale == 1.08f);
    focus_gc();
    fake_now = 1400;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(f.scale == 1.08f && fake_animating == a0);   /* settled: no more frames requested */
    focus_gc();
    /* press: 120 ms back to 1.0, border kept, then release 300 ms */
    f = focus_fx(id, FX_CARD, 1, 1);
    focus_gc();
    fake_now = 1460;
    f = focus_fx(id, FX_CARD, 1, 1);
    CHECK(near_f(f.scale, expect(1.08f, 1.0f, 60, 120), 1e-4f) && f.border_w == 4.0f);
    focus_gc();
    fake_now = 1520;
    f = focus_fx(id, FX_CARD, 1, 1);
    CHECK(f.scale == 1.0f);
    focus_gc();
    f = focus_fx(id, FX_CARD, 1, 0);
    focus_gc();
    fake_now = 1670;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(near_f(f.scale, expect(1.0f, 1.08f, 150, 300), 1e-4f));
    focus_gc();
    fake_now = 1820;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(f.scale == 1.08f);
    focus_gc();
    /* focus out: 500 ms */
    f = focus_fx(id, FX_CARD, 0, 0);
    CHECK(f.border_w == 0 && f.t == 0);
    focus_gc();
    fake_now = 2070;
    f = focus_fx(id, FX_CARD, 0, 0);
    CHECK(near_f(f.scale, expect(1.08f, 1.0f, 250, 500), 1e-4f));
    focus_gc();
    /* leaving mid-way starts from the current value */
    f = focus_fx(id, FX_CARD, 1, 0);
    float from = f.scale;
    focus_gc();
    fake_now = 2220;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(near_f(f.scale, expect(from, 1.08f, 150, 300), 1e-4f));
    focus_gc();
    /* an id not drawn in a frame is forgotten: it starts over from 1.0 */
    focus_gc();
    fake_now = 3000;
    f = focus_fx(id, FX_CARD, 1, 0);
    CHECK(f.scale == 1.0f);
    focus_gc();
}

static void test_kinds(void)
{
    FocusLook f;
    fake_now = 50000;
    set_theme(FOCUS_BORDER, 1.08f, 2.0f);
    T.c.focus = 0xFFABCDEF;
#define SETTLED(kind, foc) (focus_fx(fid(NULL, kind, 9), kind, foc, 0), focus_gc(), fake_now += 1000, \
                            f = focus_fx(fid(NULL, kind, 9), kind, foc, 0), focus_gc(), f)
    f = SETTLED(FX_CARD, 1);
    CHECK(f.scale == 1.08f && f.border_w == 4 && f.border_inset == 0 && f.glow_blur == 0 && f.border == 0xFFABCDEF);
    f = SETTLED(FX_BUTTON, 1);
    CHECK(f.scale == 1.06f && f.border_w == 4 && f.border_inset == 4 && f.glow_blur == 0);
    f = SETTLED(FX_NAV, 1);
    CHECK(f.scale == 1.1f && f.border_w == 0 && f.glow_blur == 0);
    f = SETTLED(FX_LIST, 1);
    CHECK(f.scale == 1.0f && f.border_w == 4 && f.glow_blur == 0);
    f = SETTLED(FX_LIB_BUTTON, 1);
    CHECK(f.scale == 1.1f && f.border_w == 0);
    f = SETTLED(FX_SWATCH, 1);
    CHECK(f.scale == 1.1f && f.border_w == 6);
    f = SETTLED(FX_NONE, 1);
    CHECK(f.scale == 1.0f && f.border_w == 0);
    /* GLOW: frame stays, glow 14 dp cards / 10 dp buttons in focus alpha 0.55; pressed drops the glow */
    set_theme(FOCUS_GLOW, 1.08f, 2.0f);
    f = SETTLED(FX_CARD, 1);
    CHECK(f.border_w == 4 && f.glow_blur == 28 && f.glow == argb_fade(0xFFFFFFFF, 0.55f));
    f = SETTLED(FX_BUTTON, 1);
    CHECK(f.glow_blur == 20);
    f = SETTLED(FX_LIST, 1);
    CHECK(f.glow_blur == 0);
    f = focus_fx(fid(NULL, FX_CARD, 9), FX_CARD, 1, 1);
    CHECK(f.glow_blur == 0 && f.border_w == 4);
    focus_gc();
    /* SCALE: no frame anywhere but the swatch; contrast-like skin: 4 dp border, scale 1.1, buttons capped at 1.06 */
    set_theme(FOCUS_SCALE, 1.03f, 2.0f);
    f = SETTLED(FX_CARD, 1);
    CHECK(f.scale == 1.03f && f.border_w == 0);
    f = SETTLED(FX_BUTTON, 1);
    CHECK(f.scale == 1.03f && f.border_w == 0);
    f = SETTLED(FX_SWATCH, 1);
    CHECK(f.border_w == 6);
    set_theme(FOCUS_BORDER, 1.1f, 4.0f);
    f = SETTLED(FX_CARD, 1);
    CHECK(f.scale == 1.1f && f.border_w == 8);
    /* the theme's scale changes while focused: animates to the new value */
    T.s.focusScale = 1.12f;
    f = focus_fx(fid(NULL, FX_CARD, 9), FX_CARD, 1, 0);
    CHECK(f.scale == 1.1f);
    focus_gc();
    fake_now += 300;
    f = focus_fx(fid(NULL, FX_CARD, 9), FX_CARD, 1, 0);
    CHECK(near_f(f.scale, 1.12f, 1e-6f));
    focus_gc();
    f = SETTLED(FX_BUTTON, 1);
    CHECK(f.scale == 1.06f);
}

static void test_ring_and_order(void)
{
    FocusLook f;
    memset(&f, 0, sizeof f);
    f.border_w = 4;
    f.border = 0xFFFFFFFF;
    g_strokes = 0;
    focus_ring(rectf(100, 100, 320, 180), 20, &f);   /* card: centred on the edge, 2 px out */
    CHECK(g_strokes == 1 && g_stroke_r.x == 98 && g_stroke_r.y == 98 && g_stroke_r.w == 324 && g_stroke_r.h == 184);
    CHECK(g_stroke_rad == 22 && g_stroke_w == 4);
    f.border_inset = 4;                                /* button pill: 4 px gap outwards, still a pill */
    focus_ring(rectf(0, 0, 200, 80), 40, &f);
    CHECK(g_stroke_r.x == -6 && g_stroke_r.w == 212 && g_stroke_r.h == 92 && g_stroke_rad == 46);
    f.border_inset = 0;
    focus_ring(rectf(0, 0, 100, 100), 0, &f);          /* square corners stay square */
    CHECK(g_stroke_rad == 0);
    f.border_w = 0;
    focus_ring(rectf(0, 0, 10, 10), 0, &f);
    CHECK(g_strokes == 3);
    f.border_w = 4;
    focus_ring_circle(50, 50, 96, &f);
    CHECK(g_circles == 1 && g_circle_r == 98);
    f.glow_blur = 28;
    focus_glow(rectf(0, 0, 10, 10), 4, &f);
    CHECK(g_glows == 1 && g_glow_blur == 28);
    /* the focused element comes last, every index once */
    int seen[6] = { 0 };
    for (int i = 0; i < 6; i++) seen[focus_draw_order(i, 2, 6)]++;
    for (int i = 0; i < 6; i++) CHECK(seen[i] == 1);
    CHECK(focus_draw_order(5, 2, 6) == 2 && focus_draw_order(0, 2, 6) == 0 && focus_draw_order(2, 2, 6) == 3);
    CHECK(focus_draw_order(3, -1, 6) == 3);
    CHECK(fid(&f, 1, 2) != fid(&f, 2, 1) && fid_str(&f, "a") != fid_str(&f, "b") && fid(&f, 1, 2) == fid(&f, 1, 2));
}

/* the pointer hit list: rects from focus_ring and focus_hit_rect, answered after the frame */
static void test_hits(void)
{
    set_theme(FOCUS_BORDER, 1.08f, 2.0f);
    focus_gc();
    focus_gc();                                 /* both buffers empty */
    FocusId a = fid(&T, 7, 1), b = fid(&T, 7, 2), c = fid(&T, 7, 3);
    FocusLook f = focus_fx(a, FX_CARD, 0, 0);
    focus_glow(rectf(0, 0, 100, 50), 0, &f);
    focus_ring(rectf(0, 0, 100, 50), 0, &f);    /* glow and ring of one element: one entry */
    f = focus_fx(b, FX_CARD, 1, 0);
    focus_ring(rectf(120, 0, 100, 50), 0, &f);
    focus_hit_rect(c, rectf(50, 20, 100, 10), 0);   /* drawn later, on top of a and b */
    FocusId id = 0;
    Rectf r;
    CHECK(!focus_hit_at(10, 10, &id, &r));      /* nothing until the frame is finished */
    Uint32 fr = focus_hit_frame();
    focus_gc();
    CHECK(focus_hit_frame() != fr);
    CHECK(focus_hit_at(10, 10, &id, &r) && id == a && r.w == 100);
    CHECK(focus_hit_at(130, 40, &id, NULL) && id == b);
    CHECK(focus_hit_at(60, 25, &id, NULL) && id == c);   /* the topmost wins */
    CHECK(!focus_hit_at(110, 10, NULL, NULL));
    CHECK(focus_hit_focused(&id, &r) && id == b && r.x == 120);
    focus_gc();                                 /* a frame without elements */
    CHECK(!focus_hit_at(10, 10, NULL, NULL) && !focus_hit_focused(NULL, NULL));
}

int main(void)
{
    test_curve();
    test_kinds();
    test_ring_and_order();
    test_hits();
    if (failures) printf("test_focus: %d failure(s)\n", failures);
    else printf("test_focus: ok\n");
    return failures != 0;
}
