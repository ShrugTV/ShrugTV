/* NEEDS-CONTRACT: img.h net.h app.h gfx.h */
/*
 * Unit test of src/gfx/img.c (P07) with fakes for SDL, SDL_image, gfx, net and the kernel (the test build links no
 * SDL): time keys and cache keys as Android's ImageTick/ImageCache, crop/scale and the rounded/circle masks, the load
 * path (image thread -> img_pump), at most 3 uploads per drawn frame, redraw only for pictures on screen, failure ->
 * placeholder (retried when it comes back on screen), the minute key with the old picture kept, queue order and group drop, LRU trim, the focused card's lead, big pictures trimmed first, and the hero cross-fade.
 * Five workers: they load at once, a sixth picture waits, no picture is fetched twice, the 5 s
 * request timeout, pictures on screen upload before preloads, and the 4 ms upload budget holds per frame over several
 * img_pump calls (only the frame's first upload is free).
 *: the float row-wise scaler matches the earlier double version (kept here as ref_scale_crop) to
 * 1 per channel and prints both times for 800x450 -> 320x180; an older minute preview is freed once the new one is
 * there; a full entry table keeps the pictures the frame just asked for.
 *: pictures on screen that failed on the network load again once when it comes back (EV_NET 1).
 */
#define SDL_MAIN_HANDLED
#include "img.h"
#include "app.h"
#include "events.h"
#include "gfx.h"
#include "imgcheck.h"
#include "imgdisk.h"
#include "net.h"
#include "scr.h"

#include <SDL2/SDL_image.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
static void sleep_ms(int ms) { Sleep(ms); }
static double wall_s(void)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
#include <time.h>
#include <unistd.h>
static void sleep_ms(int ms) { usleep(ms * 1000); }
static double wall_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
#endif
#include "log_stub.h"   /* the area log as no-ops */

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- fake SDL surfaces and SDL_image: a "picture" is "FAKE" w h + w*h ARGB words ---- */
static SDL_PixelFormat fake_fmt;        /* Amask: the decoded file has an alpha channel */
static int plain_copies;                /* surfaces marked as without alpha (SDL_BLENDMODE_NONE) */
int SDL_SetSurfaceBlendMode(SDL_Surface *s, SDL_BlendMode m) { (void)s; plain_copies += m == SDL_BLENDMODE_NONE; return 0; }
SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int w, int h, int depth, Uint32 r, Uint32 g, Uint32 b, Uint32 a)
{
    (void)flags; (void)depth; (void)r; (void)g; (void)b; (void)a;
    SDL_Surface *s = calloc(1, sizeof *s);
    s->w = w;
    s->h = h;
    s->pitch = w * 4;
    s->format = &fake_fmt;
    s->pixels = calloc((size_t)w * h, 4);
    return s;
}
void SDL_FreeSurface(SDL_Surface *s) { if (s) { free(s->pixels); free(s); } }
SDL_Surface *SDL_ConvertSurfaceFormat(SDL_Surface *src, Uint32 fmt, Uint32 flags)
{
    (void)fmt; (void)flags;
    SDL_Surface *s = SDL_CreateRGBSurface(0, src->w, src->h, 32, 0, 0, 0, 0);
    memcpy(s->pixels, src->pixels, (size_t)src->w * src->h * 4);
    return s;
}
typedef struct { const void *p; int n; } FakeRw;
SDL_RWops *SDL_RWFromConstMem(const void *mem, int size)
{
    FakeRw *r = malloc(sizeof *r);
    r->p = mem;
    r->n = size;
    return (SDL_RWops *)r;
}
/* the check before the decoder (its own test: test_imgcheck.c); IMG_Load_RW must never see what it refused */
int imgcheck_ok(const void *data, size_t len, int anim) { return !anim && len >= 4 && !memcmp(data, "FAKE", 4); }
SDL_Surface *IMG_Load_RW(SDL_RWops *src, int freesrc)
{
    FakeRw *r = (FakeRw *)src;
    const unsigned char *p = r->p;
    SDL_Surface *s = NULL;
    CHECK(imgcheck_ok(p, (size_t)r->n, 0));
    if (r->n >= 6 && !memcmp(p, "FAKE", 4) && r->n >= 6 + p[4] * p[5] * 4) {
        s = SDL_CreateRGBSurface(0, p[4], p[5], 32, 0, 0, 0, 0);
        memcpy(s->pixels, p + 6, (size_t)p[4] * p[5] * 4);
    }
    if (freesrc) free(r);
    return s;
}
SDL_Surface *IMG_Load(const char *file) { (void)file; return NULL; }
static volatile Uint64 perf_counter;   /* microseconds; the fake upload advances it by tex_cost_us */
static Uint64 tex_cost_us;
Uint64 SDL_GetPerformanceCounter(void) { return perf_counter; }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000; }

/* ---- fake gfx ---- */
static int creations, destroys, fills, texs, rrects, circles;
static SDL_Texture *last_tex[4];
static Argb last_tint[4];
static int n_tex_draws;
SDL_Texture *gfx_create_texture(SDL_Surface *s)
{
    (void)s;
    creations++;
    perf_counter += tex_cost_us;
    return (SDL_Texture *)(intptr_t)(0x1000 + creations);
}
void gfx_destroy_texture(SDL_Texture *t, size_t bytes) { (void)t; (void)bytes; destroys++; }
void gfx_tex(SDL_Texture *t, const SDL_Rect *src, Rectf dst, Argb tint)
{
    (void)src; (void)dst;
    if (n_tex_draws < 4) { last_tex[n_tex_draws] = t; last_tint[n_tex_draws] = tint; }
    n_tex_draws++;
    texs++;
}
void gfx_fill(Rectf r, Argb c) { (void)r; (void)c; fills++; }
void gfx_rrect(Rectf r, float rad, Argb c) { (void)r; (void)rad; (void)c; rrects++; }
void gfx_circle(float x, float y, float r, Argb c) { (void)x; (void)y; (void)r; (void)c; circles++; }
void gfx_push_alpha(float a) { (void)a; }
int gfx_warming(void) { return 0; }
void gfx_pop_alpha(void) { }

/* ---- fake kernel ---- */
static PerfStats perf;
static Uint32 now = 1000;
static int64_t wall = 1764590400000LL;      /* 2025-12-01T12:00:00Z */
static int dirties, animating, emits;
static void (*timer_fn)(void *);
Uint32 app_now(void) { return now; }
int64_t wall_ms(void) { return wall; }
void app_dirty(void) { dirties++; }
void app_animating(void) { animating++; }
static Uint32 dirty_at;
void app_dirty_at(Uint32 when_ms) { dirty_at = when_ms; }
AppTimer app_every(Uint32 ms, void (*fn)(void *), void *ud) { (void)ms; (void)ud; timer_fn = fn; return 1; }
void app_post(void (*fn)(void *), void *ud) { (void)fn; (void)ud; }
void app_emit(int ev, int a, void *d, void (*f)(void *)) { (void)ev; (void)a; (void)d; (void)f; emits++; }
int app_foreground(void) { return 1; }
/* EV_NET is the only event img.c listens to: the test calls it as the bus would */
static AppListener net_listener;
int app_listen(int ev, AppListener fn, void *ud) { (void)ud; if (ev == EV_NET) net_listener = fn; return 1; }
const PerfStats *app_perf(void) { return &perf; }
PerfStats *app_perf_mut(void) { return &perf; }
void app_perf_add(Uint64 *c, Uint64 n) { *c += n; }
const char *app_asset_dir(void) { return "./"; }
static pthread_t main_thread;
int app_is_main_thread(void) { return pthread_equal(pthread_self(), main_thread); }
void app_thread_violation(const char *f, int l) { printf("thread violation %s:%d\n", f, l); failures++; }
Screen *nav_push(const ScreenDef *d, const void *a) { (void)d; (void)a; return NULL; }
void nav_pop(void) { }
void td_metric(const char *n, double v) { (void)n; (void)v; }
void td_log(const char *fmt, ...) { (void)fmt; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }
void net_replay_images(int ms, const char *fill) { (void)ms; (void)fill; }

/* ---- fake network: answers by URL; "fail" in the URL fails; "slow" waits while slow_hold is set; "hold<k>" waits
 * while bit k of hold_mask is set; "moved" is a redirect (followed unless the request says no) ---- */
static volatile int slow_hold;
static volatile unsigned hold_mask;
static pthread_mutex_t net_lock = PTHREAD_MUTEX_INITIALIZER;
static char fetched[256][128];
static int n_fetched, in_flight, max_in_flight;
static long last_timeout;
static unsigned char picture[6 + 8 * 8 * 4];
/* the kind of the calling worker's last failure: "netfail" in the URL = offline (curl 7), else "fail" = HTTP */
static __thread NetErr last_kind;
NetErr net_last_error(void) { return last_kind; }
int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    memset(out, 0, sizeof *out);
    last_kind = strstr(url, "netfail") ? NETE_OFFLINE : strstr(url, "fail") ? NETE_HTTP : NETE_OK;
    if (o->prio != NETP_IMAGE) failures++;
    pthread_mutex_lock(&net_lock);
    last_timeout = o->timeout_ms;
    if (++in_flight > max_in_flight) max_in_flight = in_flight;
    pthread_mutex_unlock(&net_lock);
    while (strstr(url, "slow") && slow_hold) sleep_ms(1);
    const char *hp = strstr(url, "hold");
    while (hp && (hold_mask >> (hp[4] - '0') & 1)) sleep_ms(1);
    pthread_mutex_lock(&net_lock);
    in_flight--;
    if (n_fetched < 256) snprintf(fetched[n_fetched++], sizeof fetched[0], "%s", url);
    pthread_mutex_unlock(&net_lock);
    if (strstr(url, "fail")) {
        out->data = calloc(1, 1);
        return -1;
    }
    if (strstr(url, "moved") && o->no_redirect) {
        out->data = calloc(1, 1);
        out->status = 302;
        return 0;
    }
    out->data = malloc(sizeof picture);
    memcpy(out->data, picture, sizeof picture);
    out->len = sizeof picture;
    out->status = 200;
    return 0;
}
/* ---- fake disk: pictures put are counted; a URL with "copy" has a young copy, one with "old" an old one ---- */
static int n_puts;
char *img_disk_get(const char *url, size_t *n, int *fresh)
{
    *fresh = strstr(url, "copy") != NULL;
    *n = 0;
    if (!*fresh && !strstr(url, "old")) return NULL;
    if (strstr(url, "previews-ttv")) failures++;       /* never asked for a live preview */
    char *d = malloc(sizeof picture);
    memcpy(d, picture, sizeof picture);
    *n = sizeof picture;
    if (strstr(url, "broken")) d[0] = 'X';
    return d;
}
void img_disk_put(const char *url, const void *data, size_t n)
{
    (void)data;
    if (strstr(url, "previews-ttv") || n != sizeof picture) failures++;
    pthread_mutex_lock(&net_lock);
    n_puts++;
    pthread_mutex_unlock(&net_lock);
}
void buf_free(Buf *b) { free(b->data); memset(b, 0, sizeof *b); }

/* ---- internals of img.c under test ---- */
int  img_init(void);
void img_time_key(const char *url, const ImgReq *rq, int64_t now_wall_ms, int64_t live_minute, char *out, size_t n);
void img_cache_key(const char *url, const ImgReq *rq, const char *time_key, char *out, size_t n, uint64_t *base);
SDL_Surface *img_scale_crop(SDL_Surface *src, int w, int h);
void img_mask(SDL_Surface *s, float radius, int circle);
int  img_worker_count(void);
int  img_entry_limit(void);

static Uint32 P(const SDL_Surface *s, int x, int y) { return ((Uint32 *)s->pixels)[y * s->w + x]; }

static void test_keys(void)
{
    ImgReq rq = { 640, 360, 20, 0, 0, IMG_TICK_NONE, 0, 1 };
    char tk[32], key[512];
    uint64_t b1, b2;
    const char *live = "https://static-cdn.jtvnw.net/previews-ttv/live_user_x-640x360.jpg";
    const char *box = "https://static-cdn.jtvnw.net/ttv-boxart/1-285x380.jpg";
    CHECK(img_is_live_preview(live) && !img_is_live_preview(box));
    img_time_key(live, &rq, 90000000LL, 1500, tk, sizeof tk);
    CHECK(!strcmp(tk, "L1500"));
    img_time_key(box, &rq, 90000000LL, 1500, tk, sizeof tk);
    CHECK(!strcmp(tk, "T1"));                    /* 90 000 000 ms = day 1 (UTC day boundary, not local) */
    img_time_key(box, &rq, 86399999LL, 1500, tk, sizeof tk);
    CHECK(!strcmp(tk, "T0"));
    rq.tick = IMG_TICK_MINUTE;
    img_time_key(box, &rq, 0, 7, tk, sizeof tk);
    CHECK(!strcmp(tk, "L7"));
    rq.tick = IMG_TICK_DAY;
    img_time_key(live, &rq, 0, 7, tk, sizeof tk);
    CHECK(!strcmp(tk, "T0"));
    rq.tick = IMG_TICK_NONE;
    img_cache_key(box, &rq, "T5", key, sizeof key, &b1);
    CHECK(!strcmp(key, "640 x 360 T5 https://static-cdn.jtvnw.net/ttv-boxart/1-285x380.jpg #r20.0"));
    img_cache_key(box, &rq, "T6", key, sizeof key, &b2);
    CHECK(b1 == b2);                             /* same URL, size and mask: the old picture may stand in */
    rq.circle = 1;
    img_cache_key(box, &rq, "T6", key, sizeof key, &b2);
    CHECK(b1 != b2 && strstr(key, " #c"));
    rq.circle = 0;
    rq.radius = 0;
    img_cache_key(box, &rq, "T6", key, sizeof key, NULL);
    CHECK(!strcmp(key, "640 x 360 T6 https://static-cdn.jtvnw.net/ttv-boxart/1-285x380.jpg"));
}

static SDL_Surface *surf(int w, int h, const Uint32 *px)
{
    SDL_Surface *s = SDL_CreateRGBSurface(0, w, h, 32, 0, 0, 0, 0);
    memcpy(s->pixels, px, (size_t)w * h * 4);
    return s;
}

SDL_Surface *img_decode(const void *data, size_t len, int w, int h, float radius, int circle);

/* a picture without alpha is copied, not blended; one with alpha, a mask or a palette is not */
static void test_plain(void)
{
    static const unsigned char pic[6 + 16] = { 'F', 'A', 'K', 'E', 2, 2, 1, 2, 3, 255, 1, 2, 3, 255 };
    SDL_Palette pal = { 0 };
    static const struct { Uint32 alpha; int palette, circle; float radius; int plain; } T1[] = {
        { 0, 0, 0, 0, 1 }, { 0xFF000000u, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0 }, { 0, 0, 1, 0, 0 }, { 0, 0, 0, 1, 0 } };
    for (int i = 0; i < 5; i++) {
        plain_copies = 0;
        fake_fmt.Amask = T1[i].alpha;
        fake_fmt.palette = T1[i].palette ? &pal : NULL;
        SDL_Surface *s = img_decode(pic, sizeof pic, 2, 2, T1[i].radius, T1[i].circle);
        CHECK(s && plain_copies == T1[i].plain);
        SDL_FreeSurface(s);
    }
    memset(&fake_fmt, 0, sizeof fake_fmt);
}

static void test_refused(void)      /*: the check of imgcheck.c comes before the decoder */
{
    SDL_Surface *s = img_decode(picture, sizeof picture, 4, 4, 0, 0);
    CHECK(s && s->w == 4 && s->h == 4);
    SDL_FreeSurface(s);
    CHECK(!img_decode("GIF87a\x0a\0\x0a\0\0\0\0;", 14, 4, 4, 0, 0));
}

static void test_scale_mask(void)
{
    const Uint32 R = 0xFFFF0000, B = 0xFF0000FF;
    /* crop: 4x2 -> 2x2 takes the centre columns 1..2 */
    Uint32 a[8] = { R, R, B, B, R, R, B, B };
    SDL_Surface *s = surf(4, 2, a), *d = img_scale_crop(s, 2, 2);
    CHECK(P(d, 0, 0) == R && P(d, 1, 0) == B && P(d, 0, 1) == R && P(d, 1, 1) == B);
    SDL_FreeSurface(d);
    /* shrink 4x2 -> 2x1: the tent filter mostly takes the target pixel's own 2x2 block (an eighth from the next) */
    d = img_scale_crop(s, 2, 1);
    CHECK(((P(d, 0, 0) >> 16) & 255) >= 200 && (P(d, 0, 0) & 255) <= 55 && (P(d, 0, 0) >> 24) == 255);
    CHECK((P(d, 1, 0) & 255) >= 200 && ((P(d, 1, 0) >> 16) & 255) <= 55);
    SDL_FreeSurface(d);
    SDL_FreeSurface(s);
    /* a checker shrinks to grey */
    Uint32 c[16];
    for (int i = 0; i < 16; i++) c[i] = ((i / 4 + i % 4) & 1) ? 0xFFFFFFFF : 0xFF000000;
    s = surf(4, 4, c);
    d = img_scale_crop(s, 1, 1);
    Uint32 g = P(d, 0, 0);
    CHECK((g >> 24) == 255 && ((g >> 16) & 255) >= 120 && ((g >> 16) & 255) <= 135);
    SDL_FreeSurface(d);
    SDL_FreeSurface(s);
    /* enlarge 1x1 -> 3x3 */
    Uint32 one = 0xFF102030;
    s = surf(1, 1, &one);
    d = img_scale_crop(s, 3, 3);
    CHECK(P(d, 0, 0) == one && P(d, 2, 2) == one && P(d, 1, 1) == one);
    SDL_FreeSurface(d);
    SDL_FreeSurface(s);

    /* masks */
    Uint32 *w = malloc(20 * 20 * 4);
    for (int i = 0; i < 400; i++) w[i] = 0xFFFFFFFF;
    s = surf(20, 20, w);
    img_mask(s, 0, 1);
    CHECK((P(s, 0, 0) >> 24) == 0 && (P(s, 10, 10) >> 24) == 255 && (P(s, 0, 10) >> 24) > 0);
    CHECK((P(s, 0, 10) & 0xFFFFFF) == 0xFFFFFF);  /* colour untouched, only alpha */
    SDL_FreeSurface(s);
    s = surf(20, 20, w);
    img_mask(s, 4, 0);
    CHECK((P(s, 0, 0) >> 24) == 0 && (P(s, 0, 10) >> 24) == 255 && (P(s, 10, 0) >> 24) == 255);
    CHECK((P(s, 1, 1) >> 24) > 0 && (P(s, 1, 1) >> 24) < 255);
    CHECK((P(s, 19, 19) >> 24) == 0 && (P(s, 4, 4) >> 24) == 255);
    SDL_FreeSurface(s);
    s = surf(20, 20, w);
    img_mask(s, 0, 0);                           /* square: untouched */
    CHECK(P(s, 0, 0) == 0xFFFFFFFF);
    SDL_FreeSurface(s);
    free(w);
}

/* The scaler before (double, column by column over every source row), the reference for the
 * float version. */
static SDL_Surface *ref_scale_crop(SDL_Surface *src, int w, int h)
{
    SDL_Surface *dst = SDL_CreateRGBSurface(0, w, h, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
    int sw = src->w, sh = src->h;
    double scale = fmax((double)w / sw, (double)h / sh);
    double cw = w / scale, ch = h / scale;
    double ox = (sw - cw) / 2, oy = (sh - ch) / 2;
    float *tmp = malloc(sizeof(float) * 4 * (size_t)w * (size_t)sh);
    double sx = cw / w, sy = ch / h;
    double rx = sx > 1 ? sx : 1, ry = sy > 1 ? sy : 1;
    for (int x = 0; x < w; x++) {
        double c = ox + (x + 0.5) * sx - 0.5;
        int x0 = (int)floor(c - rx) + 1, x1 = (int)floor(c + rx);
        for (int y = 0; y < sh; y++) {
            double acc[4] = { 0, 0, 0, 0 }, wsum = 0;
            for (int i = x0; i <= x1; i++) {
                double wt = 1 - fabs(i - c) / rx;
                if (wt <= 0) continue;
                int ii = i < 0 ? 0 : i >= sw ? sw - 1 : i;
                Uint32 p = ((const Uint32 *)((const Uint8 *)src->pixels + (size_t)y * src->pitch))[ii];
                double a = (p >> 24) / 255.0;
                acc[0] += wt * ((p >> 16) & 255) * a;
                acc[1] += wt * ((p >> 8) & 255) * a;
                acc[2] += wt * (p & 255) * a;
                acc[3] += wt * a;
                wsum += wt;
            }
            float *o = tmp + 4 * ((size_t)y * w + x);
            for (int k = 0; k < 4; k++) o[k] = (float)(wsum > 0 ? acc[k] / wsum : 0);
        }
    }
    for (int y = 0; y < h; y++) {
        double c = oy + (y + 0.5) * sy - 0.5;
        int y0 = (int)floor(c - ry) + 1, y1 = (int)floor(c + ry);
        Uint32 *row = (Uint32 *)((Uint8 *)dst->pixels + (size_t)y * dst->pitch);
        for (int x = 0; x < w; x++) {
            double acc[4] = { 0, 0, 0, 0 }, wsum = 0;
            for (int j = y0; j <= y1; j++) {
                double wt = 1 - fabs(j - c) / ry;
                if (wt <= 0) continue;
                int jj = j < 0 ? 0 : j >= sh ? sh - 1 : j;
                const float *s = tmp + 4 * ((size_t)jj * w + x);
                for (int k = 0; k < 4; k++) acc[k] += wt * s[k];
                wsum += wt;
            }
            double a = wsum > 0 ? acc[3] / wsum : 0;
            Uint32 out = 0;
            if (a > 0) {
                int r = (int)(acc[0] / wsum / a + 0.5), g = (int)(acc[1] / wsum / a + 0.5), b = (int)(acc[2] / wsum / a + 0.5);
                int ai = (int)(a * 255 + 0.5);
                r = r > 255 ? 255 : r;
                g = g > 255 ? 255 : g;
                b = b > 255 ? 255 : b;
                out = (Uint32)ai << 24 | (Uint32)r << 16 | (Uint32)g << 8 | (Uint32)b;
            }
            row[x] = out;
        }
    }
    free(tmp);
    return dst;
}

/* a photo-like test picture: gradients, a hard edge and noise; with alpha = a varying alpha channel */
static SDL_Surface *test_picture(int w, int h, int alpha)
{
    SDL_Surface *s = SDL_CreateRGBSurface(0, w, h, 32, 0, 0, 0, 0);
    unsigned seed = 12345u + (unsigned)w * 7u + (unsigned)h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            seed = seed * 1103515245u + 12345u;
            int n = (int)((seed >> 16) & 63) - 32;
            int r = x * 255 / w + n, g = y * 255 / h - n, b = ((x / 37 + y / 23) & 1) ? 230 : 20;
            r = r < 0 ? 0 : r > 255 ? 255 : r;
            g = g < 0 ? 0 : g > 255 ? 255 : g;
            int a = alpha ? (x * 3 + y * 5 + (int)((seed >> 8) & 31)) & 255 : 255;
            ((Uint32 *)s->pixels)[y * w + x] = (Uint32)a << 24 | (Uint32)r << 16 | (Uint32)g << 8 | (Uint32)b;
        }
    return s;
}

/* largest difference per channel between the float scaler and the reference */
static int scale_diff(int sw, int sh, int w, int h, int alpha)
{
    SDL_Surface *s = test_picture(sw, sh, alpha), *a = img_scale_crop(s, w, h), *b = ref_scale_crop(s, w, h);
    int worst = 0;
    for (int i = 0; i < w * h; i++) {
        Uint32 p = ((Uint32 *)a->pixels)[i], q = ((Uint32 *)b->pixels)[i];
        for (int k = 0; k < 32; k += 8) {
            int d = abs((int)((p >> k) & 255) - (int)((q >> k) & 255));
            if (d > worst) worst = d;
        }
    }
    SDL_FreeSurface(a);
    SDL_FreeSurface(b);
    SDL_FreeSurface(s);
    return worst;
}

static void test_scale_same(void)
{
    static const int cases[][5] = {
        { 800, 450, 320, 180, 0 },                   /* the card picture */
        { 285, 380, 192, 268, 0 },                   /* box art -> game card (crop) */
        { 640, 360, 352, 198, 0 },
        { 300, 300, 192, 192, 1 },                   /* avatar with alpha */
        { 100, 50, 300, 300, 1 },                    /* enlarged and cropped */
        { 7, 5, 3, 2, 1 },
    };
    int worst = 0;
    for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        int d = scale_diff(cases[i][0], cases[i][1], cases[i][2], cases[i][3], cases[i][4]);
        CHECK(d <= 1);
        if (d > worst) worst = d;
    }
    printf("img_scale_crop float vs double: at most %d per channel over %d cases\n", worst,
           (int)(sizeof cases / sizeof cases[0]));
    /* time for 800x450 -> 320x180 (PC, test build -O1), best of 3 runs of 10 */
    SDL_Surface *s = test_picture(800, 450, 0);
    double best_old = 1e9, best_new = 1e9;
    for (int run = 0; run < 3; run++) {
        double t0 = wall_s();
        for (int i = 0; i < 10; i++) SDL_FreeSurface(ref_scale_crop(s, 320, 180));
        double t1 = wall_s();
        for (int i = 0; i < 10; i++) SDL_FreeSurface(img_scale_crop(s, 320, 180));
        double t2 = wall_s();
        if ((t1 - t0) / 10 < best_old) best_old = (t1 - t0) / 10;
        if ((t2 - t1) / 10 < best_new) best_new = (t2 - t1) / 10;
    }
    printf("img_scale_crop 800x450 -> 320x180: before %.2f ms, now %.2f ms\n", best_old * 1000, best_new * 1000);
    SDL_FreeSurface(s);
}

/* a drawn frame: the image thread got time, the loop pumps, frames rises */
static void settle(void)
{
    for (int i = 0; i < 50; i++) {
        sleep_ms(2);
        img_pump();
    }
}

static void frame(void) { perf.frames++; }

static int count_fetched(const char *needle)
{
    int n = 0;
    pthread_mutex_lock(&net_lock);
    for (int i = 0; i < n_fetched; i++) n += strstr(fetched[i], needle) != NULL;
    pthread_mutex_unlock(&net_lock);
    return n;
}

static int loading_now(void)
{
    pthread_mutex_lock(&net_lock);
    int n = in_flight;
    pthread_mutex_unlock(&net_lock);
    return n;
}

static void wait_loading(int n)
{
    for (int i = 0; i < 1000 && loading_now() < n; i++) sleep_ms(1);
}

static void test_flow(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 5, 1 };
    /* nothing: placeholder at once */
    CHECK(img_get(NULL, &rq).state == IMG_NONE);
    CHECK(img_get("", &rq).state == IMG_NONE);
    fills = 0;
    CHECK(img_draw(NULL, &rq, rectf(0, 0, 8, 8), 0xFF333333, 1) == IMG_NONE && fills == 1);

    /* a visible picture loads, uploads and asks for a redraw */
    ImgView v = img_get("https://x.test/a.jpg", &rq);
    CHECK(v.state == IMG_LOADING && !v.tex);
    CHECK(img_waiting() == 1);
    unsigned ver = img_version();
    dirties = 0;
    settle();
    v = img_get("https://x.test/a.jpg", &rq);
    CHECK(v.state == IMG_READY && v.tex && v.w == 8 && v.h == 8);
    CHECK(img_waiting() == 0);
    CHECK(dirties > 0 && img_version() != ver && emits > 0);
    CHECK(count_fetched("a.jpg") == 1);
    CHECK(perf.img_bytes == 8 * 8 * 4 && perf.img_decodes >= 1);
    frame();

    /* at most 3 uploads per drawn frame */
    char url[64];
    int before = creations;
    for (int i = 0; i < 5; i++) {
        snprintf(url, sizeof url, "https://x.test/up%d.jpg", i);
        img_get(url, &rq);
    }
    for (int i = 0; i < 300 && count_fetched("/up") < 5; i++) sleep_ms(1);
    sleep_ms(20);
    img_pump();
    img_pump();
    CHECK(creations - before == 3);
    frame();
    img_pump();
    CHECK(creations - before == 5);
    frame();

    /* a preload does not wake the screen */
    dirties = 0;
    img_preload("https://x.test/pre.jpg", &rq);
    settle();
    CHECK(count_fetched("pre.jpg") == 1 && dirties == 0);
    frame();

    /* failure: placeholder, no retry while the key stays */
    v = img_get("https://x.test/fail.jpg", &rq);
    settle();
    fills = 0;
    CHECK(img_draw("https://x.test/fail.jpg", &rq, rectf(0, 0, 8, 8), 0xFF333333, 1) == IMG_FAILED && fills == 1);
    settle();
    CHECK(count_fetched("fail.jpg") == 1);
    frame();
    /* off screen for a frame, then back (row scrolled back): loads again, as a NetImage entering the composition */
    frame();
    img_preload("https://x.test/fail.jpg", &rq);
    settle();
    CHECK(count_fetched("fail.jpg") == 1);           /* a preload does not retry */
    CHECK(img_get("https://x.test/fail.jpg", &rq).state == IMG_LOADING);
    settle();
    CHECK(count_fetched("fail.jpg") == 2);
    CHECK(img_get("https://x.test/fail.jpg", &rq).state == IMG_FAILED);
    settle();
    CHECK(count_fetched("fail.jpg") == 2);           /* still on screen: no second retry */
    frame();
}

static void test_minute_key(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 6, 1 };
    const char *live = "https://x.test/previews-ttv/live_user_a-8x8.jpg";
    img_get(live, &rq);
    settle();
    ImgView v = img_get(live, &rq);
    CHECK(v.state == IMG_READY);
    SDL_Texture *old = v.tex;
    frame();
    /* a minute later the 15 s ticker sees the new minute and asks for a redraw (the live card was drawn) */
    wall += 60000;
    dirties = 0;
    CHECK(timer_fn != NULL);
    slow_hold = 0;
    timer_fn(NULL);
    CHECK(dirties == 1);
    timer_fn(NULL);
    CHECK(dirties == 1);                         /* same minute: nothing */
    v = img_get(live, &rq);                      /* new key, still loading: the old picture stays */
    CHECK(v.state == IMG_READY && v.tex == old);
    int destroyed = destroys;
    size_t bytes_both = 0;
    settle();
    bytes_both = perf.img_bytes;                 /* the old picture was drawn in this frame: it stays for now */
    CHECK(destroys == destroyed);
    v = img_get(live, &rq);
    CHECK(v.state == IMG_READY && v.tex && v.tex != old);
    CHECK(count_fetched("live_user_a") == 2);
    frame();                                     /* next frame: the old minute is freed, the new one stays */
    img_pump();
    CHECK(destroys == destroyed + 1 && perf.img_bytes == bytes_both - 256);
    v = img_get(live, &rq);
    CHECK(v.state == IMG_READY && v.tex && v.tex != old);
    /* a box art keeps its day key: no reload */
    img_get("https://x.test/box.jpg", &rq);
    settle();
    wall += 60000;
    timer_fn(NULL);
    img_get("https://x.test/box.jpg", &rq);
    settle();
    CHECK(count_fetched("box.jpg") == 1);
    frame();
}

static void test_order_and_groups(void)
{
    ImgReq vis = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 9, 1 };
    ImgReq pre = vis;
    pre.visible = 0;
    /* hold every worker on a picture, queue a preload, then a visible one, free one worker: the visible one goes
     * first */
    int workers = img_worker_count();
    CHECK(workers == 5);                         /*: the gate's image share, 5 of 6 slots */
    hold_mask = 0x1F;
    char hu[64];
    for (int k = 0; k < workers; k++) {
        snprintf(hu, sizeof hu, "https://x.test/o_hold%d.jpg", k);
        img_get(hu, &vis);
    }
    wait_loading(workers);                       /* every worker took one and waits in the fake network */
    CHECK(loading_now() == workers);
    img_preload("https://x.test/o_pre.jpg", &pre);
    frame();
    img_get("https://x.test/o_vis.jpg", &vis);
    /* a queued picture of group 9 that the screen drops on leave */
    ImgReq g10 = vis;
    g10.group = 10;
    img_preload("https://x.test/o_dropped.jpg", &g10);
    img_forget_group(10);
    int mark = n_fetched;
    hold_mask = 0x1E;                            /* one worker: it takes o_vis, then o_pre */
    for (int i = 0; i < 1000 && count_fetched("o_pre") == 0; i++) sleep_ms(1);
    hold_mask = 0;
    settle();
    CHECK(count_fetched("o_dropped") == 0);
    int pos_vis = -1, pos_pre = -1;
    for (int i = mark; i < n_fetched; i++) {
        if (strstr(fetched[i], "o_vis")) pos_vis = i;
        if (strstr(fetched[i], "o_pre")) pos_pre = i;
    }
    CHECK(pos_vis >= 0 && pos_pre >= 0 && pos_vis < pos_pre);
    frame();
}

static void test_workers(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 14, 1 };
    ImgReq pre = rq;
    pre.visible = 0;
    /* five pictures load at once; a sixth waits for a free worker */
    hold_mask = 0x1F;
    max_in_flight = 0;
    char url[64];
    for (int k = 0; k < 5; k++) {
        snprintf(url, sizeof url, "https://x.test/w_hold%d.jpg", k);
        img_get(url, &rq);
    }
    img_get("https://x.test/w_sixth.jpg", &rq);
    wait_loading(5);
    sleep_ms(30);
    CHECK(loading_now() == 5 && max_in_flight == 5);
    CHECK(count_fetched("w_sixth") == 0 && last_timeout == 5000);
    hold_mask = 0;
    /* six pictures may arrive within one frame and the upload budget takes 3 a frame: give it three frames */
    for (int f = 0; f < 3; f++) { settle(); frame(); }
    settle();
    CHECK(count_fetched("w_sixth") == 1 && count_fetched("w_hold") == 5);
    CHECK(img_get("https://x.test/w_sixth.jpg", &rq).state == IMG_READY);
    frame();

    /* many requests at once: every picture is fetched exactly once */
    for (int i = 0; i < 24; i++) {
        snprintf(url, sizeof url, "https://x.test/w_many%02d.jpg", i);
        if (i % 3) img_get(url, &rq);
        else img_preload(url, &pre);
    }
    settle();
    int once = 1;
    for (int i = 0; i < 24; i++) {
        snprintf(url, sizeof url, "w_many%02d.jpg", i);
        once &= count_fetched(url) == 1;
    }
    CHECK(once && count_fetched("w_many") == 24);
    for (int i = 0; i < 12; i++) {                  /* upload what is left, 3 per frame */
        frame();
        img_pump();
    }

    /* pictures on screen upload before preloads that arrived with them */
    img_get("https://x.test/w_vis.jpg", &rq);
    for (int k = 0; k < 3; k++) {
        snprintf(url, sizeof url, "https://x.test/w_pre%d.jpg", k);
        img_preload(url, &pre);
    }
    for (int i = 0; i < 1000 && (count_fetched("w_vis") + count_fetched("w_pre")) < 4; i++) sleep_ms(1);
    sleep_ms(30);
    /* a new frame with a full budget; w_vis is still on screen (asked for in the frame before) */
    frame();
    img_get("https://x.test/w_vis.jpg", &rq);
    int before = creations;
    tex_cost_us = 0;
    img_pump();
    CHECK(creations - before == 3);
    CHECK(img_get("https://x.test/w_vis.jpg", &rq).state == IMG_READY);
    for (int i = 0; i < 12; i++) {                  /* upload what is left, 3 per frame */
        frame();
        img_pump();
    }

    /* upload time: 3 ms each -> two in a frame (the first is free, the second starts at 3 ms < 4 ms), and a second
     * img_pump in the same frame gets no fresh free upload */
    for (int k = 0; k < 3; k++) {
        snprintf(url, sizeof url, "https://x.test/w_cost%d.jpg", k);
        img_get(url, &rq);
    }
    for (int i = 0; i < 1000 && count_fetched("w_cost") < 3; i++) sleep_ms(1);
    sleep_ms(30);
    frame();
    for (int k = 0; k < 3; k++) {
        snprintf(url, sizeof url, "https://x.test/w_cost%d.jpg", k);
        img_get(url, &rq);
    }
    tex_cost_us = 3000;
    before = creations;
    dirties = 0;
    img_pump();
    CHECK(creations - before == 2);
    img_pump();
    img_pump();
    CHECK(creations - before == 2 && dirties > 0);   /* the third waits for the next frame, which is asked for */
    frame();
    img_pump();
    CHECK(creations - before == 3);
    tex_cost_us = 0;
    frame();
}

static void test_lru(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 11, 1 };
    img_clear_cache();
    CHECK(perf.img_bytes == 0);
    img_set_budget(3 * 256);                     /* three 8x8 pictures */
    char url[64];
    for (int i = 0; i < 5; i++) {
        snprintf(url, sizeof url, "https://x.test/lru%d.jpg", i);
        img_get(url, &rq);
        settle();
        frame();
        frame();
    }
    CHECK(perf.img_bytes <= 3 * 256);
    /* the newest is still there, the oldest went */
    CHECK(img_get("https://x.test/lru4.jpg", &rq).state == IMG_READY);
    CHECK(img_get("https://x.test/lru0.jpg", &rq).state == IMG_LOADING);
    settle();
    img_set_budget(48 << 20);
    frame();
}

/* A full cache, every old picture drawn once: a new picture on screen stays and the oldest goes. It was the new one
 * that went, right in the pump that uploaded it, so nothing new showed any more. */
static void test_lru_full(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 13, 1 };
    char url[64];
    img_clear_cache();
    img_set_budget(3 * 256);
    for (int i = 0; i < 6; i++) {
        snprintf(url, sizeof url, "https://x.test/full%d.jpg", i);
        img_get(url, &rq);
        settle();
        CHECK(img_get(url, &rq).state == IMG_READY);
        frame();
        frame();
        frame();
    }
    CHECK(perf.img_bytes <= 3 * 256);
    CHECK(img_get("https://x.test/full5.jpg", &rq).state == IMG_READY);
    CHECK(img_get("https://x.test/full0.jpg", &rq).state == IMG_LOADING);
    settle();
    img_set_budget(48 << 20);
    frame();
}

/* The focused card's picture goes before the rest of the screen although it was asked for last:
 * cardrow draws the focused card after the others, so without the lead it waited for every card scrolled in with it. */
static void test_lead(void)
{
    ImgReq vis = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 15, 1 };
    char url[64];
    hold_mask = 0x1F;
    for (int k = 0; k < 5; k++) {
        snprintf(url, sizeof url, "https://x.test/l_hold%d.jpg", k);
        img_get(url, &vis);
    }
    wait_loading(5);
    frame();
    img_get("https://x.test/l_a.jpg", &vis);
    img_get("https://x.test/l_b.jpg", &vis);
    img_lead(1);
    img_get("https://x.test/l_lead.jpg", &vis);
    img_lead(0);
    int mark = n_fetched;
    hold_mask = 0x1E;                            /* one worker: it takes the lead before l_a and l_b */
    for (int i = 0; i < 1000 && count_fetched("l_b") == 0; i++) sleep_ms(1);
    hold_mask = 0;
    for (int f = 0; f < 3; f++) { settle(); frame(); }
    int pos_lead = -1, pos_a = -1, pos_b = -1;
    for (int i = mark; i < n_fetched; i++) {
        if (strstr(fetched[i], "l_lead")) pos_lead = i;
        if (strstr(fetched[i], "l_a")) pos_a = i;
        if (strstr(fetched[i], "l_b")) pos_b = i;
    }
    CHECK(pos_lead >= 0 && pos_a > pos_lead && pos_b > pos_lead);
    CHECK(img_get("https://x.test/l_lead.jpg", &vis).state == IMG_READY);
    frame();
}

/* Over the budget a picture over 1 MB goes before older small ones: plain LRU took the oldest
 * thumbnail, so the heroes preloaded on home pushed the rows scrolled past out of the cache. */
static void test_trim_heavy(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 16, 1 };
    ImgReq big = { 600, 600, 0, 0, 0, IMG_TICK_NONE, 16, 1 };   /* 1.44 MB */
    char url[64];
    img_clear_cache();
    img_set_budget(600 * 600 * 4 + 3 * 256);
    for (int i = 0; i < 3; i++) {
        snprintf(url, sizeof url, "https://x.test/t_small%d.jpg", i);
        img_get(url, &rq);
        settle();
        frame();
        frame();
    }
    img_get("https://x.test/t_big.jpg", &big);
    settle();
    CHECK(img_get("https://x.test/t_big.jpg", &big).state == IMG_READY);
    frame();
    frame();
    img_get("https://x.test/t_small3.jpg", &rq);   /* 256 bytes over the budget */
    settle();
    frame();
    frame();
    img_pump();
    CHECK(perf.img_bytes <= 600 * 600 * 4 + 3 * 256);
    CHECK(img_get("https://x.test/t_small0.jpg", &rq).state == IMG_READY);   /* the oldest small one stayed */
    CHECK(img_get("https://x.test/t_small3.jpg", &rq).state == IMG_READY);
    CHECK(img_get("https://x.test/t_big.jpg", &big).state == IMG_LOADING);   /* the big one went */
    settle();
    img_set_budget(48 << 20);
    frame();
    img_clear_cache();
}

static void test_crossfade(void)
{
    ImgReq hero = { 8, 8, 0, 0, 150, IMG_TICK_NONE, 12, 1 };
    /* first picture of a new site: fades in from the placeholder */
    img_get("https://x.test/hero_a.jpg", &hero);
    settle();
    ImgView v = img_get("https://x.test/hero_a.jpg", &hero);
    CHECK(v.state == IMG_READY && v.fade < 1 && v.prev == NULL);
    now += 200;
    v = img_get("https://x.test/hero_a.jpg", &hero);
    CHECK(v.fade == 1);
    SDL_Texture *a = v.tex;
    frame();
    /* URL change: the old picture stays (no fade) while the new one loads, then fades out over 150 ms */
    v = img_get("https://x.test/hero_b.jpg", &hero);
    CHECK(v.state == IMG_READY && v.tex == a && v.fade == 1);
    settle();
    v = img_get("https://x.test/hero_b.jpg", &hero);
    CHECK(v.tex && v.tex != a && v.prev == a && v.fade == 0);
    now += 75;
    animating = 0;
    n_tex_draws = 0;
    img_draw("https://x.test/hero_b.jpg", &hero, rectf(0, 0, 8, 8), 0xFF333333, 1);
    CHECK(animating == 1 && n_tex_draws == 2 && last_tex[0] == a);
    /* the old one whole, the new one over it: a true blend, the page never shows through */
    CHECK(ARGB_A(last_tint[0]) == 255 && ARGB_A(last_tint[1]) > 0 && ARGB_A(last_tint[1]) < 255);
    now += 100;
    animating = 0;
    n_tex_draws = 0;
    img_draw("https://x.test/hero_b.jpg", &hero, rectf(0, 0, 8, 8), 0xFF333333, 1);
    CHECK(animating == 0 && n_tex_draws == 1 && last_tint[0] == 0xFFFFFFFF);
    /* without crossfade_ms a card switches at once */
    ImgReq card = hero;
    card.crossfade_ms = 0;
    img_get("https://x.test/card.jpg", &card);
    settle();
    v = img_get("https://x.test/card.jpg", &card);
    CHECK(v.fade == 1 && v.prev == NULL);
    frame();
    /* hero with animations off (crossfade_ms = 1): the old picture stays while the new one loads, then no fade */
    ImgReq still = hero;
    still.crossfade_ms = 1;
    still.group = 13;
    img_get("https://x.test/still_a.jpg", &still);
    settle();
    v = img_get("https://x.test/still_a.jpg", &still);
    CHECK(v.state == IMG_READY && v.fade == 1 && v.prev == NULL);
    SDL_Texture *sa = v.tex;
    frame();
    slow_hold = 1;
    v = img_get("https://x.test/slow_still_b.jpg", &still);
    CHECK(v.state == IMG_READY && v.tex == sa && v.fade == 1);
    slow_hold = 0;
    settle();
    animating = 0;
    v = img_get("https://x.test/slow_still_b.jpg", &still);
    CHECK(v.tex && v.tex != sa && v.fade == 1 && v.prev == NULL);
    frame();
}

/* A full entry table keeps what the frame just asked for: before, each new request took the
 * queued one before it (used_frame 0) as its victim, and only the frame's last picture survived. */
/*: the hero's still picture loads its bigger version behind the shown one: asked without a
 * cross-fade it leaves the shown picture's site alone, drawn with one it fades in from it; a redirect (Twitch has no
 * such preview) is a failure where the request says so, and the small one stays. */
static void test_bigger(void)
{
    ImgReq hero = { 8, 8, 0, 0, 150, IMG_TICK_NONE, 14, 1 }, ask = hero;
    ask.crossfade_ms = 0;
    ask.no_redirect = 1;
    const char *small = "https://x.test/previews-ttv/live_user_s-800x450.jpg";
    const char *big = "https://x.test/previews-ttv/live_user_s-slow-1280x720.jpg";
    img_get(small, &hero);
    settle();
    now += 200;
    ImgView v = img_get(small, &hero);
    SDL_Texture *t = v.tex;
    CHECK(v.state == IMG_READY);
    frame();
    slow_hold = 1;
    CHECK(img_get(big, &ask).state == IMG_LOADING);
    v = img_get(small, &hero);
    CHECK(v.tex == t && !v.prev);
    slow_hold = 0;
    settle();
    CHECK(img_get(big, &ask).state == IMG_READY);
    v = img_get(big, &hero);
    CHECK(v.tex && v.tex != t && v.prev == t && v.fade < 1);
    now += 200;
    v = img_get(big, &hero);
    CHECK(v.fade == 1);
    frame();
    const char *moved = "https://x.test/previews-ttv/live_user_moved-1280x720.jpg";
    img_get(moved, &ask);
    settle();
    CHECK(img_get(moved, &ask).state == IMG_FAILED);
    ImgReq follow = ask;
    follow.no_redirect = 0;
    follow.w = 9;                                /* another entry */
    img_get(moved, &follow);
    settle();
    CHECK(img_get(moved, &follow).state == IMG_READY);
    frame();
}

/*: while a picture loads, a loaded one of the same channel in another size stands in: on a card
 * at once, on a cross-fade site after 400 ms with the previous channel's picture; the real one then replaces it */
static void test_stand_in(void)
{
    ImgReq card = { 32, 18, 2, 0, 0, IMG_TICK_NONE, 15, 1 }, grid = { 30, 17, 2, 0, 0, IMG_TICK_NONE, 15, 1 };
    ImgReq face = { 10, 10, 0, 1, 0, IMG_TICK_NONE, 15, 1 }, hero = { 48, 17, 0, 0, 150, IMG_TICK_NONE, 16, 1 };
    const char *p320 = "https://x.test/previews-ttv/live_user_slowanna-320x180.jpg";
    const char *p440 = "https://x.test/previews-ttv/live_user_slowanna-440x248.jpg";
    const char *p800 = "https://x.test/previews-ttv/live_user_slowanna-800x450.jpg";
    const char *bob = "https://x.test/previews-ttv/live_user_bob-800x450.jpg";
    img_get(p320, &card);
    settle();
    ImgView v = img_get(p320, &card);
    SDL_Texture *t = v.tex;
    CHECK(v.state == IMG_READY && t && v.src.w == 0);
    frame();
    slow_hold = 1;
    v = img_get(p440, &grid);
    CHECK(v.state == IMG_LOADING && v.tex == t && v.src.w == 0);
    n_tex_draws = 0;
    CHECK(img_draw(p440, &grid, rectf(0, 0, 30, 17), 0xFF333333, 1) == IMG_LOADING && n_tex_draws == 1 && last_tex[0] == t);
    v = img_get(p440, &face);                    /* another mask */
    CHECK(v.state == IMG_LOADING && !v.tex);
    slow_hold = 0;
    settle();
    v = img_get(p440, &grid);
    CHECK(v.state == IMG_READY && v.tex && v.tex != t);
    frame();
    /* the hero: a slice of the 16:9 card picture, its rounded corners cut off */
    img_get(bob, &hero);
    settle();
    img_get(bob, &hero);
    now += 200;
    v = img_get(bob, &hero);
    SDL_Texture *b = v.tex;
    CHECK(v.state == IMG_READY && b && v.fade == 1);
    frame();
    slow_hold = 1;
    dirty_at = 0;
    v = img_get(p800, &hero);
    CHECK(v.tex == b && v.src.w == 0 && v.fade == 1 && dirty_at == now + 400);
    now += 399;
    v = img_get(p800, &hero);
    CHECK(v.tex == b);
    now += 1;
    v = img_get(p800, &hero);
    CHECK(v.tex == t && v.src.w == 32 && v.src.h == 11 && v.src.y == 3 && v.prev == b && v.prev_src.w == 0 && v.fade == 0);
    now += 200;
    v = img_get(p800, &hero);
    CHECK(v.tex == t && v.fade == 1 && !v.prev);
    slow_hold = 0;
    settle();
    v = img_get(p800, &hero);
    CHECK(v.tex && v.tex != t && v.src.w == 0 && v.prev == t && v.prev_src.h == 11);
    now += 200;
    /* a slice cannot stand in for the whole picture, and a failed one has no stand-in */
    ImgReq whole = { 64, 36, 0, 0, 0, IMG_TICK_NONE, 15, 1 };
    slow_hold = 1;
    v = img_get(p800, &whole);
    CHECK(v.state == IMG_LOADING && !v.tex);
    slow_hold = 0;
    img_get("https://x.test/previews-ttv/live_user_moved2-320x180.jpg", &card);
    settle();
    card.no_redirect = 1;
    card.w = 64;
    card.h = 36;
    img_get("https://x.test/previews-ttv/live_user_moved2-640x360.jpg", &card);
    settle();
    v = img_get("https://x.test/previews-ttv/live_user_moved2-640x360.jpg", &card);
    CHECK(v.state == IMG_FAILED && !v.tex);
    frame();
}

static void test_full_table(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 15, 1 };
    img_clear_cache();
    frame();
    int n = img_entry_limit() - 4;
    char url[64];
    for (int i = 0; i < n; i++) {
        snprintf(url, sizeof url, "https://x.test/full%04d.jpg", i);
        img_get(url, &rq);
    }
    for (int i = 0; i < 20000 && perf.img_bytes < (size_t)n * 256; i++) {   /* load and upload them, 3 a frame */
        if (i % 50 == 49) sleep_ms(1);
        frame();
        img_pump();
    }
    CHECK(perf.img_bytes == (size_t)n * 256);
    for (int i = 0; i < n; i++) {                /* each was shown once: used_frame > 0 */
        snprintf(url, sizeof url, "https://x.test/full%04d.jpg", i);
        img_get(url, &rq);
    }
    frame();
    frame();
    pthread_mutex_lock(&net_lock);
    n_fetched = 0;
    pthread_mutex_unlock(&net_lock);
    hold_mask = 0x1F;                            /* the five workers wait: the table is full */
    for (int k = 0; k < 5; k++) {
        snprintf(url, sizeof url, "https://x.test/full_hold%d.jpg", k);
        img_get(url, &rq);
    }
    wait_loading(5);
    frame();
    img_get("https://x.test/full_a.jpg", &rq);  /* one frame asks for three new pictures */
    img_get("https://x.test/full_b.jpg", &rq);
    img_get("https://x.test/full_c.jpg", &rq);
    hold_mask = 0;
    for (int i = 0; i < 1000 && count_fetched("full_") < 8; i++) sleep_ms(1);
    settle();
    CHECK(count_fetched("full_a") == 1 && count_fetched("full_b") == 1 && count_fetched("full_c") == 1);
    frame();
    img_clear_cache();
}

/*: a young copy needs no request, an old one only when the server does not answer */
static void test_disk(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 14, 1 };
    frame();
    n_puts = 0;
    img_get("https://x.test/d_copy.jpg", &rq);
    img_get("https://x.test/d_old.jpg", &rq);
    settle();
    CHECK(count_fetched("d_copy") == 0 && count_fetched("d_old") == 1 && n_puts == 1);
    CHECK(img_get("https://x.test/d_copy.jpg", &rq).state == IMG_READY);
    CHECK(img_get("https://x.test/d_old.jpg", &rq).state == IMG_READY);
    frame();
    img_get("https://x.test/d_old_fail.jpg", &rq);
    img_get("https://x.test/d_broken_copy.jpg", &rq);
    img_get("https://x.test/previews-ttv/d_copy_live.jpg", &rq);
    settle();
    CHECK(img_get("https://x.test/d_old_fail.jpg", &rq).state == IMG_READY && count_fetched("d_old_fail") == 1);
    CHECK(img_get("https://x.test/d_broken_copy.jpg", &rq).state == IMG_READY && count_fetched("d_broken_copy") == 1);
    CHECK(count_fetched("d_copy_live") == 1 && n_puts == 2);
    frame();
    img_clear_cache();
}

/*: EV_NET 1 loads again the pictures on screen whose load failed on the network, once; an HTTP
 * failure, a picture off screen and EV_NET 0 load nothing */
static void test_net_return(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 11, 1 };
    CHECK(net_listener != NULL);
    if (!net_listener) return;
    img_get("https://x.test/netfail_away.jpg", &rq);  /* failed offline, then off screen */
    settle();
    frame();
    frame();
    img_get("https://x.test/netfail_on.jpg", &rq);
    img_get("https://x.test/fail_http.jpg", &rq);
    settle();
    CHECK(img_get("https://x.test/netfail_on.jpg", &rq).state == IMG_FAILED);
    CHECK(img_get("https://x.test/fail_http.jpg", &rq).state == IMG_FAILED);
    frame();                                           /* the drawn frame asked for both */
    net_listener(EV_NET, 0, NULL, NULL);
    settle();
    CHECK(count_fetched("netfail_on") == 1);
    net_listener(EV_NET, 1, NULL, NULL);
    settle();
    CHECK(count_fetched("netfail_on") == 2);
    CHECK(count_fetched("fail_http") == 1);
    CHECK(count_fetched("netfail_away") == 1);
    /* it failed on the network again: nothing more until the next return */
    CHECK(img_get("https://x.test/netfail_on.jpg", &rq).state == IMG_FAILED);
    settle();
    frame();
    settle();
    CHECK(count_fetched("netfail_on") == 2);
    img_get("https://x.test/netfail_on.jpg", &rq);
    frame();
    net_listener(EV_NET, 1, NULL, NULL);
    settle();
    CHECK(count_fetched("netfail_on") == 3);
    frame();
    img_clear_cache();
}

/* The splash alone over home (PerfStats.cover_frames) is no change of screen: a failed picture that the next warm pass
 * asks for again is not loaded again; after a frame of another page it is */
static void test_failed_under_cover(void)
{
    ImgReq rq = { 8, 8, 0, 0, 0, IMG_TICK_NONE, 12, 1 };
    img_get("https://x.test/fail_cover.jpg", &rq);
    settle();
    frame();
    for (int i = 0; i < 3; i++) {
        frame();                                       /* the splash alone */
        perf.cover_frames++;
        CHECK(img_get("https://x.test/fail_cover.jpg", &rq).state == IMG_FAILED);
        settle();
        frame();                                       /* the warm pass that asked */
    }
    CHECK(count_fetched("fail_cover") == 1);
    frame();                                           /* another page */
    img_get("https://x.test/fail_cover.jpg", &rq);
    settle();
    CHECK(count_fetched("fail_cover") == 2);
    frame();
    img_clear_cache();
}

int main(void)
{
    main_thread = pthread_self();
    picture[0] = 'F'; picture[1] = 'A'; picture[2] = 'K'; picture[3] = 'E'; picture[4] = 8; picture[5] = 8;
    for (int i = 0; i < 64; i++) memcpy(picture + 6 + i * 4, "\x30\x20\x10\xff", 4);   /* ARGB 0xFF102030 */
    img_init();
    test_keys();
    test_refused();
    test_plain();
    test_scale_mask();
    test_scale_same();
    test_flow();
    test_minute_key();
    test_order_and_groups();
    test_workers();
    test_disk();
    test_lru();
    test_lru_full();
    test_lead();
    test_trim_heavy();
    test_crossfade();
    test_bigger();
    test_stand_in();
    test_full_table();
    test_net_return();
    test_failed_under_cover();
    printf("test_img: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
