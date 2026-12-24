/* NEEDS-CONTRACT: gfx.h app.h theme.h text.h */
/*
 * Unit test of the budget for new things and the cached layers of src/gfx/gfx.c (P03) with a
 * fake clock and fake SDL calls that only count: what a frame may make, what it leaves out, and that a panel is drawn
 * once everything it needs exists, one of them in a frame.
 */
#define SDL_MAIN_HANDLED
#include "gfx.h"
#include "app.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- fakes: the kernel, text, theme ---- */
static PerfStats perf;
PerfStats *app_perf_mut(void) { return &perf; }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); exit(1); }
static int dirties;
void app_dirty(void) { dirties++; }
static unsigned fonts;
unsigned text_gen(void) { return fonts; }
void text_cache_clear(void) {}
Theme T;
void td_drawlog_add(const char *kind, float x, float y, float w, float h, Uint32 argb, const char *text, const char *tag)
{ (void)kind; (void)x; (void)y; (void)w; (void)h; (void)argb; (void)text; (void)tag; }
void td_metric(const char *name, double value) { (void)name; (void)value; }

/* ---- fakes: SDL (1 tick = 1 us; the renderer has targets and no geometry) ---- */
static Uint64 us = 1000;
Uint64 SDLCALL SDL_GetPerformanceCounter(void) { return us; }
Uint64 SDLCALL SDL_GetPerformanceFrequency(void) { return 1000000; }
static int draws, targets;                  /* calls that reach the screen or a layer; target switches */
static SDL_Texture *target;
int SDLCALL SDL_GetRendererInfo(SDL_Renderer *r, SDL_RendererInfo *i)
{ (void)r; i->name = "software"; i->flags = SDL_RENDERER_TARGETTEXTURE; i->max_texture_width = i->max_texture_height = 4096; return 0; }
SDL_BlendMode SDLCALL SDL_ComposeCustomBlendMode(SDL_BlendFactor a, SDL_BlendFactor b, SDL_BlendOperation c, SDL_BlendFactor d,
                                                 SDL_BlendFactor e, SDL_BlendOperation f)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return SDL_BLENDMODE_INVALID; }
void *SDLCALL SDL_LoadObject(const char *f) { (void)f; return NULL; }
void *SDLCALL SDL_LoadFunction(void *h, const char *n) { (void)h; (void)n; return NULL; }
void SDLCALL SDL_ClearError(void) { }
const char *SDLCALL SDL_GetHint(const char *n) { (void)n; return NULL; }
SDL_bool SDLCALL SDL_SetHint(const char *n, const char *v) { (void)n; (void)v; return SDL_TRUE; }
int SDLCALL SDL_RenderSetClipRect(SDL_Renderer *r, const SDL_Rect *c) { (void)r; (void)c; return 0; }
int SDLCALL SDL_SetRenderDrawBlendMode(SDL_Renderer *r, SDL_BlendMode m) { (void)r; (void)m; return 0; }
int SDLCALL SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 a, Uint8 b, Uint8 c, Uint8 d) { (void)r; (void)a; (void)b; (void)c; (void)d; return 0; }
int SDLCALL SDL_RenderClear(SDL_Renderer *r) { (void)r; return 0; }
int SDLCALL SDL_RenderFillRect(SDL_Renderer *r, const SDL_Rect *d) { (void)r; (void)d; draws++; return 0; }
int SDLCALL SDL_RenderFillRects(SDL_Renderer *r, const SDL_Rect *d, int n) { (void)r; (void)d; (void)n; draws++; return 0; }
static SDL_BlendMode tex_mode, copied_mode;
int SDLCALL SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *s, const SDL_Rect *d) { (void)r; (void)t; (void)s; (void)d; draws++; copied_mode = tex_mode; return 0; }
int SDLCALL SDL_GetTextureBlendMode(SDL_Texture *t, SDL_BlendMode *m) { (void)t; *m = tex_mode; return 0; }
int SDLCALL SDL_RenderCopyEx(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *s, const SDL_Rect *d, const double a, const SDL_Point *c, const SDL_RendererFlip f) { (void)r; (void)t; (void)s; (void)d; (void)a; (void)c; (void)f; draws++; return 0; }
SDL_Texture *SDLCALL SDL_CreateTexture(SDL_Renderer *r, Uint32 f, int a, int w, int h) { (void)r; (void)f; (void)a; (void)w; (void)h; return malloc(1); }
SDL_Texture *SDLCALL SDL_CreateTextureFromSurface(SDL_Renderer *r, SDL_Surface *s) { (void)r; (void)s; return malloc(1); }
void SDLCALL SDL_DestroyTexture(SDL_Texture *t) { free(t); }
int SDLCALL SDL_SetTextureBlendMode(SDL_Texture *t, SDL_BlendMode m) { (void)t; if (m == SDL_BLENDMODE_INVALID) return -1; tex_mode = m; return 0; }
int SDLCALL SDL_SetTextureColorMod(SDL_Texture *t, Uint8 a, Uint8 b, Uint8 c) { (void)t; (void)a; (void)b; (void)c; return 0; }
int SDLCALL SDL_SetTextureAlphaMod(SDL_Texture *t, Uint8 a) { (void)t; (void)a; return 0; }
int SDLCALL SDL_SetTextureScaleMode(SDL_Texture *t, SDL_ScaleMode m) { (void)t; (void)m; return 0; }
int SDLCALL SDL_QueryTexture(SDL_Texture *t, Uint32 *f, int *a, int *w, int *h) { (void)t; (void)f; (void)a; (void)w; (void)h; return -1; }
int SDLCALL SDL_SetRenderTarget(SDL_Renderer *r, SDL_Texture *t) { (void)r; target = t; targets++; return 0; }
SDL_Texture *SDLCALL SDL_GetRenderTarget(SDL_Renderer *r) { (void)r; return target; }
void SDLCALL SDL_FreeSurface(SDL_Surface *s) { (void)s; }
int SDLCALL SDL_UpdateTexture(SDL_Texture *t, const SDL_Rect *r, const void *p, int pitch) { (void)t; (void)r; (void)p; (void)pitch; return 0; }

/* ---- the frame under test ---- */
static int made[16];                        /* the new things: made once, each takes 3 ms */
static int loading;                         /* a file is on its way */

static void thing(int i)
{
    if (made[i] || gfx_defer()) return;
    made[i] = 1;
    us += 3000;
}

/* the content of a layer: n things from the first on */
static int content(int first, int n)
{
    for (int i = first; i < first + n; i++) thing(i);
    if (loading) gfx_can_wait();
    gfx_fill(rectf(0, 0, 50, 50), 0xFFFFFFFFu);
    gfx_cached_end();
    return 1;
}

/* 1 = its code ran */
static int panel(Layer *l, unsigned gen, int first, int n) { return gfx_cached_panel(l, gen) && content(first, n); }

static int count(int first, int n) { int k = 0; for (int i = first; i < first + n; i++) k += made[i]; return k; }

static void test_budget(void)
{
    memset(made, 0, sizeof made);
    CHECK(gfx_defer() == 0 && gfx_can_wait() == 0 && gfx_deferring() == 0);      /* outside a frame: no budget */
    gfx_begin_frame();
    us += 20000;                                        /* drawing what exists does not count */
    CHECK(!gfx_deferring());
    for (int i = 0; i < 5; i++) thing(i);               /* 0, 3 and 6 ms after the first: the fourth is too late */
    CHECK(count(0, 5) == 3 && gfx_deferring() && gfx_can_wait() == 1);
    dirties = 0;
    gfx_end_frame();
    CHECK(dirties == 1);
    CHECK(gfx_defer() == 0);                            /* the frame is over */
    gfx_begin_frame();
    for (int i = 0; i < 5; i++) thing(i);
    gfx_can_wait();
    gfx_end_frame();
    CHECK(count(0, 5) == 5 && dirties == 1);            /* complete; what still loads asks by itself */
    /* one thing over the whole budget: every frame makes at least one */
    gfx_begin_frame();
    CHECK(gfx_defer() == 0);
    us += 50000;
    CHECK(gfx_defer() == 1);
    gfx_end_frame();
    gfx_begin_frame();
    CHECK(gfx_defer() == 0);
    gfx_end_frame();
    /* time that went into something else is not there; too little left: nothing new */
    gfx_begin_frame();
    gfx_defer_spent(6000);
    CHECK(gfx_defer() == 0);
    us += 2500;
    CHECK(gfx_defer() == 1);
    gfx_end_frame();
    gfx_begin_frame();
    gfx_defer_spent(9000);
    CHECK(gfx_defer() == 1);
    gfx_end_frame();
    gfx_begin_frame();
    CHECK(gfx_defer() == 0);
    /* a pass with its own time inside the frame (scr.c, home under the splash), nothing after it is left out */
    gfx_defer_begin(1000);
    CHECK(gfx_defer() == 0);
    us += 1500;
    CHECK(gfx_defer() == 1 && gfx_defer_end() == 1);
    us += 50000;
    CHECK(gfx_defer() == 0);
    gfx_end_frame();
}

static void test_layers(void)
{
    memset(made, 0, sizeof made);
    /* a plain layer is drawn at once and completely, whatever the time */
    Layer *s = gfx_cached_layer(1, 100, 100);
    gfx_begin_frame();
    CHECK(gfx_defer() == 0);
    us += 9000;
    int d = draws, t = targets;
    CHECK(gfx_cached_begin(s, 1) && content(0, 4) && count(0, 4) == 4 && draws == d + 1 && targets == t + 2);
    CHECK(gfx_defer() == 1);                            /* the frame's own time is still over */
    gfx_end_frame();
    CHECK(!gfx_cached_begin(s, 1));

    /* a panel: run through until all is made, then drawn, then kept */
    memset(made, 0, sizeof made);
    Layer *l = gfx_cached_layer(2, 640, 360);
    Rectf dst = rectf(0, 0, 640, 360);
    d = draws, t = targets, dirties = 0;
    gfx_begin_frame();
    CHECK(panel(l, 7, 0, 5) && count(0, 5) == 3);
    gfx_cached_draw(l, dst, 1);
    CHECK(draws == d && targets == t);                  /* nothing drawn, nothing to show yet */
    gfx_end_frame();
    CHECK(dirties == 1);
    gfx_begin_frame();
    CHECK(panel(l, 7, 0, 5) && count(0, 5) == 5 && draws == d && targets == t);
    gfx_end_frame();
    CHECK(dirties == 2);
    gfx_begin_frame();
    CHECK(gfx_defer() == 0);
    us += 9000;
    CHECK(!panel(l, 7, 0, 5) && draws == d);            /* the frame's time is over already: the next one draws it */
    gfx_end_frame();
    CHECK(dirties == 3);
    gfx_begin_frame();
    CHECK(panel(l, 7, 0, 5) && draws == d + 1 && targets == t + 2);
    gfx_cached_draw(l, dst, 1);
    CHECK(draws == d + 2 && gfx_deferring());           /* drawing it was this frame's work */
    gfx_end_frame();
    CHECK(dirties == 3);
    gfx_begin_frame();
    CHECK(!panel(l, 7, 0, 5));
    gfx_end_frame();
    CHECK(dirties == 3);

    /* new content: the old one stays until the new one is ready */
    gfx_begin_frame();
    d = draws;
    CHECK(panel(l, 8, 5, 5) && count(5, 5) == 3);
    gfx_cached_draw(l, dst, 1);
    CHECK(draws == d + 1);
    gfx_end_frame();
    gfx_begin_frame();
    CHECK(panel(l, 8, 5, 5) && count(5, 5) == 5);
    gfx_end_frame();
    gfx_begin_frame();
    d = draws;
    CHECK(panel(l, 8, 5, 5) && draws == d + 1);
    gfx_end_frame();

    /* two at once: one is drawn in a frame, the other in the next */
    Layer *l2 = gfx_cached_layer(3, 640, 360);
    gfx_begin_frame();
    CHECK(panel(l, 9, 0, 5) && panel(l2, 9, 0, 5));
    gfx_end_frame();
    gfx_begin_frame();
    d = draws, dirties = 0;
    CHECK(panel(l, 9, 0, 5) && !panel(l2, 9, 0, 5) && draws == d + 1);
    gfx_end_frame();
    CHECK(dirties == 1);
    gfx_begin_frame();
    CHECK(!panel(l, 9, 0, 5) && panel(l2, 9, 0, 5) && draws == d + 2);
    gfx_end_frame();
    CHECK(dirties == 1);

    /* content that changes in every frame is drawn from the fourth on */
    d = draws;
    int at = 0;
    for (int f = 1; f <= 6 && !at; f++) {
        gfx_begin_frame();
        panel(l, 100u + (unsigned)f, 0, 5);
        gfx_end_frame();
        if (draws > d) at = f;
    }
    CHECK(at == 4);

    /* a file on its way holds the drawing back and asks for no frame itself */
    loading = 1;
    dirties = 0;
    d = draws;
    for (int f = 0; f < 3; f++) {
        gfx_begin_frame();
        CHECK(panel(l2, 10, 0, 5));
        gfx_end_frame();
    }
    CHECK(draws == d && dirties == 0);
    loading = 0;
    gfx_begin_frame();
    panel(l2, 10, 0, 5);
    gfx_end_frame();
    gfx_begin_frame();
    panel(l2, 10, 0, 5);
    gfx_end_frame();
    CHECK(draws == d + 1 && dirties == 1);

    /* a fallback font arrived: the layer may show empty fields */
    fonts++;
    gfx_begin_frame();
    CHECK(panel(l2, 10, 0, 5));
    gfx_end_frame();
    gfx_begin_frame();
    CHECK(panel(l2, 10, 0, 5));
    gfx_end_frame();
    gfx_begin_frame();
    CHECK(!panel(l2, 10, 0, 5));

    /* a warm pass gets one ready as well, and its texts are not only queued */
    gfx_warm_begin();
    CHECK(gfx_warming() && gfx_cached_panel(l2, 11) && !gfx_warming());
    gfx_cached_end();
    CHECK(gfx_warming());
    gfx_warm_end();
    gfx_end_frame();
    gfx_begin_frame();
    gfx_warm_begin();
    d = draws;
    CHECK(panel(l2, 11, 0, 5) && draws == d + 1);
    gfx_warm_end();
    gfx_end_frame();

    /* outside a frame it is drawn at once (the page transition's picture of the old page) */
    memset(made, 0, sizeof made);
    d = draws;
    CHECK(panel(l2, 12, 0, 5) && count(0, 5) == 5 && draws == d + 1);
    CHECK(!gfx_cached_begin(l2, 12));
}

/* a texture without alpha is copied, blended only while it fades, and copied again after that */
static void test_plain(void)
{
    SDL_Texture *t = (SDL_Texture *)&perf;
    tex_mode = SDL_BLENDMODE_NONE;
    gfx_tex(t, NULL, rectf(0, 0, 9, 9), 0xFFFFFFFFu);
    CHECK(copied_mode == SDL_BLENDMODE_NONE);
    gfx_push_alpha(0.5f);
    gfx_tex(t, NULL, rectf(0, 0, 9, 9), 0xFFFFFFFFu);
    gfx_pop_alpha();
    CHECK(copied_mode == SDL_BLENDMODE_BLEND && tex_mode == SDL_BLENDMODE_NONE);
}

int main(void)
{
    gfx_init((SDL_Renderer *)&perf);
    test_budget();
    test_layers();
    test_plain();
    printf("test_gfx: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
