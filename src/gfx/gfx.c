/*
 * gfx.c (P03): the frame, the state stacks (clip, translate, scale, alpha), texture bookkeeping, group layers and
 * cached layers on render targets, the shape cache shared with shape.c/shade.c, and the draw log (cr_P00a.md 1).
 *
 * Coordinates: callers draw in local px; the transform maps them to frame px (the 1920x1080 frame); the clip stack is
 * kept in frame px. While a group layer is open, drawing goes to its target texture, so frame px are shifted by the
 * layer's origin ("device" px). The draw log always gets frame px.
 *
 * Main thread only (ASSERT_MAIN in the PC build).
 */
#include "gfx.h"
#include "app.h"
#include "text.h"
#include "theme.h"
#ifdef SHRUG_DESKTOP
#include "reg.h"
#include "testdrive.h"
#endif

#include <math.h>
#include <stdint.h>
#include <stdio.h>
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

#define STACK 32
#define LAYER_DEPTH 2
#define POOL 4

static SDL_Renderer *R;
static int max_tex = 2048;
static int has_targets;
static SDL_BlendMode premul_mode;        /* custom ONE, ONE_MINUS_SRC_ALPHA; 0 when the renderer refuses it */
static int premul_ok = -1;               /* -1 = not probed yet */

typedef int (SDLCALL *GeomFn)(SDL_Renderer *, SDL_Texture *, const SDL_Vertex *, int, const int *, int);
static GeomFn geom;

/* transform: X = a * x + tx, Y = a * y + ty (frame px) */
typedef struct { float a, tx, ty; } Xf;
static Xf xf = { 1, 0, 0 }, xf_stack[STACK];
static int xf_n;
static float alpha = 1, alpha_stack[STACK];
static int alpha_n;
static Rectf clip_stack[STACK];
static int clip_n;
static unsigned clip_ser[STACK], clip_ser_next;   /* gfx_clip_serial */
static int clip_empty;
static int warm_n;               /* gfx_warm_begin depth */
static float org_x, org_y;               /* frame px of the current target's (0,0) */
static int drawlog_on, notes_off;
static const char *tag;
static Uint32 frame_no = 1;
static int depth;                /* open gfx_layer_begin calls, also those beyond LAYER_DEPTH */
static float px_scale = 1;       /* gfx_px_scale */
#ifdef SHRUG_WINDOWS
static float px_x0, px_y0;       /* frame px of the window's top-left pixel (letterbox), for gfx_tex_px */
#endif

/* group layers: pooled render targets (gfx_layer_begin/end) */
static struct { SDL_Texture *tex; int w, h; Uint32 used; int busy; } pool[POOL];

/* ---- the budget for new things (gfx.h) ----
 * Measured on the C3: a text 0.6 ms, a new letter 0.2 ms, a baked shape 0.2 to 5 ms, an icon or an emoji atlas 2 to
 * 25 ms. With 8 ms a frame, whatever the first new thing costs on top, a page fills up in a few frames, most of them
 * under the page transition. SHRUG_FRAME_BUDGET=<us> sets another time, 0 switches it off (A/B on the TV). */
enum { FRAME_US = 8000 };
static int bud_us;                       /* the open pass, 0 = no budget */
static Uint64 bud_end;                   /* performance counter at which its time is over, 0 = nothing new yet */
static int bud_left, bud_wait;           /* left out: for lack of time; still being loaded */
static int bud_made;                     /* asked and made */
static int bud_late;                     /* the last frame left something out: this one goes on with it */
static int walking;                      /* a panel is run through without drawing (gfx_cached_panel) */
static int frame_us = -1;

static PerfStats *perf(void) { return app_perf_mut(); }

static void count_call(void)
{
    PerfStats *p = perf();
    p->draw_calls++;
    p->frame_draw_calls++;
}

static void count_switch(void)
{
    PerfStats *p = perf();
    p->target_switches++;
    p->frame_target_switches++;
}

/* ---- internal helpers (see the block above) ---- */

float gfxi_scale(void) { return xf.a; }
Rectf gfxi_apply(Rectf r) { return rectf(xf.a * r.x + xf.tx, xf.a * r.y + xf.ty, xf.a * r.w, xf.a * r.h); }
int   gfxi_skip(void) { return clip_empty || alpha <= 0.0f; }
int   gfxi_walking(void) { return walking; }
Argb  gfxi_faded(Argb c) { return alpha >= 1.0f ? c : argb_fade(c, alpha); }

void gfxi_note(const char *kind, Rectf r, Argb c)
{
#ifdef SHRUG_DESKTOP
    if (drawlog_on && !notes_off) td_drawlog_add(kind, r.x, r.y, r.w, r.h, c, NULL, tag);
#else
    (void)kind; (void)r; (void)c;
#endif
}

SDL_Rect gfxi_dev(Rectf r)
{
    SDL_Rect o;
    float x = r.x - org_x, y = r.y - org_y;
    o.x = (int)lroundf(x);
    o.y = (int)lroundf(y);
    o.w = (int)lroundf(x + r.w) - o.x;
    o.h = (int)lroundf(y + r.h) - o.y;
    return o;
}

static void set_color(Argb c) { SDL_SetRenderDrawColor(R, ARGB_R(c), ARGB_G(c), ARGB_B(c), ARGB_A(c)); }

void gfxi_fill_dev(const SDL_Rect *d, Argb c)
{
    if (walking || d->w <= 0 || d->h <= 0 || ARGB_A(c) == 0) return;
    set_color(c);
    /* opaque: the same pixels without blending (the software renderer blends every pixel in BLEND mode) */
    if (ARGB_A(c) == 255) SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_NONE);
    SDL_RenderFillRect(R, d);
    if (ARGB_A(c) == 255) SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    count_call();
}

void gfxi_copy_dev(SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst, Argb c)
{
    if (!t || walking || dst->w <= 0 || dst->h <= 0 || ARGB_A(c) == 0) return;
    SDL_SetTextureColorMod(t, ARGB_R(c), ARGB_G(c), ARGB_B(c));
    SDL_SetTextureAlphaMod(t, ARGB_A(c));
    /* A texture without alpha (a photo, the page's gradient) has SDL_BLENDMODE_NONE: a copy, not a blend, so the GPU need
     * not read what lies under a full-screen picture and the software renderer is faster. Only a fade blends it. */
    SDL_BlendMode m = SDL_BLENDMODE_BLEND;
    int fade = ARGB_A(c) < 255 && SDL_GetTextureBlendMode(t, &m) == 0 && m == SDL_BLENDMODE_NONE;
    if (fade) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_RenderCopy(R, t, src, dst);
    if (fade) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    count_call();
}

void gfxi_turn_dev(SDL_Texture *t, const SDL_Rect *dst, double deg, Argb c)
{
    if (!t || dst->w <= 0 || dst->h <= 0 || ARGB_A(c) == 0) return;
    SDL_SetTextureColorMod(t, ARGB_R(c), ARGB_G(c), ARGB_B(c));
    SDL_SetTextureAlphaMod(t, ARGB_A(c));
    SDL_RenderCopyEx(R, t, NULL, dst, deg, NULL, SDL_FLIP_NONE);
    count_call();
}

int gfxi_geom(SDL_Texture *t, const SDL_Vertex *v, int nv, const int *idx, int ni)
{
    if (!geom) return 0;
    if (walking) return 1;
    if (t) {
        SDL_SetTextureColorMod(t, 255, 255, 255);
        SDL_SetTextureAlphaMod(t, 255);
    }
    if (geom(R, t, v, nv, idx, ni) != 0) return 0;
    count_call();
    return 1;
}

/* ---- shape cache: every baked texture of shape.c/shade.c, LRU within BUDGET_SHAPE ---- */

#define KEY_MAX 160
typedef struct {
    int kind;
    size_t n;
    uint64_t hash;
    unsigned char key[KEY_MAX];
    GfxBaked b;
    size_t bytes;
    Uint32 used;
} CacheEnt;

static CacheEnt *cache;
static int cache_n, cache_cap;
static size_t cache_bytes;

static uint64_t fnv(int kind, const void *key, size_t n)
{
    uint64_t h = 1469598103934665603ull ^ (uint64_t)kind;
    const unsigned char *p = key;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

const GfxBaked *gfxi_cache_get(int kind, const void *key, size_t n)
{
    if (n > KEY_MAX) return NULL;
    uint64_t h = fnv(kind, key, n);
    for (int i = 0; i < cache_n; i++) {
        CacheEnt *e = &cache[i];
        if (e->hash == h && e->kind == kind && e->n == n && !memcmp(e->key, key, n)) {
            e->used = frame_no;
            return &e->b;
        }
    }
    return NULL;
}

const GfxBaked *gfxi_cache_put(int kind, const void *key, size_t n, SDL_Surface *s)
{
    if (!s) return NULL;
    if (n > KEY_MAX) { SDL_FreeSurface(s); return NULL; }
    /* baked shapes are drawn stretched while a focus scale runs: linear filtering, set while the texture is made */
    char old[16];
    const char *h = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    snprintf(old, sizeof old, "%s", h ? h : "");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_Texture *t = gfx_create_texture(s);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, old[0] ? old : "nearest");   /* unset means nearest */
    int w = s->w, hh = s->h;
    SDL_FreeSurface(s);
    if (!t) return NULL;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (cache_n == cache_cap) {
        int cap = cache_cap ? cache_cap * 2 : 64;
        CacheEnt *c = realloc(cache, (size_t)cap * sizeof *c);
        if (!c) { gfx_destroy_texture(t, (size_t)w * (size_t)hh * 4); return NULL; }
        cache = c;
        cache_cap = cap;
    }
    CacheEnt *e = &cache[cache_n++];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    e->n = n;
    e->hash = fnv(kind, key, n);
    memcpy(e->key, key, n);
    e->b.tex = t;
    e->b.w = w;
    e->b.h = hh;
    e->bytes = (size_t)w * (size_t)hh * 4;
    e->used = frame_no;
    cache_bytes += e->bytes;
    return &e->b;
}

static void cache_drop(int i)
{
    gfx_destroy_texture(cache[i].b.tex, cache[i].bytes);
    cache_bytes -= cache[i].bytes;
    cache[i] = cache[--cache_n];
}

/* Drops least recently used entries not drawn in this frame until the cache fits its budget. */
static void cache_trim(size_t budget)
{
    while (cache_bytes > budget) {
        int victim = -1;
        for (int i = 0; i < cache_n; i++)
            if (cache[i].used != frame_no && (victim < 0 || cache[i].used < cache[victim].used)) victim = i;
        if (victim < 0) break;
        cache_drop(victim);
    }
}

/* ---- setup and frame ---- */

static void probe_geometry(void)
{
    const char *env = getenv("SHRUG_GFX_GEOMETRY");
    if (env && env[0] == '0') return;
#ifdef _WIN32
    const char *lib = "SDL2.dll";
#else
    const char *lib = "libSDL2-2.0.so.0";
#endif
    /* the TV's libSDL2 may predate 2.0.18: look the function up instead of linking it */
    void *h = SDL_LoadObject(lib);
    if (h) geom = (GeomFn)SDL_LoadFunction(h, "SDL_RenderGeometry");
    SDL_ClearError();
}

int gfx_init(SDL_Renderer *r)
{
    R = r;
    SDL_RendererInfo info;
    memset(&info, 0, sizeof info);
    if (SDL_GetRendererInfo(r, &info) == 0) {
        if (info.max_texture_width > 0) max_tex = info.max_texture_width;
        if (info.max_texture_height > 0 && info.max_texture_height < max_tex) max_tex = info.max_texture_height;
        has_targets = (info.flags & SDL_RENDERER_TARGETTEXTURE) != 0;
    }
    /* the software renderer draws textured triangles with visible texel shifts (measured 2026-12-01 on the gallery):
     * there every primitive takes the texture-only path */
    if (!(info.name && !strcmp(info.name, "software"))) probe_geometry();
    premul_mode = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                                             SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE,
                                             SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
    premul_ok = -1;
    fprintf(stderr, "gfx: renderer %s, geometry %s, render targets %s, max texture %d\n",
            info.name ? info.name : "?", geom ? "yes" : "no", has_targets ? "yes" : "no", max_tex);
    return 0;
}

SDL_Renderer *gfx_renderer(void) { return R; }
int gfx_has_geometry(void) { return geom != NULL; }
int gfx_max_texture(void) { return max_tex; }

static void apply_clip(void);

void gfx_begin_frame(void)
{
    ASSERT_MAIN();
    PerfStats *p = perf();
    p->frame_draw_calls = p->frame_uploads = p->frame_target_switches = 0;
    frame_no++;
    xf.a = 1; xf.tx = xf.ty = 0;
    xf_n = alpha_n = clip_n = 0;
    clip_empty = 0;
    alpha = 1;
    tag = NULL;
    org_x = org_y = 0;
    notes_off = 0;
    depth = 0;
    warm_n = 0;
    if (frame_us < 0) { const char *v = getenv("SHRUG_FRAME_BUDGET"); frame_us = v && *v ? atoi(v) : FRAME_US; }
    gfx_defer_begin(frame_us);
    for (int i = 0; i < POOL; i++) pool[i].busy = 0;
    SDL_RenderSetClipRect(R, NULL);
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    set_color(T.c.background | 0xFF000000u);
    SDL_RenderClear(R);
#ifdef SHRUG_WINDOWS
    /* the scale SDL applies to the frame (SDL_RenderSetLogicalSize or whatever app.c/winapp.c set), the smaller axis
     * when they differ; a scale within 0.2 % of 1 counts as 1 so a 1920x1080 window keeps the old path exactly */
    float sx = 1, sy = 1;
    SDL_RenderGetScale(R, &sx, &sy);
    float s = sx < sy ? sx : sy;
    if (!(s > 0.25f && s < 8.0f) || fabsf(s - 1.0f) < 0.002f) s = 1;
    px_scale = s;
    px_x0 = px_y0 = 0;
    if (s != 1) SDL_RenderWindowToLogical(R, 0, 0, &px_x0, &px_y0);
#endif
}

float gfx_px_scale(void) { return px_scale; }

static void layers_trim(void);
static size_t shape_budget = BUDGET_SHAPE, layer_budget = BUDGET_LAYER;

static struct { int left, frames, made; } bud_stat;      /* since the last testdrive word frame_budget */

void gfx_end_frame(void)
{
    ASSERT_MAIN();
    bud_late = gfx_defer_end() > 0;
    if (bud_late) {                      /* what was left out comes in the next frame */
        app_dirty();
        bud_stat.left += bud_left;
        bud_stat.frames++;
    }
    if (bud_made > bud_stat.made) bud_stat.made = bud_made;
    cache_trim(shape_budget);
    layers_trim();
}

void gfx_set_budget(size_t shapes, size_t layers)
{
    ASSERT_MAIN();
    shape_budget = shapes;
    layer_budget = layers;
    cache_trim(shape_budget);
    layers_trim();
}

void gfx_cache_clear(void)
{
    ASSERT_MAIN();
    /* radii and widths are part of every key, so the old entries are only memory: free the shapes, keep shades */
    for (int i = cache_n - 1; i >= 0; i--)
        if (cache[i].kind != GFXK_SHADE && cache[i].kind != GFXK_RADIAL) cache_drop(i);
}

/* ---- stacks ---- */

static void apply_clip(void)
{
    if (!clip_n) {
        clip_empty = 0;
        if (!walking) SDL_RenderSetClipRect(R, NULL);
        return;
    }
    SDL_Rect o = gfxi_dev(clip_stack[clip_n - 1]);
    clip_empty = o.w <= 0 || o.h <= 0;
    if (walking) return;
    if (o.w < 0) o.w = 0;
    if (o.h < 0) o.h = 0;
    SDL_RenderSetClipRect(R, &o);
}

void gfx_warm_begin(void)
{
    ASSERT_MAIN();
    warm_n++;
    gfx_push_clip(rectf(0, 0, 0, 0));
}

void gfx_warm_end(void)
{
    ASSERT_MAIN();
    if (!warm_n) return;
    warm_n--;
    gfx_pop_clip();
}

int gfx_warming(void) { return warm_n > 0; }

void gfx_defer_begin(int us)
{
    ASSERT_MAIN();
    bud_us = us > 0 ? us : 0;
    bud_end = 0;
    bud_left = bud_wait = bud_made = 0;
}

int gfx_defer_end(void)
{
    bud_us = 0;
    return bud_left;
}

static int budgeted(void);

int gfx_deferring(void)
{
    return bud_end && budgeted() && SDL_GetPerformanceCounter() >= bud_end;
}

int gfx_defer(void)
{
    if (!budgeted()) return 0;
    Uint64 now = SDL_GetPerformanceCounter();
    if (!bud_end) bud_end = now + (Uint64)bud_us * SDL_GetPerformanceFrequency() / 1000000;
    else if (now >= bud_end) { bud_left++; return 1; }
    bud_made++;
    return 0;
}

int gfx_catching_up(void) { return bud_late; }

void gfx_defer_spent(int us)
{
    if (us >= bud_us) bud_end = 1;       /* nothing new in this frame */
    else bud_us -= us;
}

int gfx_can_wait(void)
{
    if (!budgeted()) return 0;
    bud_wait++;
    return 1;
}

void gfx_push_clip(Rectf r)
{
    ASSERT_MAIN();
    Rectf s = gfxi_apply(r);
    if (clip_n) {
        Rectf c = clip_stack[clip_n - 1];
        float x0 = SHRUG_MAX(s.x, c.x), y0 = SHRUG_MAX(s.y, c.y);
        float x1 = SHRUG_MIN(s.x + s.w, c.x + c.w), y1 = SHRUG_MIN(s.y + s.h, c.y + c.h);
        s = rectf(x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
    }
    if (clip_n < STACK) { clip_ser[clip_n] = ++clip_ser_next; clip_stack[clip_n++] = s; }
    apply_clip();
}

int gfx_clip_depth(void) { return clip_n; }
unsigned gfx_clip_serial(int level) { return level >= 1 && level <= clip_n ? clip_ser[level - 1] : 0; }
unsigned gfx_clip_pushes(void) { return clip_ser_next; }

void gfx_pop_clip(void)
{
    ASSERT_MAIN();
    if (clip_n) clip_n--;
    apply_clip();
}

void gfx_push_translate(float dx, float dy)
{
    if (xf_n < STACK) xf_stack[xf_n++] = xf;
    xf.tx += xf.a * dx;
    xf.ty += xf.a * dy;
}

void gfx_pop_translate(void) { if (xf_n) xf = xf_stack[--xf_n]; }

void gfx_push_scale(float cx, float cy, float s)
{
    if (xf_n < STACK) xf_stack[xf_n++] = xf;
    xf.tx += xf.a * cx * (1 - s);
    xf.ty += xf.a * cy * (1 - s);
    xf.a *= s;
}

void gfx_pop_scale(void) { if (xf_n) xf = xf_stack[--xf_n]; }

void gfx_push_alpha(float a)
{
    if (alpha_n < STACK) alpha_stack[alpha_n++] = alpha;
    alpha *= a < 0 ? 0 : a > 1 ? 1 : a;
}

void gfx_pop_alpha(void) { if (alpha_n) alpha = alpha_stack[--alpha_n]; }

/* ---- render targets ---- */

/* Draws a texture whose colours are premultiplied (the content of a render target) with alpha a. */
static void copy_premul(SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst, float a)
{
    if (a <= 0 || walking) return;
    Uint8 a8 = (Uint8)lroundf(255.0f * (a > 1 ? 1 : a));
    if (premul_ok < 0) premul_ok = SDL_SetTextureBlendMode(t, premul_mode) == 0;
    if (premul_ok) {
        SDL_SetTextureBlendMode(t, premul_mode);
        SDL_SetTextureColorMod(t, a8, a8, a8);
    } else {
        /* the software renderer has no custom blend modes: straight alpha, exact wherever the content is opaque */
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureColorMod(t, 255, 255, 255);
    }
    SDL_SetTextureAlphaMod(t, a8);
    SDL_RenderCopy(R, t, src, dst);
    count_call();
}

static SDL_Texture *make_target(int w, int h)
{
    SDL_Texture *t = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);
    if (!t) return NULL;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    PerfStats *p = perf();
    p->tex_creations++;
    p->tex_bytes += (size_t)w * (size_t)h * 4;
    p->layer_bytes += (size_t)w * (size_t)h * 4;
    return t;
}

static void free_target(SDL_Texture *t, int w, int h)
{
    if (!t) return;
    SDL_DestroyTexture(t);
    PerfStats *p = perf();
    size_t b = (size_t)w * (size_t)h * 4;
    p->tex_bytes = p->tex_bytes > b ? p->tex_bytes - b : 0;
    p->layer_bytes = p->layer_bytes > b ? p->layer_bytes - b : 0;
}

static void set_target(SDL_Texture *t)
{
    SDL_SetRenderTarget(R, t);
    count_switch();
}


typedef struct {
    int slot;                    /* pool slot, -1 = fallback (no target) */
    Rectf frame;                 /* bounds in frame px */
    SDL_Rect dev;                /* the target area in the frame (frame px, whole pixels) */
    float org_x, org_y;          /* origin before */
    float alpha;                 /* alpha stack before */
    int alpha_n;
    SDL_Texture *prev;
} LayerCtx;
static LayerCtx lstack[LAYER_DEPTH];

static int pool_get(int w, int h)
{
    int best = -1;
    for (int i = 0; i < POOL; i++)
        if (pool[i].tex && !pool[i].busy && pool[i].w >= w && pool[i].h >= h &&
            (best < 0 || pool[i].w * pool[i].h < pool[best].w * pool[best].h)) best = i;
    if (best >= 0) return best;
    int slot = -1;
    for (int i = 0; i < POOL; i++)
        if (!pool[i].tex) { slot = i; break; }
    if (slot < 0)
        for (int i = 0; i < POOL; i++)
            if (!pool[i].busy && (slot < 0 || pool[i].used < pool[slot].used)) slot = i;
    if (slot < 0) return -1;
    free_target(pool[slot].tex, pool[slot].w, pool[slot].h);
    pool[slot].tex = NULL;
    /* sizes in steps of 64 px, so a layer that grows by a few px (a scale animation) keeps its texture */
    int tw = SHRUG_MIN((w + 63) & ~63, max_tex), th = SHRUG_MIN((h + 63) & ~63, max_tex);
    pool[slot].tex = make_target(tw, th);
    if (!pool[slot].tex) return -1;
    pool[slot].w = tw;
    pool[slot].h = th;
    return slot;
}

int gfx_layer_begin(Rectf bounds)
{
    ASSERT_MAIN();
    int d = depth++;
    if (d >= LAYER_DEPTH) return 0;
    LayerCtx *c = &lstack[d];
    memset(c, 0, sizeof *c);
    c->slot = -1;
    c->frame = gfxi_apply(bounds);
    if (!has_targets || warm_n || walking) return 0;      /* these passes draw nothing: no target switch for them */
    /* whole pixels around the bounds, so anti-aliased edges stay inside */
    int x0 = (int)floorf(c->frame.x), y0 = (int)floorf(c->frame.y);
    int x1 = (int)ceilf(c->frame.x + c->frame.w), y1 = (int)ceilf(c->frame.y + c->frame.h);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w > max_tex || h > max_tex) return 0;
    int slot = pool_get(w, h);
    if (slot < 0) return 0;
    pool[slot].busy = 1;
    pool[slot].used = frame_no;
    c->slot = slot;
    c->dev.x = x0; c->dev.y = y0; c->dev.w = w; c->dev.h = h;
    c->org_x = org_x; c->org_y = org_y;
    c->alpha = alpha; c->alpha_n = alpha_n;
    c->prev = SDL_GetRenderTarget(R);
    set_target(pool[slot].tex);
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(R, 0, 0, 0, 0);
    SDL_RenderClear(R);
    org_x = (float)x0;
    org_y = (float)y0;
    alpha = 1;                   /* the layer's content at full alpha; the alpha in effect applies at gfx_layer_end */
    apply_clip();
    return 1;
}

void gfx_layer_end(float a, float scale)
{
    ASSERT_MAIN();
    if (!depth) return;
    int d = --depth;
    if (d >= LAYER_DEPTH) return;
    LayerCtx *c = &lstack[d];
    if (c->slot < 0) return;     /* fallback: the caller drew directly (inside its own gfx_push_alpha) */
    set_target(c->prev);
    org_x = c->org_x;
    org_y = c->org_y;
    alpha = c->alpha;
    alpha_n = c->alpha_n;
    apply_clip();
    pool[c->slot].busy = 0;
    float cx = c->frame.x + c->frame.w / 2, cy = c->frame.y + c->frame.h / 2;
    Rectf dst = rectf(cx + (c->dev.x - cx) * scale, cy + (c->dev.y - cy) * scale, c->dev.w * scale, c->dev.h * scale);
    SDL_Rect src = { 0, 0, c->dev.w, c->dev.h };
    SDL_Rect dv = gfxi_dev(dst);
    float la = a < 0 ? 0 : a > 1 ? 1 : a;
    if (!clip_empty) copy_premul(pool[c->slot].tex, &src, &dv, alpha * la);
    gfxi_note("layer", dst, ARGB((Uint32)lroundf(255 * la), 0xFFFFFF));
}

/* cached layers */
struct Layer {
    uint64_t key; int w, h; SDL_Texture *tex; unsigned gen; int valid; Uint32 used;
    unsigned next; int turns, ready;     /* on the way to the content next: contents walked since it was drawn, all made */
};
#define LAYERS 16
static struct Layer layers[LAYERS];

typedef struct {
    struct Layer *l;
    Xf xf;
    int xf_n, alpha_n, clip_n, warm_n, notes_off;
    float alpha, org_x, org_y;
    SDL_Texture *prev;
    int left;                            /* walking: what the pass had left out before */
} CachedCtx;
static CachedCtx cdraw;

/* Not while a cached layer is really drawn: that happens once, a gap would stay */
static int budgeted(void) { return bud_us && (!cdraw.l || walking); }

static size_t layer_bytes_total(void)
{
    size_t b = 0;
    for (int i = 0; i < LAYERS; i++) if (layers[i].tex) b += (size_t)layers[i].w * (size_t)layers[i].h * 4;
    for (int i = 0; i < POOL; i++) if (pool[i].tex) b += (size_t)pool[i].w * (size_t)pool[i].h * 4;
    return b;
}

static void layers_trim(void)
{
    /* pooled group targets and cached panels share one budget; whatever this frame used stays */
    while (layer_bytes_total() > layer_budget) {
        int pi = -1, li = -1;
        for (int i = 0; i < POOL; i++)
            if (pool[i].tex && !pool[i].busy && pool[i].used != frame_no && (pi < 0 || pool[i].used < pool[pi].used))
                pi = i;
        for (int i = 0; i < LAYERS; i++)
            if (layers[i].tex && layers[i].used != frame_no && &layers[i] != cdraw.l &&
                (li < 0 || layers[i].used < layers[li].used)) li = i;
        if (pi < 0 && li < 0) break;
        if (li < 0 || (pi >= 0 && pool[pi].used <= layers[li].used)) {
            free_target(pool[pi].tex, pool[pi].w, pool[pi].h);
            memset(&pool[pi], 0, sizeof pool[pi]);
        } else {
            free_target(layers[li].tex, layers[li].w, layers[li].h);
            memset(&layers[li], 0, sizeof layers[li]);
        }
    }
}

void gfx_cached_free(Layer *l)
{
    if (!l || !l->tex || l == cdraw.l) return;
    free_target(l->tex, l->w, l->h);
    memset(l, 0, sizeof *l);
}

Layer *gfx_cached_layer(uint64_t key, int w, int h)
{
    ASSERT_MAIN();
    if (!has_targets || w <= 0 || h <= 0 || w > max_tex || h > max_tex) return NULL;
    struct Layer *victim = NULL;
    for (int i = 0; i < LAYERS; i++) {
        if (layers[i].tex && layers[i].key == key && layers[i].w == w && layers[i].h == h) {
            layers[i].used = frame_no;
            return &layers[i];
        }
        if (&layers[i] == cdraw.l) continue;
        if (!victim || !layers[i].tex || (victim->tex && layers[i].used < victim->used)) victim = &layers[i];
    }
    if (!victim) return NULL;
    free_target(victim->tex, victim->w, victim->h);
    memset(victim, 0, sizeof *victim);
    victim->tex = make_target(w, h);
    if (!victim->tex) return NULL;
    victim->key = key;
    victim->w = w;
    victim->h = h;
    victim->used = frame_no;
    return victim;
}

/* A panel is drawn when everything it needs exists, one of them in a frame and nothing else new after it: the
 * settings' two previews at once took 36 to 44 ms on the C3 with every part made before (460 to 560 calls, two target
 * switches), and the ring of the stats made 120 small shapes first (60 to 90 ms).
 * PANEL_TURNS: content that changes faster than its parts are made is drawn all the same. */
enum { PANEL_TURNS = 3 };

static int cached_begin(Layer *l, unsigned content_gen, int panel)
{
    static Uint32 panel_frame;           /* the frame that drew a panel last */
    ASSERT_MAIN();
    if (!l || !l->tex || cdraw.l) return 0;
    l->used = frame_no;
    content_gen ^= text_gen() * 0x9E3779B1u;     /* a fallback font arrived: characters may have been missing */
    if (l->valid && l->gen == content_gen) return 0;
    if (panel && (!l->turns || l->next != content_gen)) {
        l->next = content_gen;
        l->ready = 0;
        l->turns++;
    }
    walking = panel && !l->ready && l->turns <= PANEL_TURNS;
    if (panel && !walking) {
        if (panel_frame == frame_no || (l->ready && gfx_deferring())) { bud_left++; return 0; }
        panel_frame = frame_no;
        bud_end = 1;
    }
    cdraw.left = bud_left + bud_wait;
    if (!walking) {
        l->gen = content_gen;
        l->valid = 1;
        l->turns = 0;
    }
    cdraw.l = l;
    cdraw.xf = xf; cdraw.xf_n = xf_n;
    cdraw.alpha = alpha; cdraw.alpha_n = alpha_n;
    cdraw.clip_n = clip_n;
    cdraw.warm_n = warm_n;
    cdraw.org_x = org_x; cdraw.org_y = org_y;
    cdraw.notes_off = notes_off;
    cdraw.prev = SDL_GetRenderTarget(R);
    xf.a = 1; xf.tx = xf.ty = 0;
    alpha = 1;
    org_x = org_y = 0;
    clip_n = 0;
    warm_n = 0;                  /* a warm pass gets the whole panel ready, texts too */
    notes_off = 1;               /* layer px are not frame px: the panel shows up once, as "layer", when drawn */
    if (!walking) {
        set_target(l->tex);
        SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(R, 0, 0, 0, 0);
        SDL_RenderClear(R);
    }
    apply_clip();
    return 1;
}

int gfx_cached_begin(Layer *l, unsigned content_gen) { return cached_begin(l, content_gen, 0); }
int gfx_cached_panel(Layer *l, unsigned content_gen) { return cached_begin(l, content_gen, bud_us > 0); }

void gfx_cached_end(void)
{
    ASSERT_MAIN();
    if (!cdraw.l) return;
    if (!walking) set_target(cdraw.prev);
    else if (bud_left + bud_wait == cdraw.left) {
        cdraw.l->ready = 1;
        bud_left++;              /* the next frame draws it */
    }
    walking = 0;
    xf = cdraw.xf; xf_n = cdraw.xf_n;
    alpha = cdraw.alpha; alpha_n = cdraw.alpha_n;
    clip_n = cdraw.clip_n;
    warm_n = cdraw.warm_n;
    org_x = cdraw.org_x; org_y = cdraw.org_y;
    notes_off = cdraw.notes_off;
    cdraw.l = NULL;
    apply_clip();
}

void gfx_cached_draw(Layer *l, Rectf dst, float a)
{
    ASSERT_MAIN();
    if (!l || !l->tex) return;
    l->used = frame_no;
    if (!l->valid) return;       /* a panel still on its way */
    Rectf s = gfxi_apply(dst);
    if (!gfxi_skip()) {
        SDL_Rect d = gfxi_dev(s);
        copy_premul(l->tex, NULL, &d, alpha * (a < 0 ? 0 : a > 1 ? 1 : a));
    }
    gfxi_note("layer", s, ARGB((Uint32)lroundf(255 * (a < 0 ? 0 : a > 1 ? 1 : a)), 0xFFFFFF));
}

/* ---- primitives without a baked shape ---- */

void gfx_fill(Rectf r, Argb c)
{
    ASSERT_MAIN();
    Rectf s = gfxi_apply(r);
    if (!gfxi_skip()) {
        SDL_Rect d = gfxi_dev(s);
        gfxi_fill_dev(&d, gfxi_faded(c));
    }
    gfxi_note("rect", s, c);
}

void gfx_fill_rects(const Rectf *r, int n, Argb c)
{
    ASSERT_MAIN();
    if (!r || n <= 0) return;
    Argb f = gfxi_faded(c);
    int skip = walking || gfxi_skip() || ARGB_A(f) == 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    SDL_Rect d[256];
    int k = 0;
    if (!skip) {
        set_color(f);
        if (ARGB_A(f) == 255) SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_NONE);
    }
    for (int i = 0; i < n; i++) {
        Rectf s = gfxi_apply(r[i]);
        if (s.x < x0) x0 = s.x;
        if (s.y < y0) y0 = s.y;
        if (s.x + s.w > x1) x1 = s.x + s.w;
        if (s.y + s.h > y1) y1 = s.y + s.h;
        if (skip) continue;
        d[k] = gfxi_dev(s);
        if (d[k].w > 0 && d[k].h > 0) k++;
        if (k == COUNT_OF(d) || (i == n - 1 && k)) {
            SDL_RenderFillRects(R, d, k);
            count_call();
            k = 0;
        }
    }
    if (!skip && ARGB_A(f) == 255) SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    gfxi_note("rects", rectf(x0, y0, x1 - x0, y1 - y0), c);
}

void gfx_scrim(Argb c)
{
    ASSERT_MAIN();
    Rectf s = rectf(0, 0, SCREEN_W, SCREEN_H);
    if (!gfxi_skip()) {
        SDL_Rect d = gfxi_dev(s);
        gfxi_fill_dev(&d, gfxi_faded(c));
    }
    gfxi_note("scrim", s, c);
}

void gfx_punch(Rectf r)
{
    ASSERT_MAIN();
    Rectf s = gfxi_apply(r);
    if (!clip_empty && !walking) {
        SDL_Rect o = gfxi_dev(s);
        SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(R, 0, 0, 0, 0);
        SDL_RenderFillRect(R, &o);
        SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
        count_call();
    }
    gfxi_note("punch", s, 0);
}

/* ---- textures ---- */

void gfx_tex(SDL_Texture *t, const SDL_Rect *src, Rectf dst, Argb tint)
{
    ASSERT_MAIN();
    if (!t) return;
    Rectf s = gfxi_apply(dst);
    if (!gfxi_skip()) {
        SDL_Rect o = gfxi_dev(s);
        gfxi_copy_dev(t, src, &o, gfxi_faded(tint));
    }
    gfxi_note("image", s, tint);
}

void gfx_tex_px(SDL_Texture *t, Rectf dst, Argb tint)
{
#ifdef SHRUG_WINDOWS
    ASSERT_MAIN();
    if (!t) return;
    if (px_scale == 1 || depth || walking || SDL_GetRenderTarget(R)) { gfx_tex(t, NULL, dst, tint); return; }
    Rectf s = gfxi_apply(dst);
    if (!gfxi_skip()) {
        Argb c = gfxi_faded(tint);
        if (ARGB_A(c)) {
            SDL_FRect o = { s.x, s.y, s.w, s.h };
            if (xf.a == 1.0f) {
                o.x = px_x0 + roundf((s.x - px_x0) * px_scale) / px_scale;
                o.y = px_y0 + roundf((s.y - px_y0) * px_scale) / px_scale;
            }
            SDL_SetTextureColorMod(t, ARGB_R(c), ARGB_G(c), ARGB_B(c));
            SDL_SetTextureAlphaMod(t, ARGB_A(c));
            SDL_RenderCopyF(R, t, NULL, &o);
            count_call();
        }
    }
    gfxi_note("image", s, tint);
#else
    gfx_tex(t, NULL, dst, tint);
#endif
}

SDL_Texture *gfx_create_texture(SDL_Surface *s)
{
    ASSERT_MAIN();
    if (!s) return NULL;
    SDL_Texture *t = SDL_CreateTextureFromSurface(R, s);
    if (!t) return NULL;
    PerfStats *p = perf();
    size_t bytes = (size_t)s->w * (size_t)s->h * 4;
    p->tex_creations++;
    p->tex_uploads++;
    p->frame_uploads++;
    p->tex_upload_bytes += bytes;
    p->tex_bytes += bytes;
    return t;
}

void gfx_destroy_texture(SDL_Texture *t, size_t bytes)
{
    ASSERT_MAIN();
    if (!t) return;
    SDL_DestroyTexture(t);
    PerfStats *p = perf();
    p->tex_bytes = p->tex_bytes > bytes ? p->tex_bytes - bytes : 0;
}

/* ---- draw log ---- */

void gfx_drawlog_enable(int on) { drawlog_on = on; }
void gfx_tag(const char *t) { tag = t; }

void gfx_drawlog_note(const char *kind, Rectf r, Argb c, const char *text)
{
#ifdef SHRUG_DESKTOP
    Rectf s = gfxi_apply(r);
    if (drawlog_on && !notes_off) td_drawlog_add(kind, s.x, s.y, s.w, s.h, c, text, tag);
#else
    (void)kind; (void)r; (void)c; (void)text;
#endif
}

Rectf gfx_frame_rect(Rectf r)
{
    Rectf f = gfxi_apply(r);
    if (gfxi_skip()) return rectf(f.x, f.y, 0, 0);
    if (clip_n) {
        Rectf c = clip_stack[clip_n - 1];
        float x0 = f.x > c.x ? f.x : c.x, y0 = f.y > c.y ? f.y : c.y;
        float x1 = f.x + f.w < c.x + c.w ? f.x + f.w : c.x + c.w, y1 = f.y + f.h < c.y + c.h ? f.y + f.h : c.y + c.h;
        f = x1 > x0 && y1 > y0 ? rectf(x0, y0, x1 - x0, y1 - y0) : rectf(x0, y0, 0, 0);
    }
    return f;
}

#ifdef SHRUG_DESKTOP
/* frame_budget [us]: metrics new_max (most new things in one frame), left_out (things left out) and left_frames (frames
 * that left something out) since the last call. With us it is the budget from now on (0 = none, 1 = one new thing a
 * frame), and every shape, text and layer is made anew: a page must look the same in the end as without a budget. */
REGISTER_TD("frame_budget", td_frame_budget);
int td_frame_budget(const char *td_args_)
{
    td_metric("new_max", bud_stat.made);
    td_metric("left_out", bud_stat.left);
    td_metric("left_frames", bud_stat.frames);
    memset(&bud_stat, 0, sizeof bud_stat);
    if (td_args_ && *td_args_) {
        frame_us = atoi(td_args_);
        gfx_cache_clear();
        text_cache_clear();
        for (int i = 0; i < LAYERS; i++) layers[i].valid = layers[i].turns = 0;
        app_dirty();
    }
    return 0;
}
#endif
