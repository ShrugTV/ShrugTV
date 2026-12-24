/*
 * Unit test of src/ui/anim.c (P08): Compose's cubic-bezier easings against a high-precision reference, tweens on the
 * frame clock, the critically damped spring against its closed form (player_live.md 0.4: stiffness 400 gives
 * 0.59 / 0.91 / 0.98 at 0.1 / 0.2 / 0.3 s), settling, retargeting and the redraw requests (app_animating);
 * "Animations: Off": both jump, with one frame asked for.
 */
#define FAKE_THEME
#include "fixtures/P08/fakes.h"
#include "anim.h"

#include <math.h>

/* reference: bisection in double on x(u) = t */
static double ref_bezier(double x1, double y1, double x2, double y2, double t)
{
    double lo = 0, hi = 1, u = t;
    for (int i = 0; i < 200; i++) {
        u = (lo + hi) / 2;
        double x = 3 * (1 - u) * (1 - u) * u * x1 + 3 * (1 - u) * u * u * x2 + u * u * u;
        if (x < t) lo = u; else hi = u;
    }
    return 3 * (1 - u) * (1 - u) * u * y1 + 3 * (1 - u) * u * u * y2 + u * u * u;
}

static void test_easing(void)
{
    double worst = 0;
    for (int i = 0; i <= 1000; i++) {
        float t = i / 1000.0f;
        double d1 = fabs(ease(EASE_FAST_OUT_SLOW_IN, t) - ref_bezier(0.4, 0, 0.2, 1, t));
        double d2 = fabs(ease(EASE_LINEAR_OUT_SLOW_IN, t) - ref_bezier(0, 0, 0.2, 1, t));
        double d3 = fabs(ease(EASE_FAST_OUT_LINEAR_IN, t) - ref_bezier(0.4, 0, 1, 1, t));
        if (d1 > worst) worst = d1;
        if (d2 > worst) worst = d2;
        if (d3 > worst) worst = d3;
    }
    printf("  easing: worst error %.2e over 3 x 1001 points\n", worst);
    CHECK(worst < 1e-4);
    CHECK(ease(EASE_LINEAR, 0.25f) == 0.25f && ease(EASE_LINEAR, -1) == 0 && ease(EASE_LINEAR, 2) == 1);
    CHECK(near_f(ease(EASE_OUT_CUBIC, 0.5f), 0.875f, 1e-6f));
    CHECK(ease(EASE_LINEAR_OUT_SLOW_IN, 0) == 0 && ease(EASE_LINEAR_OUT_SLOW_IN, 1) == 1);
}

static void test_tween(void)
{
    Tween tw = { 0 };
    T.s.animations = 1;
    tween_set(&tw, 1.0f);
    CHECK(tween_value(&tw) == 1.0f && tween_done(&tw));
    fake_now = 5000;
    int a0 = fake_animating;
    tween_to(&tw, 2.0f, 300, EASE_LINEAR);
    CHECK(!tween_done(&tw) && fake_animating > a0);
    CHECK(tween_value(&tw) == 1.0f);
    fake_now = 5150;
    a0 = fake_animating;
    CHECK(near_f(tween_value(&tw), 1.5f, 1e-5f) && fake_animating > a0 && anim_active());
    /* retarget mid-way: from the current value */
    tween_to(&tw, 0.0f, 100, EASE_LINEAR);
    fake_now = 5200;
    CHECK(near_f(tween_value(&tw), 0.75f, 1e-5f));
    fake_now = 5250;
    a0 = fake_animating;
    CHECK(tween_value(&tw) == 0.0f && tween_done(&tw) && fake_animating == a0);
    fake_now = 5251;
    CHECK(!anim_active());
    /* duration 0 jumps */
    tween_to(&tw, 3.0f, 0, EASE_LINEAR);
    CHECK(tween_value(&tw) == 3.0f && tween_done(&tw));
    /* "Animations: Reduced" does not stop a tween: it gates only the picture cross-fade, the splash and the pages */
    T.s.animations = 0;
    CHECK(!anim_enabled());
    tween_to(&tw, 4.0f, 300, EASE_LINEAR);
    CHECK(tween_value(&tw) == 3.0f && !tween_done(&tw));
    fake_now += 150;
    CHECK(near_f(tween_value(&tw), 3.5f, 1e-5f));
    fake_now += 150;
    CHECK(tween_value(&tw) == 4.0f && tween_done(&tw));
    T.s.animations = 1;
    /* tween to the value it already has: nothing runs */
    a0 = fake_animating;
    tween_to(&tw, 4.0f, 300, EASE_LINEAR);
    CHECK(tween_done(&tw) && fake_animating == a0);
}

/* how menus and dialogs come in */
static void test_rise(void)
{
    T.s.animations = 1;
    fake_now = 30000;
    int a0 = fake_animating;
    float first = anim_rise(fake_now);            /* the frame of the key */
    CHECK(first > 0.2f && first < 0.6f && fake_animating > a0);
    float last = first;
    int frames = 1;
    while (last < 1 && frames < 100) {
        fake_now += 16;
        float v = anim_rise(30000);
        CHECK(v > last);
        last = v;
        frames++;
    }
    printf("  rise: %.0f %% in the first frame, in after %u ms\n", (double)first * 100, fake_now - 30000);
    CHECK(fake_now - 30000 <= ANIM_FAST);
    /* it is in: no more frames */
    a0 = fake_animating;
    fake_now += 16;
    CHECK(anim_rise(30000) == 1.0f && fake_animating == a0 && !anim_active());
    /* "Animations" off: there at once */
    T.s.animations = 0;
    CHECK(anim_rise(fake_now) == 1.0f && fake_animating == a0);
    T.s.animations = 1;
    /* what comes in is past the middle at half its time, what goes is not yet */
    CHECK(ease(EASE_COME, 0.5f) > 0.75f && ease(EASE_GO, 0.5f) < 0.4f);
}

static void test_spring(void)
{
    Spring s = { 0 };
    fake_now = 10000;
    spring_snap(&s, 0.0f);
    spring_to(&s, 1.0f, 400.0f);
    const float want[3] = { 0.594f, 0.908f, 0.983f };   /* 1 - (1 + w t) e^(-w t), w = 20 */
    for (int i = 0; i < 3; i++) {
        fake_now += 100;
        CHECK(near_f(spring_value(&s), want[i], 0.002f));
    }
    /* frame length does not change the path (closed form): 16 ms steps land where one 300 ms step lands */
    Spring a = { 0 }, b = { 0 };
    fake_now = 20000;
    spring_snap(&a, 0);
    spring_snap(&b, 0);
    spring_to(&a, 500, 1500);
    spring_to(&b, 500, 1500);
    for (int i = 0; i < 6; i++) { fake_now += 16; spring_value(&a); }
    fake_now = 20096;
    CHECK(near_f(spring_value(&a), spring_value(&b), 0.01f));
    /* settles: px springs within 0.5 px, after ~0.2-0.3 s for 500 px (w = 38.7/s), then stop asking for frames */
    int frames = 0;
    while (!spring_done(&a) && frames < 200) { fake_now += 16; spring_value(&a); frames++; }
    printf("  spring 1500: 500 px settled after %d more 16-ms frames (%u ms total)\n", frames, fake_now - 20000);
    CHECK(spring_done(&a) && spring_value(&a) == 500.0f && fake_now - 20000 >= 150 && fake_now - 20000 <= 400);
    int a0 = fake_animating;
    fake_now += 16;
    spring_value(&a);
    CHECK(fake_animating == a0);
    /* retargeting keeps the velocity: moving on immediately, no restart from rest */
    spring_snap(&a, 0);
    spring_to(&a, 100, 1500);
    fake_now += 50;
    float x1 = spring_value(&a);
    spring_to(&a, 200, 1500);
    CHECK(a.v > 0 && a.x == x1);
    fake_now += 16;
    CHECK(spring_value(&a) > x1);
    /* a fade spring (400) settles within 0.01 */
    spring_snap(&s, 0);
    spring_to(&s, 1, 400);
    while (!spring_done(&s)) { fake_now += 16; spring_value(&s); }
    CHECK(s.x == 1.0f);
    spring_to(&s, 1, 400);
    CHECK(spring_done(&s));
}

static void test_still(void)
{
    Tween tw = { 0 };
    Spring s = { 0 };
    T.s.still = 1;
    CHECK(anim_still());
    fake_now = 30000;
    tween_set(&tw, 0);
    spring_snap(&s, 0);
    int a0 = fake_animating, d0 = fake_dirty;
    tween_to(&tw, 1, 300, EASE_LINEAR);
    CHECK(tween_done(&tw) && tween_value(&tw) == 1 && fake_dirty == d0 + 1);
    spring_to(&s, 500, 1500);
    CHECK(spring_done(&s) && spring_value(&s) == 500 && fake_dirty == d0 + 2);
    /* already there: no frame, or a caller that sets its target every tick would draw without end */
    tween_to(&tw, 1, 300, EASE_LINEAR);
    spring_to(&s, 500, 1500);
    CHECK(fake_dirty == d0 + 2 && fake_animating == a0);
    /* a spring under way when the switch flips jumps with the next target */
    T.s.still = 0;
    spring_to(&s, 0, 1500);
    fake_now += 50;
    CHECK(!spring_done(&s) && spring_value(&s) < 500 && s.x > 0);
    T.s.still = 1;
    spring_to(&s, 0, 1500);
    CHECK(spring_done(&s) && s.x == 0 && s.v == 0);
    T.s.still = 0;
}

int main(void)
{
    test_easing();
    test_tween();
    test_rise();
    test_spring();
    test_still();
    if (failures) printf("test_anim: %d failure(s)\n", failures);
    else printf("test_anim: ok\n");
    return failures != 0;
}
