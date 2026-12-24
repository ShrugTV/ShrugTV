/* CONTRACT v1 - owner: P00b, implemented by P08. Destination: src/ui/focus.h.
 * Animated focus effects per element (theme.md 4): 300 ms in, 500 ms out, 120 ms press shrink (EASE_LINEAR_OUT_SLOW_IN),
 * at once with "Animations: Off" (anim_still).
 * Scale per kind: cards T.s.focusScale, buttons 1.10 (1.0 when focusScale is 1.0), nav 1.1, list rows 1.0, library
 * buttons 1.1 without border (theme-v3), colour swatches 1.1 with a fixed 3 dp frame. Border/glow per T.s.focusStyle
 * (BORDER, GLOW, SCALE) on cards only; buttons, nav items and library buttons have no frame and a soft shadow, list
 * rows neither ("buttons B").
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
    /* v1 append ("buttons B"): the soft drop shadow of a lit button, nav item or swatch, drawn
     * by focus_glow under the content (baked 9-slice, gfx_glow): blur and y offset in px, 0 = none */
    float shadow_blur, shadow_dy;
    Argb shadow;
} FocusLook;

FocusLook focus_fx(FocusId id, FocusKind kind, int focused, int pressed);
void focus_glow(Rectf r, float radius_px, const FocusLook *f);   /* before the content */
void focus_ring(Rectf r, float radius_px, const FocusLook *f);   /* after the content */
void focus_ring_circle(float cx, float cy, float r, const FocusLook *f);
/* v1 append: the look for an element over video: frame and glow in the focus colour of TV; a light
 * skin's own is dark and vanished on the player's scrims */
void focus_over_video(FocusLook *f);
/* Draw order helper: for i in 0..n-1 of a row returns the index to draw so that focus_i comes last. */
int  focus_draw_order(int i, int focus_i, int n);
void focus_gc(void);              /* end of frame: forget ids that were not drawn */
/* v1 append (P08): pointer hit list. focus_glow/focus_ring/focus_ring_circle report the rect of
 * the element of the latest focus_fx; an element drawn without them calls focus_hit_rect itself. Queries answer from
 * the last finished frame (frame px, the topmost element wins). Id 0 is a panel: it hides the elements beneath it
 * (the on-screen keyboard). Elements under a cover (focus_cover) are not in the list. */
void   focus_hit_rect(FocusId id, Rectf r, int focused);      /* local px: current transform and clip apply */
int    focus_hit_at(float x, float y, FocusId *id, Rectf *r); /* 1 = an element lies under the point */
int    focus_hit_focused(FocusId *id, Rectf *r);              /* 1 = the focused element of the last frame */
Uint32 focus_hit_frame(void);                                 /* counts finished frames */

/* v1 append: desktop mouse mode (keys_mouse_mode). The pointer names the element under it, the
 * hover; it is looked up again after every frame, so a list scrolling under a resting pointer moves the hover too.
 * In mouse mode focus_fx dresses the hovered element instead of the focused one: a smaller scale, a thin frame on
 * cards, no glow; the focused element looks like the others until a key ends mouse mode. Outside mouse mode nothing
 * here changes a pixel (TV, Android, the remote profile). */
void   focus_pointer_at(float x, float y);       /* keys.c: the pointer moved (frame px) */
void   focus_pointer_leave(void);                /* off the page: the window, the title bar, the end of mouse mode */
int    focus_hovered(FocusId *id);               /* 1 = the pointer rests on an element (mouse mode only) */
int    focus_hit_find(FocusId id, Rectf *r);     /* 1 = that element was drawn in the last frame (its rect) */
/* what a widget shows as "focused" (fill, text colour): the hovered element in mouse mode, else `focused` */
int    focus_lit(FocusId id, int focused);
/* A short label for an element that shows only a symbol (the player's round buttons, the icon bar): shown as a
 * tooltip after the pointer rested on it 600 ms. Call after the element reported its hit in this frame. */
void   focus_hit_tip(FocusId id, const char *text);
void   focus_draw_tip(void);                     /* app.c, the last thing of a frame */

/* v1 append: no focus under a dialog. A modal overlay names a probe that says whether it covers
 * the page now (dialog.c: dialog_open); while it does, every element drawn before the overlay's own draw called
 * focus_cover_drawn() in this frame looks unfocused and unhovered (focus_fx, focus_lit) and is missing in the hit
 * list, so the page beneath shows no focus and takes no pointer. The overlay's elements light again from that call until
 * the frame ends (focus_gc). One probe at a time; NULL removes it. */
void   focus_cover(int (*covers)(void));
void   focus_cover_drawn(void);
int    focus_covered(void);                      /* 1 = elements drawn now are muted */
/* The wheel in mouse mode: scrolls the scroller (scroll.h) that drew the elements under (x, y) by dx/dy frame px,
 * without moving the focus; dy goes to the innermost vertical one, dx to the row under the pointer. 1 = taken. */
int    focus_wheel(float x, float y, float dx, float dy);
int    focus_wheel_last(void);                   /* 1 = the last focus_wheel() scrolled something (drive tests) */
void   focus_scroll_note(void *scroller);        /* scroll.c: scroller_offset was read while drawing */
Uint32 focus_hover_since(void);                  /* app_now() when the hover began, 0 = none */
/* the hit list for pointer.c: done = the last finished frame, else the one being drawn; seq indexes
 * focus_scroll_list() (the last finished frame's scrollers in drawing order), -1 = drawn before any */
typedef struct { FocusId id; Rectf r; int focused; int seq; char tip[48]; } FocusHit;
int    focus_hit_list(int done, const FocusHit **out);
int    focus_scroll_list(void *const **out);
int    focus_scroll_parent(int k);               /* the scroller whose clip was open when k was read, -1 = none */

#endif
