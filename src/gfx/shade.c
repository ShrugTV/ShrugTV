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
enum { GFXK_RRECT = 1, GFXK_RING, GFXK_GLOW, GFXK_POLY, GFXK_SHADE, GFXK_RADIAL, GFXK_ARC };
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
void     gfxi_turn_dev(SDL_Texture *t, const SDL_Rect *dst, double deg, Argb c);   /* turned about its middle */
int      gfxi_geom(SDL_Texture *t, const SDL_Vertex *v, int nv, const int *idx, int ni);   /* 1 = drawn */
int      gfxi_walking(void);                                   /* a panel is got ready, nothing is drawn (gfx_cached_panel) */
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

static void shade_draw(Rectf r, const Shade *sh, Argb tint)
{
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
    /* never left out (gfx_defer): 0.1 ms of work, and a picture without its scrim would flash */
    if (!b) {
        b = gfxi_cache_put(GFXK_SHADE, &key, sizeof key, bake_strip(sh));
        int solid = 1;
        for (int i = 0; i < key.n; i++) solid &= ARGB_A(key.c[i]) == 255;
        if (b && solid) SDL_SetTextureBlendMode(b->tex, SDL_BLENDMODE_NONE);     /* copied: gfxi_copy_dev */
    }
    if (b) {
        /* the middle row (column) of the 2-texel strip: no filtering across its thin side */
        SDL_Rect src = sh->horizontal ? (SDL_Rect){ 0, 0, b->w, 1 } : (SDL_Rect){ 0, 0, 1, b->h };
        SDL_Rect d = gfxi_dev(s);
        gfxi_copy_dev(b->tex, &src, &d, gfxi_faded(tint));
    }
    gfxi_note("shade", s, sh->s[0].c & tint);
}

void gfx_shade(Rectf r, const Shade *sh)
{
    ASSERT_MAIN();
    shade_draw(r, sh, 0xFFFFFFFFu);
}

typedef struct { Argb centre, edge; } RKey;

void gfx_radial(float cx, float cy, float radius_px, Argb centre, Argb edge)
{
    ASSERT_MAIN();
    Rectf s = gfxi_apply(rectf(cx - radius_px, cy - radius_px, 2 * radius_px, 2 * radius_px));
    if (gfxi_skip() || radius_px <= 0) { gfxi_note("radial", s, centre); return; }
    RKey key = { centre, edge };
    const GfxBaked *b = gfxi_cache_get(GFXK_RADIAL, &key, sizeof key);
    if (!b && !gfx_defer()) {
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

/* ---- the page background ---- */

#define TINT_A 0.10f                      /* TINT: the accent's alpha in the page's centre, 0 at TINT_R px */
#define TINT_R 1600.0f                    /* Compose's radius is in px */
#define FADE_BAND 64.0f
#define TINT_STEP 16                      /* px of the page per texel of its baked picture */

static Rectf page_frame;                  /* frame px: the page gfx_page_part drew last (gfx_page_fade); w 0 = none yet */

/* the skin's surface, not the stream's (theme_stream_tint): the gradient stays one bake per skin, as backdrop.c's */
static Argb page_top(void) { return (T.page_top ? T.page_top : T.c.surface) | 0xFF000000u; }

PageLook gfx_page_look(void)
{
    PageLook l = { (int)T.s.background, T.c.background | 0xFF000000u, 0, 0 };
    if (l.kind == BG_GRADIENT) l.top = page_top();
    if (l.kind == BG_TINT) l.accent = T.c.accent | 0xFF000000u;
    return l;
}

Argb gfx_page_look_color(const PageLook *l, Rectf page, float x, float y)
{
    if (l->kind == BG_GRADIENT) return shade_mix(l->top, l->bg, page.h > 0 ? (y - page.y) / page.h : 1);
    if (l->kind == BG_TINT) {
        float dx = x - page.x - page.w / 2, dy = y - page.y - page.h / 2, d = sqrtf(dx * dx + dy * dy) / TINT_R;
        return shade_mix(l->bg, l->accent, d < 1 ? (float)lroundf(TINT_A * 255) / 255.0f * (1 - d) : 0);
    }
    return l->bg;
}

Argb gfx_page_color(Rectf page, float x, float y)
{
    PageLook l = gfx_page_look();
    return gfx_page_look_color(&l, page, x, y);
}

/* TINT: background, then accent alpha 0.10 -> transparent, centred in the page. Both baked into one picture without
 * alpha (120 x 68 for the whole screen): the radial blended over the fill took 24 ms a frame in the software renderer
 * and two passes over the whole page on a TV's GPU. */
static void tint_page(Rectf page, Rectf r)
{
    struct { PageLook look; int w, h; float pw, ph; } key;
    memset(&key, 0, sizeof key);
    key.look = gfx_page_look();
    key.w = (int)ceilf(page.w / TINT_STEP);
    key.h = (int)ceilf(page.h / TINT_STEP);
    key.pw = page.w;
    key.ph = page.h;
    if (key.w < 2) key.w = 2;
    if (key.h < 2) key.h = 2;
    if (gfxi_skip() || r.w <= 0 || r.h <= 0) return;
    const GfxBaked *b = gfxi_cache_get(GFXK_RADIAL, &key, sizeof key);
    if (!b && !gfx_defer()) {
        SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, key.w, key.h, 32, SDL_PIXELFORMAT_ARGB8888);
        Rectf at0 = rectf(0, 0, page.w, page.h);
        if (sf)
            for (int y = 0; y < key.h; y++)
                for (int x = 0; x < key.w; x++)
                    ((Uint32 *)((Uint8 *)sf->pixels + (size_t)y * (size_t)sf->pitch))[x] =
                        gfx_page_look_color(&key.look, at0, (x + 0.5f) * page.w / (float)key.w,
                                            (y + 0.5f) * page.h / (float)key.h);
        b = gfxi_cache_put(GFXK_RADIAL, &key, sizeof key, sf);
        if (b) SDL_SetTextureBlendMode(b->tex, SDL_BLENDMODE_NONE);
    }
    if (!b) { gfx_fill(r, T.c.background); return; }
    int cut = r.x > page.x || r.y > page.y || r.x + r.w < page.x + page.w || r.y + r.h < page.y + page.h;
    if (cut) gfx_push_clip(r);
    Rectf s = gfxi_apply(page);
    SDL_Rect d = gfxi_dev(s);
    if (!gfxi_skip()) gfxi_copy_dev(b->tex, NULL, &d, gfxi_faded(0xFFFFFFFFu));
    gfxi_note("page", s, key.look.bg);
    if (cut) gfx_pop_clip();
}

void gfx_page_part(Rectf page, Rectf r)
{
    ASSERT_MAIN();
    page_frame = gfxi_apply(page);
    switch (T.s.background) {
    case BG_GRADIENT: {
        /* Brush.verticalGradient(surface, background) over the page's full height: one strip per skin, whatever part of
         * it shows */
        Shade sh;
        memset(&sh, 0, sizeof sh);
        sh.horizontal = 0;
        sh.from = 0;
        sh.to = 1;
        sh.n = 2;
        sh.s[0].pos = 0; sh.s[0].c = page_top();
        sh.s[1].pos = 1; sh.s[1].c = T.c.background;
        int cut = r.x > page.x || r.y > page.y || r.x + r.w < page.x + page.w || r.y + r.h < page.y + page.h;
        if (cut) gfx_push_clip(r);
        gfx_shade(page, &sh);
        if (cut) gfx_pop_clip();
        break;
    }
    case BG_TINT:
        tint_page(page, r);
        break;
    default:
        gfx_fill(r, T.c.background);
        break;
    }
}

void gfx_page_background(Rectf r) { gfx_page_part(r, r); }

/* On a page of one colour this is that shade. On the others a white strip, tinted in bands of FADE_BAND px (the page
 * changes by about one level in that), so neither a scrolling row nor another row bakes anything. */
void gfx_page_fade(Rectf r, const Shade *sh)
{
    ASSERT_MAIN();
    if (!sh) return;
    int solid = T.s.background == BG_SOLID;
    Shade s = *sh;
    for (int i = 0; i < s.n && i < 6; i++) s.s[i].c = ARGB(ARGB_A(sh->s[i].c), solid ? T.c.background : 0xFFFFFFu);
    if (solid || s.n <= 0) { shade_draw(r, &s, 0xFFFFFFFFu); return; }
    Rectf page = page_frame.w > 0 ? page_frame : rectf(0, 0, SCREEN_W, SCREEN_H);
    for (float y = 0; y < r.h; y += FADE_BAND) {
        Rectf band = rectf(r.x, r.y + y, r.w, r.h - y < FADE_BAND ? r.h - y : FADE_BAND), f = gfxi_apply(band);
        shade_draw(band, &s, gfx_page_color(page, f.x, f.y + f.h / 2));
    }
}
