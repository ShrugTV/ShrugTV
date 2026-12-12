/* CONTRACT v1 - owner: P00b. Destination: src/base/types.h.
 * Basic types and units shared by every module. Pure: no state, no functions with a body except inline helpers. */
#ifndef SHRUG_TYPES_H
#define SHRUG_TYPES_H

#include <SDL2/SDL.h>
#include <stddef.h>
#include <stdint.h>

/* The frame is always 1920x1080 px; the Android app runs at 960x540 dp, so 1 dp = 2 px (theme.md 0.1). */
#define SCREEN_W 1920
#define SCREEN_H 1080

/* Colours are 0xAARRGGBB everywhere (Android's int colour layout). */
typedef Uint32 Argb;
#define ARGB(a, rgb) ((Argb)((((Uint32)(a) & 0xFFu) << 24) | ((Uint32)(rgb) & 0xFFFFFFu)))
#define ARGB_A(c) ((Uint8)(((Uint32)(c)) >> 24))
#define ARGB_R(c) ((Uint8)(((Uint32)(c)) >> 16))
#define ARGB_G(c) ((Uint8)(((Uint32)(c)) >> 8))
#define ARGB_B(c) ((Uint8)((Uint32)(c)))
/* Same colour with alpha multiplied by f (0..1), like Compose's copy(alpha = a * f). */
static inline Argb argb_fade(Argb c, float f)
{
    float a = (float)ARGB_A(c) * (f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f);
    return ARGB((Uint32)(a + 0.5f), c);
}

/* A rectangle in px of the 1920x1080 frame (floats: animated scale/scroll positions stay sub-pixel exact). */
typedef struct { float x, y, w, h; } Rectf;
static inline Rectf rectf(float x, float y, float w, float h) { Rectf r; r.x = x; r.y = y; r.w = w; r.h = h; return r; }

#define COUNT_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define SHRUG_MIN(a, b) ((a) < (b) ? (a) : (b))
#define SHRUG_MAX(a, b) ((a) > (b) ? (a) : (b))

#endif
