/* Design options of (all off by default, docs/arch/P08.md "Design options"):
 *  - pref_accent_source "stream": the primary button, the button focus frame on the hero and the channel page and the
 *    progress bar of the recording/rewind player take a colour from the stream's picture instead of the skin's
 *    accent. The colour is computed once per decoded picture on the image worker (16 x 16 samples, img.c's tone hook),
 *    clamped to a minimum chroma and to white text contrast here, and remembered per channel login.
 *  - pref_tint_neutrals: theme.c pulls the grey tones 4 % towards the accent's hue when the theme loads; with the
 *    stream accent surfaces and secondary text follow the stream (theme_stream_tint), the background stays on the
 *    skin's accent (its gradients are baked per colour).
 *  - pref_placeholder_art: cards without a picture show a dark diagonal two-colour gradient from a hash of the channel
 *    or game name (placeholder.c) instead of the flat placeholder colour.
 * Main thread, except accent_dominant (pure, image workers). */
#ifndef SHRUG_ACCENT_H
#define SHRUG_ACCENT_H

#include "types.h"
#include "img.h"

/* The cached switches (prefs listener) */
int  accent_stream_mode(void);     /* pref_accent_source == "stream" */
int  accent_placeholder_art(void); /* pref_placeholder_art */

/* The picture's dominant colour from at most 16 x 16 samples of a w x h ARGB8888 picture (pitch in pixels); samples
 * weighted by saturation x value, transparent ones (masked corners) skipped. 0 = no clear colour (grey, dark). */
Argb accent_dominant(const Uint32 *px, int w, int h, int pitch);
/* The raw colour made usable as an accent: Oklch chroma 0.10..0.20, lightness 0.50..0.68, darker in steps until white
 * keeps 3:1 against it (the button's text is on_color: white, or #111 on the lighter ones). 0 stays 0. */
Argb accent_clamp(Argb raw);

/* What a picture tells about a channel. kind 0 = its avatar (preferred), 1 = a stream picture (fallback). Cheap when
 * the colour is known; otherwise it looks the picture up again only after another picture arrived (img_version). */
void accent_learn(const char *login, const char *url, const ImgReq *rq, int kind);
/* The page that shows this channel owns the stream accent while it is on top (or under an overlay); owner = its
 * Screen.gen. Called from draw(); a new channel starts a 300 ms Oklab cross-fade. */
void accent_follow(unsigned owner, const char *login);
/* The accent of login for a part that is not the page's (the player's progress bar), or fallback. */
Argb accent_for(const char *login, Argb fallback);

Argb accent_primary(void);         /* the primary button's fill: the stream's colour or T.c.accent */
Argb accent_on_primary(void);      /* its text colour (on_color of accent_primary) */
Argb accent_ring(void);            /* the focus frame of buttons while a stream owns the accent, 0 = the theme's */
/* 1 = c may stand in for the focus frame: built-in skin other than contrast, no own focus colour, >= 3:1 against
 * T.c.background. Cached per (c, theme_gen). */
int  accent_ring_allowed(Argb c);

void accent_frame(void);           /* app.c before every frame: drops the stream accent when its page left */

/* placeholder.c: the gradient in r (radius_px rounded corners, or a circle), seeded by a name; label = small centred
 * text (NULL = none). Colours once per (name, theme), the shape's alpha ramp baked once per size. */
void placeholder_art(Rectf r, float radius_px, int circle, const char *seed, const char *label);
/* Oklch helpers shared with placeholder.c: a colour from L, C, hue (radians), into the gamut by lowering C; L of c */
Argb  accent_oklch(double L, double C, double hue);
double accent_lightness(Argb c);

#endif
