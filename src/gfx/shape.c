/*
 * shape.c (P03): rounded rects, strokes, circles, rings, glows, convex polygons and lines (theme.md 3.1-3.2, 3.6,
 * 4.3; home.md 8.1.2; login_misc-v2).
 *
 * Nothing is rasterised per frame. Each shape is baked once on the CPU into a small white texture whose alpha is the
 * exact area coverage of every pixel (analytic: disc/rectangle intersection, polygon clipping), cached by its
 * parameters in local px, and drawn with colour/alpha modulation:
 *  - rounded rects and strokes as a 9-slice when the rect is large enough (corner tiles 1:1, edges stretched from one
 *    texel), otherwise sliced on one axis (pills) or baked at their size (circles, small rects);
 *  - glows as a 9-slice of a Gaussian-blurred rounded rect (sigma = 0.57735 * blur + 0.5, like Skia's shadow layer);
 *  - convex polygons and lines with width as one baked raster each.
 * Keys are in local px, so a focus-scale animation stretches the same textures (linear filter) and creates nothing.
 * With SDL_RenderGeometry (looked up at run time) a sliced shape is one draw call, otherwise one per slice; without
 * it a rounded rect or ring drawn unscaled at one size in two frames is baked whole and drawn with one call
 * (full_shape).
 */
#include "gfx.h"
#include "app.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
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

/* Coverage maths, not static so tests/test_shape.c can check them against numeric integration. */
double shape_disc_area(double cx, double cy, double r, double x0, double y0, double x1, double y1);
double shape_rrect_cov(double px, double py, double w, double h, const double rad[4]);
double shape_poly_cov(const double *xy, int n, double px, double py);
void   shape_fit_radii(float w, float h, float rad[4]);
SDL_Surface *shape_bake_glow(int cw, int ch, int pad, float r, float sigma);   /* test: against the double version */

#define POLY_MAX 64

/* ---- coverage ---- */

/* Integral of sqrt(r^2 - u^2) du from 0 to u (u clamped to [-r, r]). */
static double half_chord_int(double u, double r)
{
    if (u <= -r) u = -r;
    if (u >= r) u = r;
    return 0.5 * (u * sqrt(r * r - u * u) + r * r * asin(u / r));
}

/* Exact area of the disc (cx, cy, r) inside the rectangle [x0,x1] x [y0,y1]. */
double shape_disc_area(double cx, double cy, double r, double x0, double y0, double x1, double y1)
{
    if (r <= 0 || x1 <= x0 || y1 <= y0) return 0;
    double a = x0 > cx - r ? x0 : cx - r, b = x1 < cx + r ? x1 : cx + r;
    if (a >= b) return 0;
    /* breakpoints: where the circle crosses y0 or y1 (above or below the centre) */
    double bp[10];
    int n = 0;
    bp[n++] = a;
    bp[n++] = b;
    double ds[4] = { y1 - cy, cy - y0, y0 - cy, cy - y1 };
    for (int i = 0; i < 4; i++) {
        double d = ds[i];
        if (d < 0 || d > r) continue;
        double s = sqrt(r * r - d * d);
        if (cx - s > a && cx - s < b) bp[n++] = cx - s;
        if (cx + s > a && cx + s < b) bp[n++] = cx + s;
    }
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && bp[j] < bp[j - 1]; j--) { double t = bp[j]; bp[j] = bp[j - 1]; bp[j - 1] = t; }
    double area = 0;
    for (int i = 0; i + 1 < n; i++) {
        double p = bp[i], q = bp[i + 1];
        if (q <= p) continue;
        double m = (p + q) / 2, u = m - cx, h = sqrt(r * r - u * u > 0 ? r * r - u * u : 0);
        int top_h = cy + h < y1, bot_h = cy - h > y0;
        double top = top_h ? cy + h : y1, bot = bot_h ? cy - h : y0;
        if (top <= bot) continue;
        double ih = half_chord_int(q - cx, r) - half_chord_int(p - cx, r), len = q - p;
        area += (top_h ? cy * len + ih : y1 * len) - (bot_h ? cy * len - ih : y0 * len);
    }
    return area;
}

static double isect(double ax0, double ay0, double ax1, double ay1, double bx0, double by0, double bx1, double by1,
                    double out[4])
{
    double x0 = ax0 > bx0 ? ax0 : bx0, y0 = ay0 > by0 ? ay0 : by0;
    double x1 = ax1 < bx1 ? ax1 : bx1, y1 = ay1 < by1 ? ay1 : by1;
    if (out) { out[0] = x0; out[1] = y0; out[2] = x1; out[3] = y1; }
    return x1 > x0 && y1 > y0 ? (x1 - x0) * (y1 - y0) : 0;
}

/* Coverage of pixel [px,px+1] x [py,py+1] by the rounded rect [0,w] x [0,h] with radii tl, tr, br, bl. */
double shape_rrect_cov(double px, double py, double w, double h, const double rad[4])
{
    double cov = isect(px, py, px + 1, py + 1, 0, 0, w, h, NULL);
    if (cov <= 0) return 0;
    for (int c = 0; c < 4; c++) {
        double r = rad[c];
        if (r <= 0) continue;
        double bx = (c == 1 || c == 2) ? w - r : 0, by = c >= 2 ? h - r : 0;   /* corner box */
        double cx = (c == 1 || c == 2) ? w - r : r, cy = c >= 2 ? h - r : r;   /* circle centre */
        double q[4];
        double box = isect(px, py, px + 1, py + 1, bx, by, bx + r, by + r, q);
        if (box <= 0) continue;
        cov -= box - shape_disc_area(cx, cy, r, q[0], q[1], q[2], q[3]);
    }
    return cov < 0 ? 0 : cov > 1 ? 1 : cov;
}

/* Area of a convex polygon clipped to the pixel [px,px+1] x [py,py+1] (Sutherland-Hodgman, then the shoelace). */
double shape_poly_cov(const double *xy, int n, double px, double py)
{
    double a[2 * (POLY_MAX + 8)], b[2 * (POLY_MAX + 8)];
    if (n > POLY_MAX) n = POLY_MAX;
    memcpy(a, xy, sizeof(double) * 2 * (size_t)n);
    double *in = a, *out = b;
    for (int e = 0; e < 4 && n > 0; e++) {
        int axis = e & 1;                         /* 0: x, 1: y */
        double lim = (e < 2) ? (axis ? py : px) : (axis ? py + 1 : px + 1);
        int keep_ge = e < 2;
        int m = 0;
        for (int i = 0; i < n; i++) {
            double *p = &in[2 * i], *q = &in[2 * ((i + 1) % n)];
            double pv = p[axis], qv = q[axis];
            int pin = keep_ge ? pv >= lim : pv <= lim, qin = keep_ge ? qv >= lim : qv <= lim;
            if (pin) { out[2 * m] = p[0]; out[2 * m + 1] = p[1]; m++; }
            if (pin != qin) {
                double t = (lim - pv) / (qv - pv);
                out[2 * m] = p[0] + (q[0] - p[0]) * t;
                out[2 * m + 1] = p[1] + (q[1] - p[1]) * t;
                m++;
            }
        }
        n = m;
        double *t = in; in = out; out = t;
    }
    double s = 0;
    for (int i = 0; i < n; i++) {
        double *p = &in[2 * i], *q = &in[2 * ((i + 1) % n)];
        s += p[0] * q[1] - q[0] * p[1];
    }
    s = fabs(s) / 2;
    return s > 1 ? 1 : s;
}

/* Radii that do not fit are scaled down together, like Android's RoundRect (theme.md 3.1). */
void shape_fit_radii(float w, float h, float rad[4])
{
    float f = 1;
    for (int i = 0; i < 4; i++) if (rad[i] < 0) rad[i] = 0;
    float sides[4] = { rad[0] + rad[1], rad[1] + rad[2], rad[2] + rad[3], rad[3] + rad[0] };
    float len[4] = { w, h, w, h };
    for (int i = 0; i < 4; i++)
        if (sides[i] > len[i] && sides[i] > 0) { float g = len[i] / sides[i]; if (g < f) f = g; }
    if (f < 1) for (int i = 0; i < 4; i++) rad[i] *= f;
}

/* ---- baking ---- */

static SDL_Surface *mask_surface(int w, int h)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (s) SDL_FillRect(s, NULL, 0x00FFFFFFu);
    return s;
}

static void put_alpha(SDL_Surface *s, int x, int y, double cov)
{
    Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + (size_t)y * (size_t)s->pitch);
    long a = lround(cov * 255.0);
    row[x] = ((Uint32)(a < 0 ? 0 : a > 255 ? 255 : a) << 24) | 0xFFFFFFu;
}

/* Rounded rect [0,cw] x [0,ch] (radii rad), minus the inner one inset by sw when sw > 0. */
static SDL_Surface *bake_rrect(int cw, int ch, const float rad[4], float sw)
{
    SDL_Surface *s = mask_surface(cw, ch);
    if (!s) return NULL;
    double ro[4], ri[4];
    for (int i = 0; i < 4; i++) {
        ro[i] = rad[i];
        ri[i] = rad[i] - sw > 0 ? rad[i] - sw : 0;
    }
    double iw = cw - 2.0 * sw, ih = ch - 2.0 * sw;
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            double c = shape_rrect_cov(x, y, cw, ch, ro);
            if (sw > 0 && iw > 0 && ih > 0 && c > 0) c -= shape_rrect_cov(x - sw, y - sw, iw, ih, ri);
            put_alpha(s, x, y, c);
        }
    return s;
}

/* ---- slicing ---- */

typedef struct { int s0, s1, d0, d1; } Seg;   /* texels [s0,s1) -> device px [d0,d1) */
enum { MID_FILL, MID_COPY, MID_SKIP };

static int segs(int sliced, int k, int cext, int dext, Seg out[3])
{
    if (!sliced) {
        out[0].s0 = 0; out[0].s1 = cext; out[0].d0 = 0; out[0].d1 = dext;
        return 1;
    }
    int kd = (int)lroundf((float)k * gfxi_scale());
    if (2 * kd > dext) kd = dext / 2;
    out[0].s0 = 0;     out[0].s1 = k;         out[0].d0 = 0;         out[0].d1 = kd;
    out[1].s0 = k;     out[1].s1 = k + 1;     out[1].d0 = kd;        out[1].d1 = dext - kd;
    out[2].s0 = k + 1; out[2].s1 = 2 * k + 1; out[2].d0 = dext - kd; out[2].d1 = dext;
    return 3;
}

/* Draws baked texture b over device rect d: per sliced axis the corner tiles 1:1 (scaled with the transform) and
 * the middle texel stretched; mid says how the centre of a shape sliced on both axes is drawn. */
static void draw_sliced(const GfxBaked *b, int slx, int sly, int k, SDL_Rect d, Argb c, int mid)
{
    Seg sx[3], sy[3];
    int nx = segs(slx, k, b->w, d.w, sx), ny = segs(sly, k, b->h, d.h, sy);
    SDL_Vertex v[36];
    int idx[54], nv = 0, ni = 0;
    SDL_Color col = { ARGB_R(c), ARGB_G(c), ARGB_B(c), ARGB_A(c) };
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            if (sx[i].d1 <= sx[i].d0 || sy[j].d1 <= sy[j].d0) continue;
            if (nx == 3 && ny == 3 && i == 1 && j == 1 && mid == MID_SKIP) continue;
            float x0 = (float)(d.x + sx[i].d0), x1 = (float)(d.x + sx[i].d1);
            float y0 = (float)(d.y + sy[j].d0), y1 = (float)(d.y + sy[j].d1);
            float u0 = (float)sx[i].s0 / b->w, u1 = (float)sx[i].s1 / b->w;
            float v0 = (float)sy[j].s0 / b->h, v1 = (float)sy[j].s1 / b->h;
            SDL_Vertex q[4] = { { { x0, y0 }, col, { u0, v0 } }, { { x1, y0 }, col, { u1, v0 } },
                                { { x1, y1 }, col, { u1, v1 } }, { { x0, y1 }, col, { u0, v1 } } };
            memcpy(&v[nv], q, sizeof q);
            int t[6] = { nv, nv + 1, nv + 2, nv, nv + 2, nv + 3 };
            memcpy(&idx[ni], t, sizeof t);
            nv += 4;
            ni += 6;
        }
    if (nv && gfxi_geom(b->tex, v, nv, idx, ni)) return;
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            SDL_Rect dst = { d.x + sx[i].d0, d.y + sy[j].d0, sx[i].d1 - sx[i].d0, sy[j].d1 - sy[j].d0 };
            if (dst.w <= 0 || dst.h <= 0) continue;
            if (nx == 3 && ny == 3 && i == 1 && j == 1) {
                if (mid == MID_SKIP) continue;
                if (mid == MID_FILL) { gfxi_fill_dev(&dst, c); continue; }
            }
            SDL_Rect src = { sx[i].s0, sy[j].s0, sx[i].s1 - sx[i].s0, sy[j].s1 - sy[j].s0 };
            gfxi_copy_dev(b->tex, &src, &dst, c);
        }
}


/* key of a rounded rect or ring: canvas size (per axis 0 = sliced), radii, stroke width, slice size */
typedef struct { int cw, ch, k; float r[4], sw; } RKey;

/* ---- whole-shape bakes ----
 * Without SDL_RenderGeometry (the TV's SDL 2.0.14) a 9-slice costs 8-9 draw calls and a 3-slice 3; on the home and
 * channel pages rounded rects were about two thirds of all draw calls. A shape drawn unscaled at the same device
 * size in two different frames is therefore baked once more at that size, expanded from its slice canvas (corner
 * tiles 1:1, the middle texel repeated: the texels the slices show) and drawn with one SDL_RenderCopy.
 * A rounded rect drawn unscaled is baked whole at its device size the first time it is drawn, so a page's first frame
 * makes its textures and redraws make none (testdrive "creations 0"). A size that changes every frame (an animated
 * width) must not bake each frame: once its family (the slice key: radii, stroke, slice size) baked a new size, a
 * further new size of that family within FULL_ANIM_FRAMES later frames bakes only when it is drawn again in a later
 * frame; not while a page comes in over several frames (gfx_catching_up): the pills of its second frame are no
 * animation, and waiting they were baked at rest, in whatever frame came next. A focus scale keeps the sliced path
 * (keys in local px, nothing baked while it runs); textures above FULL_MAX_PX and beyond FULL_FRAME_BYTES of whole
 * shapes per frame stay sliced, so the shape cache keeps to its budget. */
#define FULL_MAX_PX        (160 * 1024)
#define FULL_FRAME_BYTES   ((size_t)BUDGET_SHAPE / 2)
#define FULL_ANIM_FRAMES   8
#define FULL_SEEN          128
#define FULL_FAMS          64

typedef struct { RKey r; int dw, dh; } FKey;
static struct { uint64_t h; Uint64 frame; } full_seen[FULL_SEEN], full_fam[FULL_FAMS];
static Uint64 full_frame = ~(Uint64)0;
static size_t full_bytes;             /* whole shapes drawn in full_frame, each texture once: 32 equal keys cost one */
static SDL_Texture *full_tex[64];     /* those textures */
static int full_n;
static int full_off;                  /* SHRUG_GFX_WHOLE=0, read once per frame */

/* The slice canvas c (sliced axes 2k+1 texels) expanded to dw x dh like segs() at scale 1. */
static SDL_Surface *expand_canvas(SDL_Surface *c, int slx, int sly, int k, int dw, int dh)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, dw, dh, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    for (int y = 0; y < dh; y++) {
        int sy = !sly || y < k ? y : y >= dh - k ? y - (dh - (2 * k + 1)) : k;
        const Uint32 *src = (const Uint32 *)((const Uint8 *)c->pixels + (size_t)sy * (size_t)c->pitch);
        Uint32 *dst = (Uint32 *)((Uint8 *)s->pixels + (size_t)y * (size_t)s->pitch);
        if (!slx) { memcpy(dst, src, (size_t)dw * 4); continue; }
        memcpy(dst, src, (size_t)k * 4);
        for (int x = k; x < dw - k; x++) dst[x] = src[k];
        memcpy(dst + dw - k, src + k + 1, (size_t)k * 4);
    }
    return s;
}

/* The whole-shape texture of the rounded rect with slice key key over device rect d, or NULL: draw it sliced. */
static const GfxBaked *full_shape(int kind_id, const RKey *key, int slx, int sly, SDL_Rect d, const float rad[4],
                                  float sw)
{
    if (!slx && !sly) return NULL;                            /* baked at its size already: one call */
    Uint64 frame = app_perf_mut()->frames;
    if (frame != full_frame) {
        full_frame = frame;
        full_bytes = 0;
        full_n = 0;
        const char *env = getenv("SHRUG_GFX_WHOLE");             /* "0": sliced only (A/B on the TV, tests) */
        full_off = env && env[0] == '0';
    }
    if (full_off) return NULL;
    if (gfx_has_geometry() || fabsf(gfxi_scale() - 1.0f) > 1e-6f) return NULL;
    int k = key->k;
    if ((slx && d.w < 2 * k + 1) || (sly && d.h < 2 * k + 1)) return NULL;
    if ((!slx && d.w != key->cw) || (!sly && d.h != key->ch)) return NULL;   /* stretched on that axis */
    if ((long)d.w * d.h > FULL_MAX_PX) return NULL;
    FKey fk;
    memset(&fk, 0, sizeof fk);
    fk.r = *key;
    fk.dw = d.w;
    fk.dh = d.h;
    const GfxBaked *b = gfxi_cache_get(kind_id, &fk, sizeof fk);
    for (int i = 0; b && i < full_n; i++) if (full_tex[i] == b->tex) return b;
    size_t bytes = (size_t)d.w * (size_t)d.h * 4;
    if (full_bytes + bytes > FULL_FRAME_BYTES) return NULL;
    if (!b && gfx_deferring()) {                    /* sliced for now, whole in the next frame */
        if (!gfxi_walking()) gfx_defer();
        return NULL;
    }
    if (!b) {
        uint64_t h = 1469598103934665603ull ^ (uint64_t)kind_id, fh = h;
        const unsigned char *p = (const unsigned char *)&fk;
        for (size_t i = 0; i < sizeof fk; i++) {
            h = (h ^ p[i]) * 1099511628211ull;
            if (i + 1 == sizeof fk.r) fh = h;                  /* the family: the slice key alone */
        }
        int fam = (int)(fh % FULL_FAMS);
        if (!gfxi_walking() && !gfx_catching_up() && full_fam[fam].h == fh && full_fam[fam].frame != frame &&
            frame - full_fam[fam].frame <= FULL_ANIM_FRAMES) {
            int slot = (int)(h % FULL_SEEN);    /* a new size soon after another: wait for a second frame */
            full_fam[fam].frame = frame;        /* a width still animating keeps its family waiting */
            if (full_seen[slot].h != h) { full_seen[slot].h = h; full_seen[slot].frame = frame; return NULL; }
            if (full_seen[slot].frame == frame) return NULL;
        }
        if (gfx_defer()) return NULL;
        int cw = slx ? 2 * k + 1 : key->cw, ch = sly ? 2 * k + 1 : key->ch;
        float fr[4];
        memcpy(fr, rad, sizeof fr);
        shape_fit_radii((float)cw, (float)ch, fr);
        SDL_Surface *c = bake_rrect(cw, ch, fr, sw);
        if (!c) return NULL;
        SDL_Surface *s = expand_canvas(c, slx, sly, k, d.w, d.h);
        SDL_FreeSurface(c);
        b = gfxi_cache_put(kind_id, &fk, sizeof fk, s);
        if (!b) return NULL;
        full_fam[fam].h = fh;
        full_fam[fam].frame = frame;
    }
    full_bytes += bytes;
    if (full_n < COUNT_OF(full_tex)) full_tex[full_n++] = b->tex;
    return b;
}

/* Rounded rect r (local px) with radii rad (tl tr br bl), filled (sw 0) or stroked inside its bounds. */
static void rrect_any(Rectf r, const float rad_in[4], float sw, Argb c, const char *kind)
{
    Rectf s = gfxi_apply(r);
    if (r.w <= 0 || r.h <= 0 || gfxi_skip()) { gfxi_note(kind, s, c); return; }
    Argb f = gfxi_faded(c);
    SDL_Rect d = gfxi_dev(s);
    if (d.w <= 0 || d.h <= 0) { gfxi_note(kind, s, c); return; }
    float rad[4];
    for (int i = 0; i < 4; i++) rad[i] = (rad_in[i]);
    shape_fit_radii(r.w, r.h, rad);
    float maxr = 0;
    for (int i = 0; i < 4; i++) if (rad[i] > maxr) maxr = rad[i];
    if (sw > 0) {
        float half = (r.w < r.h ? r.w : r.h) / 2;
        if (sw >= half) { sw = 0; }   /* the stroke fills the whole shape */
    }
    if (maxr <= 0 && sw <= 0) { gfxi_fill_dev(&d, f); gfxi_note(kind, s, c); return; }
    /* corner tiles hold the curve plus one straight texel, so the stretched middle texel's neighbours match */
    int k = (int)ceilf(maxr > sw ? maxr : sw) + 1;
    int slx = r.w >= 2 * k + 1, sly = r.h >= 2 * k + 1;
    RKey key;
    memset(&key, 0, sizeof key);
    key.cw = slx ? 0 : SHRUG_MAX((int)lroundf(r.w), 1);
    key.ch = sly ? 0 : SHRUG_MAX((int)lroundf(r.h), 1);
    key.k = k;
    memcpy(key.r, rad, sizeof rad);
    key.sw = sw;
    int kind_id = sw > 0 ? GFXK_RING : GFXK_RRECT;
    const GfxBaked *fb = full_shape(kind_id, &key, slx, sly, d, rad, sw);
    if (fb) {
        SDL_Rect src = { 0, 0, fb->w, fb->h };
        gfxi_copy_dev(fb->tex, &src, &d, f);
        gfxi_note(kind, s, c);
        return;
    }
    const GfxBaked *b = gfxi_cache_get(kind_id, &key, sizeof key);
    if (!b && !gfx_defer()) {
        int cw = slx ? 2 * k + 1 : key.cw, ch = sly ? 2 * k + 1 : key.ch;
        float fr[4];
        memcpy(fr, rad, sizeof fr);
        shape_fit_radii((float)cw, (float)ch, fr);
        b = gfxi_cache_put(kind_id, &key, sizeof key, bake_rrect(cw, ch, fr, sw));
    }
    if (b) draw_sliced(b, slx, sly, k, d, f, sw > 0 ? MID_SKIP : MID_FILL);
    gfxi_note(kind, s, c);
}

void gfx_rrect(Rectf r, float radius_px, Argb c)
{
    ASSERT_MAIN();
    float rad[4] = { radius_px, radius_px, radius_px, radius_px };
    rrect_any(r, rad, 0, c, "rrect");
}

void gfx_rrect_corners(Rectf r, float tl, float tr, float br, float bl, Argb c)
{
    ASSERT_MAIN();
    float rad[4] = { tl, tr, br, bl };
    rrect_any(r, rad, 0, c, "rrect");
}

void gfx_rrect_stroke(Rectf r, float radius_px, float width_px, Argb c)
{
    ASSERT_MAIN();
    float rad[4] = { radius_px, radius_px, radius_px, radius_px };
    if (width_px <= 0) { gfxi_note("stroke", gfxi_apply(r), c); return; }
    rrect_any(r, rad, width_px, c, "stroke");
}

void gfx_circle(float cx, float cy, float r, Argb c)
{
    ASSERT_MAIN();
    float rad[4] = { r, r, r, r };
    rrect_any(rectf(cx - r, cy - r, 2 * r, 2 * r), rad, 0, c, "circle");
}

void gfx_circle_stroke(float cx, float cy, float r, float width_px, Argb c)
{
    ASSERT_MAIN();
    float rad[4] = { r, r, r, r };
    if (width_px <= 0) { gfxi_note("ring", gfxi_apply(rectf(cx - r, cy - r, 2 * r, 2 * r)), c); return; }
    rrect_any(rectf(cx - r, cy - r, 2 * r, 2 * r), rad, width_px, c, "ring");
}

/* ---- glow ---- */

typedef struct { int cw, ch, k, pad; float r, sigma; } GKey;

/* Gaussian blur of the rounded rect [pad, cw - pad] x [pad, ch - pad] (all radii r) in a cw x ch tile. The shape is
 * symmetric about both centre lines, so only the top-left quadrant (with the middle row/column of an odd size) is
 * computed and mirrored; float throughout, zero-padded rows so the taps need no bounds checks, and the kernel's
 * symmetry halves the multiplications. A quarter of the coverage and about an eighth of the multiply-adds of the
 * straight double version; the same alpha within 1/255 (test_shape). Not static so
 * tests/test_shape.c can compare it with the straight version and time both. */
SDL_Surface *shape_bake_glow(int cw, int ch, int pad, float r, float sigma)
{
    int sw = cw - 2 * pad, sh = ch - 2 * pad;
    if (sw <= 0 || sh <= 0 || pad < 0) return NULL;
    int qw = (cw + 1) / 2, qh = (ch + 1) / 2;
    int mw = cw + 2 * pad;                                     /* mask rows, pad zeros on both sides */
    float *m = SDL_calloc((size_t)qh * (size_t)mw, sizeof(float));
    float *t = SDL_calloc((size_t)(ch + 2 * pad) * (size_t)qw, sizeof(float));   /* pad zero rows above and below */
    float *acc = SDL_calloc((size_t)qw, sizeof(float));
    float *ker = SDL_calloc((size_t)(pad + 1), sizeof(float));
    SDL_Surface *s = mask_surface(cw, ch);
    if (!m || !t || !acc || !ker || !s) {
        SDL_free(m); SDL_free(t); SDL_free(acc); SDL_free(ker);
        if (s) SDL_FreeSurface(s);
        return NULL;
    }
    double rad[4] = { r, r, r, r };
    if (rad[0] > sw / 2.0) rad[0] = rad[1] = rad[2] = rad[3] = sw / 2.0;
    if (rad[0] > sh / 2.0) rad[0] = rad[1] = rad[2] = rad[3] = sh / 2.0;
    /* coverage of the top-left quadrant, mirrored into the right half of each row */
    for (int y = pad; y < qh; y++) {
        float *row = m + (size_t)y * mw + pad;
        for (int x = pad; x < qw; x++) {
            float c = (float)shape_rrect_cov(x - pad, y - pad, sw, sh, rad);
            row[x] = c;
            row[cw - 1 - x] = c;
        }
    }
    double sum = 0;
    for (int i = 0; i <= pad; i++) sum += (i ? 2.0 : 1.0) * exp(-(double)i * i / (2.0 * sigma * sigma));
    for (int i = 0; i <= pad; i++) ker[i] = (float)(exp(-(double)i * i / (2.0 * sigma * sigma)) / sum);
    /* across: rows of the quadrant (the mask is 0 above pad, so those rows of t stay 0) */
    for (int y = pad; y < qh; y++) {
        const float *row = m + (size_t)y * mw + pad;
        float *out = t + (size_t)(y + pad) * qw;
        for (int x = 0; x < qw; x++) {
            float a = ker[0] * row[x];
            for (int i = 1; i <= pad; i++) a += ker[i] * (row[x - i] + row[x + i]);
            out[x] = a;
        }
    }
    for (int y = qh; y < ch; y++)                              /* the bottom half mirrors the top */
        memcpy(t + (size_t)(y + pad) * qw, t + (size_t)(ch - 1 - y + pad) * qw, sizeof(float) * (size_t)qw);
    /* down: one row of the quadrant at a time, tap by tap over the whole row; written to all four quadrants */
    for (int y = 0; y < qh; y++) {
        const float *c0 = t + (size_t)(y + pad) * qw;
        for (int x = 0; x < qw; x++) acc[x] = ker[0] * c0[x];
        for (int i = 1; i <= pad; i++) {
            const float *up = c0 - (size_t)i * qw, *dn = c0 + (size_t)i * qw;
            float g = ker[i];
            for (int x = 0; x < qw; x++) acc[x] += g * (up[x] + dn[x]);
        }
        for (int x = 0; x < qw; x++) {
            put_alpha(s, x, y, acc[x]);
            put_alpha(s, cw - 1 - x, y, acc[x]);
            put_alpha(s, x, ch - 1 - y, acc[x]);
            put_alpha(s, cw - 1 - x, ch - 1 - y, acc[x]);
        }
    }
    SDL_free(m);
    SDL_free(t);
    SDL_free(acc);
    SDL_free(ker);
    return s;
}

void gfx_glow(Rectf r, float radius_px, float blur_px, Argb c)
{
    ASSERT_MAIN();
    float sigma = blur_px > 0 ? 0.57735f * blur_px + 0.5f : 0;
    int pad = (int)ceilf(3 * sigma);
    Rectf g = rectf(r.x - pad, r.y - pad, r.w + 2 * pad, r.h + 2 * pad);
    Rectf s = gfxi_apply(g);
    if (r.w <= 0 || r.h <= 0 || gfxi_skip() || ARGB_A(c) == 0) { gfxi_note("glow", s, c); return; }
    if (pad <= 0) { gfx_rrect(r, radius_px, c); return; }
    SDL_Rect d = gfxi_dev(s);
    float rad = (radius_px), half = (r.w < r.h ? r.w : r.h) / 2;
    if (rad > half) rad = half;
    /* a tile reaches 3 sigma beyond the curve along the edge and 3 sigma into the shape: both profiles are flat there */
    int k = (int)ceilf(rad) + 2 * pad + 1;
    int slx = g.w >= 2 * k + 1, sly = g.h >= 2 * k + 1;
    GKey key;
    memset(&key, 0, sizeof key);
    key.cw = slx ? 0 : (int)lroundf(r.w) + 2 * pad;
    key.ch = sly ? 0 : (int)lroundf(r.h) + 2 * pad;
    key.k = k;
    key.pad = pad;
    key.r = rad;
    key.sigma = sigma;
    const GfxBaked *b = gfxi_cache_get(GFXK_GLOW, &key, sizeof key);
    if (!b && !gfx_defer()) {
        int cw = slx ? 2 * k + 1 : key.cw, ch = sly ? 2 * k + 1 : key.ch;
        b = gfxi_cache_put(GFXK_GLOW, &key, sizeof key, shape_bake_glow(cw, ch, pad, rad, sigma));
    }
    if (b) draw_sliced(b, slx, sly, k, d, gfxi_faded(c), MID_COPY);
    gfxi_note("glow", s, c);
}

/* ---- the turning arc ---- */

typedef struct { float r, sw, sweep, tail; } AKey;

/* White, the alpha is the coverage (distance to the stroke's middle line, half a pixel soft) times the fade. The
 * leading end lies on the right, the arc runs from there against the clock (y grows downwards). */
static SDL_Surface *bake_arc(int n, const AKey *k)
{
    SDL_Surface *s = mask_surface(n, n);
    if (!s) return NULL;
    double sweep = k->sweep * M_PI / 180.0, m = n / 2.0, hw = k->sw / 2.0;
    double tx = cos(sweep) * k->r, ty = -sin(sweep) * k->r;          /* the other end */
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            double px = x + 0.5 - m, py = y + 0.5 - m;
            double a = atan2(-py, px);                               /* 0 = right, growing against the clock */
            if (a < 0) a += 2 * M_PI;
            double d, f;
            if (a <= sweep) {
                d = fabs(sqrt(px * px + py * py) - k->r);
                f = a / sweep;
            } else {
                double d0 = hypot(px - k->r, py), d1 = hypot(px - tx, py - ty);
                d = d0 < d1 ? d0 : d1;
                f = d0 < d1 ? 0 : 1;
            }
            double cov = hw - d + 0.5;
            if (cov > 0) put_alpha(s, x, y, (cov > 1 ? 1 : cov) * (1 - (1 - k->tail) * f));
        }
    return s;
}

void gfx_arc(float cx, float cy, float r, float width_px, float sweep_deg, float tail, float turn, Argb c)
{
    ASSERT_MAIN();
    int n = 2 * ((int)ceilf(r + width_px / 2) + 2);     /* a clear pixel around it: the turned edges stay soft */
    Rectf s = gfxi_apply(rectf(cx - n / 2.0f, cy - n / 2.0f, (float)n, (float)n));
    if (r <= 0 || width_px <= 0 || sweep_deg <= 0 || gfxi_skip()) { gfxi_note("arc", s, c); return; }
    AKey key;
    memset(&key, 0, sizeof key);
    key.r = r;
    key.sw = width_px;
    key.sweep = sweep_deg > 359 ? 359 : sweep_deg;
    key.tail = tail;
    const GfxBaked *b = gfxi_cache_get(GFXK_ARC, &key, sizeof key);
    /* never left out to save time: one small texture, once, while the player waits anyway */
    if (!b) b = gfxi_cache_put(GFXK_ARC, &key, sizeof key, bake_arc(n, &key));
    if (b) {
        SDL_Rect d = gfxi_dev(s);
        gfxi_turn_dev(b->tex, &d, (double)(turn - floorf(turn)) * 360.0, gfxi_faded(c));
    }
    gfxi_note("arc", s, c);
}

/* ---- convex polygons and lines ---- */

typedef struct { int n; float fx, fy; Sint16 p[2 * POLY_MAX]; } PKey;

static void poly_draw(const SDL_FPoint *pts, int n, Argb c, const char *kind, const Rectf *logged)
{
    if (n > POLY_MAX) n = POLY_MAX;
    float minx = pts[0].x, maxx = pts[0].x, miny = pts[0].y, maxy = pts[0].y;
    for (int i = 1; i < n; i++) {
        minx = SHRUG_MIN(minx, pts[i].x); maxx = SHRUG_MAX(maxx, pts[i].x);
        miny = SHRUG_MIN(miny, pts[i].y); maxy = SHRUG_MAX(maxy, pts[i].y);
    }
    Rectf bb = rectf(minx, miny, maxx - minx, maxy - miny);
    Rectf lg = logged ? *logged : gfxi_apply(bb);
    if (n < 3 || gfxi_skip() || bb.w <= 0 || bb.h <= 0) { gfxi_note(kind, lg, c); return; }
    /* the raster starts at the whole px left/above the polygon; the points relative to it in 1/16 px */
    float ox = floorf(minx), oy = floorf(miny);
    PKey key;
    memset(&key, 0, sizeof key);
    key.n = n;
    /* the texture's size from the rounded points as well: one key, one size. From the exact ones a line ending at x.001
     * was baked a pixel wider, and the next one with the same key was squeezed */
    int cw = 1, ch = 1;
    for (int i = 0; i < n; i++) {
        key.p[2 * i] = (Sint16)lroundf((pts[i].x - ox) * 16);
        key.p[2 * i + 1] = (Sint16)lroundf((pts[i].y - oy) * 16);
        cw = SHRUG_MAX(cw, (key.p[2 * i] + 15) / 16);
        ch = SHRUG_MAX(ch, (key.p[2 * i + 1] + 15) / 16);
    }
    size_t ksz = offsetof(PKey, p) + sizeof(Sint16) * 2 * (size_t)n;
    const GfxBaked *b = gfxi_cache_get(GFXK_POLY, &key, ksz);
    if (!b && !gfx_defer()) {
        double xy[2 * POLY_MAX];
        for (int i = 0; i < 2 * n; i++) xy[i] = key.p[i] / 16.0;
        SDL_Surface *s = mask_surface(cw, ch);
        if (s)
            for (int y = 0; y < ch; y++)
                for (int x = 0; x < cw; x++) put_alpha(s, x, y, shape_poly_cov(xy, n, x, y));
        b = gfxi_cache_put(GFXK_POLY, &key, ksz, s);
    }
    Rectf fr = gfxi_apply(rectf(ox, oy, (float)cw, (float)ch));
    if (b) {
        SDL_Rect d = gfxi_dev(fr);
        gfxi_copy_dev(b->tex, NULL, &d, gfxi_faded(c));
    }
    gfxi_note(kind, lg, c);
}

void gfx_poly(const SDL_FPoint *pts, int n, Argb c)
{
    ASSERT_MAIN();
    if (!pts || n < 1) return;
    poly_draw(pts, n, c, "poly", NULL);
}

void gfx_line(float x0, float y0, float x1, float y1, float width_px, int round_caps, Argb c)
{
    ASSERT_MAIN();
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy), hw = width_px / 2;
    Rectf a = gfxi_apply(rectf(x0, y0, 0, 0)), b = gfxi_apply(rectf(x1, y1, 0, 0));
    Rectf logged = rectf(a.x, a.y, b.x - a.x, b.y - a.y);
    if (width_px <= 0) { gfxi_note("line", logged, c); return; }
    if (len < 1e-3f) {
        if (round_caps) {
            float rad[4] = { hw, hw, hw, hw };
            rrect_any(rectf(x0 - hw, y0 - hw, width_px, width_px), rad, 0, c, "line");
        } else {
            gfxi_note("line", logged, c);
        }
        return;
    }
    if (!round_caps && (fabsf(dx) < 1e-4f || fabsf(dy) < 1e-4f)) {
        /* axis-aligned butt line: a plain rect when its edges are whole px, else the baked raster below */
        Rectf rr = fabsf(dy) < 1e-4f ? rectf(SHRUG_MIN(x0, x1), y0 - hw, fabsf(dx), width_px)
                                     : rectf(x0 - hw, SHRUG_MIN(y0, y1), width_px, fabsf(dy));
        Rectf s = gfxi_apply(rr);
        if (fabsf(s.x - roundf(s.x)) < 0.01f && fabsf(s.y - roundf(s.y)) < 0.01f &&
            fabsf(s.w - roundf(s.w)) < 0.01f && fabsf(s.h - roundf(s.h)) < 0.01f) {
            if (!gfxi_skip()) {
                SDL_Rect d = gfxi_dev(s);
                gfxi_fill_dev(&d, gfxi_faded(c));
            }
            gfxi_note("line", logged, c);
            return;
        }
    }
    float ux = dx / len, uy = dy / len, nx = -uy * hw, ny = ux * hw;
    SDL_FPoint p[2 * 9 + 2];
    int n = 0;
    if (!round_caps) {
        p[n].x = x0 + nx; p[n].y = y0 + ny; n++;
        p[n].x = x1 + nx; p[n].y = y1 + ny; n++;
        p[n].x = x1 - nx; p[n].y = y1 - ny; n++;
        p[n].x = x0 - nx; p[n].y = y0 - ny; n++;
    } else {
        /* half circles of 8 segments at both ends */
        float base = atan2f(ny, nx);
        for (int i = 0; i <= 8; i++) {
            float t = base - (float)M_PI * i / 8;
            p[n].x = x1 + cosf(t) * hw; p[n].y = y1 + sinf(t) * hw; n++;
        }
        for (int i = 0; i <= 8; i++) {
            float t = base + (float)M_PI - (float)M_PI * i / 8;
            p[n].x = x0 + cosf(t) * hw; p[n].y = y0 + sinf(t) * hw; n++;
        }
    }
    if (gfxi_skip()) { gfxi_note("line", logged, c); return; }
    poly_draw(p, n, c, "line", &logged);
}
