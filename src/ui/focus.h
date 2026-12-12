/* CONTRACT v1 - owner: P00b, implemented by P08. Destination: src/ui/focus.h.
 * Animated focus effects per element (theme.md 4): 300 ms in, 500 ms out, 120 ms press shrink (EASE_LINEAR_OUT_SLOW_IN).
 * Scale per kind: cards T.s.focusScale, buttons min(focusScale, 1.06), nav 1.1, list rows 1.0, library buttons 1.1
 * without border (theme-v3), colour swatches 1.1 with a fixed 3 dp frame. Border/glow per T.s.focusStyle (BORDER,
 * GLOW, SCALE).
 * Usage for a focused card:
 *     FocusLook f = focus_fx(id, FX_CARD, focused, pressed);
 *     gfx_push_scale(cx, cy, f.scale); focus_glow(r, radius, &f); ...content...; focus_ring(r, radius, &f);
 *     gfx_pop_scale();
 * The focused element of a row is drawn last (focus_draw_order). Focus never recolours the element's own text. */
#ifndef SHRUG_FOCUS_H
#define SHRUG_FOCUS_H

#include "types.h"

typedef uint64_t FocusId;
FocusId fid(const void *scope, int a, int b);       /* stable id of a focusable element */
FocusId fid_str(const void *scope, const char *key);

typedef enum { FX_CARD, FX_BUTTON, FX_NAV, FX_LIST, FX_LIB_BUTTON, FX_SWATCH, FX_NONE } FocusKind;

typedef struct {
    float scale;                  /* current animated scale */
    float t;                      /* 0..1 focus amount (for colour fades) */
    float border_w;               /* px, 0 = none */
    float border_inset;           /* px: gap between the shape and the ring's outline, outwards (tv-material
                                     Border.inset); the stroke is centred on that outline */
    Argb border;
    float glow_blur;              /* px, 0 = none */
    Argb glow;
} FocusLook;

FocusLook focus_fx(FocusId id, FocusKind kind, int focused, int pressed);
void focus_glow(Rectf r, float radius_px, const FocusLook *f);   /* before the content */
void focus_ring(Rectf r, float radius_px, const FocusLook *f);   /* after the content */
void focus_ring_circle(float cx, float cy, float r, const FocusLook *f);
/* Draw order helper: for i in 0..n-1 of a row returns the index to draw so that focus_i comes last. */
int  focus_draw_order(int i, int focus_i, int n);
void focus_gc(void);              /* end of frame: forget ids that were not drawn */
/* v1 append (P08): pointer hit list. focus_glow/focus_ring/focus_ring_circle report the rect of
 * the element of the latest focus_fx; an element drawn without them calls focus_hit_rect itself. Queries answer from
 * the last finished frame (frame px, the topmost element wins). */
void   focus_hit_rect(FocusId id, Rectf r, int focused);      /* local px: current transform and clip apply */
int    focus_hit_at(float x, float y, FocusId *id, Rectf *r); /* 1 = an element lies under the point */
int    focus_hit_focused(FocusId *id, Rectf *r);              /* 1 = the focused element of the last frame */
Uint32 focus_hit_frame(void);                                 /* counts finished frames */

#endif
