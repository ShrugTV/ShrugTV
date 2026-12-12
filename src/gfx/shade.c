/*
 * shade.c (P03): baked gradients (Android BakedShade, theme.md 3.5), the baked radial glow (splash, theme TINT) and
 * the page background (themeBackground, theme.md 3.4).
 *
 * A linear Shade varies along one axis only, so it is baked as a strip (192 x 2 texels across, 2 x 108 down: the
 * resolution of Android's 192 x 108 bitmap along the gradient) and stretched with linear filtering, which gives the
 * same pixels as stretching the full bitmap. Colours are interpolated premultiplied, like Android's gradient shaders
 * (frameworks/base libs/hwui/jni/Shader.cpp passes SkGradientShader::kInterpolateColorsInPremul_Flag to linear and
 * radial gradients), so a stop of transparent black only fades the other colour out and never darkens it; the texel
 * is stored unpremultiplied for SDL's straight-alpha blend. The colour before the first and after the last stop is
 * held. Cached app-wide by the stops (gfx.c's shape cache, kinds SHADE/RADIAL).
 */
#include "gfx.h"
#include "app.h"
#include "theme.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* ---- internal to src/gfx (gfx.c defines, shape.c and shade.c use); the package owns no private header, so this
 * block is repeated in each of the three files: keep the copies identical ---- */
enum { GFXK_RRECT = 1, GFXK_RING, GFXK_GLOW, GFXK_POLY, GFXK_SHADE, GFXK_RADIAL };
typedef struct { SDL_Texture *tex; int w, h; } GfxBaked;
const GfxBaked *gfxi_cache_get(int kind, const void *key, size_t n);
const GfxBaked *gfxi_cache_put(int kind, const void *key, size_t n, SDL_Surface *s);   /* frees s */
float    gfxi_scale(void);                                     /* scale of the transform */
Rectf    gfxi_apply(Rectf r);                                  /* local px -> frame px */
int      gfxi_skip(void);                                      /* empty clip or alpha 0: draw nothing */
Argb     gfxi_faded(Argb c);                                   /* alpha stack applied */
void     gfxi_note(const char *kind, Rectf frame_r, Argb c);   /* draw log, frame px */
SDL_Rect gfxi_dev(Rectf frame_r);                              /* rounded rect on the current target */
void     gfxi_fill_dev(const SDL_Rect *d, Argb c);             /* c already faded */
void     gfxi_copy_dev(SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst, Argb c);   /* c already faded */
int      gfxi_geom(SDL_Texture *t, const SDL_Vertex *v, int nv, const int *idx, int ni);   /* 1 = drawn */
int      gfxi_defer(void);                                     /* 1: do not bake now, the next frame does (gfx_defer_begin) */
/* ---- end of the internal block ---- */

/* Not static so tests/test_shape.c can check them. */
Argb shade_mix(Argb a, Argb b, float f);
Argb shade_at(const Shade *s, float t);

#define SHADE_W 192               /* BakedShade.kt: a tenth of 1080p in both directions */
#define SHADE_H 108
#define RADIAL_N 256

Argb shade_mix(Argb a, Argb b, float f)
{
    if (f <= 0) return a;
    if (f >= 1) return b;
    /* premultiplied interpolation (Android), the result unpremultiplied for SDL's straight-alpha textures */
    float aa = (float)(a >> 24) / 255.0f, ab = (float)(b >> 24) / 255.0f;
    float al = aa + (ab - aa) * f;
    long oa = lroundf(al * 255.0f);
    if (oa <= 0) return 0;
    Uint32 o = (Uint32)oa << 24;
    for (int i = 1; i < 4; i++) {
        float x = (float)((a >> (24 - 8 * i)) & 0xFF) * aa, y = (float)((b >> (24 - 8 * i)) & 0xFF) * ab;
        long c = lroundf((x + (y - x) * f) / al);
        o |= (Uint32)(c < 0 ? 0 : c > 255 ? 255 : c) << (24 - 8 * i);
    }
    return o;
}

/* Colour at t (0..1 across the gradient's span), stops as in Android: held before the first and after the last. */
Argb shade_at(const Shade *s, float t)
{
    int n = s->n > 6 ? 6 : s->n;
    if (n <= 0) return 0;
    if (t <= s->s[0].pos) return s->s[0].c;
    for (int i = 1; i < n; i++)
        if (t <= s->s[i].pos) {
            float span = s->s[i].pos - s->s[i - 1].pos;
            return shade_mix(s->s[i - 1].c, s->s[i].c, span > 0 ? (t - s->s[i - 1].pos) / span : 1);
        }
    return s->s[n - 1].c;
}

typedef struct { int horizontal, n; float from, to, pos[6]; Argb c[6]; } SKey;

static SDL_Surface *bake_strip(const Shade *sh)
{
    int len = sh->horizontal ? SHADE_W : SHADE_H;
    int w = sh->horizontal ? len : 2, h = sh->horizontal ? 2 : len;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    float span = sh->to - sh->from;
    for (int i = 0; i < len; i++) {
        float u = (i + 0.5f) / len;                       /* texel centre, fraction of the rect */
        float t = span != 0 ? (u - sh->from) / span : (u < sh->from ? 0.0f : 1.0f);
        Argb c = shade_at(sh, t);
        for (int j = 0; j < 2; j++) {
            int x = sh->horizontal ? i : j, y = sh->horizontal ? j : i;
            ((Uint32 *)((Uint8 *)s->pixels + (size_t)y * (size_t)s->pitch))[x] = c;
        }
    }
    return s;
}

void gfx_shade(Rectf r, const Shade *sh)
{
    ASSERT_MAIN();
    Rectf s = gfxi_apply(r);
    if (!sh || sh->n <= 0) { gfxi_note("shade", s, 0); return; }
    if (gfxi_skip() || r.w <= 0 || r.h <= 0) { gfxi_note("shade", s, sh->s[0].c); return; }
    SKey key;
    memset(&key, 0, sizeof key);
    key.horizontal = sh->horizontal != 0;
    key.n = sh->n > 6 ? 6 : sh->n;
    key.from = sh->from;
    key.to = sh->to;
    for (int i = 0; i < key.n; i++) { key.pos[i] = sh->s[i].pos; key.c[i] = sh->s[i].c; }
    const GfxBaked *b = gfxi_cache_get(GFXK_SHADE, &key, sizeof key);
    if (!b && !gfxi_defer()) b = gfxi_cache_put(GFXK_SHADE, &key, sizeof key, bake_strip(sh));
    if (b) {
        /* the middle row (column) of the 2-texel strip: no filtering across its thin side */
        SDL_Rect src = sh->horizontal ? (SDL_Rect){ 0, 0, b->w, 1 } : (SDL_Rect){ 0, 0, 1, b->h };
        SDL_Rect d = gfxi_dev(s);
        gfxi_copy_dev(b->tex, &src, &d, gfxi_faded(0xFFFFFFFFu));
    }
    gfxi_note("shade", s, sh->s[0].c);
}

typedef struct { Argb centre, edge; } RKey;

void gfx_radial(float cx, float cy, float radius_px, Argb centre, Argb edge)
{
    ASSERT_MAIN();
    Rectf s = gfxi_apply(rectf(cx - radius_px, cy - radius_px, 2 * radius_px, 2 * radius_px));
    if (gfxi_skip() || radius_px <= 0) { gfxi_note("radial", s, centre); return; }
    RKey key = { centre, edge };
    const GfxBaked *b = gfxi_cache_get(GFXK_RADIAL, &key, sizeof key);
    if (!b && !gfxi_defer()) {
        SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, RADIAL_N, RADIAL_N, 32, SDL_PIXELFORMAT_ARGB8888);
        if (sf)
            for (int y = 0; y < RADIAL_N; y++)
                for (int x = 0; x < RADIAL_N; x++) {
                    float u = (x + 0.5f) / RADIAL_N * 2 - 1, v = (y + 0.5f) / RADIAL_N * 2 - 1;
                    ((Uint32 *)((Uint8 *)sf->pixels + (size_t)y * (size_t)sf->pitch))[x] =
                        shade_mix(centre, edge, sqrtf(u * u + v * v));
                }
        b = gfxi_cache_put(GFXK_RADIAL, &key, sizeof key, sf);
    }
    if (b) {
        SDL_Rect d = gfxi_dev(s);
        gfxi_copy_dev(b->tex, NULL, &d, gfxi_faded(0xFFFFFFFFu));
    }
    gfxi_note("radial", s, centre);
}

void gfx_page_background(Rectf r)
{
    ASSERT_MAIN();
    switch (T.s.background) {
    case BG_GRADIENT: {
        /* Brush.verticalGradient(surface, background) over the element's full height */
        Shade sh;
        memset(&sh, 0, sizeof sh);
        sh.horizontal = 0;
        sh.from = 0;
        sh.to = 1;
        sh.n = 2;
        sh.s[0].pos = 0; sh.s[0].c = T.c.surface;
        sh.s[1].pos = 1; sh.s[1].c = T.c.background;
        gfx_shade(r, &sh);
        break;
    }
    case BG_TINT:
        /* background, then accent alpha 0.10 -> transparent, centred, radius 1600 px (Compose's radius is in px) */
        gfx_fill(r, T.c.background);
        gfx_push_clip(r);
        gfx_radial(r.x + r.w / 2, r.y + r.h / 2, 1600, ARGB(lroundf(0.10f * 255), T.c.accent), 0x00000000u);
        gfx_pop_clip();
        break;
    default:
        gfx_fill(r, T.c.background);
        break;
    }
}
