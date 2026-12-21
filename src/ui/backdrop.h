/* The picture backdrop's gradient: the home hero (P21) and the channel page (P23) lay a still
 * picture or the muted preview into the top SCREEN_W x 680 px (1920 on the TV) and darken it with the same gradient, towards the left and
 * towards the bottom, in the page background colour and scaled by heroDim (pref_theme_hero_dim). The gradient is baked
 * once per (background, heroDim) into one unscaled texture that both pages share. Main thread only. */
#ifndef SHRUG_BACKDROP_H
#define SHRUG_BACKDROP_H

#include "types.h"

#define BACKDROP_W 1920.0f
#define BACKDROP_H 680.0f                 /* HeroHeight 340 dp */

/* From a tick: bakes the texture when it is missing or the skin changed. 1 = baked now (draw a frame). */
int  backdrop_bake(void);
/* 1 = the texture is current (backdrop_bake has nothing to do). */
int  backdrop_ready(void);
/* Draws the gradient with its top-left corner at (x, y): the baked texture, or until it exists the two stretched
 * shades of the same stops; stretched across SCREEN_W. */
void backdrop_gradient(float x, float y);

#endif
