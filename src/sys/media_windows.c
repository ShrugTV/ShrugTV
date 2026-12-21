/* media.h on Windows: libmpv, opened at run time like libcurl (no import library, no headers in
 * the tree: the few declarations below are mpv's stable client API 2). Compiles to nothing outside the Windows build.
 *
 * Picture: the screens punch alpha 0 where the video shows (gfx_punch), as on the TVs. Here nothing lies under the
 * window, so media_compose() puts the picture there itself: mpv renders into a texture, in its own OpenGL context that
 * shares objects with SDL's (mpv and SDL_Renderer would otherwise trip over each other's GL state), and SDL draws that
 * texture with the blend (1 - dst alpha, 1) just before the present - behind everything the UI has drawn.
 *
 * Quality: FFmpeg's HLS reader does not adapt and opens every variant of a master playlist. media_prepare therefore
 * picks the variant within the height cap and sends its playlist through hlsbridge_windows.c, so the playlist hook of
 * the edition sees it as on webOS.
 *
 * Failures: playerr.c names the cause from the failure text. mpv's own text says only "loading failed", so the last
 * log line that names a cause (FFmpeg's "HTTP error 403", "Failed to open", a codec, a timeout) goes with it, and the
 * local server passes Twitch's 401/403/404/410 on instead of a plain 502.
 *
 * Threads: everything runs on the main thread except media_prepare (a worker) and mpv's two callbacks, which only
 * wake the loop.
 *
 * Two players: P[mi] is the one media.h speaks of, the other one media2's (multiview) or, while nothing else needs it,
 * the warm neighbour: playstart.c has it play the prepared neighbour muted and unseen (media_warm),
 * so it holds the last seconds before the live edge and its decoder runs. Its frames are taken off screen in pump() at
 * a small size, without drawing the UI. media_play of that URL swaps the roles (mi) instead of loading: the warm player
 * gets the window and the sound, the old one stops; the picture is there in the same frame.
 *
 * The pure helpers at the top (media_windows.h) compile in every build, for tests/test_media_windows.c. */
#include "media_windows.h"
#include "clock.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- pure helpers (every build) ---- */

#define LEAD_MAX 3                   /* FFmpeg's default -3: never further back than before */

int mpvw_lead_index(int lead)
{
    return -(lead < 1 ? 1 : lead > LEAD_MAX ? LEAD_MAX : lead);
}

/* FFmpeg starts a live playlist at n + live_start_index (at least the first); that segment's date is mpv's time 0 */
double mpvw_start_pdt(const char *text, int lead)
{
    int back = -mpvw_lead_index(lead);
    double last[LEAD_MAX] = { 0 }, first = 0, at = 0;
    int n = 0;
    for (const char *p = text; p && *p; ) {
        const char *e = strchr(p, '\n');
        if (!strncmp(p, "#EXT-X-PROGRAM-DATE-TIME:", 25)) {
            char d[48];
            snprintf(d, sizeof d, "%.*s", (int)strcspn(p + 25, "\r\n"), p + 25);
            long long ms = parse_rfc3339_ms(d);
            if (ms > 0) at = ms / 1000.0;
        } else if (!strncmp(p, "#EXTINF:", 8)) {
            if (!n) first = at;
            last[n++ % LEAD_MAX] = at;
            if (at > 0) at += atof(p + 8);       /* a segment without a date of its own follows the one before */
        }
        if (!e) break;
        p = e + 1;
    }
    return n >= back ? last[(n - back) % LEAD_MAX] : first;
}

const char *mpvw_bridge_status(long st, int answered)
{
    switch (st) {
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 410: return "410 Gone";
    default: return answered && st ? "502 Bad Gateway" : "504 Gateway Timeout";
    }
}

static int has_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == needle[i]) i++;
        if (i == n) return 1;
    }
    return 0;
}

int mpvw_cause_line(const char *line)
{
    static const char *const K[] = { "http error", "failed to open", "failed to recognize", "codec", "timed out",
                                     "connection refused", "could not resolve" };
    if (!line) return 0;
    for (size_t i = 0; i < sizeof K / sizeof *K; i++)
        if (has_ci(line, K[i])) return 1;
    return 0;
}

void mpvw_error_text(const char *what, const char *cause, char *out, size_t n)
{
    if (!n) return;
    char c[160];
    size_t w = 0;
    int st = 0;
    for (const char *p = cause ? cause : ""; *p && w + 8 < sizeof c; ) {
        if (!strncmp(p, "http://", 7) || !strncmp(p, "https://", 8)) {          /* the token is in the query */
            memcpy(c + w, "<url>", 5);
            w += 5;
            while (*p && !isspace((unsigned char)*p) && *p != '\'' && *p != '"') p++;
        } else if (!strncmp(p, "HTTP error ", 11) && isdigit((unsigned char)p[11])) {   /* playerr.c reads "HTTP <n>" */
            memcpy(c + w, "HTTP ", 5);
            w += 5;
            p += 11;
            st = atoi(p);
        } else if (*p == '\r' || *p == '\n') {
            p++;
        } else {
            c[w++] = *p++;
        }
    }
    while (w && (c[w - 1] == ' ' || c[w - 1] == '.' || c[w - 1] == ':')) w--;
    c[w] = 0;
    const char *extra = st == 504 && !has_ci(c, "timed out") ? ", timed out" : "";
    if (c[0]) snprintf(out, n, "mpv: %s (%s%s)", what && *what ? what : "error", c, extra);
    else snprintf(out, n, "mpv: %s", what && *what ? what : "error");
}

#ifdef SHRUG_WINDOWS
#include "media.h"
#include "log.h"
#include "app.h"
#include "health.h"
#include "hlsbridge.h"
#include "playlist.h"
#include "quality.h"

#include <SDL2/SDL.h>

/* ---- mpv client API 2 (client.h, render.h, render_gl.h), only what is used ---- */
typedef struct mpv_handle mpv_handle;
typedef struct mpv_render_context mpv_render_context;
typedef struct { int event_id, error; uint64_t reply_userdata; void *data; } mpv_event;
typedef struct { const char *name; int format; void *data; } mpv_event_property;
typedef struct { int reason, error; } mpv_event_end_file;
typedef struct { const char *prefix, *level, *text; int log_level; } mpv_event_log_message;
typedef struct { int type; void *data; } mpv_render_param;
typedef struct { void *(*get_proc_address)(void *, const char *); void *ctx; const char *extra; } mpv_gl_init;
typedef struct { int fbo, w, h, internal_format; } mpv_gl_fbo;
enum { EV_NONE_ = 0, EV_LOG = 2, EV_START_FILE = 6, EV_END_FILE = 7, EV_RESTART = 21, EV_PROPERTY = 22 };
enum { F_STRING = 1, F_FLAG = 3, F_INT64 = 4, F_DOUBLE = 5 };
enum { RP_API = 1, RP_GL_INIT = 2, RP_FBO = 3, RP_FLIP = 4, RP_BLOCK = 12 };

static struct {
    mpv_handle *(*create)(void);
    int  (*initialize)(mpv_handle *);
    void (*terminate_destroy)(mpv_handle *);
    int  (*set_option_string)(mpv_handle *, const char *, const char *);
    int  (*set_property_string)(mpv_handle *, const char *, const char *);
    int  (*command_async)(mpv_handle *, uint64_t, const char **);
    int  (*observe_property)(mpv_handle *, uint64_t, const char *, int);
    mpv_event *(*wait_event)(mpv_handle *, double);
    void (*set_wakeup_callback)(mpv_handle *, void (*)(void *), void *);
    int  (*request_log_messages)(mpv_handle *, const char *);
    const char *(*error_string)(int);
    int  (*render_context_create)(mpv_render_context **, mpv_handle *, mpv_render_param *);
    void (*render_context_set_update_callback)(mpv_render_context *, void (*)(void *), void *);
    uint64_t (*render_context_update)(mpv_render_context *);
    int  (*render_context_render)(mpv_render_context *, mpv_render_param *);
    void (*render_context_report_swap)(mpv_render_context *);
    void (*render_context_free)(mpv_render_context *);
} M;

enum { P_CACHE_PAUSE = 1, P_TIME, P_DURATION, P_BUFFER, P_W, P_H, P_FPS, P_DROPS, P_VDROPS, P_BITRATE, P_HWDEC, P_SEEKABLE, P_VID };

typedef struct {
    mpv_handle *h;
    mpv_render_context *rc;
    SDL_atomic_t posted;             /* a wake-up is under way */
    SDL_Texture *tex;
    unsigned fbo;
    int tw, th;                      /* texture size */
    int vw, vh;                      /* the part of it mpv drew */
    Rectf win;
    int slot;                        /* the bridge slot it plays from, -1 = none */
    int state, paused, at, restarted, has_frame, stalled;
    Uint32 t0;                       /* media_play */
    long pos, dur, buf;
    long w, hgt, drops, vdrops, bitrate;
    double fps;
    int seekable;
    int novideo;                     /* mpv selected no video track ("vid" = no): audio only */
    char hwdec[32];
    char err[200];
    char cause[160];                 /* the last log line that names a cause (mpvw_cause_line), since the load */
    Uint32 frames;                   /* pictures drawn since the load */
    Uint32 rep_at, rep_frames;       /* the last health line: when, and frames then */
    long rep_pos;
    SDL_atomic_t wakes;              /* mpv's wake-ups, for the health line */
    Uint32 calls, updates;           /* render() calls, and those mpv had a new frame for */
    Uint32 upd_at, reload_at;        /* the last new frame; the last "video-reload" of a standing picture */
    long upd_pos;                    /* the position at the last new frame */
    unsigned shown;                  /* copies onto the screen since the last health line (diagnosis) */
} Player;

static Player P[2];
static int mi;                       /* the main player's index; P[1 - mi] is media2's or the warm neighbour */
#define PM (&P[mi])
#define PS (&P[1 - mi])
static int warm;                     /* PS buffers the neighbour (media_warm) */
static char warm_url[2048];
static Uint32 warm_at;               /* media_warm loaded it */
static int warm_takes;               /* zaps that took the warm player over (diagnosis) */
static Uint32 taken_at;              /* the last take-over, until its picture was on the screen */
#define WARM_W 384                   /* the warm player's frames are taken at this size (cheap; full size on take-over) */
#define WARM_H 216
static int volume = 100, muted;
static SDL_Window *window;
static SDL_Renderer *R;
static SDL_GLContext gl_ui, gl_mpv;
static SDL_BlendMode under;
static int gl_tried;

typedef void (__stdcall *GenFbo)(int, unsigned *);
typedef void (__stdcall *BindFbo)(unsigned, unsigned);
typedef void (__stdcall *FboTex)(unsigned, unsigned, unsigned, unsigned, int);
typedef unsigned (__stdcall *FboStatus)(unsigned);
typedef void (__stdcall *GetInt)(unsigned, int *);
typedef void (__stdcall *Plain)(void);
static GenFbo gen_fbo;
static BindFbo bind_fbo;
static FboTex fbo_tex;
static FboStatus fbo_status;
static GetInt get_int;
static Plain gl_flush;

/* ---- library and contexts ---- */

static SDL_Thread *lib_thread;
static int lib_tried;

static int load_lib_now(void *ud)
{
    (void)ud;
    Uint32 t = SDL_GetTicks();
    const char *env = getenv("SHRUG_MPV");
    void *so = SDL_LoadObject(env && *env ? env : "libmpv-2.dll");
    if (!so) { fprintf(stderr, "media (win): no libmpv: %s\n", SDL_GetError()); return 0; }
#define L(f) if (!(*(void **)&M.f = SDL_LoadFunction(so, "mpv_" #f))) { \
        fprintf(stderr, "media (win): libmpv lacks mpv_" #f "\n"); M.create = NULL; return 0; }
    L(create) L(initialize) L(terminate_destroy) L(set_option_string) L(set_property_string) L(command_async)
    L(observe_property) L(wait_event) L(set_wakeup_callback) L(request_log_messages) L(error_string)
    L(render_context_create) L(render_context_set_update_callback) L(render_context_update) L(render_context_render)
    L(render_context_report_swap) L(render_context_free)
#undef L
    fprintf(stderr, "media (win): libmpv loaded in %u ms\n", (unsigned)(SDL_GetTicks() - t));
    return 1;
}

/* The library is over 100 MB: loading it cost the first playback 1.7 s (2026-12-13), so media_init starts it early. */
static int load_lib(void)
{
    if (lib_thread) {
        SDL_WaitThread(lib_thread, NULL);
        lib_thread = NULL;
    } else if (!lib_tried) {
        load_lib_now(NULL);
    }
    lib_tried = 1;
    return M.create != NULL;
}

static void *gl_proc(void *ud, const char *name) { (void)ud; return SDL_GL_GetProcAddress(name); }

static void on_mpv(void) { SDL_GL_MakeCurrent(window, gl_mpv); }
static void on_ui(void) { SDL_GL_MakeCurrent(window, gl_ui); }

void media_windows_bind(SDL_Window *w, SDL_Renderer *r)
{
    window = w;
    R = r;
}

static int gl_ready(void)
{
    if (gl_tried) return gl_mpv != NULL;
    gl_tried = 1;
    SDL_RendererInfo info;
    if (!R || SDL_GetRendererInfo(R, &info) || strcmp(info.name, "opengl")) {
        fprintf(stderr, "media (win): no picture without SDL's opengl renderer\n");
        return 0;
    }
    SDL_RenderFlush(R);
    gl_ui = SDL_GL_GetCurrentContext();
    if (!gl_ui) return 0;
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    gl_mpv = SDL_GL_CreateContext(window);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (!gl_mpv) { fprintf(stderr, "media (win): GL context: %s\n", SDL_GetError()); on_ui(); return 0; }
    gen_fbo = (GenFbo)SDL_GL_GetProcAddress("glGenFramebuffers");
    bind_fbo = (BindFbo)SDL_GL_GetProcAddress("glBindFramebuffer");
    fbo_tex = (FboTex)SDL_GL_GetProcAddress("glFramebufferTexture2D");
    fbo_status = (FboStatus)SDL_GL_GetProcAddress("glCheckFramebufferStatus");
    get_int = (GetInt)SDL_GL_GetProcAddress("glGetIntegerv");
    gl_flush = (Plain)SDL_GL_GetProcAddress("glFlush");
    on_ui();
    under = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD,
                                       SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
    return gen_fbo && bind_fbo && fbo_tex && fbo_status && get_int && gl_flush;
}

/* ---- callbacks (any thread) ---- */

static void on_main(void *ud)
{
    Player *p = ud;
    SDL_AtomicSet(&p->posted, 0);
    if (warm && p == PS) return;     /* nothing to draw: pump() takes its frame off screen */
    app_dirty();
}

static void wake(void *ud)
{
    Player *p = ud;
    SDL_AtomicIncRef(&p->wakes);
    if (SDL_AtomicCAS(&p->posted, 0, 1)) app_post(on_main, p);
}

/* ---- one player ---- */

static void set(Player *p, const char *k, const char *v) { if (p->h) M.set_property_string(p->h, k, v); }

static void set_f(Player *p, const char *k, double v)
{
    char b[40];
    snprintf(b, sizeof b, "%.3f", v);
    set(p, k, b);
}

static int player_up(Player *p)
{
    if (p->h) return 1;
    if (!load_lib() || !gl_ready()) { snprintf(p->err, sizeof p->err, "libmpv not available"); return 0; }
    mpv_handle *h = M.create();
    if (!h) return 0;
    static const char *const opt[][2] = {
        { "config", "no" }, { "terminal", "no" }, { "vo", "libmpv" }, { "hwdec", "auto-safe" }, { "idle", "yes" },
        { "osc", "no" }, { "osd-level", "0" }, { "input-default-bindings", "no" }, { "ytdl", "no" },
        { "cache", "yes" }, { "cache-pause-initial", "no" }, { "demuxer-max-bytes", "64MiB" },
        { "demuxer-max-back-bytes", "16MiB" }, { "network-timeout", "60" }, { "audio-client-name", "ShrugTV" },
        { "sub-auto", "no" }, { "sid", "no" }, { "video-timing-offset", "0" },
    };
    for (size_t i = 0; i < sizeof opt / sizeof *opt; i++) {
        int e = M.set_option_string(h, opt[i][0], opt[i][1]);
        if (e < 0) fprintf(stderr, "media (win): option %s: %s\n", opt[i][0], M.error_string(e));
    }
    const char *ao = getenv("SHRUG_MPV_AO");         /* tests: "null" plays silently at the right pace */
    if (ao && *ao) M.set_option_string(h, "ao", ao);
    const char *log = getenv("SHRUG_MPV_LOG");
    M.request_log_messages(h, log && *log ? log : "warn");
    int e = M.initialize(h);
    if (e < 0) { snprintf(p->err, sizeof p->err, "mpv: %s", M.error_string(e)); M.terminate_destroy(h); return 0; }
    static const struct { int id; const char *name; int fmt; } prop[] = {
        { P_CACHE_PAUSE, "paused-for-cache", F_FLAG }, { P_TIME, "time-pos", F_DOUBLE }, { P_DURATION, "duration", F_DOUBLE },
        { P_BUFFER, "demuxer-cache-duration", F_DOUBLE }, { P_W, "video-params/w", F_INT64 }, { P_H, "video-params/h", F_INT64 },
        { P_FPS, "container-fps", F_DOUBLE }, { P_DROPS, "frame-drop-count", F_INT64 },
        { P_VDROPS, "decoder-frame-drop-count", F_INT64 }, { P_BITRATE, "video-bitrate", F_INT64 },
        { P_HWDEC, "hwdec-current", F_STRING }, { P_SEEKABLE, "seekable", F_FLAG }, { P_VID, "vid", F_STRING },
    };
    for (size_t i = 0; i < sizeof prop / sizeof *prop; i++)
        M.observe_property(h, (uint64_t)prop[i].id, prop[i].name, prop[i].fmt);

    mpv_gl_init gi = { gl_proc, NULL, NULL };
    mpv_render_param rp[] = { { RP_API, (void *)"opengl" }, { RP_GL_INIT, &gi }, { 0, NULL } };
    SDL_RenderFlush(R);
    on_mpv();
    e = M.render_context_create(&p->rc, h, rp);
    if (e >= 0 && !p->fbo) gen_fbo(1, &p->fbo);
    on_ui();
    if (e < 0) { snprintf(p->err, sizeof p->err, "mpv render: %s", M.error_string(e)); M.terminate_destroy(h); return 0; }
    p->h = h;
    M.render_context_set_update_callback(p->rc, wake, p);
    M.set_wakeup_callback(h, wake, p);
    if (p == PM) {                   /* set before the first stream */
        set_f(p, "volume", volume);
        set(p, "mute", muted ? "yes" : "no");
    }
    return 1;
}

static void forget(Player *p)
{
    p->restarted = p->has_frame = p->stalled = 0;
    p->pos = p->dur = p->buf = -1;
    p->w = p->hgt = p->drops = p->vdrops = p->bitrate = 0;
    p->fps = 0;
    p->seekable = 0;
    p->frames = 0;
    p->upd_at = 0;
    p->err[0] = 0;
    p->cause[0] = 0;                 /* novideo stays: mpv reports "vid" only when it changes */
}

static void load(Player *p, const char *url, int at, long start_ms)
{
    const char *probe = getenv("SHRUG_PROBE_VIDEO");
    if (probe && *probe) url = probe;
    forget(p);
    p->at = at;
    p->slot = bridge__slot_of(url);
    if (p->slot >= 0) bridge__set_playing(p->slot);
    p->paused = 0;                   /* a load plays: the app pauses in the background and loads again on return */
    p->t0 = SDL_GetTicks();
    if (!player_up(p)) { p->state = MEDIA_ERROR; return; }
    char start[40];
    snprintf(start, sizeof start, "%.3f", start_ms > 0 ? start_ms / 1000.0 : 0.0);
    set(p, "start", start_ms > 0 ? start : "none");
    /* a live stream joins as many segments before the edge as the bridge keeps (WIN_LIVE_LEAD in hlsbridge_windows.c,
     * FFmpeg's own 3); mpvw_start_pdt counts the same way for mpv's time 0 */
    char lavf[40] = "";
    if (!at && p->slot >= 0) snprintf(lavf, sizeof lavf, "live_start_index=%d", mpvw_lead_index(bridge__win_lead(p->slot)));
    set(p, "demuxer-lavf-o", lavf);
    set(p, "pause", p->paused ? "yes" : "no");
    const char *cmd[] = { "loadfile", url, "replace", NULL };
    int e = M.command_async(p->h, 0, cmd);
    p->state = e < 0 ? MEDIA_ERROR : MEDIA_LOADING;
    if (e < 0) snprintf(p->err, sizeof p->err, "mpv: %s", M.error_string(e));
}

static void stop(Player *p)
{
    if (p->h && p->state != MEDIA_IDLE) {
        const char *cmd[] = { "stop", NULL };
        M.command_async(p->h, 0, cmd);
    }
    p->state = MEDIA_IDLE;
    p->paused = 0;
    forget(p);
}

static void settle(Player *p)
{
    if (p->state != MEDIA_LOADING && p->state != MEDIA_PLAYING && p->state != MEDIA_PAUSED) return;
    p->state = p->paused && p->restarted ? MEDIA_PAUSED : p->restarted && !p->stalled ? MEDIA_PLAYING : MEDIA_LOADING;
}

static void property(Player *p, uint64_t id, const mpv_event_property *q)
{
    double d = q->format == F_DOUBLE && q->data ? *(double *)q->data : -1;
    long i = q->format == F_INT64 && q->data ? (long)*(int64_t *)q->data : 0;
    int f = q->format == F_FLAG && q->data ? *(int *)q->data : 0;
    switch (id) {
    case P_CACHE_PAUSE:
        if (f && p->restarted) fprintf(stderr, "media (win): buffering\n");
        p->stalled = f;
        settle(p);
        break;
    case P_TIME: if (d >= 0) p->pos = (long)(d * 1000); break;     /* unset at the end: the last one stays */
    case P_DURATION: p->dur = d <= 0 ? -1 : (long)(d * 1000); break;
    case P_BUFFER: p->buf = d < 0 ? -1 : (long)(d * 1000); break;
    case P_W: p->w = i; break;
    case P_H: p->hgt = i; break;
    case P_FPS: p->fps = d < 0 ? 0 : d; break;
    case P_DROPS: p->drops = i; break;
    case P_VDROPS: p->vdrops = i; break;
    case P_BITRATE: p->bitrate = i; break;
    case P_HWDEC: snprintf(p->hwdec, sizeof p->hwdec, "%s", q->format == F_STRING && q->data ? *(char **)q->data : ""); break;
    case P_SEEKABLE: p->seekable = f; break;
    case P_VID: p->novideo = q->format == F_STRING && q->data && !strcmp(*(char **)q->data, "no"); break;
    default: break;
    }
}

/* Every 10 s while it plays: pictures drawn against time played, so a picture that stands while the sound runs
 * shows in the log (2026-12-20 the picture stood, sound and chat ran on, nothing said so). */
static void health(Player *p)
{
    Uint32 now = SDL_GetTicks();
    if (p->state != MEDIA_PLAYING || p->paused || !p->restarted || p->novideo) { p->rep_at = 0; return; }
    if (!p->rep_at) { p->rep_at = now; p->rep_frames = p->frames; p->rep_pos = p->pos; return; }
    if (now - p->rep_at < 10000) return;
    Uint32 n = p->frames - p->rep_frames;
    long played = p->pos - p->rep_pos;
    fprintf(stderr, "media (win) %d: %u pictures in %u ms, %ld ms played, buffer %ld ms, drops %ld/%ld, "
            "wakes %d, draws %u, new frames %u%s\n",
            (int)(p - P), (unsigned)n, (unsigned)(now - p->rep_at), played, p->buf, p->drops, p->vdrops,
            SDL_AtomicSet(&p->wakes, 0), (unsigned)p->calls, (unsigned)p->updates,
            played > 3000 && n < 5 ? ", PICTURE STANDS" : "");
    fprintf(stderr, "media (win) %d: picture %dx%d of tex %dx%d at %.0f,%.0f %.0fx%.0f, shown %u, frame %d\n", (int)(p - P),
            p->vw, p->vh, p->tw, p->th, p->win.x, p->win.y, p->win.w, p->win.h, (unsigned)p->shown, p->has_frame);
    p->shown = 0;
    p->calls = p->updates = 0;
    p->rep_at = now;
    p->rep_frames = p->frames;
    p->rep_pos = p->pos;
}

static int window_hidden(void)
{
    return window && (SDL_GetWindowFlags(window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
}

/* While the window is minimised the app draws nothing (app.c), so nobody took mpv's frames: mpv dropped them
 * ("mpv_render_context_render() not being called or stuck") and after the window came back the picture stood or
 * crawled while the sound ran on (measured 2026-12-20: 0 to 319 of 600 pictures in 10 s).
 * Here the frames are taken into the player's own texture, off screen, at the size it last had. */
static void serve_hidden(Player *p)
{
    if (!p->rc || !p->tex || p->vw < 2 || p->vh < 2 || p->state == MEDIA_IDLE || !window_hidden()) return;
    SDL_RenderFlush(R);
    on_mpv();
    uint64_t flags = M.render_context_update(p->rc);
    if (flags & 1) {
        mpv_gl_fbo fb = { (int)p->fbo, p->vw, p->vh, 0 };
        int flip = 0, block = 0;
        mpv_render_param rp[] = { { RP_FBO, &fb }, { RP_FLIP, &flip }, { RP_BLOCK, &block }, { 0, NULL } };
        M.render_context_render(p->rc, rp);
        gl_flush();
        M.render_context_report_swap(p->rc);
        p->upd_at = SDL_GetTicks();
        p->upd_pos = p->pos;
    }
    on_ui();
}

/* The way back if the picture stands anyway while the sound runs and the window shows it: mpv opens the video
 * track again ("video-reload"), at most every 10 s. */
static void unstick(Player *p)
{
    Uint32 now = SDL_GetTicks();
    if (p->state != MEDIA_PLAYING || p->paused || !p->restarted || p->novideo || !p->upd_at || window_hidden()) return;
    if (now - p->upd_at < 2500 || p->pos - p->upd_pos < 2000 || (p->reload_at && now - p->reload_at < 10000)) return;
    fprintf(stderr, "media (win) %d: picture stands for %u ms while %ld ms played, video reload\n", (int)(p - P),
            (unsigned)(now - p->upd_at), p->pos - p->upd_pos);
    const char *cmd[] = { "video-reload", NULL };
    M.command_async(p->h, 0, cmd);
    p->reload_at = now;
    p->upd_at = now;
    p->upd_pos = p->pos;
}

static void warm_stop(const char *why);
static int render(Player *p, int w, int h);

/* The warm neighbour's frames, off screen at WARM_W x WARM_H: mpv waits for each frame to be taken, and a player whose
 * frames nobody takes stalls. Nothing of the UI is drawn for it (on_main). */
static void serve_warm(Player *p)
{
    if (!p->rc || p->state == MEDIA_IDLE) return;
    if (render(p, WARM_W, WARM_H)) M.render_context_report_swap(p->rc);
}

static void pump(Player *p)
{
    if (!p->h) return;
    int is_warm = warm && p == PS;
    if (is_warm) {
        if (window_hidden()) { warm_stop("window minimised"); return; }
        serve_warm(p);
    } else {
        serve_hidden(p);
        unstick(p);
        health(p);
    }
    for (;;) {
        mpv_event *e = M.wait_event(p->h, 0);
        if (e->event_id == EV_NONE_) break;
        if (e->event_id == EV_LOG) {
            mpv_event_log_message *m = e->data;
            if (strstr(m->text, "duplicated MOOV")) continue;     /* every fMP4 segment */
            fprintf(stderr, "mpv %s: %s", m->prefix, m->text);
            if (p->state != MEDIA_IDLE && mpvw_cause_line(m->text)) snprintf(p->cause, sizeof p->cause, "%s", m->text);
        } else if (e->event_id == EV_RESTART) {
            if (p->state == MEDIA_IDLE) continue;
            if (!p->restarted)
                fprintf(stderr, "media (win): plays after %u ms, %ldx%ld, hwdec %s\n", (unsigned)(SDL_GetTicks() - p->t0),
                        p->w, p->hgt, p->hwdec[0] ? p->hwdec : "none");
            p->restarted = 1;
            p->cause[0] = 0;         /* it plays again: an earlier warning is no cause for a later failure */
            settle(p);
        } else if (e->event_id == EV_END_FILE) {
            mpv_event_end_file *f = e->data;
            if (p->state == MEDIA_IDLE) continue;
            if (f->reason == 0) {
                fprintf(stderr, "media (win): ended at %ld of %ld ms\n", p->pos, p->dur);
                if (p->dur > 0) p->pos = p->dur;
                p->state = MEDIA_ENDED;
            }
            else if (f->reason == 4) {
                p->state = MEDIA_ERROR;
                mpvw_error_text(M.error_string(f->error), p->cause, p->err, sizeof p->err);
                fprintf(stderr, "media (win): %s\n", p->err);
            }
        } else if (e->event_id == EV_PROPERTY) {
            property(p, e->reply_userdata, e->data);
        }
    }
}

/* ---- picture ---- */

/* Draws p's newest frame into its texture; w, h = the picture's size in window pixels. 1 = it drew. */
static int render(Player *p, int w, int h)
{
    int ow, oh;
    if (SDL_GetRendererOutputSize(R, &ow, &oh)) return 0;
    /* A window larger than the texture (the hero's and the channel page's 16:9 preview is wider than the frame is
     * high, part of it lies off screen) shrinks with its aspect kept: clamping w and h on their own gave mpv a flatter
     * box, it letterboxed into it and the stretched copy showed a dark strip at both sides (~45 px at 2400x1300 and
     * 80 %). Within the output nothing changes (the TV frame's 1920x1080 hero fits exactly). */
    if (w > ow || h > oh) {
        float f = (float)ow / (float)w, fh = (float)oh / (float)h;
        if (fh < f) f = fh;
        w = (int)(w * f + 0.5f);
        h = (int)(h * f + 0.5f);
        if (w > ow) w = ow;
        if (h > oh) h = oh;
    }
    if (w < 2 || h < 2) return 0;
    int fresh = 0;
    if (!p->tex || p->tw != ow || p->th != oh) {
        if (p->tex) SDL_DestroyTexture(p->tex);
        p->tex = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, ow, oh);
        if (!p->tex) return 0;
        p->tw = ow;
        p->th = oh;
        fresh = 1;
        LOGAD(LA_MEDIA, "win: video texture %dx%d for player %d", ow, oh, (int)(p - P) + 1);
    }
    SDL_RenderFlush(R);
    int id = 0;
    if (fresh) {
        if (SDL_GL_BindTexture(p->tex, NULL, NULL)) return 0;
        get_int(0x8069 /* GL_TEXTURE_BINDING_2D */, &id);
        SDL_GL_UnbindTexture(p->tex);
        gl_flush();
    }
    on_mpv();
    if (fresh) {
        bind_fbo(0x8D40 /* GL_FRAMEBUFFER */, p->fbo);
        fbo_tex(0x8D40, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, 0x0DE1 /* GL_TEXTURE_2D */, (unsigned)id, 0);
        unsigned st = fbo_status(0x8D40);
        if (st != 0x8CD5) fprintf(stderr, "media (win): framebuffer incomplete (0x%x)\n", st);
        bind_fbo(0x8D40, 0);
    }
    uint64_t flags = M.render_context_update(p->rc);
    p->calls++;
    if (flags & 1) {
        p->updates++;
        p->upd_at = SDL_GetTicks();
        p->upd_pos = p->pos;
    }
    int resized = w != p->vw || h != p->vh;
    int drew = (flags & 1) || fresh || resized;
    if (drew) {
        mpv_gl_fbo fb = { (int)p->fbo, w, h, 0 };
        int flip = 0, block = 0;
        mpv_render_param rp[] = { { RP_FBO, &fb }, { RP_FLIP, &flip }, { RP_BLOCK, &block }, { 0, NULL } };
        M.render_context_render(p->rc, rp);
        gl_flush();
        if (resized)
            LOGAD(LA_MEDIA, "win: player %d draws %dx%d (video %ldx%ld)", (int)(p - P) + 1, w, h, (long)p->w, (long)p->hgt);
        p->vw = w;
        p->vh = h;
        if ((flags & 1) && p->restarted) {
            if (!p->has_frame)
                fprintf(stderr, "media (win)%s: first picture after %u ms\n", warm && p == PS ? " warm" : "",
                        (unsigned)(SDL_GetTicks() - p->t0));
            p->has_frame = 1;
            p->frames++;
        }
    }
    on_ui();
    return drew;
}

void media_compose(void)
{
    if (!gl_mpv) return;
    float sx, sy;
    SDL_RenderGetScale(R, &sx, &sy);
    /* the second video lies over the first: "behind" means drawn first; the warm neighbour is not shown */
    for (int i = 0; i < 2; i++) {
        Player *p = i ? PM : PS;
        if (!p->rc || p->state == MEDIA_IDLE || (warm && p == PS)) continue;
        render(p, (int)(p->win.w * sx + 0.5f), (int)(p->win.h * sy + 0.5f));
        if (!p->tex || !p->has_frame) continue;
        SDL_Rect s = { 0, 0, p->vw, p->vh };
        SDL_FRect d = { p->win.x, p->win.y, p->win.w, p->win.h };
        SDL_SetTextureBlendMode(p->tex, under);
        SDL_RenderCopyF(R, p->tex, &s, &d);
        p->shown++;
        if (p == PM && taken_at) {
            fprintf(stderr, "media (win): taken-over picture on the screen %u ms after the zap\n",
                    (unsigned)(SDL_GetTicks() - taken_at));
            taken_at = 0;
        }
    }
}

void media_presented(void)
{
    for (int i = 0; i < 2; i++)
        if (P[i].rc && P[i].state != MEDIA_IDLE && !(warm && &P[i] == PS)) M.render_context_report_swap(P[i].rc);
}

/* ---- media.h ---- */

int media_init(const char *app_id)
{
    (void)app_id;
    mi = 0;
    warm = 0;
    for (int i = 0; i < 2; i++) {
        P[i].win = rectf(0, 0, SCREEN_W, SCREEN_H);
        P[i].state = MEDIA_IDLE;
        forget(&P[i]);
    }
    bridge_init();
    lib_thread = SDL_CreateThread(load_lib_now, "mpvload", NULL);
    lib_tried = lib_thread != NULL;
    return 0;
}

/* A master usher refused (bridge_resolve returns -status, its error_code in out) becomes "!http <status> [<code>]" as
 * on webOS (media_webos.c), which playstart.c reads; any other failure leaves the master in out. */
void media_prepare(const char *master_url, char *out, int n, int ahead, int slot)
{
    LOG_MEDIA_CALL(ahead ? "prepare ahead" : "prepare", master_url, slot, -1);
    out[0] = 0;
    int rc = bridge_resolve(master_url, out, n, ahead, slot);
    if (rc <= -400) {
        char code[64];
        snprintf(code, sizeof code, "%s", out);
        snprintf(out, (size_t)n, "!http %d%s%s", -rc, code[0] ? " " : "", code);
    } else if (rc != 0) {
        snprintf(out, (size_t)n, "%s", master_url);
    }
}

void media_release(int slot) { LOG_MEDIA_CALL("release", NULL, slot, -1); bridge_halt(slot); }
void media_set_quality(int max_height) { quality_set_current(max_height); }
/* The main player's sound after a load or a swap: the handle may have been media2's or the muted warm one before */
static void main_audio(void)
{
    set_f(PM, "volume", volume);
    set(PM, "mute", muted ? "yes" : "no");
}

/* ---- the warm neighbour ---- */

static void warm_stop(const char *why)
{
    if (!warm) return;
    warm = 0;
    fprintf(stderr, "media (win): warm neighbour stops (%s)\n", why);
    stop(PS);
    warm_url[0] = 0;
}

int media_warm(const char *url)
{
    if (!url || !*url) { warm_stop("not wanted"); return 0; }
    if (warm && !strcmp(warm_url, url)) return PS->state != MEDIA_ERROR && PS->state != MEDIA_ENDED;
    if (window_hidden()) return 0;
    if (!warm && PS->state != MEDIA_IDLE) return 0;      /* multiview's second video */
    if (warm) stop(PS);
    snprintf(warm_url, sizeof warm_url, "%s", url);
    warm = 1;
    warm_at = SDL_GetTicks();
    LOG_MEDIA_CALL("warm", url, -1, -1);
    PS->win = PM->win;
    load(PS, url, 0, 0);
    set(PS, "mute", "yes");
    fprintf(stderr, "media (win): warm neighbour loads in player %d\n", 1 - mi);
    return PS->state != MEDIA_ERROR;
}

int media_warm_plays(const char *url)
{
    return warm && url && !strcmp(warm_url, url) && PS->state == MEDIA_PLAYING;
}

/* media_play of the warm URL: the warm player becomes the main one */
static int warm_take(const char *url)
{
    if (!warm || strcmp(warm_url, url) || (PS->state != MEDIA_PLAYING && PS->state != MEDIA_LOADING)) return 0;
    Player *old = PM, *p = PS;
    long ahead = p->buf;
    Uint32 age = SDL_GetTicks() - warm_at;
    warm = 0;
    warm_url[0] = 0;
    mi = 1 - mi;
    p->win = old->win;
    p->paused = 0;
    p->rep_at = 0;
    p->upd_at = 0;
    main_audio();
    stop(old);
    warm_takes++;
    taken_at = SDL_GetTicks();
    fprintf(stderr, "media (win): zap takes the warm neighbour over (player %d, warm %u ms, %s, buffer %ld ms, %ldx%ld)\n",
            mi, (unsigned)age, p->has_frame ? "picture ready" : "no picture yet", ahead, p->w, p->hgt);
    app_dirty();
    return 1;
}

void media_play(const char *hls_url)
{
    LOG_MEDIA_CALL("play", hls_url, -1, -1);
    if (warm_take(hls_url)) return;
    load(PM, hls_url, 0, 0);
    main_audio();
}

void media_play_at(const char *hls_url, long start_ms)
{
    LOG_MEDIA_CALL("play at", hls_url, -1, start_ms);
    load(PM, hls_url, 1, start_ms);
    main_audio();
}

void media_stop(void) { LOG_MEDIA_CALL("stop", NULL, -1, -1); stop(PM); }
void media_stop_but(int slot) { LOG_MEDIA_CALL("stop but", NULL, slot, -1); (void)slot; media_stop(); }
void media_pump(void) { pump(&P[0]); pump(&P[1]); }
int  media_state(void) { return PM->state; }
int  media_shows_video(void) { return 1; }
const char *media_error(void) { return PM->err; }

void media_quit(void)
{
    load_lib();                      /* joins the thread */
    for (int i = 0; i < 2; i++) {
        Player *p = &P[i];
        if (p->rc) {
            M.render_context_set_update_callback(p->rc, NULL, NULL);
            on_mpv();
            M.render_context_free(p->rc);
            on_ui();
            p->rc = NULL;
        }
        if (p->h) M.terminate_destroy(p->h);
        p->h = NULL;
        p->state = MEDIA_IDLE;
    }
    warm = 0;
    if (warm_takes) fprintf(stderr, "media (win): %d zap(s) took the warm neighbour over\n", warm_takes);
}

void media_force_error(const char *why)
{
    stop(PM);
    snprintf(PM->err, sizeof PM->err, "%s", why ? why : "error");
    PM->state = MEDIA_ERROR;
}

void media_pause(void) { LOG_MEDIA_CALL("pause", NULL, -1, -1); PM->paused = 1; set(PM, "pause", "yes"); settle(PM); }
void media_resume(void) { LOG_MEDIA_CALL("resume", NULL, -1, -1); PM->paused = 0; set(PM, "pause", "no"); settle(PM); }

void media_seek(long ms)
{
    LOG_MEDIA_CALL("seek", NULL, -1, ms);
    Player *p = PM;
    if (!p->h || p->state == MEDIA_IDLE || p->state == MEDIA_ERROR || p->state == MEDIA_ENDED) return;
    char t[40];
    snprintf(t, sizeof t, "%.3f", ms / 1000.0);
    const char *cmd[] = { "seek", t, "absolute", NULL };
    M.command_async(p->h, 0, cmd);
}

void media_set_rate(float rate) { set_f(PM, "speed", rate < 0.25f ? 0.25f : rate > 2.0f ? 2.0f : rate); }
int  media_can_rate(void) { return 1; }
long media_position_ms(void) { return PM->state == MEDIA_IDLE ? -1 : PM->pos; }
long media_duration_ms(void) { return PM->at ? PM->dur : -1; }

/* The wall clock minus the program date of what plays, as on the TV: the bridge knows the date of the segment mpv
 * started with, and mpv counts its time from there. */
long media_live_offset_ms(void)
{
    const Player *p = PM;
    if (p->at || p->slot < 0 || p->pos < 0 || p->state == MEDIA_IDLE) return -1;
    double t0 = bridge__pdt_at_zero(p->slot);
    if (t0 <= 0) return -1;
    long long off = wall_ms() - (long long)(t0 * 1000.0) - p->pos;
    return off < 0 ? 0 : off > 3600000 ? -1 : (long)off;
}

long media_buffered_ms(void) { return PM->buf; }
int  media_live_seekable(void) { return 0; }
/* audio only (no video track): a picture as soon as it plays, as on webOS */
int  media_has_picture(void)
{
    const Player *p = PM;
    return (p->has_frame || (p->novideo && p->restarted)) && p->state != MEDIA_IDLE && p->state != MEDIA_ERROR;
}

int media_stats(char *out, int n)
{
    if (!out || n <= 0) return 0;
    out[0] = 0;
    const Player *p = PM;
    if (!p->w) return 0;
    int k = snprintf(out, (size_t)n, "width=%ld;height=%ld;fps=%.0f;bitrate=%ld;dropped=%ld;hwdec=%s;shown=%u;", p->w, p->hgt,
                     p->fps, p->bitrate, p->drops + p->vdrops, p->hwdec, (unsigned)p->frames);
    return k < 0 ? 0 : k >= n ? n - 1 : k;
}

void media_set_window(Rectf r)
{
    LOG_MEDIA_WINDOW(r);
    PM->win = r;
    if (warm) PS->win = r;           /* a take-over keeps the window, the warm player's size follows it */
    app_dirty();
}

void media_set_volume(int pct)
{
    volume = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    set_f(PM, "volume", volume);
}

int  media_volume(void) { return volume; }
void media_set_muted(int on) { muted = on; set(PM, "mute", muted ? "yes" : "no"); }
void media_keep_last_frame(int on) { (void)on; }
void media_sim(int what) { (void)what; }

int  media2_supported(void) { return 1; }
void media2_play(const char *hls_url, Rectf r, int volume_pct)
{
    LOG_MEDIA_CALL("second play", hls_url, -1, volume_pct);
    warm_stop("multiview needs the second player");
    PS->win = r;
    load(PS, hls_url, 0, 0);
    set(PS, "mute", "no");          /* the handle may have been the main one, muted for a page preview */
    media2_set_volume(volume_pct);
}
void media2_stop(void) { LOG_MEDIA_CALL("second stop", NULL, -1, -1); if (!warm) stop(PS); }
int  media2_state(void) { return warm ? MEDIA_IDLE : PS->state; }
void media2_set_window(Rectf r) { if (warm) return; PS->win = r; app_dirty(); }
void media2_set_volume(int pct) { if (!warm) set_f(PS, "volume", pct < 0 ? 0 : pct > 100 ? 100 : pct); }

#else
typedef int media_windows_unused;   /* ISO C: no empty translation unit */
#endif
