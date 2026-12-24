/* The picture backdrop's gradient: the home hero (P21) and the channel page (P23) lay a still
 * picture or the muted preview into the top SCREEN_W x 680 px (1920 on the TV) and darken it with the same gradient,
 * towards the left and towards the bottom, in the colours the page background has there (gfx_page_color of the whole
 * frame) and scaled by heroDim (pref_theme_hero_dim). The gradient is baked once per skin and heroDim into one unscaled
 * texture that both pages share. Main thread only.
 * The home layout "Cinema" shows the picture over the whole frame and has a gradient of its own:
 * dark at the left behind the texts and at the bottom behind the rows, whole at the top right. */
#ifndef SHRUG_BACKDROP_H
#define SHRUG_BACKDROP_H

#include "types.h"

#define BACKDROP_W 1920.0f
#define BACKDROP_H 680.0f                 /* HeroHeight 340 dp */

/* From a tick: has the texture baked by a thread (bgload.h) when it is missing or the skin changed; it asks for a frame
 * when it is there. Always 0: nothing to draw yet (baked here it held the start for 50 to 120 ms). */
int  backdrop_bake(void);
/* 1 = the texture is current (backdrop_bake has nothing to do). */
int  backdrop_ready(void);
/* Draws the gradient with its top-left corner at (x, y): the baked texture, or until it exists the two stretched
 * shades of the same stops; stretched across SCREEN_W. */
void backdrop_gradient(float x, float y);

/* The same three for the whole frame (Cinema): baked at half size (2 MB), as nothing in it is sharp. */
int  backdrop_full_bake(void);
int  backdrop_full_ready(void);
void backdrop_full(void);

#endif
