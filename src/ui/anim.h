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

/* v1 append: one scale for what comes and goes, instead of some 15 lengths and four curves.
 *   ANIM_FAST    menus, dialogs and signs (seek target, volume, zap) coming in; bars and signs going
 *   ANIM_NORMAL  bars coming in; a strip of cards going
 *   ANIM_LARGE   what moves over half the screen: a strip of cards coming in, a started card's picture (pl_grow.c)
 * What comes in is fast first and settles, what goes speeds up and is gone. Focus effects (focus.c), the page fade
 * (scr.c), springs and the cross-fades of pictures keep their own. */
enum { ANIM_FAST = 120, ANIM_NORMAL = 200, ANIM_LARGE = 320 };
#define EASE_COME EASE_LINEAR_OUT_SLOW_IN
#define EASE_GO EASE_FAST_OUT_LINEAR_IN

float ease(Ease e, float t);                                  /* 0..1 -> 0..1 */
float cubic_bezier(float x1, float y1, float x2, float y2, float t);

typedef struct { float from, to; Uint32 t0; int dur_ms; Ease e; int running; } Tween;
void  tween_set(Tween *tw, float value);                      /* jump, no animation */
void  tween_to(Tween *tw, float to, int dur_ms, Ease e);      /* from the current value; dur 0 or anim_still() = jump */
float tween_value(Tween *tw);                                 /* app_animating() while running */
int   tween_done(const Tween *tw);

/* Compose spring(dampingRatio = 1, stiffness): 1500 for dp values, 400 for fades (player_live.md 0.4). */
typedef struct { float x, v, target, stiffness; Uint32 last; int running; } Spring;
void  spring_snap(Spring *s, float value);
void  spring_to(Spring *s, float target, float stiffness);
float spring_value(Spring *s);                                /* integrates to app_now(); settles within 0.5 */
int   spring_done(const Spring *s);

/* pref_theme_animations has three steps. "Reduced" (anim_enabled() 0) gates what Android's
 * switch gates, the picture cross-fade (NetImage.kt) and the start splash (StartSplash.kt), plus the page transitions
 * of the screen stack (scr.c); those callers check it themselves. "Off" (anim_still() 1) stops
 * the rest as well: every tween and spring jumps to its target - focus, lists, panels, overlay fades - and the chat
 * neither slides nor plays its emotes (chatcfg.c). Only what says "still working" keeps turning (loading rings). */
int   anim_enabled(void);
int   anim_still(void);
int   anim_active(void);          /* app.c: anything read this frame still running */
/* v1 append: how far a menu or dialog opened at `since` has come in, 0..1 within ANIM_FAST. Its
 * first frame already shows a part of it: the key answers at once. 1 with the "Animations" switch off. Drawn by rise.h */
float anim_rise(Uint32 since);

#endif
