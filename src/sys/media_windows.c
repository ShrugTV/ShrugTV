/* media.h on Windows: libmpv, opened at run time like libcurl (no import library, no headers in
 * the tree: the few declarations below are mpv's stable client API 2). Compiles to nothing outside the Windows build.
 *
 * Picture: the screens punch alpha 0 where the video shows (gfx_punch), as on the TVs. Here nothing lies under the
 * window, so media_compose() puts the picture there itself: mpv renders into textures, in a thread and an OpenGL
 * context of its own that shares objects with SDL's (mpv and SDL_Renderer would otherwise trip over each other's GL
 * state), and SDL draws the newest finished one with the blend (1 - dst alpha, 1) just before the present - behind
 * everything the UI has drawn. How the two threads hand over: "the picture thread" below.
 *
 * Quality: FFmpeg's HLS reader does not adapt and opens every variant of a master playlist. media_prepare therefore
 * picks the variant within the height cap and sends its playlist through hlsbridge_windows.c, so the playlist hook of
 * the edition sees it as on webOS.
 *
 * Failures: playerr.c names the cause from the failure text. mpv's own text says only "loading failed", so the last
 * log line that names a cause (FFmpeg's "HTTP error 403", "Failed to open", a codec, a timeout) goes with it, and the
 * local server passes Twitch's 401/403/404/410 on instead of a plain 502.
 *
 * Certificates: segments, clips and most recordings are fetched by mpv itself, and mpv accepts any
 * certificate unless told otherwise. player_up() hands it the app's CA bundle and has it check the chain and the host
 * name; without that no player starts. tools/test_win_tls.py plays against local servers with wrong certificates.
 *
 * Threads: everything runs on the main thread except media_prepare (a worker), mpv's two callbacks, which only wake
 * somebody, and the picture thread, the only one that calls mpv_render_*.
 *
 * Two players: P[mi] is the one media.h speaks of, the other one media2's (multiview) or, while nothing else needs it,
 * the warm neighbour: playstart.c has it play the prepared neighbour muted and unseen (media_warm),
 * so it holds the last seconds before the live edge and its decoder runs. Four of its pictures a second are drawn, the
 * others only taken, without drawing the UI. media_play of that URL swaps the roles (mi) instead of loading: the warm
 * player gets the window and the sound, the old one stops; the picture is there in the same frame.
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

/* OpenSSL's "certificate verify failed" as FFmpeg logs it: the shipped libmpv carries no error texts, only the code */
int mpvw_cert_line(const char *line)
{
    return line && (has_ci(line, "error:0a000086") || has_ci(line, "certificate verify failed"));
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

PicPlan mpvw_pic_plan(int fresh, int redraw, int seen, int ui_first, unsigned since_ms, unsigned every_ms)
{
    if (!seen) return fresh ? PIC_TAKE : PIC_NONE;
    if (redraw) return PIC_DRAW;
    if (!fresh) return PIC_NONE;
    return ui_first || since_ms < every_ms ? PIC_TAKE : PIC_DRAW;
}

unsigned mpvw_pic_slow_ms(int hz)
{
    unsigned two = hz > 0 ? 2500u / (unsigned)hz : 0;
    return two > 30 ? two : 30;
}

#ifdef SHRUG_WINDOWS
#include "media.h"
#include "log.h"
#include "app.h"
#include "captions.h"
#include "health.h"
#include "hlsbridge.h"
#include "keys.h"
#include "playlist.h"
#include "quality.h"
#include "winapp.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
enum { RP_API = 1, RP_GL_INIT = 2, RP_FBO = 3, RP_FLIP = 4, RP_BLOCK = 12, RP_SKIP = 13 };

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

#define CERT_CAUSE "certificate refused"

enum { P_CACHE_PAUSE = 1, P_TIME, P_DURATION, P_BUFFER, P_W, P_H, P_FPS, P_DROPS, P_VDROPS, P_BITRATE, P_HWDEC, P_SEEKABLE, P_VID, P_TRACKS, P_SUBTEXT };

/* A texture for one picture. The mark says who has it; everything else in it belongs to that one. READY: the graphics
 * card has all commands for it. */
enum { SHOT_FREE, SHOT_MAKING, SHOT_DRAWING, SHOT_READY, SHOT_FRONT };
#define SHOTS 3
typedef struct {
    int mark;                        /* SHOT_*, under gl_m */
    SDL_Texture *tex;                /* made on the main thread */
    unsigned id;                     /* its GL name */
    int tw, th;                      /* its size */
    int vw, vh;                      /* the part of it mpv drew */
    unsigned serial;                 /* which of mpv's frames it shows */
    Uint32 t0;                       /* its commands went out */
    void *drawn;                     /* a fence after them, NULL = done (the picture thread's, set to NULL under gl_m) */
    void *used;                      /* a fence after the screen's last draw with it */
} Shot;

enum { JOB_NONE, JOB_OPEN, JOB_CLOSE };

typedef struct {
    mpv_handle *h;
    mpv_render_context *rc;          /* the picture thread's; set while the main thread waits for it */
    SDL_atomic_t posted;             /* a wake-up is under way */
    Rectf win;
    int slot;                        /* the bridge slot it plays from, -1 = none */
    int state, paused, at, restarted, has_frame, stalled;
    Uint32 t0;                       /* media_play */
    long pos, dur, buf;
    long w, hgt, drops, vdrops, bitrate;
    double fps;
    int seekable;
    int cc, cc_sid;                  /* the captions' track (0 none) and the one chosen (-1 unknown) */
    int novideo;                     /* mpv selected no video track ("vid" = no): audio only */
    char hwdec[32];
    char err[200];
    char cause[160];                 /* the last log line that names a cause (mpvw_cause_line), since the load */
    Uint32 frames;                   /* pictures put on the screen since the load */
    Uint32 rep_at, rep_frames;       /* the last health line: when, and frames then */
    long rep_pos;
    Uint64 rep_ui;                   /* the UI's frames then */
    SDL_atomic_t wakes;              /* mpv's wake-ups, for the health line */
    Uint32 upd_at, reload_at;        /* the last new frame; the last "video-reload" of a standing picture */
    unsigned upd_n;                  /* which one that was */
    long upd_pos;                    /* the position at the last new frame */
    Uint32 idle_at;                  /* stopped then: its textures go after a while */

    /* shared with the picture thread, under gl_m */
    Shot shot[SHOTS];
    int want_w, want_h;              /* the size to draw in, 0 = nobody sees it (this and the next three: written by */
    int tex_w, tex_h;                /* the main thread only); the textures' size */
    Uint32 every;                    /* at most one picture in that many ms, 0 = each */
    unsigned mark;                   /* mpv's frames up to this one belong to what played before */
    int kick, redraw;                /* mpv has something; the current picture is wanted again */
    int again;                       /* the same, as soon as the picture that waits is shown */
    int job, job_err;                /* JOB_*, and how the last one ended */
    unsigned taken;                  /* mpv's frames so far */
    unsigned pic;                    /* the last of them that was drawn, or taken while nobody sees it */
    unsigned n_new, n_drawn, n_left; /* since the last health line: new frames, pictures drawn, frames left out */
    Uint32 slowest;                  /* the longest picture since then, ms */
    Uint32 last_ms, drawn_at;        /* the last picture: how long it took, when its commands went out */
    int rest;                        /* it was slow: the next one is left out if the UI comes first */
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
#define WARM_EVERY_MS 250            /* the warm player's pictures: four a second, sharp and at most that old on take-over */
#define TRIM_MS 5000                 /* a stopped player gives its textures back after that */
#define UI_FIRST_MS 500              /* that long after a key or the mouse the UI comes first */
static int volume = 100, muted;
static SDL_Window *window;
static SDL_Renderer *R;
static SDL_GLContext gl_mpv;         /* shares its objects with the renderer's */
static SDL_BlendMode under;
static int gl_tried;

typedef void (__stdcall *GenFbo)(int, unsigned *);
typedef void (__stdcall *BindFbo)(unsigned, unsigned);
typedef void (__stdcall *FboTex)(unsigned, unsigned, unsigned, unsigned, int);
typedef unsigned (__stdcall *FboStatus)(unsigned);
typedef void (__stdcall *GetInt)(unsigned, int *);
typedef void (__stdcall *Plain)(void);
typedef void *(__stdcall *Fence)(unsigned, unsigned);
typedef unsigned (__stdcall *FenceWait)(void *, unsigned, uint64_t);
typedef void (__stdcall *FenceDrop)(void *);
static GenFbo gen_fbo;
static BindFbo bind_fbo;
static FboTex fbo_tex;
static FboStatus fbo_status;
static GetInt get_int;
static Plain gl_flush, gl_finish;
static Fence fence;                  /* OpenGL 3.2; without them glFinish does it */
static FenceWait fence_wait, fence_after;
static FenceDrop fence_drop;

static SDL_Thread *gl_thread;        /* the picture thread */
static SDL_mutex *gl_m;
static SDL_cond *gl_c;               /* something to do for it, or a job done */
static int gl_quit;                  /* under gl_m */
static void *gl_surface;             /* its drawing surface (winapp_gl_surface) */
static unsigned slow_ms = 30;        /* a picture that takes longer is slow (under gl_m) */
static int ui_first;                 /* a key or the mouse moments ago (under gl_m) */

/* ---- library and contexts ---- */

static SDL_Thread *lib_thread;
static int lib_tried;

/* libmpv does not load without a vulkan-1.dll, which comes with the graphics driver and not with Windows: a PC without
 * one gets the app's own, which knows no Vulkan (windows/novulkan.c). libmpv then takes the one that
 * is loaded already. SHRUG_NOVULKAN=1: as on such a PC (tests) */
static void need_vulkan(void)
{
    const char *none = getenv("SHRUG_NOVULKAN");
    if (!(none && *none == '1') && LoadLibraryA("vulkan-1.dll")) return;
    char own[700];
    DWORD k = GetModuleFileNameA(NULL, own, sizeof own - 32);
    while (k && own[k - 1] != '\\') k--;
    strcpy(own + k, "lib\\novulkan\\vulkan-1.dll");
    fprintf(stderr, "media (win): no Vulkan on this PC, %s\n", LoadLibraryA(own) ? "going on without" : "and its stand-in is missing");
}

static int load_lib_now(void *ud)
{
    (void)ud;
    Uint32 t = SDL_GetTicks();
    need_vulkan();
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

void media_windows_bind(SDL_Window *w, SDL_Renderer *r)
{
    window = w;
    R = r;
}

static int picture_loop(void *ud);
static unsigned refresh_slow_ms(void);

static int gl_ready(void)
{
    if (gl_tried) return gl_thread != NULL;
    gl_tried = 1;
    Uint32 t = SDL_GetTicks();
    SDL_RendererInfo info;
    if (!R || SDL_GetRendererInfo(R, &info) || strcmp(info.name, "opengl")) {
        fprintf(stderr, "media (win): no picture without SDL's opengl renderer\n");
        return 0;
    }
    SDL_RenderFlush(R);
    SDL_GLContext gl_ui = SDL_GL_GetCurrentContext();
    if (!gl_ui) return 0;
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    gl_mpv = SDL_GL_CreateContext(window);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (!gl_mpv) fprintf(stderr, "media (win): GL context: %s\n", SDL_GetError());
    SDL_GL_MakeCurrent(window, gl_ui);   /* the new one is the picture thread's from here on */
    if (!gl_mpv) return 0;
#define G(v, name) *(void **)&v = SDL_GL_GetProcAddress(name)
    G(gen_fbo, "glGenFramebuffers");
    G(bind_fbo, "glBindFramebuffer");
    G(fbo_tex, "glFramebufferTexture2D");
    G(fbo_status, "glCheckFramebufferStatus");
    G(get_int, "glGetIntegerv");
    G(gl_flush, "glFlush");
    G(gl_finish, "glFinish");
    G(fence, "glFenceSync");
    G(fence_wait, "glClientWaitSync");
    G(fence_after, "glWaitSync");
    G(fence_drop, "glDeleteSync");
#undef G
    if (!fence_wait || !fence_after || !fence_drop) fence = NULL;
    if (!gen_fbo || !bind_fbo || !fbo_tex || !fbo_status || !get_int || !gl_flush || !gl_finish) return 0;
    under = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD,
                                       SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
    gl_surface = winapp_gl_surface(window);
    slow_ms = refresh_slow_ms();
    if (gl_surface) gl_thread = SDL_CreateThread(picture_loop, "picture", NULL);
    fprintf(stderr, "media (win): picture thread %s after %u ms%s\n", gl_thread ? "starts" : "FAILED",
            (unsigned)(SDL_GetTicks() - t), fence ? "" : ", no fences");
    return gl_thread != NULL;
}

/* ---- callbacks (any thread) ---- */

static Shot *marked(Player *p, int mark)
{
    for (int i = 0; i < SHOTS; i++)
        if (p->shot[i].mark == mark) return &p->shot[i];
    return NULL;
}

/* mpv has events (its clock ticks with every frame): the loop runs and pump() reads them, no frame for that alone */
static void on_events(void *ud) { SDL_AtomicSet(&((Player *)ud)->posted, 0); }

static void wake(void *ud)
{
    Player *p = ud;
    SDL_AtomicIncRef(&p->wakes);
    if (SDL_AtomicCAS(&p->posted, 0, 1)) app_post(on_events, p);
}

/* The picture thread has a new picture; a frame drawn since then may have shown it already */
static void on_picture(void *ud)
{
    Player *p = ud;
    if (warm && p == PS) return;
    SDL_LockMutex(gl_m);
    int ready = marked(p, SHOT_READY) != NULL;
    SDL_UnlockMutex(gl_m);
    if (ready) app_dirty();
}

/* mpv has a frame, or wants the current one drawn again */
static void kick(void *ud)
{
    Player *p = ud;
    SDL_LockMutex(gl_m);
    p->kick = 1;
    SDL_CondBroadcast(gl_c);
    SDL_UnlockMutex(gl_m);
}

/* ---- the picture thread ----
 * mpv used to draw on the main thread. A picture that waited for the graphics card (another program loading it, a
 * shader compiled for its first use) held up keys, lists and the sound's controls with it, up to 432 ms (logs of 3.3
 * to 3.7).
 *
 * A player has three textures (Shot). The picture thread draws into a free one and marks it ready as soon as the card
 * has all commands; the main thread shows the ready one and frees the one before. Fences keep the order on the card:
 * before the UI draws with a picture, and before the next picture goes where the UI's last draw may still be under way.
 * No thread waits for them, so picture and UI go to the card in one turn, as before the thread. (Showing finished
 * pictures only took two: 217 pictures in 10 s with a vsync of 27 ms and another program on the card, 353 before.)
 * gl_m guards the marks and is never held while drawing.
 *
 * mpvw_pic_plan decides about each frame. mpv drops frames nobody takes ("not being called or stuck") and came back
 * from a minimised window with a standing picture (0 to 319 of 600 in 10 s), so every frame is
 * taken; some with MPV_RENDER_PARAM_SKIP_RENDERING, which costs no drawing:
 * - all while minimised, and those between the warm neighbour's four pictures a second;
 * - while a picture waits for the main thread, whose present may block longer than a video frame lasts: it would never
 *   be seen. As soon as the main thread takes that picture the newest frame is drawn;
 * - the one after a slow picture for half a second after a key or the mouse: the card is the UI's first then, and the
 *   UI shows finished pictures only (front), so its frames do not wait for one. Slow is over 30 ms and over two and a
 *   half screen refreshes: AMD's driver has one queue for both contexts, a picture waits there for the vsync of the
 *   app's own present (measured 2026-12-23, RX 9070 XT: 0.5 ms without vsync, 14 to 21 ms with it). */

/* The one framebuffer gets the texture for this picture only: a texture still attached would outlive its deletion */
static void attach(unsigned fbo, unsigned tex)
{
    bind_fbo(0x8D40 /* GL_FRAMEBUFFER */, fbo);
    fbo_tex(0x8D40, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, 0x0DE1 /* GL_TEXTURE_2D */, tex, 0);
    if (tex && fbo_status(0x8D40) != 0x8CD5) fprintf(stderr, "media (win): framebuffer incomplete\n");
    bind_fbo(0x8D40, 0);
}

/* A fence after everything this context has asked of the card so far; without fences it waits */
static void *fence_here(void)
{
    void *f = fence ? fence(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0) : NULL;
    if (!f) gl_finish();
    return f;
}

/* The card goes on in this context when the other one's fence is reached */
static void after(void *f) { if (f) fence_after(f, 0, ~(uint64_t)0 /* GL_TIMEOUT_IGNORED */); }

static void draw_picture(Player *p, Shot *s)
{
    static unsigned fbo;
    if (!fbo) gen_fbo(1, &fbo);
    after(s->used);
    if (s->used) fence_drop(s->used);
    if (s->drawn) fence_drop(s->drawn);
    s->used = s->drawn = NULL;
    attach(fbo, s->id);
    mpv_gl_fbo fb = { (int)fbo, s->vw, s->vh, 0 };
    int flip = 0, block = 0;
    mpv_render_param rp[] = { { RP_FBO, &fb }, { RP_FLIP, &flip }, { RP_BLOCK, &block }, { 0, NULL } };
    M.render_context_render(p->rc, rp);
    attach(fbo, 0);
    s->drawn = fence_here();
    gl_flush();
}

static void take_undrawn(Player *p)
{
    int skip = 1, block = 0;
    mpv_render_param rp[] = { { RP_SKIP, &skip }, { RP_BLOCK, &block }, { 0, NULL } };
    M.render_context_render(p->rc, rp);
}

/* The texture for the next picture, of the size in use now: the free one that was drawn longest ago, else the one the
 * main thread has not shown yet */
static Shot *shot_to_draw(Player *p)
{
    Shot *unused = NULL, *unseen = NULL;
    for (int i = 0; i < SHOTS; i++) {
        Shot *s = &p->shot[i];
        if (!s->tex || s->tw != p->tex_w || s->th != p->tex_h) continue;
        if (s->mark == SHOT_FREE && (!unused || s->serial < unused->serial)) unused = s;
        if (s->mark == SHOT_READY) unseen = s;
    }
    return unused ? unused : unseen;
}

/* One wake-up of p. gl_m is held on the way in and out, not while drawing. */
static void one_picture(Player *p)
{
    p->kick = 0;
    SDL_UnlockMutex(gl_m);
    int fresh = (int)(M.render_context_update(p->rc) & 1);
    SDL_LockMutex(gl_m);
    Shot *unseen = marked(p, SHOT_READY);
    int redraw = p->redraw, w = p->want_w;
    int early = !redraw && !p->every && unseen && unseen->serial > p->mark;
    p->redraw = 0;
    if (early && fresh) p->again = 1;            /* front() asks for it */
    Shot *s = w > 0 && !early ? shot_to_draw(p) : NULL;      /* none (a new window size): fit() asks again */
    Uint32 t = SDL_GetTicks();
    int first = p->pic <= p->mark;   /* of what plays now: at once */
    PicPlan plan = mpvw_pic_plan(fresh, redraw, s != NULL, !first && ui_first && p->rest, t - p->drawn_at,
                                 first ? 0 : p->every);
    if (plan == PIC_NONE) return;
    if (fresh) { p->taken++; p->n_new++; }
    if (plan == PIC_DRAW) {
        s->mark = SHOT_DRAWING;
        s->vw = w;
        s->vh = p->want_h;
        s->serial = p->taken;
        s->t0 = p->drawn_at = t;
    } else {
        p->n_left++;
        if (!w) p->pic = p->taken;
    }
    p->rest = 0;
    SDL_UnlockMutex(gl_m);
    if (plan == PIC_DRAW) draw_picture(p, s);
    else take_undrawn(p);
    M.render_context_report_swap(p->rc);         /* mpv goes on with the next frame while the card draws this one */
    if (plan == PIC_DRAW) app_post(on_picture, p);
    SDL_LockMutex(gl_m);
    if (plan != PIC_DRAW) return;
    p->n_drawn++;
    p->pic = s->serial;
    unseen = marked(p, SHOT_READY);
    if (unseen) unseen->mark = SHOT_FREE;        /* another size, or the warm neighbour's */
    s->mark = SHOT_READY;
}

/* Waits up to 2 ms for the picture that is on the card longest and notes how long it took; 0 = there is none */
static int look_after(void)
{
    static int slow = -1;            /* tests: SHRUG_VIDEO_SLOW=<ms> stands for a graphics card under load */
    if (slow < 0) { const char *e = getenv("SHRUG_VIDEO_SLOW"); slow = e ? atoi(e) : 0; }
    Player *p = NULL;
    Shot *s = NULL;
    for (int i = 0; i < 2 * SHOTS; i++) {
        Shot *q = &P[i / SHOTS].shot[i % SHOTS];
        if (q->drawn && (!s || (Sint32)(q->t0 - s->t0) < 0)) { s = q; p = &P[i / SHOTS]; }
    }
    if (!s) return 0;
    SDL_UnlockMutex(gl_m);           /* only this thread drops the fence */
    int over = fence_wait(s->drawn, 0, 2000000u) != 0x911B /* GL_TIMEOUT_EXPIRED */;
    if (over && SDL_GetTicks() - s->t0 < (Uint32)slow) { SDL_Delay(1); over = 0; }
    SDL_LockMutex(gl_m);
    if (!over) return 1;
    fence_drop(s->drawn);
    s->drawn = NULL;
    p->last_ms = SDL_GetTicks() - s->t0;
    p->rest = p->last_ms > slow_ms;
    if (p->last_ms > p->slowest) p->slowest = p->last_ms;
    if (s->mark == SHOT_READY) {     /* the UI left it until now */
        SDL_UnlockMutex(gl_m);
        app_post(on_picture, p);
        SDL_LockMutex(gl_m);
    }
    return 1;
}

static void *gl_proc(void *ud, const char *name) { (void)ud; return SDL_GL_GetProcAddress(name); }

/* Opens or closes p's render context; gl_m as above */
static void picture_job(Player *p)
{
    int job = p->job, e = 0;
    mpv_render_context *rc = p->rc;
    SDL_UnlockMutex(gl_m);
    if (job == JOB_OPEN) {
        mpv_gl_init gi = { gl_proc, NULL, NULL };
        mpv_render_param rp[] = { { RP_API, (void *)"opengl" }, { RP_GL_INIT, &gi }, { 0, NULL } };
        rc = NULL;
        e = M.render_context_create(&rc, p->h, rp);
        if (e >= 0) M.render_context_set_update_callback(rc, kick, p);
    } else if (rc) {
        M.render_context_set_update_callback(rc, NULL, NULL);
        M.render_context_free(rc);
        rc = NULL;
    }
    SDL_LockMutex(gl_m);
    p->rc = rc;
    p->job = JOB_NONE;
    p->job_err = e;
    SDL_CondBroadcast(gl_c);
}

static int picture_loop(void *ud)
{
    (void)ud;
    int ok = winapp_gl_use(gl_surface, gl_mpv), turn = 0;
    if (!ok) fprintf(stderr, "media (win): the picture thread cannot use its GL context\n");
    SDL_LockMutex(gl_m);
    for (;;) {
        Player *p = NULL;
        for (int i = 0; i < 2 && !p; i++) {
            Player *q = &P[(turn + i) & 1];
            if (q->job != JOB_NONE || (q->rc && (q->kick || q->redraw))) p = q;
        }
        if (!p) {
            if (gl_quit) break;
            if (!look_after()) SDL_CondWait(gl_c, gl_m);
            continue;
        }
        turn = (int)(p - P) + 1;     /* the other one first next time */
        if (p->job == JOB_NONE) one_picture(p);
        else if (ok) picture_job(p);
        else {
            p->job = JOB_NONE;
            p->job_err = -20;        /* MPV_ERROR_GENERIC */
            SDL_CondBroadcast(gl_c);
        }
    }
    SDL_UnlockMutex(gl_m);
    if (ok) winapp_gl_use(gl_surface, NULL);
    return 0;
}

/* ---- the main thread's side of it ---- */

/* Has p's render context opened or closed and waits for it (a few ms, once per player) */
static int ask_picture_thread(Player *p, int job)
{
    SDL_LockMutex(gl_m);
    p->job = job;
    SDL_CondBroadcast(gl_c);
    while (p->job != JOB_NONE) SDL_CondWait(gl_c, gl_m);
    int e = p->job_err;
    SDL_UnlockMutex(gl_m);
    return e;
}

static SDL_Texture *new_texture(int tw, int th, unsigned *name)
{
    SDL_Texture *tex = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, tw, th);
    int id = 0;
    if (tex && !SDL_GL_BindTexture(tex, NULL, NULL)) {
        get_int(0x8069 /* GL_TEXTURE_BINDING_2D */, &id);
        SDL_GL_UnbindTexture(tex);
    }
    if (!id) {
        fprintf(stderr, "media (win): no video texture %dx%d: %s\n", tw, th, SDL_GetError());
        if (tex) SDL_DestroyTexture(tex);
        return NULL;
    }
    SDL_SetTextureBlendMode(tex, under);
    *name = (unsigned)id;
    return tex;
}

/* p's textures get this size (0 = away with them); only the main thread may make them (SDL). One in use keeps its size
 * until it is free again. 1 = there is a new one. */
static int fit(Player *p, int tw, int th)
{
    int made = 0;
    for (int i = 0; i < SHOTS; i++) {
        Shot *s = &p->shot[i];
        if (s->tw == tw && s->th == th) continue;        /* only this thread writes them */
        SDL_LockMutex(gl_m);
        int mine = s->mark == SHOT_FREE;
        if (mine) s->mark = SHOT_MAKING;
        SDL_UnlockMutex(gl_m);
        if (!mine) continue;
        if (s->used) fence_drop(s->used);
        if (s->tex) SDL_DestroyTexture(s->tex);
        s->used = NULL;
        s->tex = tw > 0 ? new_texture(tw, th, &s->id) : NULL;
        s->tw = tw;
        s->th = th;
        made += s->tex != NULL;
        if (s->tex) gl_flush();      /* the other context knows it from here on */
        SDL_LockMutex(gl_m);
        s->mark = SHOT_FREE;
        SDL_UnlockMutex(gl_m);
    }
    return made > 0;
}

/* The size p's picture takes on the screen in pixels, and the output's; 0 = none */
static int picture_size(const Player *p, int *w, int *h, int *ow, int *oh)
{
    float sx, sy;
    if (SDL_GetRendererOutputSize(R, ow, oh)) return 0;
    SDL_RenderGetScale(R, &sx, &sy);
    *w = (int)(p->win.w * sx + 0.5f);
    *h = (int)(p->win.h * sy + 0.5f);
    /* A window larger than the texture (the hero's and the channel page's 16:9 preview is wider than the frame is
     * high, part of it lies off screen) shrinks with its aspect kept: clamping w and h on their own gave mpv a flatter
     * box, it letterboxed into it and the stretched copy showed a dark strip at both sides (~45 px at 2400x1300 and
     * 80 %). Within the output nothing changes (the TV frame's 1920x1080 hero fits exactly). */
    if (*w > *ow || *h > *oh) {
        float f = (float)*ow / (float)*w, fh = (float)*oh / (float)*h;
        if (fh < f) f = fh;
        *w = (int)(*w * f + 0.5f);
        *h = (int)(*h * f + 0.5f);
        if (*w > *ow) *w = *ow;
        if (*h > *oh) *h = *oh;
    }
    return *w >= 2 && *h >= 2;
}

/* What p's pictures should be from now on: the size of its window, at most one in `every` ms; unseen: none drawn. A
 * change draws the current one again. The textures have the output's size and mpv draws into a part of them, so a window
 * that moves and shrinks (the mini player) needs no new ones. */
static void want(Player *p, int seen, Uint32 every)
{
    int w = 0, h = 0, tw = p->tex_w, th = p->tex_h, made = 0;
    if (seen && !picture_size(p, &w, &h, &tw, &th)) w = h = 0;
    if (w > 0) made = fit(p, tw, th);
    if (!made && w == p->want_w && h == p->want_h && every == p->every) return;
    if (made) LOGAD(LA_MEDIA, "win: video textures %dx%d for player %d", tw, th, (int)(p - P) + 1);
    if (w != p->want_w || h != p->want_h)
        LOGAD(LA_MEDIA, "win: player %d draws %dx%d (video %ldx%ld)", (int)(p - P) + 1, w, h, (long)p->w, (long)p->hgt);
    SDL_LockMutex(gl_m);
    p->want_w = w;
    p->want_h = h;
    p->tex_w = tw;
    p->tex_h = th;
    p->every = every;
    if (w > 0) p->redraw = 1;
    SDL_CondBroadcast(gl_c);
    SDL_UnlockMutex(gl_m);
}

/* The newest picture of what plays, NULL = none yet */
static Shot *front(Player *p)
{
    SDL_LockMutex(gl_m);
    Shot *old = marked(p, SHOT_FRONT), *ready = marked(p, SHOT_READY);
    ui_first = app_now() - keys_last_interaction() < UI_FIRST_MS;
    if (ready && ready->drawn && ui_first && p->last_ms > slow_ms && old && old->serial > p->mark)
        ready = NULL;                /* look_after() tells when it is done */
    if (ready) {
        ready->mark = SHOT_FRONT;
        after(ready->drawn);
        if (p->again) {
            p->again = 0;
            p->redraw = 1;
            SDL_CondBroadcast(gl_c);
        }
    }
    SDL_UnlockMutex(gl_m);
    if (ready && old) {              /* its last draw was in an earlier frame, the driver has it already */
        old->used = fence_here();
        SDL_LockMutex(gl_m);
        old->mark = SHOT_FREE;
        SDL_UnlockMutex(gl_m);
    }
    Shot *s = ready ? ready : old;
    if (!s || s->serial <= p->mark) return NULL;
    if (ready) p->frames++;
    return s;
}

/* A stopped player gives its textures back (three times the output's size), at the next loop step after TRIM_MS */
static void trim(Player *p)
{
    if (!p->idle_at || SDL_GetTicks() - p->idle_at < TRIM_MS) return;
    want(p, 0, 0);
    int busy = 0;
    SDL_LockMutex(gl_m);
    for (int i = 0; i < SHOTS; i++) {
        if (p->shot[i].mark == SHOT_DRAWING) busy = 1;
        else p->shot[i].mark = SHOT_FREE;
    }
    SDL_UnlockMutex(gl_m);
    fit(p, 0, 0);
    if (!busy) p->idle_at = 0;
}

/* ---- one player ---- */

static void set(Player *p, const char *k, const char *v) { if (p->h) M.set_property_string(p->h, k, v); }

static void set_f(Player *p, const char *k, double v)
{
    char b[40];
    snprintf(b, sizeof b, "%.3f", v);
    set(p, k, b);
}

/* mpv's default accepts every certificate: whoever sits in the network path could feed the decoder pictures of his own
 * and read the signed addresses. With both options FFmpeg checks the chain against the app's CA
 * bundle and the host name, for a file, a playlist and each segment of it. 0 = not set, and then nothing plays. */
const char *net_ca_path(void);       /* net.c, not in net.h (as in sevenws.c) */

static int check_certificates(Player *p, mpv_handle *h)
{
    const char *const opt[][2] = { { "tls-ca-file", net_ca_path() }, { "tls-verify", "yes" } };
    if (!opt[0][1][0]) { snprintf(p->err, sizeof p->err, "no CA bundle, certificates cannot be checked"); return 0; }
    for (size_t i = 0; i < sizeof opt / sizeof *opt; i++) {
        int e = M.set_option_string(h, opt[i][0], opt[i][1]);
        if (e < 0) { snprintf(p->err, sizeof p->err, "mpv option %s: %s", opt[i][0], M.error_string(e)); return 0; }
    }
    return 1;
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
        { "sub-auto", "no" }, { "sid", "no" }, { "sub-visibility", "no" }, { "video-timing-offset", "0" },
        { "curl-enabled", "no" },    /* FFmpeg fetches, not the curl linked into mpv since 0.42 */
    };
    for (size_t i = 0; i < sizeof opt / sizeof *opt; i++) {
        int e = M.set_option_string(h, opt[i][0], opt[i][1]);
        if (e < 0) fprintf(stderr, "media (win): option %s: %s\n", opt[i][0], M.error_string(e));
    }
    if (!check_certificates(p, h)) {
        fprintf(stderr, "media (win): no player: %s\n", p->err);
        M.terminate_destroy(h);
        return 0;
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
        { P_TRACKS, "track-list", F_STRING }, { P_SUBTEXT, "sub-text", F_STRING },
    };
    for (size_t i = 0; i < sizeof prop / sizeof *prop; i++)
        M.observe_property(h, (uint64_t)prop[i].id, prop[i].name, prop[i].fmt);

    p->h = h;
    e = ask_picture_thread(p, JOB_OPEN);
    if (e < 0) {
        snprintf(p->err, sizeof p->err, "mpv render: %s", M.error_string(e));
        p->h = NULL;
        M.terminate_destroy(h);
        return 0;
    }
    M.set_wakeup_callback(h, wake, p);
    if (p == PM) {                   /* set before the first stream */
        set_f(p, "volume", volume);
        set(p, "mute", muted ? "yes" : "no");
    }
    return 1;
}

/* mpv's frames so far were of something else; started = 0: the next ones too */
static void set_mark(Player *p, int started)
{
    SDL_LockMutex(gl_m);
    p->mark = started ? p->taken : ~0u;
    SDL_UnlockMutex(gl_m);
}

static void forget(Player *p)
{
    p->restarted = p->has_frame = p->stalled = 0;
    p->pos = p->dur = p->buf = -1;
    p->w = p->hgt = p->drops = p->vdrops = p->bitrate = 0;
    p->fps = 0;
    p->seekable = 0;
    p->frames = 0;
    set_mark(p, 0);                  /* until EV_START_FILE nothing that comes belongs to it */
    p->upd_at = 0;
    p->err[0] = 0;
    p->cc = 0;
    p->cc_sid = -1;                  /* mpv keeps "sid" from file to file */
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
    p->idle_at = 0;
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
    p->idle_at = SDL_GetTicks() | 1;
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
    case P_TRACKS: p->cc = captions_mpv_track(q->format == F_STRING && q->data ? *(char **)q->data : NULL); break;
    case P_SUBTEXT:
        if (p == PM && p->cc) captions_say(q->format == F_STRING && q->data ? *(char **)q->data : "");
        break;
    default: break;
    }
}

/* The captions of the main video: mpv makes their track once the first ones came; decoded only
 * while they are on, never drawn by mpv (sub-visibility no), the player draws the text */
static void captions_pump(Player *p)
{
    int want_cc = p == PM && p->cc && captions_on() ? p->cc : 0;
    if (p == PM) captions_found(p->cc && p->state != MEDIA_IDLE);
    if (want_cc == p->cc_sid) return;
    p->cc_sid = want_cc;
    char id[16];
    snprintf(id, sizeof id, "%d", want_cc);
    set(p, "sid", want_cc ? id : "no");
}

static unsigned refresh_slow_ms(void)
{
    SDL_DisplayMode m;
    int d = SDL_GetWindowDisplayIndex(window);
    return mpvw_pic_slow_ms(d >= 0 && !SDL_GetCurrentDisplayMode(d, &m) ? m.refresh_rate : 60);
}

/* Every 10 s while it plays: pictures drawn against time played, so a picture that stands while the sound runs
 * shows in the log (2026-12-20 the picture stood, sound and chat ran on, nothing said so). */
static void health(Player *p)
{
    Uint32 now = SDL_GetTicks();
    if (p->state != MEDIA_PLAYING || p->paused || !p->restarted || p->novideo) { p->rep_at = 0; return; }
    if (!p->rep_at) { p->rep_at = now; p->rep_frames = p->frames; p->rep_pos = p->pos; p->rep_ui = app_perf()->frames; return; }
    if (now - p->rep_at < 10000) return;
    Uint32 n = p->frames - p->rep_frames;
    long played = p->pos - p->rep_pos;
    unsigned slow = refresh_slow_ms();
    SDL_LockMutex(gl_m);
    unsigned fresh = p->n_new, drawn = p->n_drawn, left = p->n_left, longest = (unsigned)p->slowest;
    p->n_new = p->n_drawn = p->n_left = 0;
    p->slowest = 0;
    slow_ms = slow;
    SDL_UnlockMutex(gl_m);
    Uint64 ui = app_perf()->frames;
    fprintf(stderr, "media (win) %d: %u pictures shown in %u ms, %ld ms played, buffer %ld ms, drops %ld/%ld, wakes %d, "
            "UI frames %u; mpv: %u frames, %u drawn, longest %u ms, %u left out, hwdec %s%s\n",
            (int)(p - P), (unsigned)n, (unsigned)(now - p->rep_at), played, p->buf, p->drops, p->vdrops,
            SDL_AtomicSet(&p->wakes, 0), (unsigned)(ui - p->rep_ui), fresh, drawn, longest, left,
            p->hwdec[0] ? p->hwdec : "none", played > 3000 && fresh < 5 ? ", PICTURE STANDS" : "");
    fprintf(stderr, "media (win) %d: picture %dx%d of tex %dx%d at %.0f,%.0f %.0fx%.0f, frame %d\n", (int)(p - P),
            p->want_w, p->want_h, p->tex_w, p->tex_h, p->win.x, p->win.y, p->win.w, p->win.h, p->has_frame);
    p->rep_at = now;
    p->rep_frames = p->frames;
    p->rep_pos = p->pos;
    p->rep_ui = ui;
}

static int window_hidden(void) { return winapp_unseen(window); }

/* The way back if the picture stands anyway while the sound runs and the window shows it: mpv opens the video
 * track again ("video-reload"), at most every 10 s. */
static void unstick(Player *p)
{
    Uint32 now = SDL_GetTicks();
    if (!p->upd_at) return;
    if (p->state != MEDIA_PLAYING || p->paused || !p->restarted || p->novideo || window_hidden()) {
        p->upd_at = now;             /* a jump while paused or loading is no time played */
        p->upd_pos = p->pos;
        return;
    }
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

/* When mpv's last frame came (unstick), and the first picture of what plays now */
static void note_frames(Player *p)
{
    SDL_LockMutex(gl_m);
    unsigned n = p->taken, pic = p->pic, mark = p->mark;
    SDL_UnlockMutex(gl_m);
    if (n != p->upd_n) {
        p->upd_n = n;
        p->upd_at = SDL_GetTicks();
        p->upd_pos = p->pos;
    }
    if (p->has_frame || !p->restarted || pic <= mark) return;
    p->has_frame = 1;
    fprintf(stderr, "media (win)%s: first picture after %u ms\n", warm && p == PS ? " warm" : "",
            (unsigned)(SDL_GetTicks() - p->t0));
}

/* The server's certificate was refused. Nothing that follows helps: FFmpeg would skip a live stream segment by segment
 * until the stall watch gives up after 40 s, so before the first picture the load ends here. Later it stays the named
 * cause of whatever fails next. */
static void certificate_refused(Player *p)
{
    snprintf(p->cause, sizeof p->cause, "%s", CERT_CAUSE);
    if (p->state != MEDIA_LOADING || p->restarted) return;
    const char *cmd[] = { "stop", NULL };
    M.command_async(p->h, 0, cmd);
    p->state = MEDIA_ERROR;
    mpvw_error_text("loading failed", p->cause, p->err, sizeof p->err);
    fprintf(stderr, "media (win): %s\n", p->err);
}

static void pump(Player *p)
{
    if (!p->h) return;
    int state = p->state, picture = p->has_frame, events = 0;
    if (warm && p == PS) {
        if (window_hidden()) { warm_stop("window minimised"); return; }
        want(p, 1, WARM_EVERY_MS);
    } else if (p->state == MEDIA_IDLE) {
        trim(p);
    } else {
        if (window_hidden()) want(p, 0, 0);      /* in sight again: media_compose */
        unstick(p);
        health(p);
    }
    for (;;) {
        mpv_event *e = M.wait_event(p->h, 0);
        if (e->event_id == EV_NONE_) break;
        events++;
        if (e->event_id == EV_LOG) {
            mpv_event_log_message *m = e->data;
            if (strstr(m->text, "duplicated MOOV")) continue;     /* every fMP4 segment */
            fprintf(stderr, "mpv %s: %s", m->prefix, m->text);
            if (p->state == MEDIA_IDLE) continue;
            if (mpvw_cert_line(m->text)) certificate_refused(p);
            else if (mpvw_cause_line(m->text) && strcmp(p->cause, CERT_CAUSE))
                snprintf(p->cause, sizeof p->cause, "%s", m->text);
        } else if (e->event_id == EV_START_FILE) {
            if (p->state != MEDIA_IDLE) set_mark(p, 1);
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
    note_frames(p);
    captions_pump(p);
    if (warm && p == PS) return;
    /* the clock is drawn with every picture; without a video track only the events move it */
    if (p->state != state || p->has_frame != picture || (events && p->novideo)) app_dirty();
}

/* ---- picture ---- */

void media_compose(void)
{
    if (!gl_thread) return;
    /* the second video lies over the first: "behind" means drawn first; the warm neighbour is not shown */
    for (int i = 0; i < 2; i++) {
        Player *p = i ? PM : PS;
        if (!p->rc || p->state == MEDIA_IDLE || (warm && p == PS)) continue;
        want(p, 1, 0);
        Shot *t = front(p);
        if (!t || !p->has_frame) continue;
        SDL_Rect s = { 0, 0, t->vw, t->vh };
        SDL_FRect d = { p->win.x, p->win.y, p->win.w, p->win.h };
        SDL_RenderCopyF(R, t->tex, &s, &d);
        if (p == PM && taken_at) {
            fprintf(stderr, "media (win): taken-over picture on the screen %u ms after the zap\n",
                    (unsigned)(SDL_GetTicks() - taken_at));
            taken_at = 0;
        }
    }
}

/* ---- media.h ---- */

int media_init(const char *app_id)
{
    (void)app_id;
    mi = 0;
    warm = 0;
    gl_m = SDL_CreateMutex();
    gl_c = SDL_CreateCond();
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
const char *media_error(void) { return PM->err; }

void media_quit(void)
{
    load_lib();                      /* joins the thread */
    if (gl_thread) {
        for (int i = 0; i < 2; i++)
            if (P[i].rc) ask_picture_thread(&P[i], JOB_CLOSE);
        SDL_LockMutex(gl_m);
        gl_quit = 1;
        SDL_CondBroadcast(gl_c);
        SDL_UnlockMutex(gl_m);
        SDL_WaitThread(gl_thread, NULL);
        gl_thread = NULL;
    }
    for (int i = 0; i < 2; i++) {
        if (P[i].h) M.terminate_destroy(P[i].h);
        P[i].h = NULL;
        P[i].state = MEDIA_IDLE;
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
