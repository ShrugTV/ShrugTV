/* What the caches may hold: one table by the device's memory and by what the app is doing,
 * instead of fixed numbers. The caches trim themselves and never drop what the last drawn frame shows, so the way back
 * from the background is one frame and not a reload. membudget.c has the rules. */
#ifndef SHRUG_MEMBUDGET_H
#define SHRUG_MEMBUDGET_H

#include <stddef.h>

typedef struct { size_t img, text, glyph, layer, shape, anim; } MemBudget;

/* pure (tests/test_membudget.c): ram_mb 0 = unknown, back = behind another app, low = memory warnings so far (0..2) */
void membudget_pick(int ram_mb, int back, int low, MemBudget *out);

/* app.c, main thread */
void membudget_foreground(int on);            /* another app has the screen (0), or this one again (1) */
void membudget_low(void);                     /* the system is short of memory (SDL_APP_LOWMEMORY) */

#endif
