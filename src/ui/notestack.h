/* The note stack: one place for the notes over a picture. A screen that offers it (the player)
 * opens it every frame before it draws its own notes (raid, notice, a zap note); toast_draw() then puts the toast below
 * them instead of at its own position. Top right under the clock, at most NS_MAX notes at once, each at most NS_MAX_W
 * wide, NS_GAP apart, all in the same glass box (ns_box) and faded in over NS_FADE_MS. Nothing is retained but the
 * column of the current frame; a frame without ns_open() has no stack and the toasts sit where they always do. */
#ifndef SHRUG_NOTESTACK_H
#define SHRUG_NOTESTACK_H

#include "types.h"

#define NS_MAX 2
#define NS_MAX_W 560.0f
#define NS_GAP 16.0f
#define NS_RADIUS 32.0f           /* 16 dp, like the toast card: fixed, not scaled by cornerScale */
#define NS_FADE_MS 200

void ns_open(float right, float top);            /* this frame has a stack: its right edge and its top */
int  ns_place(float w, float h, Rectf *out);     /* the next slot (w capped at NS_MAX_W); 0 = the stack is full */
int  ns_active(void);                            /* ns_open() was called in this frame */
int  ns_count(void);                             /* slots taken in this frame */
void ns_frame_end(int screen_slots);             /* toast_draw(): the frame is over; the slots the screen took */
int  ns_last_busy(void);                         /* slots the screen took in the last frame (0 without a stack) */
void ns_box(Rectf r, float alpha);               /* the shared glass box */
/* this frame's boxes fill fully opaque: a status card in the middle of the picture lies under the stack, and its text
 * must not show through a note; ns_open() and ns_frame_end() reset it */
void ns_solid(int on);
float ns_fade(Uint32 since, Uint32 now);         /* 0..1 over NS_FADE_MS (decelerate), asks for frames meanwhile */

#endif
