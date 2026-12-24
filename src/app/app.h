/* CONTRACT v1 - owner: P00b (kernel, real in wave 0). Destination: src/app/app.h.
 * Main loop services: the frame scheduler (draw only when dirty or animating), timers, the cross-thread post/event
 * bus, lifecycle and perf counters. The loop itself is in app.c; main.c only calls app_run(). */
#ifndef SHRUG_APP_H
#define SHRUG_APP_H

#include "types.h"

int  app_run(int argc, char **argv);          /* main.c only */
void launch_early(const char *params);      /* services/launch.c: the token of a link's stream, before the window */
const char *app_launch_params(void);         /* v1 append (cr_P16.md 2): argv[1] of app_run (webOS launch
                                                parameters JSON), NULL when absent */
const char *app_data_dir(void);               /* ends with '/': prefs.json, stores, priv/ */
const char *app_asset_dir(void);              /* ends with '/': fonts, icons, emoji, companion */
const char *app_version(void);                /* "1.61.1" style, from appinfo.json at build time */
int  app_is_tv(void);                         /* 0 in the PC build */
void app_quit(void);

/* Frame time: sampled once per loop pass (clock.h); every animation reads this, so one frame sees one instant. */
Uint32 app_now(void);

/* ---- frames: the screen is drawn only when something asked for it (CPU rule, 109 % lesson) ---- */
void app_dirty(void);                         /* main thread: draw one frame soon */
void app_dirty_at(Uint32 when_ms);            /* main thread: draw at that app_now() time (clocks, HUD expiry) */
void app_redraw_at(Uint32 when_ms);           /* draw code: the same for what this frame shows (a minute that changes).
                                                 The next drawn frame forgets it, so whoever still draws asks again
                                                 and a page that is covered or left wakes nobody */
void app_animating(void);                     /* a value still moves: draw the next vsync frame too */

/* ---- timers (main thread; callbacks run on the main thread) ---- */
typedef int AppTimer;                         /* 0 = none */
AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud);
AppTimer app_every(Uint32 period_ms, void (*fn)(void *ud), void *ud);
/* Temporary (src/sys/tvdiag.c): after the start rotated the logs, delete the oldest files in
 * <home>/logs until they take at most 20 MB together. No-op in the PC build. */
void tvdiag_trim_logs(const char *home);
void app_timer_cancel(AppTimer t);

/* ---- cross-thread ---- */
/* Any thread: run fn(ud) on the main thread soon (wakes the loop). Ownership of ud stays with the caller's protocol. */
void app_post(void (*fn)(void *ud), void *ud);
/* Server threads (httpd, mqtt): run fn on the main thread and wait; 0 = ran, -1 = timed out (fn is then skipped).
 * timeout_ms is the wait for its start: once fn runs, the call waits for its end, ud stays the caller's until then.
 * Never from the main thread (returns -1 at once), and the main thread never joins a server thread without first
 * stopping it from accepting new calls (httpd_stop/mqtt stop wake pending callers with -1). */
int  app_call_sync(void (*fn)(void *ud), void *ud, Uint32 timeout_ms);
/* Event bus (events.h ids; package-private ids per the EV_USER rule there). Any thread. data belongs to the bus after the call and is freed with free_fn after all
 * listeners ran (free_fn NULL: not freed). Listeners run on the main thread, in registration order. */
void app_emit(int ev, int a, void *data, void (*free_fn)(void *));
typedef void (*AppListener)(int ev, int a, void *data, void *ud);
int  app_listen(int ev, AppListener fn, void *ud);    /* main thread; returns a handle > 0 */
void app_unlisten(int handle);

/* ---- lifecycle (webOS relaunch / visibility, SDL_APP_* events on the PC) ---- */
int    app_foreground(void);
void   app_restart_ui(void);                  /* language change (uncovered-5): drop every screen, open home again */

/* ---- threads ---- */
int  app_is_main_thread(void);
void app_thread_violation(const char *file, int line);   /* logs and aborts in the PC build */
#ifdef SHRUG_DESKTOP
#define ASSERT_MAIN() do { if (!app_is_main_thread()) app_thread_violation(__FILE__, __LINE__); } while (0)
#else
#define ASSERT_MAIN() do { } while (0)
#endif

/* ---- perf counters (PC and TV; testdrive asserts on them, the debug page shows them) ---- */
typedef struct {
    Uint64 loops, frames;                     /* loop passes, presented frames */
    Uint64 cover_frames;                      /* of those the ones that drew only a covering splash (nav_cover) */
    Uint64 text_renders, text_cache_hits;     /* text textures composed / served from cache */
    Uint64 glyph_renders;                     /* glyph bitmaps rasterised */
    Uint64 tex_creations, tex_uploads, tex_upload_bytes;   /* any SDL_CreateTexture / SDL_UpdateTexture */
    Uint64 draw_calls, target_switches;       /* SDL_RenderCopy/Geometry calls, SDL_SetRenderTarget calls */
    Uint64 img_decodes, net_requests;
    Uint32 last_frame_us, max_frame_us;       /* CPU time of the draw pass */
    Uint32 frame_draw_calls, frame_uploads, frame_target_switches;   /* of the last frame */
    size_t tex_bytes, text_bytes, img_bytes, layer_bytes, glyph_bytes;
    size_t rss_bytes;                         /* /proc/self/statm on the TV, working set on the PC */
} PerfStats;
const PerfStats *app_perf(void);
PerfStats *app_perf_mut(void);                /* foundation modules count into it (main thread only) */
/* Counters bumped off the main thread (img_decodes on the image thread, net_requests on any worker) go through this
 * atomic add instead of app_perf_mut(): */
void app_perf_add(Uint64 *counter, Uint64 n);

/* Memory budgets (bytes) the caches trim to at frame end; assumptions until measured on the C3 (P37). */
enum {
    BUDGET_IMG   = 48 << 20,
    BUDGET_TEXT  = 16 << 20,
    BUDGET_LAYER =  8 << 20,
    BUDGET_GLYPH =  4 << 20,
    BUDGET_EMOJI =  4 << 20,
    BUDGET_SHAPE =  4 << 20
};

#endif
