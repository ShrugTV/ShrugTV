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
 * Threads: everything runs on the main thread except media_prepare (a worker) and mpv's two callbacks, which only
 * wake the loop. */
#ifdef SHRUG_WINDOWS
#include "media.h"
#include "media_windows.h"
#include "app.h"
#include "health.h"
#include "clock.h"
#include "hlsbridge.h"
#include "playlist.h"
#include "quality.h"

#include <SDL2/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

enum { P_CACHE_PAUSE = 1, P_TIME, P_DURATION, P_BUFFER, P_W, P_H, P_FPS, P_DROPS, P_VDROPS, P_BITRATE, P_HWDEC, P_SEEKABLE };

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
    char hwdec[32];
    char err[200];
    Uint32 frames;                   /* pictures drawn since the load */
} Player;

static Player P[2];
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
    app_dirty();
}

static void wake(void *ud)
{
    Player *p = ud;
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
        { P_HWDEC, "hwdec-current", F_STRING }, { P_SEEKABLE, "seekable", F_FLAG },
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
    if (p == &P[0]) {                /* set before the first stream */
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
    p->err[0] = 0;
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
    default: break;
    }
}

static void pump(Player *p)
{
    if (!p->h) return;
    for (;;) {
        mpv_event *e = M.wait_event(p->h, 0);
        if (e->event_id == EV_NONE_) break;
        if (e->event_id == EV_LOG) {
            mpv_event_log_message *m = e->data;
            if (!strstr(m->text, "duplicated MOOV")) fprintf(stderr, "mpv %s: %s", m->prefix, m->text);   /* every fMP4 segment */
        } else if (e->event_id == EV_RESTART) {
            if (p->state == MEDIA_IDLE) continue;
            if (!p->restarted)
                fprintf(stderr, "media (win): plays after %u ms, %ldx%ld, hwdec %s\n", (unsigned)(SDL_GetTicks() - p->t0),
                        p->w, p->hgt, p->hwdec[0] ? p->hwdec : "none");
            p->restarted = 1;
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
                snprintf(p->err, sizeof p->err, "mpv: %s", M.error_string(f->error));
                fprintf(stderr, "media (win): %s\n", p->err);
            }
        } else if (e->event_id == EV_PROPERTY) {
            property(p, e->reply_userdata, e->data);
        }
    }
}

/* ---- picture ---- */

/* Draws p's newest frame into its texture; w, h = the picture's size in window pixels. */
static void render(Player *p, int w, int h)
{
    int ow, oh;
    if (SDL_GetRendererOutputSize(R, &ow, &oh)) return;
    if (w > ow) w = ow;
    if (h > oh) h = oh;
    if (w < 2 || h < 2) return;
    int fresh = 0;
    if (!p->tex || p->tw != ow || p->th != oh) {
        if (p->tex) SDL_DestroyTexture(p->tex);
        p->tex = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, ow, oh);
        if (!p->tex) return;
        p->tw = ow;
        p->th = oh;
        fresh = 1;
    }
    SDL_RenderFlush(R);
    int id = 0;
    if (fresh) {
        if (SDL_GL_BindTexture(p->tex, NULL, NULL)) return;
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
    int resized = w != p->vw || h != p->vh;
    if ((flags & 1) || fresh || resized) {
        mpv_gl_fbo fb = { (int)p->fbo, w, h, 0 };
        int flip = 0, block = 0;
        mpv_render_param rp[] = { { RP_FBO, &fb }, { RP_FLIP, &flip }, { RP_BLOCK, &block }, { 0, NULL } };
        M.render_context_render(p->rc, rp);
        gl_flush();
        p->vw = w;
        p->vh = h;
        if ((flags & 1) && p->restarted) {
            if (!p->has_frame)
                fprintf(stderr, "media (win): first picture after %u ms\n", (unsigned)(SDL_GetTicks() - p->t0));
            p->has_frame = 1;
            p->frames++;
        }
    }
    on_ui();
}

void media_compose(void)
{
    if (!gl_mpv) return;
    float sx, sy;
    SDL_RenderGetScale(R, &sx, &sy);
    /* the second video lies over the first: "behind" means drawn first */
    for (int i = 1; i >= 0; i--) {
        Player *p = &P[i];
        if (!p->rc || p->state == MEDIA_IDLE) continue;
        render(p, (int)(p->win.w * sx + 0.5f), (int)(p->win.h * sy + 0.5f));
        if (!p->tex || !p->has_frame) continue;
        SDL_Rect s = { 0, 0, p->vw, p->vh };
        SDL_FRect d = { p->win.x, p->win.y, p->win.w, p->win.h };
        SDL_SetTextureBlendMode(p->tex, under);
        SDL_RenderCopyF(R, p->tex, &s, &d);
    }
}

void media_presented(void)
{
    for (int i = 0; i < 2; i++)
        if (P[i].rc && P[i].state != MEDIA_IDLE) M.render_context_report_swap(P[i].rc);
}

/* ---- media.h ---- */

int media_init(const char *app_id)
{
    (void)app_id;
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

void media_prepare(const char *master_url, char *out, int n, int ahead, int slot)
{
    bridge_resolve(master_url, out, n, ahead, slot);
}

void media_release(int slot) { bridge_halt(slot); }
void media_set_quality(int max_height) { quality_set_current(max_height); }
void media_play(const char *hls_url) { load(&P[0], hls_url, 0, 0); }
void media_play_at(const char *hls_url, long start_ms) { load(&P[0], hls_url, 1, start_ms); }
void media_stop(void) { stop(&P[0]); }
void media_stop_but(int slot) { (void)slot; media_stop(); }
void media_pump(void) { pump(&P[0]); pump(&P[1]); }
int  media_state(void) { return P[0].state; }
int  media_shows_video(void) { return 1; }
const char *media_error(void) { return P[0].err; }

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
}

void media_force_error(const char *why)
{
    stop(&P[0]);
    snprintf(P[0].err, sizeof P[0].err, "%s", why ? why : "error");
    P[0].state = MEDIA_ERROR;
}

void media_pause(void) { P[0].paused = 1; set(&P[0], "pause", "yes"); settle(&P[0]); }
void media_resume(void) { P[0].paused = 0; set(&P[0], "pause", "no"); settle(&P[0]); }

void media_seek(long ms)
{
    Player *p = &P[0];
    if (!p->h || p->state == MEDIA_IDLE || p->state == MEDIA_ERROR || p->state == MEDIA_ENDED) return;
    char t[40];
    snprintf(t, sizeof t, "%.3f", ms / 1000.0);
    const char *cmd[] = { "seek", t, "absolute", NULL };
    M.command_async(p->h, 0, cmd);
}

void media_set_rate(float rate) { set_f(&P[0], "speed", rate < 0.25f ? 0.25f : rate > 2.0f ? 2.0f : rate); }
int  media_can_rate(void) { return 1; }
long media_position_ms(void) { return P[0].state == MEDIA_IDLE ? -1 : P[0].pos; }
long media_duration_ms(void) { return P[0].at ? P[0].dur : -1; }

/* The wall clock minus the program date of what plays, as on the TV: the bridge knows the date of the segment mpv
 * started with, and mpv counts its time from there. */
long media_live_offset_ms(void)
{
    const Player *p = &P[0];
    if (p->at || p->slot < 0 || p->pos < 0 || p->state == MEDIA_IDLE) return -1;
    double t0 = bridge__pdt_at_zero(p->slot);
    if (t0 <= 0) return -1;
    long long off = wall_ms() - (long long)(t0 * 1000.0) - p->pos;
    return off < 0 ? 0 : off > 3600000 ? -1 : (long)off;
}

long media_buffered_ms(void) { return P[0].buf; }
int  media_live_seekable(void) { return 0; }
int  media_has_picture(void) { return P[0].has_frame && P[0].state != MEDIA_IDLE && P[0].state != MEDIA_ERROR; }

int media_stats(char *out, int n)
{
    if (!out || n <= 0) return 0;
    out[0] = 0;
    if (!P[0].w) return 0;
    int k = snprintf(out, (size_t)n, "width=%ld;height=%ld;fps=%.0f;bitrate=%ld;dropped=%ld;hwdec=%s;shown=%u;", P[0].w, P[0].hgt,
                     P[0].fps, P[0].bitrate, P[0].drops + P[0].vdrops, P[0].hwdec, (unsigned)P[0].frames);
    return k < 0 ? 0 : k >= n ? n - 1 : k;
}

void media_set_window(Rectf r) { P[0].win = r; app_dirty(); }

void media_set_volume(int pct)
{
    volume = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    set_f(&P[0], "volume", volume);
}

int  media_volume(void) { return volume; }
void media_set_muted(int on) { muted = on; set(&P[0], "mute", muted ? "yes" : "no"); }
void media_keep_last_frame(int on) { (void)on; }
void media_sim(int what) { (void)what; }

int  media2_supported(void) { return 1; }
void media2_play(const char *hls_url, Rectf r, int volume_pct)
{
    P[1].win = r;
    load(&P[1], hls_url, 0, 0);
    media2_set_volume(volume_pct);
}
void media2_stop(void) { stop(&P[1]); }
int  media2_state(void) { return P[1].state; }
void media2_set_window(Rectf r) { P[1].win = r; app_dirty(); }
void media2_set_volume(int pct) { set_f(&P[1], "volume", pct < 0 ? 0 : pct > 100 ? 100 : pct); }

#else
typedef int media_windows_unused;   /* ISO C: no empty translation unit */
#endif
