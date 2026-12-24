/*
 * Network and asset pictures (img.h, P07; theme.md 5.9, home.md 5.9 and 8.3.15, Android NetImage.kt).
 *
 * Main thread: img_get/img_draw look a picture up by its cache key and queue a load when it is missing; img_pump
 * uploads decoded pictures (pictures on screen first; at most 3 per drawn frame and 4 ms of upload time per frame,
 * summed over all img_pump calls of the frame; only the frame's first upload may exceed it), frees older minute
 * previews of a URL once the new one is there, and trims the cache to its byte budget (LRU).
 * Image workers (IMG_WORKERS threads on one queue): fetch at NETP_IMAGE through the net gate
 * with IMG_TIMEOUT_MS (a hanging CDN request holds one worker for 5 s, not every picture for 10 s), decode with
 * SDL_image, scale to the requested size (ContentScale.Crop, centred, tent filter), multiply the alpha with the
 * rounded-rect or circle coverage, and hand the surface back. Visible requests go before preloads, FIFO within each.
 * A picture that is no live preview comes from the disk when a young copy is there (imgdisk.h); an
 * older copy is shown when the server does not answer.
 * A worker takes a job under the lock (E_QUEUED -> E_FETCHING), so no entry is loaded twice; the main thread never
 * frees an E_FETCHING entry (img_clear_cache marks it dead, img_pump frees it once its worker handed it back). The
 * workers are detached and live as long as the process (no shutdown hook, as with the single thread before).
 *
 * Cache key as Android's ImageCache: "<w> x <h> <time key> <url>" (+ the mask, baked into the picture here). Time
 * key (ImageTick): a URL with "/previews-ttv/" gets "L" + the minute, refreshed by a 15 s ticker while the app is in
 * front; every other URL "T" + the UTC day. When the key changes, the old picture of the same URL and size stays
 * until the new one is there; a failed load shows the placeholder and is not retried while the picture stays on
 * screen; a picture that comes back on screen (row scrolled back, page entered again) loads again, as a NetImage
 * entering the composition does on Android (Glide caches no failures). A picture on screen whose load failed on the
 * network (offline, DNS, timeout, a broken line) loads again once when the network comes back (EV_NET 1,
 *); an HTTP error or a broken picture does not. With crossfade_ms (hero) a URL change fades
 * from the old picture (or the placeholder) to the new one. While a picture loads, a loaded one of the same channel in
 * another size stands in for it (find_stand_in): at once instead of a placeholder, on a cross-fade site after
 * STAND_IN_MS instead of the previous channel's picture.
 */
#include "img.h"
#include "log.h"
#include "app.h"
#include "clock.h"
#include "crash.h"
#include "events.h"
#include "gfx.h"
#include "imgcheck.h"
#include "imgdisk.h"
#include "net.h"
#include "netstat.h"
#include "reg.h"

#include <SDL2/SDL_image.h>
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENT 2048                 /* entries (pictures, failures, queued loads); the bytes are BUDGET_IMG's */
#define HBUCKETS 4096                /* hash chains by key and by base (power of two) */
#define MAX_BYTES_DOWNLOAD (8L << 20)
#define UPLOADS_PER_FRAME 3
#define UPLOAD_US_PER_FRAME 4000
#define HEAVY_BYTES (1L << 20)       /* trim: a picture over 1 MB goes before the small ones */
#define IMG_WORKERS 5                /* = the share the net gate gives images: 5 of 6 slots */
#define IMG_TIMEOUT_MS 5000          /* per picture request (connect and total), net.c's default is 10 s */
#define LIVE_MS 60000LL              /* ImageTick.LIVE_MS */
#define TAG_MS 86400000LL            /* ImageTick.TAG_MS */
#define TICK_CHECK_MS 15000          /* NetImage: the minute is checked every 15 s */

typedef enum { E_QUEUED, E_FETCHING, E_DECODED, E_READY, E_FAILED } EState;

typedef struct Ent {
    uint64_t hash;                   /* of key */
    uint64_t base;                   /* of the key without the time key: same URL, size and mask */
    uint64_t pic;                    /* of the URL without its "-320x180": the same picture in any size */
    char *key, *url;
    int w, h, circle;
    float radius;
    EState st;
    int visible, live, no_redirect;
    unsigned group;
    unsigned long seq;               /* queue order */
    Uint64 asked_screen;             /* screen_frame() + 1 of the same moment: did it leave the screen since? */
    Uint64 asked_frame;              /* PerfStats.frames + 1 of the last img_get: on the current screen when it is
                                      * >= the frame count (frames rises after each draw pass) */
    Uint64 used_frame;               /* the same for the last time its texture was handed out (LRU) */
    Uint64 lead_frame;               /* the same for the last img_get between img_lead(1) and img_lead(0) */
    Uint64 lead_us;                  /* when it became the lead while not ready (0 = measured or not waiting) */
    int arrived;                     /* the thread finished it (decoded or failed); img_pump looks at it */
    int net_failed;                  /* E_FAILED on the network (netstat.h kinds): EV_NET 1 loads it again if on screen */
    SDL_Surface *surf;               /* E_DECODED: waiting for the upload */
    SDL_Texture *tex;                /* E_READY */
    size_t bytes;
    Argb tone;                       /* dominant colour (img_tone_hook), 0 = none or no hook */
    int dead;                        /* E_FETCHING entry of a cleared cache: freed when the thread hands it back */
    int stood_in;                    /* another size stood in for it: logged when it comes */
    Uint32 asked_ms;                 /* app_now() of its first request */
    struct Ent *hnext, *bnext, *pnext;   /* chains of by_hash / by_base / by_pic */
} Ent;

/* Cross-fade sites (crossfade_ms > 0): one per (group, size, mask); the hero is the only user on a screen. */
#define SITES 8
typedef struct {
    int used; unsigned group; int w, h, circle; float radius; uint64_t shown, from; Uint32 t0, ms; int from_ph;
    Uint64 used_frame;
    uint64_t want; Uint32 want_t;    /* the picture asked for (Ent.base) and since when */
} Site;
/* A site keeps its old picture this long before a loaded one of the new channel in another size stands in: most
 * pictures are there by then, only a late one (1 to 2.4 s to its first byte) gets it */
#define STAND_IN_MS 400

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER;
static Ent *ents[MAX_ENT];
static int n_ents;
static Ent *by_hash[HBUCKETS], *by_base[HBUCKETS], *by_pic[HBUCKETS];   /* every entry of ents[] is in one chain of each */
static int stale_pending;            /* a live preview turned ready: older ones of its URL may be freed (img_pump) */
static unsigned long seq_next;
static int n_workers;
static size_t budget = BUDGET_IMG, total_bytes;
static unsigned version;
static int64_t live_tick;
static AppTimer ticker;
static Site sites[SITES];
static int uploads_this_frame;
static Uint64 upload_us_this_frame;  /* upload time spent in the frame upload_frame, over all img_pump calls */
static Uint64 upload_frame = (Uint64)-1;
static Uint64 live_frame;            /* frames + 1 when a live preview was last asked for */
static int lead_on;                  /* img_lead: the pictures asked for now are the focused card's */
static int lead_rank = 1;            /* td img_policy: 0 = the lead goes in line like any picture on screen */
static Argb (*tone_fn)(const Uint32 *px, int w, int h, int pitch);   /* */
static int trim_lru;                 /* td img_policy: 1 = trim by age alone (before) */
/* lead statistics (td img_stats): focus stops whose picture was there / had to load, loaded while still focused (sum
 * and max of the wait), the focus moved on before it came */
static unsigned lead_hits, lead_waits, lead_done, lead_lost;
static Uint64 lead_sum_us, lead_max_us;
static unsigned stand_ins;           /* pictures another size stood in for (td img_stats) */
#ifdef SHRUG_DESKTOP
static Uint64 stats_decodes0;        /* img_decodes at the last "img_stats reset" */
#endif

/* ---- keys ---- */

static uint64_t fnv(const char *s, uint64_t h)
{
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return h;
}

int img_is_live_preview(const char *url) { return url && strstr(url, "/previews-ttv/") != NULL; }

static int is_live(const char *url, const ImgReq *rq)
{
    if (rq && rq->tick == IMG_TICK_MINUTE) return 1;
    if (rq && rq->tick == IMG_TICK_DAY) return 0;
    return img_is_live_preview(url);   /* IMG_TICK_NONE: Android's rule by URL (every picture has a time key) */
}

/* Writes the time key of url ("L<minute>" or "T<day>") into out. Exposed for tests. */
void img_time_key(const char *url, const ImgReq *rq, int64_t now_wall_ms, int64_t live_minute, char *out, size_t n)
{
    if (is_live(url, rq)) snprintf(out, n, "L%lld", (long long)live_minute);
    else snprintf(out, n, "T%lld", (long long)(now_wall_ms / TAG_MS));
}

/* "<w> x <h> <time key> <url>" plus the mask; *base = the same without the time key. Exposed for tests. */
void img_cache_key(const char *url, const ImgReq *rq, const char *time_key, char *out, size_t n, uint64_t *base)
{
    char mask[48];
    if (rq->circle) snprintf(mask, sizeof mask, "c");
    else if (rq->radius > 0) snprintf(mask, sizeof mask, "r%.1f", (double)rq->radius);
    else mask[0] = 0;
    snprintf(out, n, "%d x %d %s %s%s%s", rq->w, rq->h, time_key, url, *mask ? " #" : "", mask);
    if (base) {
        char b[64];
        snprintf(b, sizeof b, "%d x %d %s|", rq->w, rq->h, mask);
        *base = fnv(url, fnv(b, 1469598103934665603ULL));
    }
}

/* the hash of the URL without its size token, the "320x180" of "...-320x180.jpg" */
static uint64_t pic_hash(const char *url)
{
    const char *cut = NULL, *end = NULL;
    for (const char *p = strchr(url, '-'); p; p = strchr(p + 1, '-')) {
        const char *q = p + 1, *x;
        while (isdigit((unsigned char)*q)) q++;
        if (q == p + 1 || *q != 'x') continue;
        x = ++q;
        while (isdigit((unsigned char)*q)) q++;
        if (q > x && *q == '.') { cut = p + 1; end = q; }
    }
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = url; *p; p++) {
        if (p == cut) p = end;
        h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    }
    return h;
}

static int64_t live_now(void) { return wall_ms() / LIVE_MS; }

/* ---- the cache (lock held for every function in this block) ---- */

static void link_ent(Ent *e)
{
    Ent **h = &by_hash[e->hash & (HBUCKETS - 1)], **b = &by_base[e->base & (HBUCKETS - 1)];
    Ent **p = &by_pic[e->pic & (HBUCKETS - 1)];
    e->hnext = *h;
    *h = e;
    e->bnext = *b;
    *b = e;
    e->pnext = *p;
    *p = e;
}

static void unlink_ent(Ent *e)
{
    Ent **pp = &by_hash[e->hash & (HBUCKETS - 1)];
    while (*pp && *pp != e) pp = &(*pp)->hnext;
    if (*pp) *pp = e->hnext;
    pp = &by_base[e->base & (HBUCKETS - 1)];
    while (*pp && *pp != e) pp = &(*pp)->bnext;
    if (*pp) *pp = e->bnext;
    pp = &by_pic[e->pic & (HBUCKETS - 1)];
    while (*pp && *pp != e) pp = &(*pp)->pnext;
    if (*pp) *pp = e->pnext;
}

static Ent *find(uint64_t h, const char *key)
{
    /* a dead entry (cleared while a worker loads it) is gone for requests: the key gets a fresh entry */
    for (Ent *e = by_hash[h & (HBUCKETS - 1)]; e; e = e->hnext)
        if (!e->dead && e->hash == h && !strcmp(e->key, key)) return e;
    return NULL;
}

static Ent *find_ready_base(uint64_t base, const Ent *not)
{
    Ent *best = NULL;
    for (Ent *e = by_base[base & (HBUCKETS - 1)]; e; e = e->bnext)
        if (e != not && e->base == base && e->st == E_READY && (!best || e->seq > best->seq)) best = e;
    return best;
}

/* The part of s's picture that a request of w x h shows (crop to fill; *src all 0 = all of it). 0: s cannot stand in
 * for it - another mask, a slice of the picture itself (the hero's), or its rounded corners would show. */
static int stand_in_src(const Ent *s, int w, int h, int circle, float radius, SDL_Rect *src)
{
    memset(src, 0, sizeof *src);
    if (s->w <= 0 || s->h <= 0 || w <= 0 || h <= 0) return 0;        /* a picture in its own size (chat) */
    if (s->circle != circle || (radius > 0 && s->radius <= 0)) return 0;
    float a = (float)s->w / (float)s->h, b = (float)w / (float)h;
    if (b < a * 0.97f) return 0;
    if (b <= a * 1.03f) return radius > 0 || s->radius <= 0;
    if (circle || radius > 0 || a < 1.7f || a > 1.85f) return 0;     /* only a slice of a whole 16:9 picture */
    src->w = s->w;
    src->h = (int)((float)s->w / b);
    src->y = (s->h - src->h) / 2;
    return (float)src->y >= s->radius;
}

/* the largest loaded picture of the same channel, recording or person in another size */
static Ent *find_stand_in(const Ent *want, SDL_Rect *src)
{
    Ent *best = NULL;
    SDL_Rect r;
    for (Ent *e = by_pic[want->pic & (HBUCKETS - 1)]; e; e = e->pnext)
        if (e != want && e->pic == want->pic && e->st == E_READY && (!best || e->w > best->w) &&
            stand_in_src(e, want->w, want->h, want->circle, want->radius, &r)) {
            best = e;
            *src = r;
        }
    return best;
}

static void stands_in(Ent *want)
{
    if (!want->stood_in) stand_ins++;
    want->stood_in = 1;
}

static Ent *find_hash(uint64_t h)
{
    for (Ent *e = by_hash[h & (HBUCKETS - 1)]; e; e = e->hnext)
        if (e->hash == h) return e;
    return NULL;
}

static void ent_free(Ent *e)
{
    if (e->tex) gfx_destroy_texture(e->tex, e->bytes);
    if (e->tex) total_bytes -= e->bytes;
    if (e->surf) SDL_FreeSurface(e->surf);
    free(e->key);
    free(e->url);
    free(e);
}

static void remove_at(int i)
{
    unlink_ent(ents[i]);
    ents[i] = ents[--n_ents];
}

static Uint64 frame_no(void) { return app_perf()->frames; }

/* Frames that drew the screens. The splash alone (nav_cover) is no change of screen: home below it is still there. */
static Uint64 screen_frame(void) { return app_perf()->frames - app_perf()->cover_frames; }

static void noop(void *ud) { (void)ud; }

/* Asked for in the frame being drawn now or in the last drawn one: the picture is on the current screen. */
static int on_screen(const Ent *e) { return e->asked_frame && e->asked_frame >= frame_no(); }

/* The same for the focused card's pictures (img_lead): they go before the rest of the screen. */
static int is_lead(const Ent *e) { return lead_rank && e->lead_frame && e->lead_frame >= frame_no(); }

static Uint64 now_us(void)
{
    Uint64 f = SDL_GetPerformanceFrequency();
    return f ? SDL_GetPerformanceCounter() * 1000000 / f : 0;
}

/* Frees room for one more entry: never what the current screen asks for or the last frame drew
 * (a stand-in included), never a load in progress. First the least recently used ready or failed entry, then a
 * queued one that is off screen (scrolled away before preloads, the oldest first). 0 = nothing may go. */
static int make_room(void)
{
    if (n_ents < MAX_ENT) return 1;
    Uint64 f = frame_no();
    int victim = -1, queued = -1;
    for (int i = 0; i < n_ents; i++) {
        Ent *e = ents[i];
        if (e->dead || on_screen(e) || (e->used_frame && e->used_frame >= f)) continue;
        if (e->st == E_READY || e->st == E_FAILED) {
            if (victim < 0 || e->used_frame < ents[victim]->used_frame) victim = i;
        } else if (e->st == E_QUEUED) {
            const Ent *q = queued < 0 ? NULL : ents[queued];
            if (!q || e->visible > q->visible || (e->visible == q->visible && e->seq < q->seq)) queued = i;
        }
    }
    if (victim < 0) victim = queued;
    if (victim < 0) return 0;
    Ent *e = ents[victim];
    remove_at(victim);
    ent_free(e);
    return 1;
}

static void mark_asked(Ent *e)
{
    e->asked_frame = frame_no() + 1;
    e->asked_screen = screen_frame() + 1;
}

static Ent *request(const char *url, const ImgReq *rq, int visible)
{
    char tk[32], key[1200];
    uint64_t base;
    img_time_key(url, rq, wall_ms(), live_tick, tk, sizeof tk);
    img_cache_key(url, rq, tk, key, sizeof key, &base);
    uint64_t h = fnv(key, 1469598103934665603ULL);
    Ent *e = find(h, key);
    if (e) {
        if (visible && e->st == E_FAILED && !e->arrived && e->asked_screen < screen_frame()) {
            /* back on screen after a failed load: NetImage's LaunchedEffect runs again and loads (no failure cache).
             * Counted in frames of the screens: between two warm passes the splash draws alone, and each pass loaded
             * the failed picture again, whose failure asked for the next frame (20 frames and 10 requests a second
             * under the splash without network) */
            e->st = E_QUEUED;
            e->visible = 1;
            e->seq = seq_next++;
            pthread_cond_signal(&work);
        }
        if (visible) mark_asked(e);
        if (visible && !e->visible && e->st == E_QUEUED) {
            e->visible = 1;
            e->seq = seq_next++;     /* now on screen: behind the visible ones already waiting */
        }
        if (rq->group && e->st == E_QUEUED) e->group = rq->group;
        return e;
    }
    if (!make_room()) return NULL;
    e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->hash = h;
    e->base = base;
    e->pic = pic_hash(url);
    e->asked_ms = app_now();
    e->key = strdup(key);
    e->url = strdup(url);
    if (!e->key || !e->url) {
        free(e->key);
        free(e->url);
        free(e);
        return NULL;
    }
    e->w = rq->w;
    e->h = rq->h;
    e->circle = rq->circle;
    e->radius = rq->radius;
    e->live = is_live(url, rq);
    e->no_redirect = rq->no_redirect;
    e->group = rq->group;
    e->visible = visible;
    e->seq = seq_next++;
    if (visible) mark_asked(e);
    e->st = E_QUEUED;
    ents[n_ents++] = e;
    link_ent(e);
    pthread_cond_signal(&work);
    return e;
}

/* ---- decode, scale, mask (image thread; pure functions exposed for tests) ---- */

/* Tent taps of one axis: target pixel t takes source pixels idx[off[t]..off[t+1]) (clamped to the edge) with the
 * normalised weights wt[]; lo..hi = the source range they touch. 0 on no memory. */
typedef struct { int *off, *idx; float *wt; int lo, hi; } Taps;

static void taps_free(Taps *t) { free(t->off); free(t->idx); free(t->wt); }

static int taps_make(Taps *t, int n, int n_src, double origin, double step)
{
    double r = step > 1 ? step : 1;
    int per = (int)ceil(2 * r) + 2;
    t->off = malloc(sizeof(int) * (size_t)(n + 1));
    t->idx = malloc(sizeof(int) * (size_t)n * (size_t)per);
    t->wt = malloc(sizeof(float) * (size_t)n * (size_t)per);
    if (!t->off || !t->idx || !t->wt) return 0;
    t->lo = n_src;
    t->hi = -1;
    int k = 0;
    double w[64], *wb = per <= 64 ? w : malloc(sizeof(double) * (size_t)per);
    if (!wb) return 0;
    for (int o = 0; o < n; o++) {
        double c = origin + (o + 0.5) * step - 0.5;
        int i0 = (int)floor(c - r) + 1, i1 = (int)floor(c + r), k0 = k;
        double sum = 0;
        t->off[o] = k;
        for (int i = i0; i <= i1 && k - k0 < per; i++) {
            double wt = 1 - fabs(i - c) / r;
            if (wt <= 0) continue;
            int ii = i < 0 ? 0 : i >= n_src ? n_src - 1 : i;
            t->idx[k] = ii;
            wb[k - k0] = wt;
            sum += wt;
            if (ii < t->lo) t->lo = ii;
            if (ii > t->hi) t->hi = ii;
            k++;
        }
        for (int j = k0; j < k; j++) t->wt[j] = (float)(wb[j - k0] / sum);
    }
    t->off[n] = k;
    if (wb != w) free(wb);
    return 1;
}

/* Separable tent filter from the centred crop of src (ContentScale.Crop) to w x h, premultiplied while filtering.
 * Support = max(1, source pixels per target pixel): bilinear when enlarging, an area-like average when shrinking.
 * Cache-friendly in float: the taps of both axes are computed once, the horizontal pass runs
 * row by row over only the source rows the vertical taps touch (one premultiplied float row of the crop's columns),
 * and the vertical pass adds whole rows. Same result as the earlier double version to 1 per channel (test_img). */
SDL_Surface *img_scale_crop(SDL_Surface *src, int w, int h)
{
    if (!src || w <= 0 || h <= 0) return NULL;
    SDL_Surface *dst = SDL_CreateRGBSurface(0, w, h, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
    if (!dst) return NULL;
    int sw = src->w, sh = src->h;
    double scale = fmax((double)w / sw, (double)h / sh);
    double cw = w / scale, ch = h / scale;
    double ox = (sw - cw) / 2, oy = (sh - ch) / 2;
    if (fabs(cw - w) < 1e-6 && fabs(ch - h) < 1e-6 && fabs(ox - (int)ox) < 1e-6 && fabs(oy - (int)oy) < 1e-6) {
        for (int y = 0; y < h; y++)   /* same size: a plain copy of the crop */
            memcpy((Uint8 *)dst->pixels + (size_t)y * dst->pitch,
                   (const Uint8 *)src->pixels + (size_t)(y + (int)oy) * src->pitch + (size_t)(int)ox * 4, (size_t)w * 4);
        return dst;
    }
    Taps tx = { 0 }, ty = { 0 };
    float *tmp = NULL, *prow = NULL, *acc = NULL;
    if (!taps_make(&tx, w, sw, ox, cw / w) || !taps_make(&ty, h, sh, oy, ch / h)) goto fail;
    int rows = ty.hi - ty.lo + 1, cols = tx.hi - tx.lo + 1;
    size_t row4 = 4 * (size_t)w;
    tmp = malloc(sizeof(float) * row4 * (size_t)rows);   /* the filtered rows ty.lo..ty.hi, premultiplied RGBA */
    prow = malloc(sizeof(float) * 4 * (size_t)cols);     /* one source row, premultiplied, columns tx.lo..tx.hi */
    acc = malloc(sizeof(float) * row4);
    if (!tmp || !prow || !acc) goto fail;
    const float inv255 = 1.0f / 255.0f;
    for (int y = ty.lo; y <= ty.hi; y++) {
        const Uint32 *sp = (const Uint32 *)((const Uint8 *)src->pixels + (size_t)y * src->pitch) + tx.lo;
        for (int x = 0; x < cols; x++) {
            Uint32 p = sp[x];
            float a = (float)(p >> 24) * inv255;
            float *q = prow + 4 * (size_t)x;
            q[0] = (float)((p >> 16) & 255) * a;
            q[1] = (float)((p >> 8) & 255) * a;
            q[2] = (float)(p & 255) * a;
            q[3] = a;
        }
        float *o = tmp + row4 * (size_t)(y - ty.lo);
        for (int x = 0; x < w; x++, o += 4) {
            float r = 0, g = 0, b = 0, a = 0;
            for (int k = tx.off[x]; k < tx.off[x + 1]; k++) {
                const float *q = prow + 4 * (size_t)(tx.idx[k] - tx.lo);
                float wt = tx.wt[k];
                r += wt * q[0];
                g += wt * q[1];
                b += wt * q[2];
                a += wt * q[3];
            }
            o[0] = r;
            o[1] = g;
            o[2] = b;
            o[3] = a;
        }
    }
    for (int y = 0; y < h; y++) {
        memset(acc, 0, sizeof(float) * row4);
        for (int k = ty.off[y]; k < ty.off[y + 1]; k++) {
            const float *sr = tmp + row4 * (size_t)(ty.idx[k] - ty.lo);
            float wt = ty.wt[k];
            for (size_t i = 0; i < row4; i++) acc[i] += wt * sr[i];
        }
        Uint32 *row = (Uint32 *)((Uint8 *)dst->pixels + (size_t)y * dst->pitch);
        const float *c = acc;
        for (int x = 0; x < w; x++, c += 4) {
            float a = c[3];
            Uint32 out = 0;
            if (a > 0) {
                int r = (int)(c[0] / a + 0.5f), g = (int)(c[1] / a + 0.5f), b = (int)(c[2] / a + 0.5f);
                int ai = (int)(a * 255 + 0.5f);
                r = r > 255 ? 255 : r;
                g = g > 255 ? 255 : g;
                b = b > 255 ? 255 : b;
                ai = ai > 255 ? 255 : ai;
                out = (Uint32)ai << 24 | (Uint32)r << 16 | (Uint32)g << 8 | (Uint32)b;
            }
            row[x] = out;
        }
    }
    free(acc);
    free(prow);
    free(tmp);
    taps_free(&tx);
    taps_free(&ty);
    return dst;
fail:
    free(acc);
    free(prow);
    free(tmp);
    taps_free(&tx);
    taps_free(&ty);
    SDL_FreeSurface(dst);
    return NULL;
}

/* Coverage of a pixel centre at distance d from the arc's centre for radius r (1 px anti-aliasing band). */
static float cover(double d, double r)
{
    double c = r - d + 0.5;
    return (float)(c <= 0 ? 0 : c >= 1 ? 1 : c);
}

/* Multiplies the alpha of an ARGB8888 surface with the rounded-rect (radius px) or circle coverage. */
void img_mask(SDL_Surface *s, float radius, int circle)
{
    if (!s || (!circle && radius <= 0)) return;
    int w = s->w, h = s->h;
    double r = circle ? (w < h ? w : h) / 2.0 : radius;
    if (r > w / 2.0) r = w / 2.0;
    if (r > h / 2.0) r = h / 2.0;
    for (int y = 0; y < h; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + (size_t)y * s->pitch);
        double py = y + 0.5;
        for (int x = 0; x < w; x++) {
            double pxc = x + 0.5, cx, cy;
            if (circle) {
                cx = w / 2.0;
                cy = h / 2.0;
            } else {
                if (pxc >= r && pxc <= w - r) continue;      /* outside the corner columns */
                if (py >= r && py <= h - r) continue;        /* outside the corner rows */
                cx = pxc < r ? r : w - r;
                cy = py < r ? r : h - r;
            }
            float c = cover(sqrt((pxc - cx) * (pxc - cx) + (py - cy) * (py - cy)), r);
            if (c >= 1) continue;
            Uint32 a = (Uint32)((row[x] >> 24) * c + 0.5f);
            row[x] = (row[x] & 0x00FFFFFFu) | a << 24;
        }
    }
}

/* Bytes -> a w x h picture ready to upload (NULL when it does not decode or imgcheck.c refuses it). Exposed for tests. */
SDL_Surface *img_decode(const void *data, size_t len, int w, int h, float radius, int circle)
{
    if (!imgcheck_ok(data, len, 0)) return NULL;
    SDL_RWops *rw = SDL_RWFromConstMem(data, (int)len);
    if (!rw) return NULL;
    SDL_Surface *raw = IMG_Load_RW(rw, 1);
    if (!raw) return NULL;
    int solid = !raw->format->Amask && !raw->format->palette && radius <= 0 && !circle;
    SDL_Surface *argb = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(raw);
    if (!argb) return NULL;
    if (w <= 0 || h <= 0) {
        w = argb->w;
        h = argb->h;
    }
    SDL_Surface *out = img_scale_crop(argb, w, h);
    SDL_FreeSurface(argb);
    if (out) img_mask(out, radius, circle);
    if (out && solid) SDL_SetSurfaceBlendMode(out, SDL_BLENDMODE_NONE);      /* its texture is copied (gfxi_copy_dev) */
    return out;
}

/* ---- the image workers ---- */

/* Order: the focused card's pictures, the rest of the current screen, preloads (the next cards),
 * pictures scrolled away; FIFO within each. Before the lead the focused card came last: it is drawn last in its row
 * (cardrow pass 2), so a card scrolled in got the highest seq of its row and waited for every other new card. */
static int rank(const Ent *e) { return is_lead(e) ? -1 : on_screen(e) ? 0 : e->visible ? 2 : 1; }

static Ent *next_job(void)            /* lock held */
{
    Ent *best = NULL;
    int best_rank = 4;
    for (int i = 0; i < n_ents; i++) {
        Ent *e = ents[i];
        if (e->st != E_QUEUED) continue;
        int r = rank(e);
        if (!best || r < best_rank || (r == best_rank && e->seq < best->seq)) {
            best = e;
            best_rank = r;
        }
    }
    return best;
}

/* img_decode with its time, for the diagnostic log */
static SDL_Surface *decode_timed(const void *data, size_t len, int w, int h, float radius, int circle, unsigned *ms)
{
    Uint64 t0 = now_us();
    SDL_Surface *s = img_decode(data, len, w, h, radius, circle);
    *ms = (unsigned)((now_us() - t0) / 1000);
    return s;
}

static void *image_thread(void *unused)
{
    (void)unused;
    crash_thread_enter();   /* */
    pthread_mutex_lock(&lock);
    for (;;) {
        Ent *e = next_job();
        if (!e) {
            pthread_cond_wait(&work, &lock);
            continue;
        }
        e->st = E_FETCHING;
        char *url = strdup(e->url);
        int w = e->w, h = e->h, circle = e->circle, live = e->live, no_redirect = e->no_redirect;
        float radius = e->radius;
        pthread_mutex_unlock(&lock);

        SDL_Surface *s = NULL;
        Argb tone = 0;
        const char *from = "-";
        long status = 0;
        unsigned ms = 0;
        size_t bytes = 0;
        NetErr kind = NETE_OK;
        if (url) {
            NetOpts o;
            memset(&o, 0, sizeof o);
            o.prio = NETP_IMAGE;
            o.timeout_ms = IMG_TIMEOUT_MS;
            o.max_bytes = MAX_BYTES_DOWNLOAD;
            o.no_redirect = no_redirect;
            int fresh = 0;
            size_t n = 0;
            char *copy = live ? NULL : img_disk_get(url, &n, &fresh);
            if (copy && fresh) s = decode_timed(copy, bytes = n, w, h, radius, circle, &ms);
            if (s) from = "disk";
            if (!s) {
                Buf b;
                int rc = net_request_ex(url, &o, &b);
                kind = net_last_error();
                status = rc ? -rc : b.status;
                from = "net";
                if (rc == 0 && b.status == 200 && b.len) {
                    s = decode_timed(b.data, bytes = b.len, w, h, radius, circle, &ms);
                    if (s && !live) img_disk_put(url, b.data, b.len);
                } else if (copy && !fresh && (rc != 0 || b.status >= 500)) {
                    s = decode_timed(copy, bytes = n, w, h, radius, circle, &ms);
                    from = "stale disk copy";
                }
                buf_free(&b);
            }
            if (s) app_perf_add(&app_perf_mut()->img_decodes, 1);
            tone = s && tone_fn ? tone_fn((const Uint32 *)s->pixels, s->w, s->h, s->pitch / 4) : 0;
            /* the diagnostic log: failures and big pictures (the hero's) at debug, every picture
             * at trace; with the bytes and the time on this worker (decode, scale, mask) */
            int lv = s && w * h < 1000000 ? LOG_TRACE : LOG_DEBUG;
            if (LOG_ON(LA_IMG, lv)) {
                char u[64];
                log_short_url(url, u, sizeof u);
                if (s) log_area(LA_IMG, lv, "picture %dx%d from %s, %lu KB in %u ms: %s", w, h, from,
                                (unsigned long)(bytes / 1024), ms, u);
                else log_area(LA_IMG, LOG_DEBUG, "picture %dx%d failed (%s %ld): %s", w, h, from, status, u);
            }
            free(copy);
            free(url);
        }

        pthread_mutex_lock(&lock);
        e->surf = s;
        e->tone = s ? tone : 0;
        e->st = s ? E_DECODED : E_FAILED;
        e->net_failed = !s && (kind == NETE_OFFLINE || kind == NETE_DNS || kind == NETE_TIMEOUT || kind == NETE_UNSTABLE);
        e->arrived = 1;
        pthread_mutex_unlock(&lock);
        app_post(noop, NULL);        /* wake the loop: img_pump uploads it */
        pthread_mutex_lock(&lock);
    }
    return NULL;
}

static void ensure_thread(void)      /* lock held: starts the workers once; again only while none runs */
{
    static int tried;
    if (n_workers >= IMG_WORKERS || (tried && n_workers > 0)) return;
    tried = 1;
    while (n_workers < IMG_WORKERS) {
        pthread_t t;
        if (pthread_create(&t, NULL, image_thread, NULL) != 0) break;
        pthread_detach(t);
        n_workers++;
    }
}

/* Test hook: the size of the entry table. */
int img_entry_limit(void) { return MAX_ENT; }

/* Test hook: the number of running image workers. */
int img_worker_count(void)
{
    pthread_mutex_lock(&lock);
    int n = n_workers;
    pthread_mutex_unlock(&lock);
    return n;
}

/* The Windows window shows the 1080p UI scaled to its size: pictures get linear filtering there, so thumbnails and
 * emotes do not shimmer in a small window. Text has its own (fonts.c); the TV keeps nearest. */
static SDL_Texture *picture_texture(SDL_Surface *s)
{
#ifdef SHRUG_WINDOWS
    char old[16];
    const char *h = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    snprintf(old, sizeof old, "%s", h ? h : "");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_Texture *t = gfx_create_texture(s);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, old[0] ? old : "nearest");   /* unset means nearest */
    return t;
#else
    return gfx_create_texture(s);
#endif
}

/* ---- main thread ---- */

static void tick_check(void *ud)
{
    (void)ud;
    if (!app_foreground()) return;   /* the Android loop runs only while STARTED */
    int64_t t = live_now();
    if (t == live_tick) return;
    live_tick = t;
    /* visible live pictures re-request with the new key; their old picture stays until the new one is there */
    if (live_frame && live_frame >= frame_no()) app_dirty();
}

/* The network is back: the pictures the last drawn frame asked for whose load failed on the
 * network load again, each once per return (a failure after it waits for the next return or for coming back on
 * screen). Pictures off screen load when they are asked for again, as before. */
static unsigned long net_refetches;  /* testdrive */
static void on_net(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (a != 1) return;
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < n_ents; i++) {
        Ent *e = ents[i];
        if (e->dead || e->st != E_FAILED || !e->net_failed || !on_screen(e)) continue;
        e->st = E_QUEUED;
        e->net_failed = 0;
        e->arrived = 0;
        e->lead_us = 0;
        e->visible = 1;
        e->seq = seq_next++;
        n++;
    }
    if (n) pthread_cond_broadcast(&work);
    net_refetches += (unsigned long)n;
    pthread_mutex_unlock(&lock);
    if (n) LOGAI(LA_IMG, "network back: %d failed picture(s) on screen load again", n);
}

REGISTER_INIT(img_init, INIT_ICONS);
int img_init(void)
{
    live_tick = live_now();
    if (!ticker) ticker = app_every(TICK_CHECK_MS, tick_check, NULL);
    static int listening;
    if (!listening) listening = app_listen(EV_NET, on_net, NULL);
    return 0;
}

int img_waiting(void)
{
    ASSERT_MAIN();
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < n_ents; i++) {
        const Ent *e = ents[i];
        n += !e->dead && on_screen(e) && (e->st == E_QUEUED || e->st == E_FETCHING || e->st == E_DECODED);
    }
    pthread_mutex_unlock(&lock);
    return n;
}

ImgView img_get(const char *url, const ImgReq *rq)
{
    ASSERT_MAIN();
    ImgView v;
    memset(&v, 0, sizeof v);
    v.fade = 1;
    if (!url || !*url || !rq) {
        v.state = IMG_NONE;
        return v;
    }
    if (gfx_warming()) {               /* a warm pass (gfx.h): not on screen, nothing asked */
        v.state = IMG_LOADING;
        return v;
    }
    Uint64 f = frame_no();
    pthread_mutex_lock(&lock);
    ensure_thread();
    Ent *e = request(url, rq, rq->visible);
    Ent *show = NULL;
    if (!e) {
        v.state = IMG_LOADING;
    } else if (e->st == E_READY) {
        show = e;
        v.state = IMG_READY;
    } else if (e->st == E_FAILED) {
        v.state = IMG_FAILED;
    } else {
        /* still loading: the old picture of the same URL and size (previous time key) stays meanwhile */
        show = find_ready_base(e->base, e);
        v.state = show ? IMG_READY : IMG_LOADING;
    }
    if (e && e->live) live_frame = f + 1;
    if (e && lead_on && rq->visible) {
        /* the focus came to it now (not drawn focused last frame); the statistics count the card's picture, not its
         * 20 dp avatar */
        if ((!e->lead_frame || e->lead_frame < f) && rq->w * rq->h >= 64 * 64) {
            e->lead_us = 0;
            if (show) lead_hits++;
            else if (e->st != E_FAILED) {
                lead_waits++;
                e->lead_us = now_us();
            }
        }
        e->lead_frame = f + 1;
    }
    if (show) {
        show->used_frame = f + 1;
        v.tex = show->tex;
        v.w = show->w;
        v.h = show->h;
    } else if (e && e->st != E_FAILED && rq->crossfade_ms <= 0 && !rq->no_redirect) {
        /* nothing yet: a loaded picture of the same channel in another size instead of the placeholder (not for the
         * hero's sharp one, asked for behind the picture on show) */
        Ent *in = find_stand_in(e, &v.src);
        if (in) {
            in->used_frame = f + 1;
            stands_in(e);
            v.tex = in->tex;
            v.w = in->w;
            v.h = in->h;
        }
    }
    if (rq->crossfade_ms > 0) {
        /* the site's last shown picture fades out while the new one fades in (Compose Crossfade, tween) */
        int si = -1, free_i = -1;
        for (int i = 0; i < SITES; i++) {
            Site *s = &sites[i];
            if (s->used && s->group == rq->group && s->w == rq->w && s->h == rq->h && s->circle == rq->circle &&
                s->radius == rq->radius) { si = i; break; }
            if (!s->used && free_i < 0) free_i = i;
        }
        if (si < 0) {
            if (free_i < 0) {        /* reuse the least recently drawn site */
                free_i = 0;
                for (int i = 1; i < SITES; i++) if (sites[i].used_frame < sites[free_i].used_frame) free_i = i;
            }
            si = free_i;
            Site *s = &sites[si];
            memset(s, 0, sizeof *s);
            s->used = 1;
            s->group = rq->group;
            s->w = rq->w;
            s->h = rq->h;
            s->circle = rq->circle;
            s->radius = rq->radius;
            s->shown = show ? show->hash : 0;   /* ready at once (memory cache): no fade, as on Android */
        }
        Site *s = &sites[si];
        s->used_frame = f;
        if (e && s->want != e->base) {
            s->want = e->base;
            s->want_t = app_now();
        }
        if (!show && e && e->st != E_FAILED) {
            /* the new URL is still loading: the site keeps its picture until the new one is there (NetImage), or until
             * STAND_IN_MS are over and another size of the new one is loaded */
            Ent *cur = s->shown ? find_hash(s->shown) : NULL;
            if (cur && cur->st != E_READY) cur = NULL;
            SDL_Rect src;
            Ent *in = cur && cur->pic == e->pic ? NULL : find_stand_in(e, &src);
            if (in && (Uint32)(app_now() - s->want_t) >= STAND_IN_MS) {
                cur = in;
                stands_in(e);
            } else if (in) {
                app_dirty_at(s->want_t + STAND_IN_MS);
            }
            if (cur) {
                show = cur;
                show->used_frame = f + 1;
                v.tex = show->tex;
                v.w = show->w;
                v.h = show->h;
                v.state = IMG_READY;
            }
        }
        if (show && (show->w != rq->w || show->h != rq->h))
            stand_in_src(show, rq->w, rq->h, rq->circle, rq->radius, &v.src);
        uint64_t now_shown = show ? show->hash : 0;
        if (now_shown != s->shown) {
            s->from = s->shown;
            s->from_ph = s->shown == 0;
            s->shown = now_shown;
            s->t0 = app_now();
            /* crossfade_ms = 1 (hero with T.s.animations off): the site keeps the old picture, the switch is instant */
            s->ms = rq->crossfade_ms > 1 ? (Uint32)rq->crossfade_ms : 0;
        }
        if (s->ms) {
            Uint32 el = app_now() - s->t0;
            if (el >= s->ms) {
                s->ms = 0;
            } else {
                Ent *old = s->from ? find_hash(s->from) : NULL;
                if (old && old->st == E_READY) {
                    old->used_frame = f + 1;
                    v.prev = old->tex;
                    if (old->w != rq->w || old->h != rq->h)
                        stand_in_src(old, rq->w, rq->h, rq->circle, rq->radius, &v.prev_src);
                }
                v.fade = (float)el / (float)s->ms;
                if (!v.prev && !s->from_ph) v.fade = 1;   /* the old picture is gone: no fade from nothing */
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return v;
}

/* FastOutSlowInEasing = cubic-bezier(0.4, 0, 0.2, 1), Compose tween's default (theme.md 5.9) */
static float ease(float t)
{
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    float lo = 0, hi = 1, u = t;
    for (int i = 0; i < 20; i++) {
        u = (lo + hi) / 2;
        float x = 3 * (1 - u) * (1 - u) * u * 0.4f + 3 * (1 - u) * u * u * 0.2f + u * u * u;
        if (x < t) lo = u;
        else hi = u;
    }
    return 3 * (1 - u) * u * u * 1.0f + u * u * u;   /* y1 = 0, y2 = 1 */
}

static void placeholder_shape(const ImgReq *rq, Rectf dst, Argb c)
{
    if (rq->circle) gfx_circle(dst.x + dst.w / 2, dst.y + dst.h / 2, (dst.w < dst.h ? dst.w : dst.h) / 2, c);
    else if (rq->radius > 0) gfx_rrect(dst, rq->radius * (rq->w > 0 ? dst.w / rq->w : 1), c);
    else gfx_fill(dst, c);
}

ImgState img_draw(const char *url, const ImgReq *rq, Rectf dst, Argb placeholder, float alpha)
{
    ImgReq none;
    if (!rq) {
        memset(&none, 0, sizeof none);
        none.w = (int)dst.w;
        none.h = (int)dst.h;
        none.visible = 1;
        rq = &none;
    }
    ImgView v = img_get(url, rq);
    gfx_push_alpha(alpha);
    if (v.fade < 1) {
        /* the new picture fades in over the whole old one: with the old one fading out under it a quarter of the page
         * showed through half way, a dark blink where a sharper version of the same picture comes (#696) */
        float t = ease(v.fade), old = v.tex ? 1 : 1 - t;
        app_animating();
        if (v.prev) gfx_tex(v.prev, v.prev_src.w ? &v.prev_src : NULL, dst, argb_fade(0xFFFFFFFF, old));
        else placeholder_shape(rq, dst, argb_fade(placeholder, old));
        if (v.tex) gfx_tex(v.tex, v.src.w ? &v.src : NULL, dst, argb_fade(0xFFFFFFFF, t));
        else placeholder_shape(rq, dst, argb_fade(placeholder, t));
    } else if (v.tex) {
        gfx_tex(v.tex, v.src.w ? &v.src : NULL, dst, 0xFFFFFFFF);
    } else {
        placeholder_shape(rq, dst, placeholder);
    }
    gfx_pop_alpha();
    return v.state;
}

void img_lead(int on) { lead_on = on; }

void img_tone_hook(Argb (*fn)(const Uint32 *px, int w, int h, int pitch)) { tone_fn = fn; }

int img_tone(const char *url, const ImgReq *rq, Argb *out)
{
    ASSERT_MAIN();
    if (!url || !*url || !rq || !out) return 0;
    char tk[32], key[1200];
    uint64_t base;
    img_time_key(url, rq, wall_ms(), live_tick, tk, sizeof tk);
    img_cache_key(url, rq, tk, key, sizeof key, &base);
    pthread_mutex_lock(&lock);
    Ent *e = find(fnv(key, 1469598103934665603ULL), key);
    if (!e || (e->st != E_READY && e->st != E_DECODED)) e = find_ready_base(base, e);
    int ok = e && (e->st == E_READY || e->st == E_DECODED);
    if (ok) *out = e->tone;
    pthread_mutex_unlock(&lock);
    return ok;
}

void img_preload(const char *url, const ImgReq *rq)
{
    ASSERT_MAIN();
    if (!url || !*url || !rq) return;
    pthread_mutex_lock(&lock);
    ensure_thread();
    request(url, rq, 0);
    pthread_mutex_unlock(&lock);
}

void img_forget_group(unsigned group)
{
    if (!group) return;
    pthread_mutex_lock(&lock);
    for (int i = n_ents - 1; i >= 0; i--) {
        Ent *e = ents[i];
        if (e->group == group && e->st == E_QUEUED) {
            remove_at(i);
            ent_free(e);
        }
    }
    for (int i = 0; i < SITES; i++) if (sites[i].used && sites[i].group == group) sites[i].used = 0;
    pthread_mutex_unlock(&lock);
}

/* Lock held: a live preview that turned ready makes the older pictures of its URL, size and mask (earlier minutes)
 * dead weight - nothing shows them again (find_ready_base takes the newest), but they were drawn a minute ago and so
 * outlived the pictures of every other page in the LRU. Freed unless the frame being drawn
 * used it (used_frame > f; such a sweep is tried again in the next pump) or a cross-fade site holds it (its shown
 * picture, or the one fading out). */
static void drop_stale(Uint64 f)
{
    if (!stale_pending) return;
    int again = 0;
    for (int i = n_ents - 1; i >= 0; i--) {
        Ent *e = ents[i];
        if (!e->live || e->st != E_READY || e->dead) continue;
        const Ent *newest = find_ready_base(e->base, NULL);
        if (newest == e || !newest->live) continue;
        if (e->used_frame > f) {
            again = 1;
            continue;
        }
        int held = 0;
        for (int k = 0; k < SITES && !held; k++)
            held = sites[k].used && (sites[k].shown == e->hash || (sites[k].ms && sites[k].from == e->hash));
        if (held) continue;
        remove_at(i);
        ent_free(e);
    }
    stale_pending = again;
}

/* Lock held: down to the budget, never what the last frame drew. Pictures over HEAVY_BYTES go first, the least
 * recently drawn of them first, and only then the small ones by age: with plain LRU the hero
 * pictures home preloads for every focused stream (1920x680 = 5.2 MB, 40 thumbnails' worth) filled the 48 MB after
 * about nine cards and pushed out the thumbnails of the row scrolled past, so scrolling back loaded them again. The
 * hero on screen is drawn every frame and so never a victim. */
static void trim(Uint64 f)
{
    while (total_bytes > budget) {
        int victim = -1, victim_heavy = 0;
        for (int i = 0; i < n_ents; i++) {
            Ent *e = ents[i];
            if (e->st != E_READY || e->used_frame >= f) continue;
            int heavy = !trim_lru && e->bytes > HEAVY_BYTES;
            if (victim < 0 || heavy > victim_heavy ||
                (heavy == victim_heavy && e->used_frame < ents[victim]->used_frame)) {
                victim = i;
                victim_heavy = heavy;
            }
        }
        if (victim < 0) return;
        Ent *e = ents[victim];
        remove_at(victim);
        ent_free(e);
    }
}

void img_pump(void)
{
    ASSERT_MAIN();
    Uint64 f = frame_no();
    if (f != upload_frame) {
        upload_frame = f;
        uploads_this_frame = 0;
        upload_us_this_frame = 0;
    }
    Uint64 freq = SDL_GetPerformanceFrequency();
    int arrived = 0, redraw = 0, waiting = 0;
    unsigned groups[UPLOADS_PER_FRAME];
    int n_groups = 0;
    pthread_mutex_lock(&lock);
    /* pass 0: dead and failed entries and the uploads of the focused card's pictures; pass 1: the rest of the screen;
     * pass 2: preloads and pictures scrolled away, with what is left of the frame's budget (several workers can hand
     * back more than a frame uploads) */
    for (int pass = 0; pass < 3; pass++) {
        for (int i = n_ents - 1; i >= 0; i--) {
            Ent *e = ents[i];
            if (pass == 0 && e->dead && e->st != E_FETCHING) {
                remove_at(i);
                ent_free(e);
                continue;
            }
            if (pass == 0 && e->arrived && e->st == E_FAILED) {
                /* the placeholder replaces what the screen showed meanwhile (an older picture of the same URL) */
                e->arrived = 0;
                e->lead_us = 0;
                if (on_screen(e)) redraw = 1;
                continue;
            }
            if (e->st != E_DECODED || e->dead) continue;
            if ((is_lead(e) ? 0 : on_screen(e) ? 1 : 2) != pass) continue;
            /* the frame's budget: 3 uploads and 4 ms over all pumps of the frame; only its first upload is free */
            if (uploads_this_frame >= UPLOADS_PER_FRAME ||
                (uploads_this_frame > 0 && upload_us_this_frame >= UPLOAD_US_PER_FRAME)) {
                waiting |= pass < 2;
                continue;
            }
            e->arrived = 0;
            Uint64 u0 = SDL_GetPerformanceCounter();
            SDL_Texture *t = picture_texture(e->surf);
            if (freq) upload_us_this_frame += (SDL_GetPerformanceCounter() - u0) * 1000000 / freq;
            e->bytes = (size_t)e->surf->w * (size_t)e->surf->h * 4;
            SDL_FreeSurface(e->surf);
            e->surf = NULL;
            uploads_this_frame++;
            arrived++;
            if (!t) {
                e->st = E_FAILED;
                e->bytes = 0;
                if (on_screen(e)) redraw = 1;
                continue;
            }
            e->tex = t;
            e->st = E_READY;
            if (e->stood_in)
                LOGAD(LA_IMG, "picture %dx%d is there %u ms after it was asked for, another size stood in: %s", e->w, e->h,
                      (unsigned)(app_now() - e->asked_ms), e->url);
            if (e->lead_us) {                /* the focused card's picture came: how long the focus waited for it */
                if (e->lead_frame && e->lead_frame >= f) {
                    Uint64 us = now_us() - e->lead_us;
                    lead_done++;
                    lead_sum_us += us;
                    if (us > lead_max_us) lead_max_us = us;
                } else {
                    lead_lost++;
                }
                e->lead_us = 0;
            }
            /* counts as used by the last frame: at 0 it was the LRU's first victim, so with a full cache trim() below
             * freed every new picture right after its upload and the screen asked for it again, without end
             * */
            e->used_frame = f;
            total_bytes += e->bytes;
            if (e->live) stale_pending = 1;
            /* asked for in the last drawn frame -> the screen shows it: redraw; a preload or a picture scrolled
             * away does not wake the screen (CPU rule) */
            if (on_screen(e)) redraw = 1;
            int seen = 0;
            for (int k = 0; k < n_groups; k++) seen |= groups[k] == e->group;
            if (!seen && n_groups < UPLOADS_PER_FRAME) groups[n_groups++] = e->group;
        }
    }
    drop_stale(f);
    trim(f);
    size_t bytes = total_bytes;
    pthread_mutex_unlock(&lock);
    app_perf_mut()->img_bytes = bytes;
    if (arrived) {
        version++;
        for (int k = 0; k < n_groups; k++) app_emit(EV_IMAGE, (int)groups[k], NULL, NULL);
    }
    /* decoded pictures of the screen wait for the next frame's budget: draw it, its pump uploads the next three */
    if (redraw || waiting) app_dirty();
}

void img_clear_cache(void)
{
    ASSERT_MAIN();
    pthread_mutex_lock(&lock);
    for (int i = n_ents - 1; i >= 0; i--) {
        Ent *e = ents[i];
        if (e->st == E_FETCHING) {
            e->dead = 1;             /* the thread still writes into it; img_pump frees it afterwards */
            continue;
        }
        remove_at(i);
        ent_free(e);
    }
    memset(sites, 0, sizeof sites);
    pthread_mutex_unlock(&lock);
    app_perf_mut()->img_bytes = total_bytes;
    version++;
}

/* A smaller budget holds at once, not at the next pump: on Android the main thread stops right after the call
 * (membudget.c). */
void img_set_budget(size_t bytes)
{
    ASSERT_MAIN();
    pthread_mutex_lock(&lock);
    budget = bytes;
    trim(frame_no());
    size_t now = total_bytes;
    pthread_mutex_unlock(&lock);
    app_perf_mut()->img_bytes = now;
}

unsigned img_version(void) { return version; }

/* ---- PC gallery and testdrive words (tests/drive/P07/img.td) ---- */
#ifdef SHRUG_DESKTOP
#include "scr.h"
#include "testdrive.h"

/* Public CDN pictures only (box art and a live preview), recorded in tests/net/P07/gallery/; the last card's host
 * does not exist (and is not in the recording), so its load fails and it must show the placeholder. */
static const char *const gal_urls[] = {
    "https://static-cdn.jtvnw.net/ttv-boxart/509658-285x380.jpg",
    "https://static-cdn.jtvnw.net/ttv-boxart/21779-285x380.jpg",
    "https://static-cdn.jtvnw.net/ttv-boxart/27471-285x380.jpg",
    "https://static-cdn.jtvnw.net/previews-ttv/live_user_twitch-640x360.jpg",
    "https://static-cdn.jtvnw.net/ttv-boxart/32982-285x380.jpg",
    "https://example.invalid/missing-285x380.jpg",
};
static int gal_hero;                /* index into gal_urls of the hero picture (td word img_hero) */
static int64_t gal_tick0;

static void gal_enter(Screen *s, const void *arg) { (void)s; (void)arg; gal_tick0 = live_tick; }
static int gal_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if (k->code == K_BACK && k->act == KA_DOWN) { nav_pop(); return 1; }
    return 0;
}

static void gal_draw(Screen *s)
{
    const Argb ph = 0xFF26262C;      /* dev page: a fixed placeholder grey */
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xFF0E0E10);
    /* hero: 960x540 with the 150 ms cross-fade */
    ImgReq hero = { 960, 540, 0, 0, 150, IMG_TICK_NONE, s->gen, 1 };
    img_draw(gal_urls[gal_hero], &hero, rectf(80, 60, 960, 540), ph, 1);
    /* cards: game 192x268 r20, a circle 192, a live preview 320x180 r20, a square card and a failing card */
    ImgReq game = { 192, 268, 20, 0, 0, IMG_TICK_NONE, s->gen, 1 };
    img_draw(gal_urls[1], &game, rectf(80, 680, 192, 268), ph, 1);
    ImgReq circ = { 192, 192, 0, 1, 0, IMG_TICK_NONE, s->gen, 1 };
    img_draw(gal_urls[2], &circ, rectf(320, 680, 192, 192), ph, 1);
    ImgReq live = { 320, 180, 20, 0, 0, IMG_TICK_NONE, s->gen, 1 };
    img_draw(gal_urls[3], &live, rectf(560, 680, 320, 180), ph, 1);
    ImgReq sq = { 192, 268, 0, 0, 0, IMG_TICK_NONE, s->gen, 1 };
    img_draw(gal_urls[4], &sq, rectf(920, 680, 192, 268), ph, 1);
    ImgState failing = img_draw(gal_urls[5], &game, rectf(1160, 680, 192, 268), ph, 1);
    /* the same picture at the hero size as a preload (no redraw when it arrives) */
    ImgReq pre = hero;
    pre.visible = 0;
    pre.crossfade_ms = 0;
    img_preload(gal_urls[0], &pre);

    int ready = 0, live_ready = 0, fading = 0;
    long long live_min = -1;          /* the newest minute among the ready live previews */
    pthread_mutex_lock(&lock);
    for (int i = 0; i < n_ents; i++) {
        ready += ents[i]->st == E_READY;
        live_ready += ents[i]->st == E_READY && ents[i]->live;
        const char *lk = ents[i]->st == E_READY && ents[i]->live ? strstr(ents[i]->key, " L") : NULL;
        if (lk && atoll(lk + 2) > live_min) live_min = atoll(lk + 2);
    }
    for (int i = 0; i < SITES; i++) fading += sites[i].used && sites[i].ms != 0;
    pthread_mutex_unlock(&lock);
    td_metric("img_ready", ready);
    td_metric("img_live_ready", live_ready);
    td_metric("img_fading", fading);
    td_metric("img_failed_card", failing == IMG_FAILED);
    td_metric("img_net_refetches", (double)net_refetches);
    td_metric("img_live_tick", (double)(live_tick - gal_tick0));
    td_metric("img_live_minute", live_min < 0 ? -1 : (double)(live_min - gal_tick0));
}

static const ScreenDef gal_def = { "dev_img", 0, SCR_OPAQUE, TRANS_NONE, TRANS_NONE, gal_enter, NULL, NULL, NULL,
                                   gal_key, NULL, NULL, gal_draw, NULL, NULL };

REGISTER_GALLERY("img", img_gallery);
void img_gallery(int gallery_page_)
{
    gal_hero = gallery_page_ ? 4 : 0;
    nav_push(&gal_def, NULL);
}

/* img_policy <lead 0|1> <trim 0|1>: the lead rank of the focused card and the bytes x age trim
 * on or off, so one build measures before and after */
REGISTER_TD("img_policy", td_img_policy);
int td_img_policy(const char *td_args_)
{
    char *av[2], buf[64];
    if (td_args(td_args_, av, 2, buf, sizeof buf) != 2) return 1;
    pthread_mutex_lock(&lock);
    lead_rank = atoi(av[0]) != 0;
    trim_lru = atoi(av[1]) == 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

/* img_netsim <ms> [<fill.jpg>]: replayed pictures take ms each, unrecorded ones are answered with the fill picture
 * (net_replay_images; a relative path lies below SHRUG_NET_DIR, the script's tests/net/<folder>/) */
REGISTER_TD("img_netsim", td_img_netsim);
int td_img_netsim(const char *td_args_)
{
    char *av[2], buf[700], path[1400];
    int n = td_args(td_args_, av, 2, buf, sizeof buf);
    if (n < 1) return 1;
    const char *fill = n > 1 ? av[1] : NULL, *base = getenv("SHRUG_NET_DIR");
    if (fill && base && *base && fill[0] != '/' && fill[0] != '\\' && !strchr(fill, ':')) {
        snprintf(path, sizeof path, "%s/%s", base, fill);
        fill = path;
    }
    net_replay_images(atoi(av[0]), fill);
    return 0;
}

/* img_stats [reset]: logs the lead statistics and the cache size, and reports them as metrics img_stand_ins (pictures
 * another size stood in for), img_lead_hits,
 * img_lead_waits, img_lead_done, img_lead_lost, img_lead_avg_ms, img_lead_max_ms, img_cache_mb, img_entries and
 * img_decodes_since (pictures decoded since the reset) */
REGISTER_TD("img_stats", td_img_stats);
int td_img_stats(const char *td_args_)
{
    pthread_mutex_lock(&lock);
    if (td_args_ && !strncmp(td_args_, "reset", 5)) {
        lead_hits = lead_waits = lead_done = lead_lost = stand_ins = 0;
        lead_sum_us = lead_max_us = 0;
        stats_decodes0 = app_perf()->img_decodes;
        pthread_mutex_unlock(&lock);
        return 0;
    }
    unsigned hits = lead_hits, waits = lead_waits, done = lead_done, lost = lead_lost;
    double avg = done ? (double)lead_sum_us / done / 1000.0 : 0, mx = (double)lead_max_us / 1000.0;
    double mb = (double)total_bytes / (1 << 20);
    int ents_n = n_ents;
    unsigned stood = stand_ins;
    double decodes = (double)(app_perf()->img_decodes - stats_decodes0);
    pthread_mutex_unlock(&lock);
    td_log("img stats: lead hits %u waits %u done %u lost %u avg %.1f ms max %.1f ms; cache %.1f MB in %d entries, "
           "%.0f decodes", hits, waits, done, lost, avg, mx, mb, ents_n, decodes);
    td_metric("img_stand_ins", stood);
    td_metric("img_lead_hits", hits);
    td_metric("img_lead_waits", waits);
    td_metric("img_lead_done", done);
    td_metric("img_lead_lost", lost);
    td_metric("img_lead_avg_ms", avg);
    td_metric("img_lead_max_ms", mx);
    td_metric("img_cache_mb", mb);
    td_metric("img_entries", ents_n);
    td_metric("img_decodes_since", decodes);
    return 0;
}

/* img_hero <n>: the gallery's hero shows gal_urls[n] (same site: cross-fade) */
REGISTER_TD("img_hero", td_img_hero);
int td_img_hero(const char *td_args_)
{
    int n = atoi(td_args_ ? td_args_ : "0");
    if (n < 0 || n >= COUNT_OF(gal_urls)) return 1;
    gal_hero = n;
    app_dirty();
    return 0;
}
#endif
