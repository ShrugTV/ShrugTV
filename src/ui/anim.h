/* CONTRACT v1 - owner: P00b, implemented by P08. Destination: src/ui/anim.h.
 * Easings, tweens and critically damped springs (theme.md 4.1, player_live.md 0.4, settings.md 2.1). Reading a
 * running value calls app_animating(), so the loop draws vsync frames exactly while something moves. */
#ifndef SHRUG_ANIM_H
#define SHRUG_ANIM_H

#include "types.h"

typedef enum {
    EASE_LINEAR,
    EASE_FAST_OUT_SLOW_IN,        /* cubic-bezier(0.4, 0, 0.2, 1), Compose FastOutSlowIn */
    EASE_LINEAR_OUT_SLOW_IN,      /* (0, 0, 0.2, 1): tv-material focus enter */
    EASE_FAST_OUT_LINEAR_IN,      /* (0.4, 0, 1, 1) */
    EASE_OUT_CUBIC,
    EASE__N
} Ease;

float ease(Ease e, float t);                                  /* 0..1 -> 0..1 */
float cubic_bezier(float x1, float y1, float x2, float y2, float t);

typedef struct { float from, to; Uint32 t0; int dur_ms; Ease e; int running; } Tween;
void  tween_set(Tween *tw, float value);                      /* jump, no animation */
void  tween_to(Tween *tw, float to, int dur_ms, Ease e);      /* from the current value; dur 0 = jump. Not gated by
                                                                 the "Animations" switch (decision 2026-12-01) */
float tween_value(Tween *tw);                                 /* app_animating() while running */
int   tween_done(const Tween *tw);

/* Compose spring(dampingRatio = 1, stiffness): 1500 for dp values, 400 for fades (player_live.md 0.4). */
typedef struct { float x, v, target, stiffness; Uint32 last; int running; } Spring;
void  spring_snap(Spring *s, float value);
void  spring_to(Spring *s, float target, float stiffness);
float spring_value(Spring *s);                                /* integrates to app_now(); settles within 0.5 */
int   spring_done(const Spring *s);

/* T.s.animations (pref_theme_animations). It gates what Android gates, the picture cross-fade (NetImage.kt) and the
 * start splash (StartSplash.kt), plus the page transitions of the screen stack (scr.c); those
 * callers check it themselves. Tweens, springs, focus and overlay fades keep animating when it is off (decision (b) of
 * 2026-12-01, cr_P08.md 3). */
int   anim_enabled(void);
int   anim_active(void);          /* app.c: anything read this frame still running */

#endif
