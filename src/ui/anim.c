/*
 * Motion (anim.h; theme.md 4.1, player_live.md 0.4, home.md 5.2): Compose's easing curves, tweens on the frame time
 * app_now() and Compose's critically damped spring (dampingRatio 1), integrated in closed form so a frame of any
 * length lands exactly where Compose's spring would be. Reading a running value calls app_animating(), so the loop
 * draws vsync frames while something moves and goes back to 0 frames once everything settled (CPU rule).
 */
#include "anim.h"
#include "app.h"
#include "theme.h"

#include <math.h>

static Uint32 active_at;      /* app_now() of the last read of a running value */
static int active_any;

static void mark(void)
{
    active_at = app_now();
    active_any = 1;
    app_animating();
}

/* Compose CubicBezierEasing.transform: x(u) = t solved for u, then y(u). Newton first, bisection when it strays. */
float cubic_bezier(float x1, float y1, float x2, float y2, float t)
{
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    double ax = 3.0 * x1 - 3.0 * x2 + 1.0, bx = 3.0 * x2 - 6.0 * x1, cx = 3.0 * x1;
    double u = t;
    int ok = 0;
    for (int i = 0; i < 8; i++) {
        double x = ((ax * u + bx) * u + cx) * u - t;
        if (fabs(x) < 1e-7) { ok = 1; break; }
        double dx = (3.0 * ax * u + 2.0 * bx) * u + cx;
        if (fabs(dx) < 1e-9) break;
        u -= x / dx;
        if (u < 0 || u > 1) break;
    }
    if (!ok) {
        double lo = 0, hi = 1;
        u = t;
        for (int i = 0; i < 40; i++) {
            double x = ((ax * u + bx) * u + cx) * u;
            if (fabs(x - t) < 1e-7) break;
            if (x < t) lo = u; else hi = u;
            u = (lo + hi) / 2;
        }
    }
    double ay = 3.0 * y1 - 3.0 * y2 + 1.0, by = 3.0 * y2 - 6.0 * y1, cy = 3.0 * y1;
    return (float)(((ay * u + by) * u + cy) * u);
}

float ease(Ease e, float t)
{
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    switch (e) {
    case EASE_FAST_OUT_SLOW_IN: return cubic_bezier(0.4f, 0.0f, 0.2f, 1.0f, t);
    case EASE_LINEAR_OUT_SLOW_IN: return cubic_bezier(0.0f, 0.0f, 0.2f, 1.0f, t);
    case EASE_FAST_OUT_LINEAR_IN: return cubic_bezier(0.4f, 0.0f, 1.0f, 1.0f, t);
    case EASE_OUT_CUBIC: { float v = 1 - t; return 1 - v * v * v; }
    default: return t;
    }
}

/* ---------------------------------------------------------------- tweens */

void tween_set(Tween *tw, float value)
{
    tw->from = tw->to = value;
    tw->running = 0;
}

void tween_to(Tween *tw, float to, int dur_ms, Ease e)
{
    float cur = tween_value(tw);
    if (dur_ms <= 0 || T.s.still) {
        if (cur != to) app_dirty();          /* a running tween asks for its frames itself, a jump needs the one */
        tween_set(tw, to);
        return;
    }
    if (!tw->running && cur == to) { tw->to = to; return; }
    tw->from = cur;
    tw->to = to;
    tw->t0 = app_now();
    tw->dur_ms = dur_ms;
    tw->e = e;
    tw->running = 1;
    app_animating();
}

float tween_value(Tween *tw)
{
    if (!tw->running) return tw->to;
    Sint32 el = (Sint32)(app_now() - tw->t0);
    if (el >= tw->dur_ms) { tw->running = 0; tw->from = tw->to; return tw->to; }
    mark();
    float t = el <= 0 ? 0.0f : (float)el / (float)tw->dur_ms;
    return tw->from + (tw->to - tw->from) * ease(tw->e, t);
}

int tween_done(const Tween *tw) { return !tw->running; }

/* ---------------------------------------------------------------- springs */

/* Compose's visibility thresholds: Dp springs settle within 0.1 dp, a plain Float within 0.01. A spring of stiffness
 * >= 1000 animates px here (1500 = animateDpAsState / scrolling), so 0.5 px is invisible; softer springs (400 =
 * fadeIn/fadeOut) animate 0..1 values and use Compose's 0.01. */
static float threshold(float stiffness) { return stiffness >= 1000.0f ? 0.5f : 0.01f; }

void spring_snap(Spring *s, float value)
{
    s->x = s->target = value;
    s->v = 0;
    s->running = 0;
    s->last = app_now();
    if (s->stiffness <= 0) s->stiffness = 1500.0f;
}

void spring_to(Spring *s, float target, float stiffness)
{
    if (T.s.still) {
        if (s->x != target) app_dirty();
        spring_snap(s, target);
        return;
    }
    if (!s->running) { s->v = 0; s->last = app_now(); }
    else spring_value(s);                 /* integrate up to now with the old target, keep the velocity */
    s->target = target;
    s->stiffness = stiffness > 0 ? stiffness : 1500.0f;
    s->running = s->x != target || s->v != 0;
    if (s->running) app_animating();
}

/* Critically damped: x(t) = target + (d0 + (v0 + w d0) t) e^(-w t), d0 = x0 - target, w = sqrt(stiffness). */
float spring_value(Spring *s)
{
    if (!s->running) return s->x;
    Uint32 now = app_now();
    Sint32 el = (Sint32)(now - s->last);
    if (el > 0) {
        double t = el / 1000.0, w = sqrt((double)s->stiffness), d0 = (double)s->x - s->target, v0 = s->v;
        double ex = exp(-w * t), c = v0 + w * d0;
        s->x = (float)(s->target + (d0 + c * t) * ex);
        s->v = (float)((c - w * (d0 + c * t)) * ex);
        s->last = now;
    }
    float eps = threshold(s->stiffness);
    if (fabsf(s->x - s->target) < eps && fabsf(s->v) < eps * sqrtf(s->stiffness)) {
        s->x = s->target;
        s->v = 0;
        s->running = 0;
        return s->x;
    }
    mark();
    return s->x;
}

int spring_done(const Spring *s) { return !s->running; }

int anim_enabled(void) { return T.s.animations; }
int anim_still(void) { return T.s.still; }

#define HEAD_MS 16                /* the first frame stands where a frame later would be */

float anim_rise(Uint32 since)
{
    Uint32 el = app_now() - since + HEAD_MS;
    if (el >= ANIM_FAST || !anim_enabled()) return 1;
    mark();
    return ease(EASE_COME, (float)el / ANIM_FAST);
}

/* app.c asks after drawing: was a running value read during this loop pass (same frame time)? */
int anim_active(void) { return active_any && active_at == app_now(); }
