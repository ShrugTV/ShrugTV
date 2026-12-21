/* CONTRACT v1 - owner: P00b, implemented by P03. Destination: src/gfx/gfx.h.
 * Drawing primitives (theme.md 3, 4.3-4.4; home.md 8.1.2; login_misc-v2) on SDL2's GLES2 renderer.
 * Performance rules:
 *  - nothing is rasterised per frame: corners, rings, glows, gradients and radial glows are baked ONCE on the CPU into
 *    small textures keyed by their parameters and drawn with colour/alpha mod (at most 9 copies per primitive);
 *  - SDL_RenderGeometry is looked up at run time (the TV's libSDL2 version is unknown); every primitive has a
 *    texture-only path; gfx_has_geometry() tells which one runs;
 *  - focus scale uses the transform stack, never a render target; gfx_layer_* (render targets) only for exact group
 *    alpha/scale and for cached panels; every SDL_SetRenderTarget counts in PerfStats.target_switches.
 * Main thread only (ASSERT_MAIN in the PC build). */
#ifndef SHRUG_GFX_H
#define SHRUG_GFX_H

#include "types.h"

int  gfx_init(SDL_Renderer *r);           /* probes SDL_RenderGeometry, render targets, max texture size */
SDL_Renderer *gfx_renderer(void);
int  gfx_has_geometry(void);
int  gfx_max_texture(void);               /* GLES max texture size (atlases and long texts split below it) */
void gfx_begin_frame(void);               /* app.c: resets per-frame counters, clears to T.c.background */
void gfx_end_frame(void);                 /* app.c: trims shape caches to budget */
void gfx_cache_clear(void);               /* corner radius / border width changed (theme_shape_gen) */

/* ---- state stacks: every primitive below is transformed by them ---- */
void gfx_push_clip(Rectf r);              /* intersects with the current clip (in transformed space) */
void gfx_pop_clip(void);
/* v1 append: the clip stack's depth now; for a level 1..depth the number of its push (0 = no
 * such level); the pushes so far. The desktop wheel tells by them whether a scroller's clip is still open (focus.c) */
int      gfx_clip_depth(void);
unsigned gfx_clip_serial(int level);
unsigned gfx_clip_pushes(void);
void gfx_push_translate(float dx, float dy);
void gfx_pop_translate(void);
void gfx_push_scale(float cx, float cy, float s);   /* about a centre (tv-material graphicsLayer) */
void gfx_pop_scale(void);
void gfx_push_alpha(float a);             /* multiplies the alpha of every primitive (cheap, per primitive) */
void gfx_pop_alpha(void);
/* Exact group alpha/scale (dimmed VOD card 0.4 over overlapping parts, splash exit scale 1.04): renders into a pooled
 * target. Returns 0 when render targets are unavailable. On 0 the caller draws inside its own gfx_push_alpha(alpha) /
 * gfx_pop_alpha() and still calls gfx_layer_end, which then does nothing:
 *     int layered = gfx_layer_begin(b);
 *     if (!layered) gfx_push_alpha(0.4f);
 *     draw_card(...);
 *     if (!layered) gfx_pop_alpha();
 *     gfx_layer_end(0.4f, 1.0f);
 * gfx_layer_end is called after every gfx_layer_begin, whatever it returned; layers nest at most 2 deep. */
int  gfx_layer_begin(Rectf bounds);
/* v1 append (P03): r in frame px under the current transform, cut to the clip; w = h = 0 when
 * nothing of it shows (pointer hit list). */
Rectf gfx_frame_rect(Rectf r);
/* v1 append (P03): a warm pass. Between begin and end nothing is drawn (an empty clip, no layer),
 * text_draw only queues the texts it has no texture for yet (text_trim renders them after the frame, under a time
 * budget) and img_get asks for nothing. For what is about to scroll in: the card past the row's edge, the row below
 * the page. Nests. */
void gfx_warm_begin(void);
void gfx_warm_end(void);
int  gfx_warming(void);
/* v1 append: a pass that nobody sees (home under the start splash) may leave things out. Once it
 * took us microseconds, shapes without a texture are not baked and texts without one go to the warm queue; what is
 * missing comes in the next pass. Never inside a render target: a cached layer is drawn once and would keep the gap.
 * gfx_defer_end returns how many shapes were left out. */
void gfx_defer_begin(int us);
int  gfx_defer_end(void);
int  gfx_deferring(void);                /* the pass is over its time */
void gfx_layer_end(float alpha, float scale);

/* ---- primitives (px of the 1920x1080 frame) ---- */
void gfx_fill(Rectf r, Argb c);
/* v1 append: n rects of one colour in one SDL_RenderFillRects call per 256 (the settings
 * preview's hills: 7000 single fills cost 62-76 ms on the TV). The drawlog gets one "rects" entry (their bounds). */
void gfx_fill_rects(const Rectf *r, int n, Argb c);
void gfx_rrect(Rectf r, float radius_px, Argb c);                       /* AA corners from cached quarter textures */
void gfx_rrect_stroke(Rectf r, float radius_px, float width_px, Argb c);    /* stroke inside the bounds */
void gfx_rrect_corners(Rectf r, float tl, float tr, float br, float bl, Argb c);   /* per-corner radii (sheets) */
void gfx_circle(float cx, float cy, float r, Argb c);
void gfx_circle_stroke(float cx, float cy, float r, float width_px, Argb c);
void gfx_line(float x0, float y0, float x1, float y1, float width_px, int round_caps, Argb c);
void gfx_poly(const SDL_FPoint *pts, int n, Argb c);                    /* convex; geometry or cached raster */
void gfx_glow(Rectf r, float radius_px, float blur_px, Argb c);         /* 9-slice Gaussian, sigma 0.577*blur+0.5 */
void gfx_scrim(Argb c);                                                 /* full frame, honours the clip */
void gfx_punch(Rectf r);                                                /* alpha 0, BLENDMODE_NONE: video shows */

/* Gradients: Android BakedShade (192x108 bake, stretched), cached by stops. */
typedef struct { float pos; Argb c; } GradStop;
typedef struct { int horizontal; float from, to; /* fraction of the rect */ int n; GradStop s[6]; } Shade;
void gfx_shade(Rectf r, const Shade *s);
void gfx_radial(float cx, float cy, float radius_px, Argb centre, Argb edge);   /* splash glow, baked */
void gfx_page_background(Rectf r);       /* T.s.background SOLID / GRADIENT / TINT (theme.md 3.4) */

/* Textures (images, icons, QR, layers). tint 0xFFFFFFFF = none; alpha of tint and the alpha stack apply. */
void gfx_tex(SDL_Texture *t, const SDL_Rect *src, Rectf dst, Argb tint);
void gfx_tex_crop(SDL_Texture *t, int tw, int th, Rectf dst, Argb tint);   /* ContentScale.Crop, centred */
/* v1 append: device px per frame px of the window. The Windows app's window is rarely 1920x1080
 * and SDL scales the frame to it; text and icons rasterise at this scale so they stay sharp. Read from the renderer
 * in every gfx_begin_frame (the window size and the letterbox can change any time); always 1 on the TV and Android. */
float gfx_px_scale(void);
/* A texture rasterised at gfx_px_scale(): dst is its size in frame px (texture px / scale). On the window and under a
 * pure translation its top-left snaps to a whole device pixel, so every texel lands on one pixel; inside a layer or a
 * focus scale it is drawn like gfx_tex. With scale 1 it is gfx_tex(t, NULL, dst, tint). */
void gfx_tex_px(SDL_Texture *t, Rectf dst, Argb tint);

/* Cached layers: an offscreen texture for a complex, rarely changing panel (settings preview, stats charts). */
typedef struct Layer Layer;
Layer *gfx_cached_layer(uint64_t key, int w, int h);    /* LRU within BUDGET_LAYER */
int  gfx_cached_begin(Layer *l, unsigned content_gen);  /* 1 = content changed: draw into it now, then _end */
void gfx_cached_end(void);
void gfx_cached_draw(Layer *l, Rectf dst, float alpha);
void gfx_cached_free(Layer *l);                         /* gives its target back now (NULL: nothing) */

/* Texture bookkeeping: every texture the foundation creates goes through these (PerfStats). */
SDL_Texture *gfx_create_texture(SDL_Surface *s);        /* counts tex_creations/uploads/bytes */
void gfx_destroy_texture(SDL_Texture *t, size_t bytes);

/* Test support (PC): a log of every primitive (kind, final rect after transforms, colour, text, tag) for testdrive
 * geometry asserts ("assert text \"Ansehen\" x=230+-2 y=286+-2"). */
void gfx_drawlog_enable(int on);
void gfx_tag(const char *tag);            /* names the following primitives until the next tag (NULL ends) */
void gfx_drawlog_note(const char *kind, Rectf r, Argb c, const char *text);   /* used by text/img/icons */

#endif
