/* How menus and dialogs come in: within ANIM_FAST they fade in and rise by 12 px. Everything drawn
 * between the two calls takes part; gfx_scrim only fades, it is never moved. Their keys count from the first frame,
 * and they go at once: what the user closed is out of the way.
 * Screens get it from the stack with TRANS_SLIDE_UP (scr.c), in-place menus from menu.c. */
#ifndef SHRUG_RISE_H
#define SHRUG_RISE_H

#include "anim.h"
#include "gfx.h"

#include <math.h>

#define RISE_PX 12

static inline void rise_begin(Uint32 since)
{
    float in = anim_rise(since);
    gfx_push_alpha(in);
    gfx_push_translate(0, roundf((1 - in) * RISE_PX));   /* whole px: the texts stay sharp */
}

static inline void rise_end(void)
{
    gfx_pop_translate();
    gfx_pop_alpha();
}

#endif
