/* NEEDS-CONTRACT: gfx.h app.h theme.h */
/* LINK: shade.c backdrop.c */
/*
 * Unit test of the baked shapes (src/gfx/shape.c) and gradients (src/gfx/shade.c), P03:
 *  - the coverage maths against numeric integration (disc/rect area, rounded rect, polygon);
 *  - baked masks: symmetry, area, the ring and the glow;
 *  - the quadrant glow bake against the straight double convolution it replaced (alpha within 1/255), timed;
 *  - slicing: replaying the recorded draw calls of a 9-slice / 3-slice gives exactly the pixels of a full bake;
 *  - caching: one bake per shape, none more while a focus scale runs (keys in local px);
 *  - whole-shape bakes without geometry (SHRUG_GFX_WHOLE=0 turns them off for the tests above): one call, the same
 *    pixels, no bake per frame for a width that changes every frame, none under a focus scale, with geometry or above
 *    the size limit;
 *  - gradients: stops held outside, premultiplied interpolation (Android), the page background styles, a part of the
 *    page and a fade into it, the picture backdrop's gradient on a light, a dark and two graded pages.
 * gfx.c's internals and the few SDL calls are faked here (the test links no SDL and has no renderer).
 */
#define SDL_MAIN_HANDLED
#include "gfx.h"
#include "app.h"
#include "backdrop.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- the internal block of src/gfx (see gfx.c) ---- */
enum { GFXK_RRECT = 1, GFXK_RING, GFXK_GLOW, GFXK_POLY, GFXK_SHADE, GFXK_RADIAL, GFXK_ARC };
typedef struct { SDL_Texture *tex; int w, h; } GfxBaked;

double shape_disc_area(double cx, double cy, double r, double x0, double y0, double x1, double y1);
double shape_rrect_cov(double px, double py, double w, double h, const double rad[4]);
double shape_poly_cov(const double *xy, int n, double px, double py);
void   shape_fit_radii(float w, float h, float rad[4]);
SDL_Surface *shape_bake_glow(int cw, int ch, int pad, float r, float sigma);
Argb   shade_mix(Argb a, Argb b, float f);
Argb   shade_at(const Shade *s, float t);

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- fakes: SDL surfaces ---- */
SDL_Surface *SDL_CreateRGBSurfaceWithFormat(Uint32 flags, int w, int h, int depth, Uint32 format)
{
    (void)flags; (void)depth; (void)format;
    SDL_Surface *s = calloc(1, sizeof *s);
    s->w = w; s->h = h; s->pitch = w * 4;
    s->pixels = calloc((size_t)w * (size_t)h, 4);
    return s;
}
int SDL_FillRect(SDL_Surface *s, const SDL_Rect *r, Uint32 c)
{
    (void)r;
    for (int i = 0; i < s->w * s->h; i++) ((Uint32 *)s->pixels)[i] = c;
    return 0;
}
void SDL_FreeSurface(SDL_Surface *s) { if (s) { free(s->pixels); free(s); } }
void *SDL_calloc(size_t n, size_t sz) { return calloc(n, sz); }
void SDL_free(void *p) { free(p); }

/* ---- fakes: the kernel and theme ---- */
static PerfStats perf;
PerfStats *app_perf_mut(void) { return &perf; }
void app_dirty(void) { }
/* bgload.h without its thread */
void bgload(SDL_Surface *(*make)(void *), void (*done)(void *, SDL_Surface *), void *ud) { done(ud, make(ud)); }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); exit(1); }
Theme T;

/* ---- fakes: gfx.c internals (cache, transform, draw calls recorded) ---- */
typedef struct { int kind; size_t n; unsigned char key[200]; GfxBaked b; SDL_Surface *s; } Ent;
static Ent ents[256];
static int n_ents, puts_n;
static float scale_ = 1, tx_, ty_;
static int geom_on;

typedef struct { int fill; SDL_Texture *tex; SDL_Rect src, dst; Argb c; } Call;
static Call calls[256];
static int n_calls, n_geom;

static void reset_calls(void) { n_calls = 0; n_geom = 0; }

const GfxBaked *gfxi_cache_get(int kind, const void *key, size_t n)
{
    for (int i = 0; i < n_ents; i++)
        if (ents[i].kind == kind && ents[i].n == n && !memcmp(ents[i].key, key, n)) return &ents[i].b;
    return NULL;
}
const GfxBaked *gfxi_cache_put(int kind, const void *key, size_t n, SDL_Surface *s)
{
    if (!s || n > sizeof ents[0].key || n_ents == 256) return NULL;
    Ent *e = &ents[n_ents++];
    e->kind = kind; e->n = n; memcpy(e->key, key, n);
    e->s = s;                                   /* kept: the "texture" is the surface */
    e->b.tex = (SDL_Texture *)s; e->b.w = s->w; e->b.h = s->h;
    puts_n++;
    return &e->b;
}
float gfxi_scale(void) { return scale_; }
Rectf gfxi_apply(Rectf r) { return rectf(scale_ * r.x + tx_, scale_ * r.y + ty_, scale_ * r.w, scale_ * r.h); }
int gfxi_skip(void) { return 0; }
int gfx_defer(void) { return 0; }
static int catching_up;
int gfx_catching_up(void) { return catching_up; }
int gfxi_walking(void) { return 0; }
int gfx_deferring(void) { return 0; }
Argb gfxi_faded(Argb c) { return c; }
static char last_kind[16];
static Rectf last_note;
void gfxi_note(const char *kind, Rectf r, Argb c) { (void)c; snprintf(last_kind, sizeof last_kind, "%s", kind); last_note = r; }
SDL_Rect gfxi_dev(Rectf r)
{
    SDL_Rect o;
    o.x = (int)lroundf(r.x); o.y = (int)lroundf(r.y);
    o.w = (int)lroundf(r.x + r.w) - o.x; o.h = (int)lroundf(r.y + r.h) - o.y;
    return o;
}
void gfxi_fill_dev(const SDL_Rect *d, Argb c)
{
    if (n_calls < 256) { calls[n_calls].fill = 1; calls[n_calls].dst = *d; calls[n_calls].c = c; n_calls++; }
}
void gfxi_copy_dev(SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst, Argb c)
{
    if (n_calls >= 256) return;
    Call *k = &calls[n_calls++];
    k->fill = 0; k->tex = t; k->dst = *dst; k->c = c;
    if (src) k->src = *src;
    else { SDL_Surface *s = (SDL_Surface *)t; k->src.x = k->src.y = 0; k->src.w = s->w; k->src.h = s->h; }
}
static double last_deg;
void gfxi_turn_dev(SDL_Texture *t, const SDL_Rect *dst, double deg, Argb c)
{
    gfxi_copy_dev(t, NULL, dst, c);
    last_deg = deg;
}
int gfx_has_geometry(void) { return geom_on; }
int gfxi_geom(SDL_Texture *t, const SDL_Vertex *v, int nv, const int *idx, int ni)
{
    (void)t; (void)v; (void)nv; (void)idx; (void)ni;
    if (geom_on) n_geom++;
    return geom_on;
}

/* gfx.c functions shade.c calls */
static int n_fill, n_clip, n_unclip;
void gfx_fill(Rectf r, Argb c) { (void)r; (void)c; n_fill++; }
static Rectf last_clip;
void gfx_push_clip(Rectf r) { last_clip = r; n_clip++; }
void gfx_pop_clip(void) { n_unclip++; }

/* and backdrop.c: the "texture" is a copy of the surface */
static SDL_Surface *made;
static int made_n;
SDL_Texture *gfx_create_texture(SDL_Surface *s)
{
    made = SDL_CreateRGBSurfaceWithFormat(0, s->w, s->h, 32, 0);
    memcpy(made->pixels, s->pixels, (size_t)s->pitch * (size_t)s->h);
    made_n++;
    return (SDL_Texture *)made;
}
void gfx_destroy_texture(SDL_Texture *t, size_t bytes) { (void)bytes; SDL_FreeSurface((SDL_Surface *)t); }
void gfx_tex(SDL_Texture *t, const SDL_Rect *src, Rectf dst, Argb tint) { (void)t; (void)src; (void)dst; (void)tint; }
int SDL_SetTextureBlendMode(SDL_Texture *t, SDL_BlendMode m) { (void)t; (void)m; return 0; }
const char *SDL_GetHint(const char *name) { (void)name; return NULL; }
SDL_bool SDL_SetHint(const char *name, const char *value) { (void)name; (void)value; return SDL_TRUE; }

/* ---- helpers ---- */

static double num_disc(double cx, double cy, double r, double x0, double y0, double x1, double y1, int n)
{
    double s = 0, dx = (x1 - x0) / n, dy = (y1 - y0) / n;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            double x = x0 + (i + 0.5) * dx - cx, y = y0 + (j + 0.5) * dy - cy;
            if (x * x + y * y <= r * r) s += dx * dy;
        }
    return s;
}

static Uint8 alpha_at(SDL_Surface *s, int x, int y) { return (Uint8)(((Uint32 *)s->pixels)[y * s->w + x] >> 24); }

/* Replays the recorded calls of one shape into an alpha canvas (scale 1: tiles 1:1, slices stretched). */
static void replay(Uint8 *out, int w, int h, int ox, int oy)
{
    memset(out, 0, (size_t)w * (size_t)h);
    for (int i = 0; i < n_calls; i++) {
        Call *k = &calls[i];
        for (int y = 0; y < k->dst.h; y++)
            for (int x = 0; x < k->dst.w; x++) {
                int X = k->dst.x + x - ox, Y = k->dst.y + y - oy;
                if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
                Uint8 a = 255;
                if (!k->fill) {
                    SDL_Surface *s = (SDL_Surface *)k->tex;
                    int sx = k->src.x + (k->src.w == k->dst.w ? x : x * k->src.w / k->dst.w);
                    int sy = k->src.y + (k->src.h == k->dst.h ? y : y * k->src.h / k->dst.h);
                    a = alpha_at(s, sx, sy);
                }
                if (out[Y * w + X]) printf("  overlap at %d,%d\n", X, Y);
                out[Y * w + X] = a;
            }
    }
}

/* The replayed pixels of the rrect (w x h at 10,20, radii rad, stroke sw) against a direct evaluation. */
static int slice_matches(int w, int h, const float rad_in[4], float sw)
{
    float rad[4];
    memcpy(rad, rad_in, sizeof rad);
    shape_fit_radii((float)w, (float)h, rad);
    Uint8 *img = malloc((size_t)w * (size_t)h);
    replay(img, w, h, 10, 20);
    double ro[4], ri[4];
    for (int i = 0; i < 4; i++) { ro[i] = rad[i]; ri[i] = rad[i] - sw > 0 ? rad[i] - sw : 0; }
    int bad = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double c = shape_rrect_cov(x, y, w, h, ro);
            if (sw > 0) c -= shape_rrect_cov(x - sw, y - sw, w - 2 * sw, h - 2 * sw, ri);
            int want = (int)lround(c * 255);
            if (abs(want - img[y * w + x]) > 0) {
                if (bad < 3) printf("  %dx%d r=%g sw=%g: px %d,%d got %d want %d\n", w, h, rad[0], sw, x, y,
                                    img[y * w + x], want);
                bad++;
            }
        }
    free(img);
    return bad == 0;
}

/* ---- tests ---- */

static void test_disc(void)
{
    /* whole disc over a grid of pixels = pi r^2; fractional centres and radii */
    double cs[][3] = { { 10, 10, 7 }, { 10.3, 9.6, 6.6 }, { 0.5, 0.5, 0.4 }, { 20, 3.25, 13.6 } };
    for (int k = 0; k < 4; k++) {
        double s = 0;
        for (int y = -30; y < 50; y++)
            for (int x = -30; x < 50; x++) s += shape_disc_area(cs[k][0], cs[k][1], cs[k][2], x, y, x + 1, y + 1);
        CHECK(fabs(s - M_PI * cs[k][2] * cs[k][2]) < 1e-7, "disc %d sums to %.12f", k, s);
    }
    /* single pixels in every quadrant against numeric integration (max error in LSB of 255) */
    double worst = 0;
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 24; x++) {
            double a = shape_disc_area(12.3, 11.7, 9.4, x, y, x + 1, y + 1);
            double b = num_disc(12.3, 11.7, 9.4, x, y, x + 1, y + 1, 400);
            if (fabs(a - b) > worst) worst = fabs(a - b);
        }
    CHECK(worst * 255 < 0.2, "disc vs numeric: %.4f LSB", worst * 255);
    CHECK(shape_disc_area(5, 5, 3, 4, 4, 5, 5) == 1.0, "pixel inside");
    CHECK(shape_disc_area(5, 5, 3, 0, 0, 1, 1) == 0.0, "pixel outside");
}

static void test_rrect_cov(void)
{
    double rad[4] = { 20, 20, 20, 20 };
    double s = 0;
    for (int y = 0; y < 80; y++)
        for (int x = 0; x < 120; x++) s += shape_rrect_cov(x, y, 120, 80, rad);
    CHECK(fabs(s - (120.0 * 80 - (4 - M_PI) * 400)) < 1e-6, "rrect area %.6f", s);
    /* mirror symmetry of the four corners */
    int asym = 0;
    for (int y = 0; y < 80; y++)
        for (int x = 0; x < 120; x++) {
            double a = shape_rrect_cov(x, y, 120, 80, rad);
            if (fabs(a - shape_rrect_cov(119 - x, y, 120, 80, rad)) > 1e-9 ||
                fabs(a - shape_rrect_cov(x, 79 - y, 120, 80, rad)) > 1e-9) asym++;
        }
    CHECK(asym == 0, "rrect asymmetric in %d px", asym);
    float fr[4] = { 80, 80, 80, 80 };
    shape_fit_radii(200, 80, fr);
    CHECK(fabsf(fr[0] - 40) < 1e-6f, "radii fit to half the height: %g", fr[0]);
    float fr2[4] = { 100, 0, 100, 0 };
    shape_fit_radii(160, 160, fr2);
    CHECK(fabsf(fr2[0] - 100) < 1e-6f, "diagonal radii need no fit: %g", fr2[0]);
}

static void test_poly_cov(void)
{
    double sq[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
    CHECK(fabs(shape_poly_cov(sq, 4, 0, 0) - 1) < 1e-12, "unit square");
    double tri[6] = { 0, 0, 1, 0, 0, 1 };
    CHECK(fabs(shape_poly_cov(tri, 3, 0, 0) - 0.5) < 1e-12, "half pixel");
    double hex[12] = { 10, 2, 16, 4.5, 16, 11.5, 10, 14, 4, 11.5, 4, 4.5 };
    double s = 0;
    for (int y = 0; y < 16; y++) for (int x = 0; x < 20; x++) s += shape_poly_cov(hex, 6, x, y);
    double area = 0;
    for (int i = 0; i < 6; i++) area += hex[2 * i] * hex[2 * ((i + 1) % 6) + 1] - hex[2 * ((i + 1) % 6)] * hex[2 * i + 1];
    CHECK(fabs(s - fabs(area) / 2) < 1e-9, "hexagon area %.9f vs %.9f", s, fabs(area) / 2);
}

static void test_slices(void)
{
    float r20[4] = { 20, 20, 20, 20 };
    /* card 320x180 r20: 9-slice (4 corners, 4 edges, centre fill) */
    reset_calls();
    gfx_rrect(rectf(10, 20, 320, 180), 20, 0xFFFFFFFFu);
    CHECK(n_calls == 9, "9-slice: %d calls", n_calls);
    CHECK(slice_matches(320, 180, r20, 0), "9-slice pixels");
    /* pill 200x80 r40: sliced across only */
    float r40[4] = { 40, 40, 40, 40 };
    reset_calls();
    gfx_rrect(rectf(10, 20, 200, 80), 40, 0xFFFFFFFFu);
    CHECK(n_calls == 3, "3-slice pill: %d calls", n_calls);
    CHECK(slice_matches(200, 80, r40, 0), "pill pixels");
    /* circle 97: baked at its size */
    float r485[4] = { 48.5f, 48.5f, 48.5f, 48.5f };
    reset_calls();
    gfx_circle(10 + 48.5f, 20 + 48.5f, 48.5f, 0xFFFFFFFFu);
    CHECK(n_calls == 1, "circle: %d calls", n_calls);
    CHECK(slice_matches(97, 97, r485, 0), "circle pixels");
    CHECK(!strcmp(last_kind, "circle"), "circle logged as %s", last_kind);
    /* fractional radius, per-corner radii, strokes */
    float r136[4] = { 13.6f, 13.6f, 13.6f, 13.6f };
    reset_calls();
    gfx_rrect(rectf(10, 20, 120, 80), 13.6f, 0xFFFFFFFFu);
    CHECK(slice_matches(120, 80, r136, 0), "radius 13.6 pixels");
    float rc[4] = { 4, 20, 40, 10 };
    reset_calls();
    gfx_rrect_corners(rectf(10, 20, 200, 120), 4, 20, 40, 10, 0xFFFFFFFFu);
    CHECK(slice_matches(200, 120, rc, 0), "per-corner pixels");
    reset_calls();
    gfx_rrect_stroke(rectf(10, 20, 320, 180), 20, 4, 0xFFFFFFFFu);
    CHECK(n_calls == 8, "ring 9-slice without centre: %d calls", n_calls);
    CHECK(slice_matches(320, 180, r20, 4), "ring pixels");
    reset_calls();
    gfx_rrect_stroke(rectf(10, 20, 120, 80), 20, 2.5f, 0xFFFFFFFFu);
    CHECK(slice_matches(120, 80, r20, 2.5f), "ring 2.5 px pixels");
    float r3[4] = { 3, 3, 3, 3 };
    reset_calls();
    gfx_rrect_stroke(rectf(10, 20, 120, 80), 3, 6, 0xFFFFFFFFu);
    CHECK(slice_matches(120, 80, r3, 6), "ring wider than its radius");
    /* with geometry: one call */
    geom_on = 1;
    reset_calls();
    gfx_rrect(rectf(10, 20, 320, 180), 20, 0xFFFFFFFFu);
    CHECK(n_geom == 1 && n_calls == 0, "geometry: %d geometry, %d other calls", n_geom, n_calls);
    geom_on = 0;
}

static void test_cache(void)
{
    int before = puts_n;
    gfx_rrect(rectf(0, 0, 320, 180), 20, 0xFF00FF00u);
    gfx_rrect(rectf(500, 300, 640, 360), 20, 0xFFFF0000u);   /* same corners, other size and colour */
    CHECK(puts_n == before, "a known corner bakes again (%d new)", puts_n - before);
    /* focus scale 1.0 -> 1.1: the same textures, only stretched */
    for (int i = 0; i <= 10; i++) {
        scale_ = 1.0f + 0.01f * i;
        tx_ = -100 * (scale_ - 1);
        reset_calls();
        gfx_rrect(rectf(100, 100, 320, 180), 20, 0xFFFFFFFFu);
        gfx_rrect_stroke(rectf(100, 100, 320, 180), 20, 4, 0xFFFFFFFFu);
        gfx_glow(rectf(100, 100, 320, 180), 20, 28, 0x8CFFFFFFu);
        gfx_circle(500, 500, 48.5f, 0xFFFFFFFFu);
    }
    int after_first = puts_n;
    for (int i = 0; i <= 10; i++) {
        scale_ = 1.0f + 0.01f * i;
        gfx_rrect(rectf(100, 100, 320, 180), 20, 0xFFFFFFFFu);
        gfx_rrect_stroke(rectf(100, 100, 320, 180), 20, 4, 0xFFFFFFFFu);
        gfx_glow(rectf(100, 100, 320, 180), 20, 28, 0x8CFFFFFFu);
        gfx_circle(500, 500, 48.5f, 0xFFFFFFFFu);
    }
    CHECK(puts_n == after_first, "scale animation bakes %d textures", puts_n - after_first);
    scale_ = 1;
    tx_ = 0;
}

/* a new frame: PerfStats.frames is the frame the whole-shape bakes count in */
static void next_frame(void) { perf.frames++; reset_calls(); }

static void test_whole(void)
{
    float r20[4] = { 20, 20, 20, 20 };
    perf.frames = 1000;
    int before = puts_n;
    reset_calls();
    gfx_rrect(rectf(10, 20, 300, 170), 20, 0xFFFFFFFFu);
    CHECK(n_calls == 1 && !calls[0].fill, "unscaled: one copy, %d calls", n_calls);
    CHECK(puts_n == before + 1, "one whole bake, %d", puts_n - before);
    CHECK(slice_matches(300, 170, r20, 0), "whole card pixels = slices");
    CHECK(!strcmp(last_kind, "rrect"), "whole card logged as %s", last_kind);
    next_frame();
    gfx_rrect(rectf(10.3f, 20, 300, 170), 20, 0xFF123456u);
    CHECK(n_calls == 1 && puts_n == before + 1, "other colour: %d calls, %d bakes", n_calls, puts_n - before);
    CHECK(calls[0].c == 0xFF123456u, "colour by modulation");
    /* many sizes of one family in one frame (badges of different widths): all whole at once */
    perf.frames += 20;
    reset_calls();
    for (int w = 60; w < 70; w++) gfx_rrect(rectf(10, 20, (float)w, 28), 4, 0xA6000000u);
    CHECK(n_calls == 10, "ten badge widths in one frame: %d calls", n_calls);
    /* the 2 MB a frame count textures, not drawings: a keyboard's 200 equal keys (19 KB each) stay whole */
    perf.frames += 20;
    reset_calls();
    for (int i = 0; i < 200; i++) gfx_rrect(rectf(10, 20, 67, 73), 12, 0xFFFFFFFFu);
    CHECK(n_calls == 200, "200 equal keys: %d calls", n_calls);
/* pill (3-slice), ring (8 slices), per-corner radii */
    float r40[4] = { 40, 40, 40, 40 };
    next_frame(); gfx_rrect(rectf(10, 20, 200, 80), 40, 0xFFFFFFFFu);
    next_frame(); gfx_rrect(rectf(10, 20, 200, 80), 40, 0xFFFFFFFFu);
    CHECK(n_calls == 1, "whole pill: %d calls", n_calls);
    CHECK(slice_matches(200, 80, r40, 0), "whole pill pixels");
    next_frame(); gfx_rrect_stroke(rectf(10, 20, 320, 180), 20, 4, 0xFFFFFFFFu);
    next_frame(); gfx_rrect_stroke(rectf(10, 20, 320, 180), 20, 4, 0xFFFFFFFFu);
    CHECK(n_calls == 1, "whole ring: %d calls", n_calls);
    CHECK(slice_matches(320, 180, r20, 4), "whole ring pixels");
    float rc[4] = { 4, 20, 40, 10 };
    next_frame(); gfx_rrect_corners(rectf(10, 20, 200, 120), 4, 20, 40, 10, 0xFFFFFFFFu);
    next_frame(); gfx_rrect_corners(rectf(10, 20, 200, 120), 4, 20, 40, 10, 0xFFFFFFFFu);
    CHECK(n_calls == 1, "whole per-corner: %d calls", n_calls);
    CHECK(slice_matches(200, 120, rc, 0), "whole per-corner pixels");
    float r136[4] = { 13.6f, 13.6f, 13.6f, 13.6f };
    perf.frames += 20;
    next_frame(); gfx_rrect(rectf(10, 20, 101, 28), 13.6f, 0xA6000000u);
    next_frame(); gfx_rrect(rectf(10, 20, 101, 28), 13.6f, 0xA6000000u);
    CHECK(n_calls == 1, "whole badge: %d calls", n_calls);
    CHECK(slice_matches(101, 28, r136, 0), "whole badge pixels");
    /* a width that changes every frame bakes its first size only, the size it stops at in its second frame */
    perf.frames += 20;
    before = puts_n;
    for (int i = 0; i < 30; i++) { next_frame(); gfx_rrect(rectf(10, 20, 400 + i, 120), 20, 0xFFFFFFFFu); }
    CHECK(puts_n == before + 1, "animated width bakes %d", puts_n - before);
    CHECK(n_calls == 9, "animated width sliced: %d calls", n_calls);
    next_frame(); gfx_rrect(rectf(10, 20, 429, 120), 20, 0xFFFFFFFFu);
    CHECK(n_calls == 1 && puts_n == before + 2, "settled width: %d calls, %d bakes", n_calls, puts_n - before);
    /* a page over several frames is no animation: the new sizes of its second frame are baked in it */
    catching_up = 1;
    next_frame(); gfx_rrect(rectf(10, 20, 431, 120), 20, 0xFFFFFFFFu);
    CHECK(n_calls == 1 && puts_n == before + 3, "second frame of a page: %d calls, %d bakes", n_calls, puts_n - before);
    catching_up = 0;
    /* focus scale, geometry, too large: sliced */
    scale_ = 1.1f;
    next_frame(); gfx_rrect(rectf(10, 20, 330, 180), 20, 0xFFFFFFFFu);
    next_frame(); gfx_rrect(rectf(10, 20, 330, 180), 20, 0xFFFFFFFFu);
    CHECK(n_calls == 9, "scaled: %d calls", n_calls);
    scale_ = 1;
    geom_on = 1;
    next_frame(); gfx_rrect(rectf(10, 20, 340, 180), 20, 0xFFFFFFFFu);
    next_frame(); gfx_rrect(rectf(10, 20, 340, 180), 20, 0xFFFFFFFFu);
    CHECK(n_geom == 1 && n_calls == 0, "geometry: %d geometry, %d calls", n_geom, n_calls);
    geom_on = 0;
    next_frame(); gfx_rrect(rectf(10, 20, 640, 360), 20, 0xFFFFFFFFu);
    next_frame(); gfx_rrect(rectf(10, 20, 640, 360), 20, 0xFFFFFFFFu);
    CHECK(n_calls == 9, "large: %d calls", n_calls);
}

/* the turning arc: one texture for every angle, one call a frame, the fade towards the tail */
static void test_arc(void)
{
    int before = puts_n;
    for (int i = 0; i < 60; i++) {
        next_frame();
        gfx_arc(500, 400, 72, 4, 97, 0.35f, i / 22.0f, 0xFFFFFFFFu);
        CHECK(n_calls == 1, "arc: %d calls", n_calls);
        CHECK(fabs(last_deg - fmod(i * 360 / 22.0, 360)) < 0.01, "arc turned by %g in step %d", last_deg, i);
    }
    CHECK(puts_n == before + 1, "a turning arc bakes %d textures", puts_n - before);
    CHECK(!strcmp(last_kind, "arc"), "arc logged as %s", last_kind);
    SDL_Surface *s = (SDL_Surface *)calls[0].tex;
    int m = s->w / 2;
    CHECK(s->w == s->h && s->w == calls[0].dst.w && calls[0].dst.x + m == 500 && calls[0].dst.y + m == 400,
          "arc %dx%d at %d,%d", s->w, s->h, calls[0].dst.x, calls[0].dst.y);
    /* full alpha at the leading end (right), about a third at the tail (97 degrees against the clock), none opposite */
    int lead = alpha_at(s, m + 71, m - 2), tail = alpha_at(s, m - 7, m - 72), off = alpha_at(s, m, m + 71);
    CHECK(lead > 245 && tail > 80 && tail < 105 && off == 0, "arc alpha: lead %d, tail %d, off %d", lead, tail, off);
    /* coverage: the area of a round-capped stroke, its outside row and column clear (it is turned with a filter) */
    int edge = 0;
    for (int i = 0; i < s->w; i++) edge += alpha_at(s, i, 0) + alpha_at(s, 0, i) + alpha_at(s, i, s->h - 1) + alpha_at(s, s->w - 1, i);
    CHECK(edge == 0, "arc touches its edge: %d", edge);
    next_frame();
    gfx_arc(500, 400, 72, 4, 97, 1.0f, 0, 0xFFFFFFFFu);
    s = (SDL_Surface *)calls[0].tex;
    double sum = 0, want = 72 * 97 * M_PI / 180 * 4 + M_PI * 4;
    for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) sum += alpha_at(s, x, y) / 255.0;
    CHECK(fabs(sum - want) < want * 0.01, "arc area %.1f, want %.1f", sum, want);
}

static void test_glow(void)
{
    reset_calls();
    gfx_glow(rectf(200, 160, 320, 180), 20, 28, 0x8CFFFFFFu);
    CHECK(!strcmp(last_kind, "glow"), "glow logged as %s", last_kind);
    CHECK(fabsf(last_note.x - 150) < 0.01f && fabsf(last_note.w - 420) < 0.01f, "glow rect %g %g", last_note.x,
          last_note.w);
    /* the baked tile: sigma 0.57735 * 28 + 0.5, pad 3 sigma; sum of alpha = area of the shape (blur keeps mass) */
    const GfxBaked *b = NULL;
    for (int i = 0; i < n_ents; i++) if (ents[i].kind == GFXK_GLOW) b = &ents[i].b;
    CHECK(b != NULL, "glow baked");
    if (!b) return;
    SDL_Surface *s = (SDL_Surface *)b->tex;
    int pad = 50, k = (b->w - 1) / 2;
    CHECK(b->w == b->h && k == 20 + 2 * pad + 1, "glow tile %dx%d", b->w, b->h);
    double sum = 0;
    for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) sum += alpha_at(s, x, y) / 255.0;
    int sw = s->w - 2 * pad;
    double area = (double)sw * sw - (4 - M_PI) * 400;
    CHECK(fabs(sum - area) / area < 0.01, "glow mass %.1f vs shape %.1f", sum, area);
    CHECK(alpha_at(s, k, k) == 255 && alpha_at(s, 0, 0) == 0, "glow centre %d corner %d", alpha_at(s, k, k),
          alpha_at(s, 0, 0));
    /* the profile across the edge falls monotonically and is the same in every column of the middle */
    int mono = 1;
    for (int y = 1; y < k; y++) if (alpha_at(s, k, y) < alpha_at(s, k, y - 1)) mono = 0;
    CHECK(mono, "glow edge profile not monotonic");
    int flat = 1;
    for (int y = 0; y < k; y++)
        if (alpha_at(s, k - 1, y) != alpha_at(s, k, y) || alpha_at(s, k + 1, y) != alpha_at(s, k, y)) flat = 0;
    CHECK(flat, "glow middle columns differ (stretched slice would show it)");
    CHECK(n_calls == 9, "glow 9-slice: %d calls", n_calls);
}

/* The glow bake before: the whole tile, two full passes, accumulated in double. */
static SDL_Surface *ref_bake_glow(int cw, int ch, int pad, float r, float sigma)
{
    int sw = cw - 2 * pad, sh = ch - 2 * pad;
    if (sw <= 0 || sh <= 0) return NULL;
    float *m = calloc((size_t)cw * (size_t)ch, sizeof(float));
    float *t = calloc((size_t)cw * (size_t)ch, sizeof(float));
    float *ker = calloc((size_t)(2 * pad + 1), sizeof(float));
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, cw, ch, 32, 0);
    double rad[4] = { r, r, r, r };
    if (rad[0] > sw / 2.0) rad[0] = rad[1] = rad[2] = rad[3] = sw / 2.0;
    if (rad[0] > sh / 2.0) rad[0] = rad[1] = rad[2] = rad[3] = sh / 2.0;
    for (int y = 0; y < sh; y++)
        for (int x = 0; x < sw; x++) m[(size_t)(y + pad) * cw + x + pad] = (float)shape_rrect_cov(x, y, sw, sh, rad);
    double sum = 0;
    for (int i = -pad; i <= pad; i++) sum += ker[i + pad] = (float)exp(-(double)i * i / (2.0 * sigma * sigma));
    for (int i = 0; i <= 2 * pad; i++) ker[i] = (float)(ker[i] / sum);
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            double a = 0;
            for (int i = -pad; i <= pad; i++) {
                int xx = x + i;
                if (xx >= 0 && xx < cw) a += ker[i + pad] * m[(size_t)y * cw + xx];
            }
            t[(size_t)y * cw + x] = (float)a;
        }
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            double a = 0;
            for (int i = -pad; i <= pad; i++) {
                int yy = y + i;
                if (yy >= 0 && yy < ch) a += ker[i + pad] * t[(size_t)yy * cw + x];
            }
            long v = lround(a * 255.0);
            ((Uint32 *)s->pixels)[y * cw + x] = ((Uint32)(v < 0 ? 0 : v > 255 ? 255 : v) << 24) | 0xFFFFFFu;
        }
    free(m);
    free(t);
    free(ker);
    return s;
}

static double ms_per_bake(SDL_Surface *(*bake)(int, int, int, float, float), int cw, int ch, int pad, float r,
                          float sigma, int n)
{
    clock_t t0 = clock();
    for (int i = 0; i < n; i++) SDL_FreeSurface(bake(cw, ch, pad, r, sigma));
    return 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC / n;
}

/* The quadrant bake gives the alpha of the straight double version within 1/255 for the glows the skins draw (card
 * tile, round channel card, button heights, odd and even sizes, a radius clamped by a thin shape); timed with
 * SHRUG_BENCH=1. */
static void test_glow_bake(void)
{
    static const struct { const char *name; float w, h, rad, blur; } cs[] = {   /* w or h 0: sliced, the 2k+1 tile */
        { "card tile", 0, 0, 20, 28 },
        { "channel circle", 192, 192, 96, 28 },     /* round channel card, baked whole */
        { "button 56", 0, 56, 28, 20 },             /* pill, sliced along */
        { "button 47x33", 47, 33, 10, 20 },         /* odd sizes */
        { "thin bar", 300, 3, 8, 6 },               /* radius clamped to h/2 */
    };
    int bench = getenv("SHRUG_BENCH") && *getenv("SHRUG_BENCH") == '1';
    for (size_t c = 0; c < sizeof cs / sizeof cs[0]; c++) {
        float sigma = 0.57735f * cs[c].blur + 0.5f;
        int pad = (int)ceilf(3 * sigma);
        int k = (int)ceilf(cs[c].rad) + 2 * pad + 1;
        int cw = cs[c].w > 0 ? (int)lroundf(cs[c].w) + 2 * pad : 2 * k + 1;
        int ch = cs[c].h > 0 ? (int)lroundf(cs[c].h) + 2 * pad : 2 * k + 1;
        SDL_Surface *a = shape_bake_glow(cw, ch, pad, cs[c].rad, sigma), *b = ref_bake_glow(cw, ch, pad, cs[c].rad, sigma);
        CHECK(a && b && a->w == b->w && a->h == b->h, "%s: sizes", cs[c].name);
        if (!a || !b) { SDL_FreeSurface(a); SDL_FreeSurface(b); continue; }
        int worst = 0, rgb = 1;
        for (int i = 0; i < cw * ch; i++) {
            Uint32 pa = ((Uint32 *)a->pixels)[i], pb = ((Uint32 *)b->pixels)[i];
            int d = abs((int)(pa >> 24) - (int)(pb >> 24));
            if (d > worst) worst = d;
            if ((pa & 0xFFFFFFu) != 0xFFFFFFu) rgb = 0;
        }
        CHECK(worst <= 1 && rgb, "%s %dx%d: alpha differs by up to %d", cs[c].name, cw, ch, worst);
        if (bench) {
            int n = cw * ch > 40000 ? 5 : 20;
            double o = ms_per_bake(ref_bake_glow, cw, ch, pad, cs[c].rad, sigma, n);
            double q = ms_per_bake(shape_bake_glow, cw, ch, pad, cs[c].rad, sigma, n);
            printf("bench glow %-15s %3dx%-3d pad %2d: %7.2f ms -> %6.2f ms (x%.1f), max diff %d\n", cs[c].name, cw, ch,
                   pad, o, q, q > 0 ? o / q : 0.0, worst);
        }
        SDL_FreeSurface(a);
        SDL_FreeSurface(b);
    }
}

static void test_lines(void)
{
    reset_calls();
    gfx_line(100, 620, 400, 620, 4, 0, 0xFFFFFFFFu);
    CHECK(n_calls == 1 && calls[0].fill && calls[0].dst.y == 618 && calls[0].dst.h == 4 && calls[0].dst.w == 300,
          "butt line as rect: %d calls", n_calls);
    reset_calls();
    gfx_line(100, 500, 400, 580, 4, 1, 0xFFFFFFFFu);
    CHECK(n_calls == 1 && !calls[0].fill, "round-cap line as one baked raster");
    CHECK(!strcmp(last_kind, "line") && fabsf(last_note.w - 300) < 0.01f && fabsf(last_note.h - 80) < 0.01f,
          "line logged %s %g %g", last_kind, last_note.w, last_note.h);
    /* the raster's covered area = rect + two half discs */
    SDL_Surface *s = (SDL_Surface *)calls[0].tex;
    double sum = 0;
    for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) sum += alpha_at(s, x, y) / 255.0;
    double len = sqrt(300.0 * 300 + 80 * 80), want = len * 4 + M_PI * 4;
    CHECK(fabs(sum - want) < 1.5, "line area %.2f vs %.2f", sum, want);
    SDL_FPoint tri[3] = { { 700, 500 }, { 780, 550 }, { 700, 600 } };
    reset_calls();
    gfx_poly(tri, 3, 0xFFFFFFFFu);
    s = (SDL_Surface *)calls[0].tex;
    sum = 0;
    for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) sum += alpha_at(s, x, y) / 255.0;
    CHECK(fabs(sum - 4000) < 1.0, "triangle area %.2f", sum);
    /* a line that ends a hair past a whole px has the key of the one that does not: one texture, drawn 1:1 by both */
    reset_calls();
    gfx_line(900.002f, 500, 900.002f, 517, 6, 1, 0xFFFFFFFFu);
    gfx_line(900, 500, 900, 517, 6, 1, 0xFFFFFFFFu);
    CHECK(n_calls == 2 && calls[0].tex == calls[1].tex, "same key, same texture");
    CHECK(calls[1].dst.w == ((SDL_Surface *)calls[1].tex)->w && calls[1].dst.w == 6, "drawn %d wide, baked %d",
          calls[1].dst.w, ((SDL_Surface *)calls[1].tex)->w);
}

static void test_shades(void)
{
    Shade sh = { 1, 0, 0.7f, 3, { { 0, 0xF50B0B0Eu }, { 0.543f, 0xBF0B0B0Eu }, { 1, 0 } } };
    CHECK(shade_at(&sh, -1) == 0xF50B0B0Eu && shade_at(&sh, 2) == 0, "stops held outside");
    /* premultiplied like Android: halfway between opaque red and transparent black is full red at half alpha */
    CHECK(shade_mix(0xFFFF0000u, 0x00000000u, 0.5f) == 0x80FF0000u, "mix %08X", shade_mix(0xFFFF0000u, 0, 0.5f));
    /* two opaque stops: plain per-channel mix */
    CHECK(shade_mix(0xFF000000u, 0xFFFFFFFFu, 0.5f) == 0xFF808080u, "opaque mix %08X",
          shade_mix(0xFF000000u, 0xFFFFFFFFu, 0.5f));
    /* accent alpha 0.10 -> transparent (TINT): the colour stays the accent while it fades */
    CHECK((shade_mix(0x1A9147FFu, 0, 0.5f) & 0xFFFFFFu) == 0x9147FFu, "tint mix %08X", shade_mix(0x1A9147FFu, 0, 0.5f));
    reset_calls();
    gfx_shade(rectf(60, 460, 960, 340), &sh);
    CHECK(n_calls == 1 && calls[0].src.w == 192 && calls[0].src.h == 1 && calls[0].dst.w == 960, "shade strip %dx%d",
          calls[0].src.w, calls[0].src.h);
    /* texel i holds the gradient at its centre: (i + 0.5) / 192 of the rect, over the span 0..0.7 */
    SDL_Surface *s = (SDL_Surface *)calls[0].tex;
    Uint32 *px = s->pixels;
    CHECK(px[0] == shade_at(&sh, (0.5f / 192) / 0.7f) && px[191] == 0, "strip ends %08X %08X", px[0], px[191]);
    int before = puts_n;
    gfx_shade(rectf(0, 0, 100, 100), &sh);
    CHECK(puts_n == before, "same stops bake again");
    Shade v = { 0, 0.55f, 1, 2, { { 0, 0 }, { 1, 0xFF0B0B0Eu } } };
    reset_calls();
    gfx_shade(rectf(0, 0, 100, 100), &v);
    CHECK(calls[0].src.w == 1 && calls[0].src.h == 108, "vertical strip %dx%d", calls[0].src.w, calls[0].src.h);
    /* page background */
    T.c.background = 0xFF0B0B0Eu; T.c.surface = 0xFF17171Cu; T.c.accent = 0xFF9147FFu;
    T.s.background = BG_SOLID;
    n_fill = 0;
    gfx_page_background(rectf(0, 0, 1920, 1080));
    CHECK(n_fill == 1, "SOLID fills");
    T.s.background = BG_GRADIENT;
    reset_calls();
    gfx_page_background(rectf(0, 0, 1920, 1080));
    s = n_calls ? (SDL_Surface *)calls[0].tex : NULL;
    CHECK(s && ((Uint32 *)s->pixels)[0] == shade_mix(0xFF17171Cu, 0xFF0B0B0Eu, 0.5f / 108),
          "GRADIENT starts at surface");
    T.s.background = BG_TINT;
    n_fill = n_clip = n_unclip = 0;
    reset_calls();
    gfx_page_background(rectf(0, 0, 1920, 1080));
    CHECK(n_fill == 0 && n_clip == 0 && n_calls == 1, "TINT: one picture, nothing under it");
    CHECK(calls[0].dst.x == 0 && calls[0].dst.w == 1920 && calls[0].dst.h == 1080, "TINT covers the page");
    s = (SDL_Surface *)calls[0].tex;
    CHECK(s->w == 120 && s->h == 68, "TINT baked %dx%d", s->w, s->h);
    int off = 0;
    for (int ty = 0; ty < s->h; ty++)
        for (int tx = 0; tx < s->w; tx++) {
            Uint32 px1 = ((Uint32 *)((Uint8 *)s->pixels + ty * s->pitch))[tx];
            if (px1 != gfx_page_color(rectf(0, 0, 1920, 1080), (tx + 0.5f) * 16, (ty + 0.5f) * 1080 / 68)) off++;
        }
    CHECK(off == 0, "TINT: %d texels off the page's colour", off);
    before = puts_n;
    reset_calls();
    gfx_page_part(rectf(0, 0, 1920, 1080), rectf(0, 680, 1920, 400));
    CHECK(puts_n == before && n_calls == 1 && n_fill == 0 && n_clip == 1 && n_unclip == 1, "TINT: a part, clipped");
}

static int far_from(Argb a, Argb b)       /* the largest channel difference */
{
    int d = 0;
    for (int s = 0; s < 24; s += 8) {
        int e = abs((int)((a >> s) & 255) - (int)((b >> s) & 255));
        if (e > d) d = e;
    }
    return d;
}

/*: a part of the page, a fade into it */
static void test_page(void)
{
    const Rectf frame = rectf(0, 0, 1920, 1080);
    T.c.background = 0xFF08161Cu; T.c.surface = 0xFF123456u; T.page_top = 0xFF0F2630u; T.c.accent = 0xFFFF7A45u;
    T.s.background = BG_GRADIENT;
    CHECK(gfx_page_color(frame, 5, 0) == 0xFF0F2630u && gfx_page_color(frame, 5, 1080) == 0xFF08161Cu, "page ends");
    CHECK(gfx_page_color(frame, 5, 680) == shade_mix(0xFF0F2630u, 0xFF08161Cu, 680 / 1080.0f), "page at 680");
    CHECK(gfx_page_color(rectf(0, -680, 1920, 1080), 5, 900) == 0xFF08161Cu, "below the page: its end");
    reset_calls();
    n_clip = n_unclip = 0;
    gfx_page_background(frame);
    int before = puts_n;
    CHECK(n_clip == 0, "the whole page needs no clip");
    gfx_page_part(frame, rectf(0, 680, 1920, 400));
    CHECK(puts_n == before && n_calls == 2 && calls[1].dst.y == 0 && calls[1].dst.h == 1080 && n_clip == 1 &&
          n_unclip == 1 && last_clip.y == 680, "a part is the page's strip under a clip");
    /* the fade: one white strip, each band in the page's colour at its middle */
    Shade fade = { 1, 0, 1, 3, { { 0, 0xFF000000u }, { 0.4f, 0xBF000000u }, { 1, 0 } } };
    reset_calls();
    gfx_page_fade(rectf(136, 500, 240, 300), &fade);
    CHECK(n_calls == 5, "fade: %d bands", n_calls);
    int y = 500;
    for (int i = 0; i < n_calls; i++) {
        SDL_Rect d = calls[i].dst;
        CHECK(d.y == y && d.x == 136 && d.w == 240, "band %d at %d", i, d.y);
        CHECK(calls[i].c == gfx_page_color(frame, 136, d.y + d.h / 2.0f), "band %d colour %08X", i, calls[i].c);
        y += d.h;
    }
    CHECK(y == 800, "bands end at %d", y);
    CHECK((((Uint32 *)((SDL_Surface *)calls[0].tex)->pixels)[0] & 0xFFFFFFu) == 0xFFFFFFu, "white strip");
    before = puts_n;
    gfx_page_fade(rectf(136, 377, 240, 300), &fade);
    CHECK(puts_n == before, "a scrolling row bakes nothing");
    /* the page moved up with the channel page's header: so does the fade's colour */
    gfx_page_part(rectf(0, -300, 1920, 1080), frame);
    reset_calls();
    gfx_page_fade(rectf(136, 500, 240, 64), &fade);
    CHECK(n_calls == 1 && calls[0].c == gfx_page_color(rectf(0, -300, 1920, 1080), 136, 532), "moved page");
    /* a tint: what the radial draws over the background */
    T.s.background = BG_TINT;
    CHECK(gfx_page_color(frame, 960, 540) == shade_mix(0xFF08161Cu, 0xFFFF7A45u, 26 / 255.0f), "tint centre");
    CHECK(far_from(gfx_page_color(frame, 0, 540), shade_mix(0xFF08161Cu, 0xFFFF7A45u, 0.1f * 0.4f)) <= 1, "tint edge");
    /* one colour: the plain shade in it, no bands */
    T.s.background = BG_SOLID;
    CHECK(gfx_page_color(frame, 5, 680) == 0xFF08161Cu, "solid page");
    Shade same = { 1, 0, 1, 3, { { 0, 0xFF08161Cu }, { 0.4f, 0xBF08161Cu }, { 1, 0x0008161Cu } } };
    gfx_shade(rectf(0, 0, 9, 9), &same);
    before = puts_n;
    reset_calls();
    gfx_page_fade(rectf(136, 500, 240, 300), &fade);
    CHECK(puts_n == before && n_calls == 1 && calls[0].c == 0xFFFFFFFFu, "solid: the shade of the background");
    T.page_top = 0;
}

/*: the backdrop's gradient ends in the page and never passes a darker colour on its way */
static void test_backdrop(void)
{
    static const struct { const char *name; Argb bg, top, accent; BackgroundStyle st; } P[] = {
        { "light", 0xFFF2F1FBu, 0xFFFFFFFFu, 0xFF7B3FE4u, BG_SOLID }, { "dracula", 0xFF21222Cu, 0xFF282A36u, 0xFFFF79C6u, BG_SOLID },
        { "ocean", 0xFF08161Cu, 0xFF0F2630u, 0xFF1FC8B8u, BG_GRADIENT }, { "nord", 0xFF2E3440u, 0xFF3B4252u, 0xFF88C0D0u, BG_GRADIENT },
        { "sunset", 0xFF1A0F0Cu, 0xFF2A1712u, 0xFFFF7A45u, BG_TINT },
    };
    const Rectf frame = rectf(0, 0, 1920, 1080);
    T.s.heroDim = 1;
    for (int k = 0; k < COUNT_OF(P); k++) {
        T.c.background = P[k].bg; T.c.surface = P[k].top; T.c.accent = P[k].accent; T.s.background = P[k].st;
        int n = made_n;
        CHECK(!backdrop_ready(), "%s: another skin", P[k].name);
        backdrop_bake();
        CHECK(backdrop_ready() && made_n == n + 1, "%s: baked", P[k].name);
        backdrop_bake();
        CHECK(made_n == n + 1, "%s: one bake", P[k].name);
        const Uint32 *px = made->pixels;
        int worst = 0, seam = 0;
        for (int y = 0; y < 680; y++)
            for (int x = 3; x < 1920; x += 101) {
                Uint32 c = px[y * 1920 + x];
                if (!(c >> 24)) continue;
                int d = far_from(c, gfx_page_color(frame, x, y));
                if (d > worst) worst = d;
            }
        for (int x = 3; x < 1920; x += 101) {
            Uint32 c = px[679 * 1920 + x];
            int d = far_from(c, gfx_page_color(frame, x, 680));
            if (d > seam) seam = d;
            CHECK((c >> 24) == 255, "%s: covers at its end, alpha %u", P[k].name, c >> 24);
        }
        CHECK(worst <= 1 && seam <= 1, "%s: %d levels off the page, %d at its end", P[k].name, worst, seam);
    }
    /* a stream's tint on the surfaces does not bake it again: the page keeps the skin's surface */
    T.s.background = BG_GRADIENT;
    T.page_top = P[2].top;
    backdrop_bake();
    T.c.surface = 0xFF102731u;
    CHECK(backdrop_ready(), "stream tint: no new bake");
    T.page_top = 0;
    /* the main skin keeps the picture it had: the faint veil of transparent black included */
    T.c.background = 0xFF0B0A12u; T.s.background = BG_SOLID;
    backdrop_bake();
    CHECK(backdrop_ready(), "main skin baked");
    const Uint32 *px = made->pixels;
    static const struct { int x, y; Uint32 c; } M[] = {
        { 110, 100, 0xF50B0A12u }, { 110, 500, 0xF908080Eu }, { 1300, 100, 0x70050509u }, { 1800, 400, 0x16010102u },
        { 1400, 620, 0xD409080Eu }, { 1800, 679, 0xFF0B0A12u },
    };
    for (int i = 0; i < COUNT_OF(M); i++) {
        Uint32 c = px[M[i].y * 1920 + M[i].x];
        CHECK(c == M[i].c, "main skin at %d,%d: %08X", M[i].x, M[i].y, c);
    }

    /* the layout "Cinema": a gradient of its own at half size, both stay */
    CHECK(!backdrop_full_ready(), "Cinema's is not baked with the hero's");
    int n = made_n;
    backdrop_full_bake();
    CHECK(backdrop_full_ready() && backdrop_ready() && made_n == n + 1, "Cinema baked");
    CHECK(made->w == 960 && made->h == 540, "Cinema %dx%d", made->w, made->h);
    CHECK(alpha_at(made, 850, 60) == 0 && alpha_at(made, 959, 180) == 0, "Cinema: the top right is the picture");
    CHECK(alpha_at(made, 100, 220) >= 0.90f * 255 && alpha_at(made, 500, 220) >= 0.78f * 255, "Cinema: dark behind the texts");
    CHECK(alpha_at(made, 959, 340) >= 0.88f * 255 && alpha_at(made, 959, 539) >= 0.94f * 255, "Cinema: dark behind the rows");
    for (int y = 1; y < 540; y++)
        CHECK(alpha_at(made, 940, y) >= alpha_at(made, 940, y - 1) && alpha_at(made, 940, y) - alpha_at(made, 940, y - 1) <= 4,
              "Cinema: no edge at row %d", y);
}

int main(void)
{
    putenv("SHRUG_GFX_WHOLE=0");      /* the slicing tests: the sliced path, as with whole-shape bakes off */
    test_disc();
    test_rrect_cov();
    test_poly_cov();
    test_slices();
    test_cache();
    putenv("SHRUG_GFX_WHOLE=");
    test_whole();
    test_arc();
    test_glow();
    test_glow_bake();
    test_lines();
    test_shades();
    test_page();
    test_backdrop();
    printf("test_shape: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
