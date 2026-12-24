/*
 * Animated chat emotes and 7TV name paints (P36; chat-22, chat-23, uncovered U5).
 *
 * Animated emotes (pref_chat_usegifs, Android GifDrawable/WebpDrawable): the chat view binds each emote picture to
 * its animated file (ea_bind) and draws through ea_draw. 7TV "2x_static.png" -> "2x.gif" (the CDN has a GIF of
 * every animated emote; the TV has no WebP), BTTV "/2x" (the GIF itself), Twitch "emotesv2_" ids "static" ->
 * "default". A file is fetched only when its emote is drawn, on an own thread at NETP_IMAGE, decoded with SDL_image's
 * IMG_LoadAnimation_RW, every frame scaled to the drawn height (tent filter of img.c) into one atlas, uploaded in a
 * posted callback (one atlas per loop pass, never in the draw pass). Until then the still picture shows (Twitch:
 * nothing, it is the same download), and for good when the animation does not load.
 *
 * The TV's own SDL is 2.0.14; the app ships SDL2_image 2.8.12 (tools/build.py lib/), whose GIF loader needs no other
 * library. IMG_LoadAnimation_RW and IMG_FreeAnimation are looked up at run time (SDL_LoadFunction), so an SDL_image
 * without them (older than 2.6) only means stills; SHRUG_NO_ANIM=1 forces that path on the PC.
 *
 * CPU rule: only drawn emotes step, the frame is chosen from the frame clock on a 40 ms grid (at most 25 changes a
 * second) and ea_draw asks for the next frame with app_dirty_at at the next grid point where a drawn emote changes.
 * Nothing drawn, nothing asked: a hidden chat or a still chat draws 0 frames.
 * Memory: at most 2 MB per emote (frames dropped evenly beyond that, their delays added to the kept ones), 16 MB in
 * all (least recently drawn first out; ea_set_budget has less on a small device and behind another app). The finished
 * atlas also goes to the disk (emotedisk.c): an emote that comes again is neither loaded nor decoded.
 *
 * The frame meter of the statistics overlay (EmoteFrameMeter.kt, U5): every frame step of a drawn emote ticks it;
 * windows of 3 s give "n emotes x fps each = frames/s".
 *
 * 7TV paints (PaintSpan.kt): the name is drawn white into a cached layer, then multiplied with the gradient (a
 * surface of the name's size, SDL_BLENDMODE_MOD), so the layer holds the painted name; drawn like any layer.
 *
 * The package owns no header: the block below is the interface (DECLS scheme of docs/arch/P28.md). Tests define
 * EMOTE_ANIM_PURE to get only the pure functions.
 */
#ifndef EMOTE_ANIM_DECLS
#define EMOTE_ANIM_DECLS

#include "types.h"
#include "emotes.h"
#include "text.h"
#define SEVENWS_DECLS_ONLY
#include "sevenws.c"
#undef SEVENWS_DECLS_ONLY

/* The chat view laid out an emote picture (static_url = what it draws when not animated). animated =
 * pref_chat_usegifs of this chat; emote_px = the drawn height. Cheap; called for every placed emote. */
void ea_bind(const char *static_url, const Emote *e, int animated, int emote_px);
/* A GIF of a message, key and file are the same URL; px = the height it is drawn with. It may be
 * bigger than an emote (ENTRY_GIF_BYTES). */
void ea_bind_gif(const char *url, int animated, int px);
/* Width by height of a loaded animation: 1 = known, 0 = still on its way, -1 = there is none (draw the still) */
int  ea_aspect(const char *url, float *aspect);
unsigned ea_changes(void);      /* counts every GIF that arrived or failed: a row can take its place now */
/* Draws the animation's current frame into dst when static_url is bound to a loaded animation: 1 = drawn (or
 * nothing to draw yet for a Twitch emote), 0 = draw the still picture yourself. */
int  ea_draw(const char *static_url, Rectf dst);
/* Statistics overlay row "Animated emotes" (U5): 1 = at least one emote moved in the last full window */
int  ea_meter(float *frames_per_s, int *emotes);
/* Draws s with a 7TV paint at (x, y) (top of the line box, like text_draw); bold = the synthetic bold copy */
void ea_paint_text(const char *s, const TextStyle *ts, float x, float y, const SwPaint *p, int bold);
/* Frees every animation, in memory and on disk (settings "Clear caches") */
void ea_clear(void);
/* What the animations may hold (16 MB at the start); trims at once: in front never one the last frames drew, behind
 * another app the least recently drawn first, whatever it was (membudget.c). Main thread. */
void ea_set_budget(size_t bytes);

/* ---- pure (tests) ---- */
#define EA_STEP_MS 40                       /* 25 frame steps a second at most */
int    ea_delay_ms(int gif_delay_ms);       /* a GIF delay of 0..10 ms plays as 100 ms, like the browsers */
int    ea_frame_at(const int *ends, int n, Uint32 t);       /* ends[i] = sum of the delays 0..i */
Uint32 ea_next_step(const int *ends, int n, Uint32 now);   /* app time of the next grid point with another frame */
int    ea_anim_url(const Emote *e, const char *static_url, char *out, size_t n);   /* 0 = no animated file */
Uint32 ea_paint_color(const SwPaint *p, float t);           /* ARGB at gradient position t */
void   ea_paint_fill(const SwPaint *p, int w, int h, Uint32 *px, int pitch);   /* ARGB, rgb times alpha (MOD) */

typedef struct {
    Uint32 start;
    int frames;
    int n;
    unsigned id[128];
    int count[128];
    float fps, median, fastest;
    int emotes;
} EaMeter;
void ea_meter_tick(EaMeter *m, unsigned id, Uint32 now);
void ea_meter_roll(EaMeter *m, Uint32 now);

#endif

#ifndef EMOTE_ANIM_DECLS_ONLY

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- pure part ----------------------------------------------------------------------------------------------- */

int ea_delay_ms(int d) { return d <= 10 ? 100 : d; }

int ea_frame_at(const int *ends, int n, Uint32 t)
{
    if (n <= 1 || ends[n - 1] <= 0) return 0;
    int k = (int)(t % (Uint32)ends[n - 1]);
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (ends[mid] > k) hi = mid;
        else lo = mid + 1;
    }
    return lo;
}

Uint32 ea_next_step(const int *ends, int n, Uint32 now)
{
    Uint32 g = now - now % EA_STEP_MS;
    int f = ea_frame_at(ends, n, g);
    if (n <= 1 || ends[n - 1] <= 0) return g + 1000000u;
    /* walk the grid until the frame differs (at most one loop of the animation) */
    Uint32 limit = (Uint32)ends[n - 1] + EA_STEP_MS;
    for (Uint32 d = EA_STEP_MS; d <= limit; d += EA_STEP_MS)
        if (ea_frame_at(ends, n, g + d) != f) return g + d;
    return g + 1000000u;     /* the grid never shows a change */
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

int ea_anim_url(const Emote *e, const char *url, char *out, size_t n)
{
    out[0] = 0;
    if (!e || !url || !*url) return 0;
    if (e->provider == EMOTES_TWITCH) {
        if (strncmp(e->id, "emotesv2_", 9)) return 0;
        emote_twitch_url(e->id, 1, out, n);
        return out[0] != 0;
    }
    if (!e->animated) return 0;
    if (e->provider == EMOTES_7TV) {
        if (!ends_with(url, "_static.png")) return 0;
        size_t k = strlen(url) - strlen("_static.png");
        if (k + 5 > n) return 0;
        memcpy(out, url, k);
        memcpy(out + k, ".gif", 5);
        return 1;
    }
    if (e->provider == EMOTES_BTTV) {
        snprintf(out, n, "%s", url);      /* cdn.betterttv.net/emote/<id>/2x answers the GIF (measured 2026-12-08) */
        return 1;
    }
    return 0;                             /* FFZ: Android loads no animated FFZ files either */
}

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

Uint32 ea_paint_color(const SwPaint *p, float t)
{
    if (p->n <= 0) return 0xFFFFFFFFu;
    if (p->n == 1 || t <= p->pos[0]) return p->argb[0];
    if (t >= p->pos[p->n - 1]) return p->argb[p->n - 1];
    int i = 0;
    while (i + 1 < p->n && !(t < p->pos[i + 1])) i++;
    if (i + 1 >= p->n) return p->argb[p->n - 1];
    float a = p->pos[i], b = p->pos[i + 1];
    float f = b > a ? (t - a) / (b - a) : 1.0f;
    Uint32 c0 = p->argb[i], c1 = p->argb[i + 1], out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        float x = (float)((c0 >> sh) & 255), y = (float)((c1 >> sh) & 255);
        int v = (int)lroundf(x + (y - x) * f);
        out |= (Uint32)(v < 0 ? 0 : v > 255 ? 255 : v) << sh;
    }
    return out;
}

void ea_paint_fill(const SwPaint *p, int w, int h, Uint32 *px, int pitch)
{
    float cx = w / 2.0f, cy = h / 2.0f;
    float rad = p->angle * 3.14159265f / 180.0f;
    float dx = sinf(rad) * w / 2.0f, dy = -cosf(rad) * h / 2.0f;
    float ax = cx - dx, ay = cy - dy, vx = 2 * dx, vy = 2 * dy, vv = vx * vx + vy * vy;
    float r = (w > h ? w : h) / 2.0f;
    for (int y = 0; y < h; y++) {
        Uint32 *row = px + (size_t)y * (size_t)pitch;
        for (int x = 0; x < w; x++) {
            float qx = x + 0.5f, qy = y + 0.5f, t;
            if (p->radial) t = r > 0 ? sqrtf((qx - cx) * (qx - cx) + (qy - cy) * (qy - cy)) / r : 0;
            else t = vv > 0 ? ((qx - ax) * vx + (qy - ay) * vy) / vv : 0;
            t = p->repeat ? t - floorf(t) : clamp01(t);
            Uint32 c = ea_paint_color(p, t);
            /* MOD multiplies the colour only: a translucent stop darkens instead (approximation) */
            Uint32 a = c >> 24;
            Uint32 rr = ((c >> 16) & 255) * a / 255, gg = ((c >> 8) & 255) * a / 255, bb = (c & 255) * a / 255;
            row[x] = 0xFF000000u | rr << 16 | gg << 8 | bb;
        }
    }
}

void ea_meter_roll(EaMeter *m, Uint32 now)
{
    if (!m->start) m->start = now ? now : 1;
    Uint32 span = now - m->start;
    if (span < 3000) return;
    m->fps = (float)m->frames * 1000.0f / (float)span;
    m->emotes = m->n;
    float rates[128];
    for (int i = 0; i < m->n; i++) rates[i] = (float)m->count[i] * 1000.0f / (float)span;
    for (int i = 1; i < m->n; i++)          /* insertion sort, n <= 128 */
        for (int j = i; j > 0 && rates[j - 1] > rates[j]; j--) {
            float t = rates[j]; rates[j] = rates[j - 1]; rates[j - 1] = t;
        }
    m->fastest = m->n ? rates[m->n - 1] : 0;
    m->median = m->n ? rates[m->n / 2] : 0;
    m->frames = 0;
    m->n = 0;
    m->start = now;
}

void ea_meter_tick(EaMeter *m, unsigned id, Uint32 now)
{
    ea_meter_roll(m, now);
    m->frames++;
    for (int i = 0; i < m->n; i++)
        if (m->id[i] == id) { m->count[i]++; return; }
    if (m->n < 128) {
        m->id[m->n] = id;
        m->count[m->n++] = 1;
    }
}

#ifndef EMOTE_ANIM_PURE

#include "app.h"
#include "emotedisk.h"
#include "gfx.h"
#include "imgcheck.h"
#include "log.h"
#include "net.h"
#include "reg.h"

#include <SDL2/SDL_image.h>
#include <pthread.h>

#define MAX_ANIM 512
#define ENTRY_MAX_BYTES (2u << 20)
#define ENTRY_GIF_BYTES (4u << 20)
#define URL_MAX 360              /* a GIF of Giphy carries a long query (ChatMsg.gif_url) */
#define BUDGET_ANIM (16u << 20)
#define MAX_FRAMES 256
#define MAX_DOWNLOAD (6L << 20)

/* img.c: centred crop-scale with a tent filter (not part of img.h) */
SDL_Surface *img_scale_crop(SDL_Surface *src, int w, int h);

typedef enum { A_IDLE, A_QUEUED, A_LOADING, A_DECODED, A_READY, A_FAILED } AState;

typedef struct {
    char key[URL_MAX];      /* the still picture's URL; "" = free slot */
    char url[URL_MAX];      /* the animated file */
    unsigned hash;
    int px;                 /* drawn height */
    int twitch;             /* the still is the same download: draw nothing until this one is there */
    int gif;                /* a GIF of a message: ENTRY_GIF_BYTES */
    int enabled;            /* animated emotes on in the chat that bound it */
    AState st;
    /* filled by the thread (DECODED), the atlas uploaded on the main thread (READY) */
    SDL_Surface *atlas;
    SDL_Texture *tex;
    int fw, fh, cols, n;
    int *ends;
    size_t bytes;
    Uint64 used;            /* frame number of the last bind/draw */
    int shown;              /* frame index shown last (meter) */
    unsigned long seq;      /* queue order */
} Anim;

static Anim A[MAX_ANIM];
static pthread_mutex_t A_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t A_work = PTHREAD_COND_INITIALIZER;
static int thread_up;
static unsigned long seq_no;
static size_t total_bytes, budget = BUDGET_ANIM;
static int max_tex = 2048;
static int api = -1;
static EaMeter meter;
static int upload_posted;
static unsigned gif_changes;            /* main thread, under the lock */

typedef IMG_Animation *(SDLCALL *LoadAnimFn)(SDL_RWops *, int);
typedef void (SDLCALL *FreeAnimFn)(IMG_Animation *);
static LoadAnimFn load_anim;
static FreeAnimFn free_anim;

static unsigned str_hash(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static Uint64 frame_now(void) { return app_perf()->frames; }

/* SDL_image's animation API, looked up once (main thread) */
static int anim_api(void)
{
    if (api >= 0) return api;
    api = 0;
    const char *off = getenv("SHRUG_NO_ANIM");
    if (off && *off == '1') {
        LOGI("anim", "SHRUG_NO_ANIM=1: emotes stay still");
        return api;
    }
    static const char *const names[] = { "SDL2_image.dll", "libSDL2_image-2.0.so.0", "libSDL2_image.so", NULL };
    for (int i = 0; names[i] && !api; i++) {
        void *h = SDL_LoadObject(names[i]);
        if (!h) continue;
        *(void **)&load_anim = SDL_LoadFunction(h, "IMG_LoadAnimation_RW");
        *(void **)&free_anim = SDL_LoadFunction(h, "IMG_FreeAnimation");
        api = load_anim && free_anim;
    }
    SDL_ClearError();
    max_tex = gfx_max_texture() > 0 ? gfx_max_texture() : 2048;
    if (max_tex > 4096) max_tex = 4096;
    LOGI("anim", "SDL_image animation API %s", api ? "found" : "missing: emotes stay still");
    return api;
}

static Anim *find(const char *key, unsigned h)
{
    for (int i = 0; i < MAX_ANIM; i++)
        if (A[i].hash == h && A[i].key[0] && !strcmp(A[i].key, key)) return &A[i];
    return NULL;
}

/* lock held */
static void drop_frames(Anim *a)
{
    if (a->tex) gfx_destroy_texture(a->tex, a->bytes);
    if (a->tex) total_bytes = total_bytes > a->bytes ? total_bytes - a->bytes : 0;
    a->tex = NULL;
    if (a->atlas) SDL_FreeSurface(a->atlas);
    a->atlas = NULL;
    free(a->ends);
    a->ends = NULL;
    a->bytes = 0;
    a->n = 0;
}

static int busy(const Anim *a) { return a->st == A_QUEUED || a->st == A_LOADING || a->st == A_DECODED; }

/* a free slot, else the least recently used idle one */
static Anim *slot(void)
{
    Anim *best = NULL;
    for (int i = 0; i < MAX_ANIM; i++) {
        if (!A[i].key[0]) return &A[i];
        if (busy(&A[i])) continue;
        if (!best || A[i].used < best->used) best = &A[i];
    }
    if (best) {
        drop_frames(best);
        memset(best, 0, sizeof *best);
    }
    return best;
}

static void bind(const char *url, const char *au, int same_file, int gif, int px);

void ea_bind(const char *url, const Emote *e, int animated, int px)
{
    if (!url || !*url || !e) return;
    char au[200];
    bind(url, animated && ea_anim_url(e, url, au, sizeof au) ? au : NULL, e->provider == EMOTES_TWITCH, 0, px);
}

void ea_bind_gif(const char *url, int animated, int px)
{
    if (url && *url && strlen(url) < URL_MAX) bind(url, animated ? url : NULL, 1, 1, px);
}

int ea_aspect(const char *url, float *aspect)
{
    pthread_mutex_lock(&A_lock);
    Anim *a = find(url, str_hash(url));
    int r = !a || !a->enabled || a->st == A_FAILED ? -1 : a->fw > 0 && a->fh > 0 ? 1 : 0;
    if (r == 1) *aspect = (float)a->fw / (float)a->fh;
    pthread_mutex_unlock(&A_lock);
    return r;
}

unsigned ea_changes(void) { return gif_changes; }

/* au = the animated file, NULL = none or not wanted */
static void bind(const char *url, const char *au, int same_file, int gif, int px)
{
    unsigned h = str_hash(url);
    pthread_mutex_lock(&A_lock);
    Anim *a = find(url, h);
    if (!au) {
        if (a) a->enabled = 0;
        pthread_mutex_unlock(&A_lock);
        return;
    }
    pthread_mutex_unlock(&A_lock);
    if (!anim_api()) return;
    pthread_mutex_lock(&A_lock);
    a = find(url, h);
    if (!a && (a = slot()) != NULL) {
        snprintf(a->key, sizeof a->key, "%s", url);
        a->hash = h;
        a->st = A_IDLE;
        a->shown = -1;
    }
    if (a) {
        snprintf(a->url, sizeof a->url, "%s", au);
        a->twitch = same_file;
        a->gif = gif;
        a->enabled = 1;
        a->used = frame_now();
        if (a->px != px && !busy(a)) {      /* another emote size (Adjust chat): decode again when drawn */
            drop_frames(a);
            a->st = A_IDLE;
        }
        if (!busy(a)) a->px = px;
    }
    pthread_mutex_unlock(&A_lock);
}

/* ---- the decode thread ---- */

/* frames of the animation into one atlas of fh-high cells; NULL when it does not decode */
static SDL_Surface *build_atlas(IMG_Animation *an, int px, size_t most, int *fw, int *fh, int *cols, int *nout, int **ends_out)
{
    if (!an || an->count < 1 || an->w <= 0 || an->h <= 0) return NULL;
    int h = px > 0 ? px : an->h;
    int w = (int)lroundf((float)h * (float)an->w / (float)an->h);
    if (w < 1) w = 1;
    if (w > max_tex) w = max_tex;
    size_t per = (size_t)w * (size_t)h * 4;
    int keep = an->count;
    int by_bytes = (int)(most / (per ? per : 1));
    if (by_bytes < 1) by_bytes = 1;
    if (keep > by_bytes) keep = by_bytes;
    if (keep > MAX_FRAMES) keep = MAX_FRAMES;
    int c = max_tex / w;
    if (c < 1) c = 1;
    if (c > keep) c = keep;
    int rows = (keep + c - 1) / c;
    if (rows * h > max_tex) {
        rows = max_tex / h;
        if (rows < 1) return NULL;
        keep = rows * c;
    }
    SDL_Surface *atlas = SDL_CreateRGBSurfaceWithFormat(0, c * w, rows * h, 32, SDL_PIXELFORMAT_ARGB8888);
    int *ends = calloc((size_t)keep, sizeof *ends);
    if (!atlas || !ends) {
        if (atlas) SDL_FreeSurface(atlas);
        free(ends);
        return NULL;
    }
    SDL_FillRect(atlas, NULL, 0);
    /* keep frames evenly; a dropped frame's delay goes to the kept one before it */
    int total = 0, k = 0;
    for (int i = 0; i < an->count && k < keep; i++) {
        int from = (int)((long long)k * an->count / keep);
        if (i != from) continue;
        int to = (int)((long long)(k + 1) * an->count / keep);
        int d = 0;
        for (int j = i; j < to && j < an->count; j++) d += ea_delay_ms(an->delays ? an->delays[j] : 100);
        SDL_Surface *f = an->frames[i];
        SDL_Surface *conv = f ? SDL_ConvertSurfaceFormat(f, SDL_PIXELFORMAT_ARGB8888, 0) : NULL;
        SDL_Surface *sc = conv ? img_scale_crop(conv, w, h) : NULL;
        if (conv) SDL_FreeSurface(conv);
        if (sc) {
            int cx = (k % c) * w, cy = (k / c) * h;
            for (int y = 0; y < h; y++)
                memcpy((Uint8 *)atlas->pixels + (size_t)(cy + y) * (size_t)atlas->pitch + (size_t)cx * 4,
                       (Uint8 *)sc->pixels + (size_t)y * (size_t)sc->pitch, (size_t)w * 4);
            SDL_FreeSurface(sc);
        }
        total += d;
        ends[k++] = total;
    }
    *fw = w;
    *fh = h;
    *cols = c;
    *nout = k;
    *ends_out = ends;
    return atlas;
}

static Anim *next_job(void)            /* lock held: the oldest queued */
{
    Anim *best = NULL;
    for (int i = 0; i < MAX_ANIM; i++)
        if (A[i].st == A_QUEUED && (!best || A[i].seq < best->seq)) best = &A[i];
    return best;
}

static void upload_cb(void *ud);

/* "emotes: <n> from disk (<ms> ms each), <n> loaded (<ms> ms each)" when the queue is empty, once a minute at most;
 * decode thread */
static struct { int disk, net, disk_all, net_all; Uint32 disk_ms, net_ms, at; } tally;

static void tally_add(int disk, Uint32 ms, int queue_empty)
{
    if (disk) { tally.disk++; tally.disk_all++; tally.disk_ms += ms; }
    else { tally.net++; tally.net_all++; tally.net_ms += ms; }
    Uint32 now = SDL_GetTicks();
    if (!queue_empty || (tally.at && now - tally.at < 60000)) return;
    LOGI("anim", "emotes: %d from disk (%u ms each), %d loaded (%u ms each)", tally.disk,
         (unsigned)(tally.disk ? tally.disk_ms / (Uint32)tally.disk : 0), tally.net,
         (unsigned)(tally.net ? tally.net_ms / (Uint32)tally.net : 0));
    tally.disk = tally.net = 0;
    tally.disk_ms = tally.net_ms = 0;
    tally.at = now ? now : 1;
}

static void *decode_thread(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&A_lock);
    for (;;) {
        Anim *a = next_job();
        if (!a) {
            pthread_cond_wait(&A_work, &A_lock);
            continue;
        }
        a->st = A_LOADING;
        char url[URL_MAX];
        snprintf(url, sizeof url, "%s", a->url);
        int px = a->px;
        size_t most = a->gif ? ENTRY_GIF_BYTES : ENTRY_MAX_BYTES;
        pthread_mutex_unlock(&A_lock);

        NetOpts o;
        memset(&o, 0, sizeof o);
        o.prio = NETP_IMAGE;
        o.timeout_ms = 15000;
        o.max_bytes = MAX_DOWNLOAD;
        Buf b = { 0 };
        int fw = 0, fh = 0, cols = 0, n = 0, *ends = NULL;
        Uint32 t0 = SDL_GetTicks();
        SDL_Surface *atlas = emote_disk_get(url, px, max_tex, &fw, &fh, &cols, &n, &ends);
        int disk = atlas != NULL;
        /* imgcheck.c refuses a broken file and one too big when decoded: the emote stays still */
        if (!disk && net_request_ex(url, &o, &b) == 0 && b.status == 200 &&
            imgcheck_ok(b.data, b.len, 1)) {
            SDL_RWops *rw = SDL_RWFromConstMem(b.data, (int)b.len);
            IMG_Animation *an = rw ? load_anim(rw, 1) : NULL;
            if (an) {
                atlas = build_atlas(an, px, most, &fw, &fh, &cols, &n, &ends);
                free_anim(an);
                if (atlas) emote_disk_put(url, px, atlas, fw, fh, cols, n, ends);
            }
            app_perf_add(&app_perf_mut()->img_decodes, 1);
        }
        buf_free(&b);

        pthread_mutex_lock(&A_lock);
        if (a->st == A_LOADING && !strcmp(a->url, url)) {
            a->atlas = atlas;
            a->ends = ends;
            a->fw = fw;
            a->fh = fh;
            a->cols = cols;
            a->n = n;
            a->st = atlas ? A_DECODED : A_FAILED;
            atlas = NULL;
            ends = NULL;
        }
        int post = !upload_posted, queue_empty = !next_job();
        upload_posted = 1;
        pthread_mutex_unlock(&A_lock);
        if (atlas) SDL_FreeSurface(atlas);
        free(ends);
        if (post) app_post(upload_cb, NULL);
        tally_add(disk, SDL_GetTicks() - t0, queue_empty);
        pthread_mutex_lock(&A_lock);
    }
    return NULL;
}

/* lock held */
static void trim(void)
{
    Uint64 f = frame_now();
    int seen = app_foreground();           /* what the last frames drew stays, but not while nobody sees it */
    while (total_bytes > budget) {
        Anim *old = NULL;
        for (int i = 0; i < MAX_ANIM; i++)
            if (A[i].st == A_READY && (!seen || A[i].used + 1 < f) && (!old || A[i].used < old->used)) old = &A[i];
        if (!old) break;
        drop_frames(old);
        old->st = A_IDLE;
    }
}

/* main thread: one decoded atlas per loop pass becomes a texture */
static void upload_cb(void *ud)
{
    (void)ud;
    pthread_mutex_lock(&A_lock);
    upload_posted = 0;
    Anim *a = NULL;
    int more = 0;
    for (int i = 0; i < MAX_ANIM; i++)
        if (A[i].st == A_DECODED) {
            if (!a) a = &A[i];
            else more = 1;
        }
    int redraw = 0;
    if (a) {
        SDL_Texture *t = gfx_create_texture(a->atlas);
        size_t bytes = (size_t)a->atlas->w * (size_t)a->atlas->h * 4;
        SDL_FreeSurface(a->atlas);
        a->atlas = NULL;
        if (t) {
            SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
            a->tex = t;
            a->bytes = bytes;
            total_bytes += bytes;
            a->st = A_READY;
            a->shown = -1;
            trim();
        } else {
            free(a->ends);
            a->ends = NULL;
            a->st = A_FAILED;
        }
        redraw = a->used + 2 >= frame_now();      /* drawn lately: show it */
    }
    static int failed_seen;
    int failed = 0;
    for (int i = 0; i < MAX_ANIM; i++) failed += A[i].gif && A[i].st == A_FAILED;
    if (failed != failed_seen || (a && a->gif)) {
        failed_seen = failed;
        gif_changes++;
        redraw = 1;
    }
    if (more) upload_posted = 1;
    pthread_mutex_unlock(&A_lock);
    if (more) app_post(upload_cb, NULL);
    if (redraw) app_dirty();
}

static void ensure_thread(void)        /* lock held */
{
    if (thread_up) return;
    pthread_t t;
    if (pthread_create(&t, NULL, decode_thread, NULL) == 0) {
        pthread_detach(t);
        thread_up = 1;
    }
}

int ea_draw(const char *url, Rectf dst)
{
    if (!url || !*url) return 0;
    unsigned h = str_hash(url);
    pthread_mutex_lock(&A_lock);
    Anim *a = find(url, h);
    if (!a || !a->enabled) {
        pthread_mutex_unlock(&A_lock);
        return 0;
    }
    a->used = frame_now();
    if (a->st == A_IDLE) {
        a->st = A_QUEUED;
        a->seq = seq_no++;
        ensure_thread();
        pthread_cond_signal(&A_work);
    }
    if (a->st != A_READY || !a->tex) {
        int r = a->twitch && a->st != A_FAILED;
        pthread_mutex_unlock(&A_lock);
        return r;
    }
    Uint32 now = app_now();
    Uint32 g = now - now % EA_STEP_MS;
    int f = a->n > 1 ? ea_frame_at(a->ends, a->n, g) : 0;
    SDL_Rect src = { (f % a->cols) * a->fw, (f / a->cols) * a->fh, a->fw, a->fh };
    SDL_Texture *tex = a->tex;
    int step = a->n > 1;
    Uint32 next = step ? ea_next_step(a->ends, a->n, now) : 0;
    int ticked = step && f != a->shown;
    a->shown = f;
    unsigned id = a->hash;
    pthread_mutex_unlock(&A_lock);
    gfx_tex(tex, &src, dst, 0xFFFFFFFFu);
    if (step) {
        app_dirty_at(next);
        if (ticked) ea_meter_tick(&meter, id, now);
    }
    return 1;
}

int ea_meter(float *fps, int *emotes)
{
    ea_meter_roll(&meter, app_now());
    if (fps) *fps = meter.fps;
    if (emotes) *emotes = meter.emotes;
    return meter.emotes > 0;
}

void ea_set_budget(size_t bytes)
{
    pthread_mutex_lock(&A_lock);
    budget = bytes;
    trim();
    pthread_mutex_unlock(&A_lock);
}

void ea_clear(void)
{
    pthread_mutex_lock(&A_lock);
    for (int i = 0; i < MAX_ANIM; i++) {
        if (busy(&A[i])) continue;
        drop_frames(&A[i]);
        memset(&A[i], 0, sizeof A[i]);
    }
    pthread_mutex_unlock(&A_lock);
    emote_disk_clear();
}

/* ---- 7TV paints ---- */

void ea_paint_text(const char *s, const TextStyle *ts, float x, float y, const SwPaint *p, int bold)
{
    if (!s || !*s || !p || p->n <= 0) return;
    if (p->n == 1) {
        text_draw(s, ts, NULL, x, y, (Argb)p->argb[0]);
        if (bold) text_draw(s, ts, NULL, x + 1, y, (Argb)p->argb[0]);
        return;
    }
    TextMetrics m = text_measure(s, ts, NULL);
    float lh = text_line_height(ts);
    int w = (int)ceilf(m.w) + 2, h = (int)ceilf(lh > m.h ? lh : m.h);
    unsigned kh = str_hash(s) ^ (unsigned)ts->px * 0x9E3779B1u ^ (unsigned)(bold | ts->strike << 1) * 0x85EBCA6Bu;
    uint64_t key = (uint64_t)0x7A1D0000u << 32 ^ (uint64_t)kh << 16 ^ p->id;
    Layer *l = gfx_cached_layer(key, w, h);
    if (!l) {
        /* no render target: the first stop as a solid colour (what Android draws for one-colour paints) */
        text_draw(s, ts, NULL, x, y, (Argb)p->argb[0]);
        if (bold) text_draw(s, ts, NULL, x + 1, y, (Argb)p->argb[0]);
        return;
    }
    if (gfx_cached_begin(l, 1)) {
        text_draw(s, ts, NULL, 0, 0, 0xFFFFFFFFu);
        if (bold) text_draw(s, ts, NULL, 1, 0, 0xFFFFFFFFu);
        SDL_Surface *g = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
        if (g) {
            ea_paint_fill(p, w, h, (Uint32 *)g->pixels, g->pitch / 4);
            SDL_Texture *t = gfx_create_texture(g);
            if (t) {
                SDL_SetTextureBlendMode(t, SDL_BLENDMODE_MOD);
                gfx_tex(t, NULL, rectf(0, 0, (float)w, (float)h), 0xFFFFFFFFu);
                gfx_destroy_texture(t, (size_t)w * (size_t)h * 4);
            }
            SDL_FreeSurface(g);
        }
        gfx_cached_end();
    }
    gfx_cached_draw(l, rectf(x, y, (float)w, (float)h), 1.0f);
    gfx_drawlog_note("text", rectf(x, y, (float)w, (float)h), (Argb)p->argb[0], s);
}

/* ---- testdrive (PC) ---- */
#ifdef SHRUG_DESKTOP
#include "testdrive.h"

/* "emote_anim report": metrics anim_api, anim_entries, anim_ready, anim_failed, anim_bytes (KB), anim_fps,
 * anim_emotes (the frame meter of the last full 3 s window), anim_disk and anim_net (emotes that came from the disk and
 * from the server since the start). "emote_anim drop": every animation freed, the disk keeps them. "emote_anim stills":
 * every animation freed and the API treated as missing (the still fallback, as SHRUG_NO_ANIM=1); "emote_anim auto":
 * looked up again. */
REGISTER_TD("emote_anim", td_emote_anim);
int td_emote_anim(const char *td_args_)
{
    char buf[256], *argv[4];
    int n = td_args(td_args_, argv, 4, buf, sizeof buf);
    if (n < 1) return 1;
    if (!strcmp(argv[0], "report")) {
        int entries = 0, ready = 0, failed = 0;
        pthread_mutex_lock(&A_lock);
        for (int i = 0; i < MAX_ANIM; i++) {
            if (!A[i].key[0]) continue;
            entries++;
            ready += A[i].st == A_READY;
            failed += A[i].st == A_FAILED;
        }
        size_t bytes = total_bytes;
        pthread_mutex_unlock(&A_lock);
        float fps = 0;
        int em = 0;
        ea_meter(&fps, &em);
        td_metric("anim_api", api > 0);
        td_metric("anim_entries", entries);
        td_metric("anim_ready", ready);
        td_metric("anim_failed", failed);
        td_metric("anim_bytes", (double)(bytes >> 10));
        td_metric("anim_fps", fps);
        td_metric("anim_emotes", em);
        td_metric("anim_disk", tally.disk_all);
        td_metric("anim_net", tally.net_all);
        return 0;
    }
    if (!strcmp(argv[0], "drop")) {
        pthread_mutex_lock(&A_lock);
        for (int i = 0; i < MAX_ANIM; i++)
            if (A[i].st == A_READY) { drop_frames(&A[i]); A[i].st = A_IDLE; }
        pthread_mutex_unlock(&A_lock);
        app_dirty();
        return 0;
    }
    if (!strcmp(argv[0], "stills")) {     /* as an SDL_image without the animation API (SHRUG_NO_ANIM=1) */
        ea_clear();
        api = 0;
        return 0;
    }
    if (!strcmp(argv[0], "auto")) {       /* look the API up again */
        api = -1;
        return 0;
    }
    return 1;
}
#endif

#endif /* EMOTE_ANIM_PURE */

#endif
