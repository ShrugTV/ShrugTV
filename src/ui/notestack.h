/* The note stack: one place for the notes over a picture. A screen that offers it (the player)
 * opens it every frame before it draws its own notes (raid, notice, a zap note); toast_draw() then puts the toast below
 * them instead of at its own position. Top right under the clock, at most NS_MAX notes at once (three: a live card, a
 * raid card and a notice can come together,; a toast then waits), each at most NS_MAX_W wide,
 * NS_GAP apart, all in the same glass box (ns_box) and faded in over NS_FADE_MS. Nothing is retained but the
 * column of the current frame; a frame without ns_open() has no stack and the toasts sit where they always do. */
#ifndef SHRUG_NOTESTACK_H
#define SHRUG_NOTESTACK_H

#include "types.h"

#define NS_MAX 3
#define NS_MAX_W 560.0f
#define NS_GAP 16.0f
#define NS_RADIUS 32.0f           /* 16 dp, like the toast card: fixed, not scaled by cornerScale */
#define NS_FADE_MS 200
/* A card that switches the channel takes OK only this long after it was first seen: a press meant
 * for the picture (the bar) landed on "Switch now" when a card came up in that moment. Counted from the first frame
 * that shows it: an overlay may hide it when it is offered. */
#define NS_OK_AFTER_MS 800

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
/* One card with buttons owns the keys: before, the live card, the raid card and the status card
 * each drew their focused pill white, so two looked focused. A card asks ns_keys(owner) before it draws its buttons
 * and draws them focused only on 1. The first asker of a frame wins; the player draws its cards in the order it hands
 * them the keys (extensions such as the live card, then the raid card, then the status card), so the white pill is
 * the one OK presses. Without ns_open() in this frame every asker gets 1 (no stack, no arbitration).
 * ns_last_keys() names the owner of the last finished frame (NULL = none), for the key handlers between frames. */
int  ns_keys(const void *owner);
const void *ns_last_keys(void);

#endif
