/*
 * The kernel loop (docs/arch/ARCHITECTURE.md 3): boot, the frame scheduler, timers, the cross-thread post/event bus,
 * lifecycle and the perf counters. The screen is drawn only when something asked for it (app_dirty, app_dirty_at,
 * app_animating, a screen's tick, a testdrive shot); while nothing moves the loop sleeps until the next deadline,
 * at most 1000 ms, so an idle screen costs 0 frames (the 109 % CPU lesson of 0.6.x, theme-G19).
 */
#include "app.h"
#include "accent.h"
#include "anim.h"
#include "clock.h"
#include "crash.h"
#include "events.h"
#include "focus.h"
#include "fsutil.h"
#include "gfx.h"
#include "heap.h"
#include "img.h"
#include "jobs.h"
#include "keyhints.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "membudget.h"
#include "minutelog.h"
#include "net.h"
#include "playstart.h"
#include "preview.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "store.h"
#include "text.h"
#include "toast.h"
#include "player.h"
#include "datamirror.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif
#ifdef SHRUG_WINDOWS
#include "media_windows.h"
#include "winapp.h"
#include "winmedia.h"
#endif

#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

#define APP_ID "com.shrug.shrugtv.webos"
#ifndef SHRUG_VERSION
#define SHRUG_VERSION "3.9.0"          /* the builds pass pkg/appinfo.json's version */
#endif
static SDL_Window *app_win;
#define MAX_SLEEP_MS 1000
#define MEDIA_POLL_MS 100   /* loop wake-up while a medium is open (Luna answers do not wake it) */
#define TIMERS 64
#define LISTENERS 128

static SDL_threadID main_tid;
static SDL_Renderer *renderer;
static Uint32 now_cached;
static int quitting, dirty, in_draw, anim_req, animating;
static Uint32 dirty_at;            /* 0 = none */
static Uint32 redraw_at;           /* the same for what the last frame drew (app_redraw_at) */
static Uint32 wake_event;          /* SDL user event type that only wakes the loop */
static int foreground = 1;
static Uint32 hidden_since;
#ifdef SHRUG_WINDOWS
/* Minimised: on a desktop that is a covered window, not the TV's background. The app stays in
 * the foreground (stream and sound go on, MQTT, companion and remote stay up); only nothing is drawn. */
static int win_hidden;
#endif

static PerfStats perf;
static SDL_SpinLock perf_lock;

/* ---- small helpers ---- */

static int due(Uint32 now, Uint32 t) { return (Sint32)(now - t) >= 0; }

static void wake(void)
{
    if (!wake_event || !SDL_WasInit(SDL_INIT_EVENTS)) return;
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = wake_event;
    SDL_PushEvent(&e);
}

/* ---- paths, version ---- */

const char *app_data_dir(void)
{
    static char dir[700];
    if (dir[0]) return dir;
#ifdef SHRUG_DESKTOP
    /* Test runs may use their own folder (cr_P00a.md 3), so they never touch the developer's sign-in */
    const char *env = getenv("SHRUG_DATA_DIR");
    if (env && *env) {
        size_t n = strlen(env);
        snprintf(dir, sizeof dir, "%s%s", env, env[n - 1] == '/' || env[n - 1] == '\\' ? "" : "/");
        return dir;
    }
#ifdef SHRUG_WINDOWS
    /* portable.txt beside shrugtv.exe: <exe folder>\data\ */
    const char *portable = winapp_portable_dir();
    if (portable) {
        snprintf(dir, sizeof dir, "%s", portable);
        return dir;
    }
    /* not the PC test build's folder: two programs on one sign-in would use up each other's refresh token */
    char *p = SDL_GetPrefPath("ShrugTV", "ShrugTV");
#else
    char *p = SDL_GetPrefPath("ShrugTV", "shrugtv-webos");
#endif
    snprintf(dir, sizeof dir, "%s", p ? p : "./");
    SDL_free(p);
#else
    /* In the TV's jail HOME is the app's own folder; SDL's pref path below it is not created there */
    snprintf(dir, sizeof dir, "%s/", getenv("HOME") ? getenv("HOME") : ".");
#endif
    return dir;
}

const char *app_asset_dir(void)
{
    static char dir[700];
    if (dir[0]) return dir;
#ifdef SHRUG_ANDROID
    /* SDL_RWFromFile takes a relative path from the APK, not from the folder android_main.c extracted the assets to
     * and runs in: an absolute path */
    char cwd[600];
    snprintf(dir, sizeof dir, "%s/assets/", getcwd(cwd, sizeof cwd) ? cwd : ".");
    return dir;
#endif
    char *base = SDL_GetBasePath();
    snprintf(dir, sizeof dir, "%sassets/", base ? base : "./");
    SDL_free(base);
    return dir;
}

const char *app_version(void) { return SHRUG_VERSION; }

int app_is_tv(void)
{
#ifdef SHRUG_DESKTOP
    return 0;
#else
    return 1;
#endif
}

void app_quit(void)
{
    quitting = 1;
    wake();
}

Uint32 app_now(void) { return now_cached ? now_cached : now_ms(); }

/* ---- frames ---- */

void app_dirty(void) { dirty = 1; }

void app_dirty_at(Uint32 when_ms)
{
    if (!dirty_at || (Sint32)(when_ms - dirty_at) < 0) dirty_at = when_ms ? when_ms : 1;
}

void app_redraw_at(Uint32 when_ms)
{
    if (!redraw_at || (Sint32)(when_ms - redraw_at) < 0) redraw_at = when_ms ? when_ms : 1;
}

void app_animating(void) { anim_req = 1; }

/* ---- timers ---- */

static struct { AppTimer id; Uint32 at, period; void (*fn)(void *); void *ud; } timers[TIMERS];
static AppTimer next_timer_id;

static AppTimer add_timer(Uint32 delay, Uint32 period, void (*fn)(void *), void *ud)
{
    ASSERT_MAIN();
    for (int i = 0; i < TIMERS; i++) {
        if (timers[i].id) continue;
        if (++next_timer_id <= 0) next_timer_id = 1;
        timers[i].id = next_timer_id;
        timers[i].at = app_now() + delay;
        timers[i].period = period;
        timers[i].fn = fn;
        timers[i].ud = ud;
        return timers[i].id;
    }
    fprintf(stderr, "app: no free timer\n");
    return 0;
}

AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud) { return add_timer(delay_ms, 0, fn, ud); }
AppTimer app_every(Uint32 period_ms, void (*fn)(void *ud), void *ud)
{
    return add_timer(period_ms, period_ms ? period_ms : 1, fn, ud);
}

void app_timer_cancel(AppTimer t)
{
    for (int i = 0; t && i < TIMERS; i++)
        if (timers[i].id == t) timers[i].id = 0;
}

static void run_timers(Uint32 now)
{
    for (int i = 0; i < TIMERS; i++) {
        if (!timers[i].id || !due(now, timers[i].at)) continue;
        AppTimer id = timers[i].id;
        void (*fn)(void *) = timers[i].fn;
        void *ud = timers[i].ud;
        if (timers[i].period) timers[i].at = now + timers[i].period;
        else timers[i].id = 0;
        fn(ud);
        (void)id;
    }
}

/* Milliseconds until the earliest timer, dirty_at or redraw_at, capped */
static Uint32 next_deadline(Uint32 now, Uint32 cap)
{
    Uint32 best = cap;
    for (int i = 0; i < TIMERS; i++) {
        if (!timers[i].id) continue;
        Sint32 d = (Sint32)(timers[i].at - now);
        if (d <= 0) return 0;
        if ((Uint32)d < best) best = (Uint32)d;
    }
    const Uint32 frames_at[2] = { dirty_at, redraw_at };
    for (int i = 0; i < 2; i++) {
        if (!frames_at[i]) continue;
        Sint32 d = (Sint32)(frames_at[i] - now);
        if (d <= 0) return 0;
        if ((Uint32)d < best) best = (Uint32)d;
    }
    return best;
}

/* ---- cross-thread: posts, sync calls, events ---- */

typedef struct Post {
    struct Post *next;
    void (*fn)(void *);
    void *ud;
    /* app_call_sync */
    SDL_sem *done;
    int abandoned, begun;
    /* app_emit */
    int ev, a;
    void *data;
    void (*free_fn)(void *);
    int is_event;
} Post;

static SDL_mutex *post_lock;
static Post *post_head, *post_tail;

static void enqueue(Post *p)
{
    SDL_LockMutex(post_lock);
    if (post_tail) post_tail->next = p;
    else post_head = p;
    post_tail = p;
    SDL_UnlockMutex(post_lock);
    wake();
}

void app_post(void (*fn)(void *ud), void *ud)
{
    Post *p = calloc(1, sizeof *p);
    if (!p) return;
    p->fn = fn;
    p->ud = ud;
    enqueue(p);
}

int app_call_sync(void (*fn)(void *ud), void *ud, Uint32 timeout_ms)
{
    if (app_is_main_thread() || !post_lock) return -1;
    Post *p = calloc(1, sizeof *p);
    if (!p) return -1;
    p->fn = fn;
    p->ud = ud;
    p->done = SDL_CreateSemaphore(0);
    if (!p->done) { free(p); return -1; }
    enqueue(p);
    int rc = SDL_SemWaitTimeout(p->done, timeout_ms);
    SDL_LockMutex(post_lock);
    int begun = p->begun;
    if (rc != 0 && !begun) p->abandoned = 1;   /* the main thread frees it and skips fn */
    SDL_UnlockMutex(post_lock);
    if (rc != 0 && !begun) return -1;
    if (rc != 0) SDL_SemWait(p->done);         /* fn is at work on ud: the caller may free it only after that */
    SDL_DestroySemaphore(p->done);
    free(p);
    return 0;
}

static struct { int handle, ev; AppListener fn; void *ud; } listeners[LISTENERS];
static int next_listener;

int app_listen(int ev, AppListener fn, void *ud)
{
    ASSERT_MAIN();
    for (int i = 0; i < LISTENERS; i++) {
        if (listeners[i].handle) continue;
        listeners[i].handle = ++next_listener;
        listeners[i].ev = ev;
        listeners[i].fn = fn;
        listeners[i].ud = ud;
        return listeners[i].handle;
    }
    return 0;
}

void app_unlisten(int handle)
{
    for (int i = 0; handle && i < LISTENERS; i++)
        if (listeners[i].handle == handle) listeners[i].handle = 0;
}

void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    Post *p = calloc(1, sizeof *p);
    if (!p) { if (free_fn) free_fn(data); return; }
    p->is_event = 1;
    p->ev = ev;
    p->a = a;
    p->data = data;
    p->free_fn = free_fn;
    enqueue(p);
}

/* Cold start stages in the log, from the start of app_run: "boot <ms> ms: <stage>" */
static Uint64 boot_t0;
static int boot_first_frame = 1, boot_home_ready = 1;

static void boot_mark(const char *stage)
{
    Uint64 d = SDL_GetPerformanceCounter() - boot_t0;
    fprintf(stderr, "boot %u ms: %s\n", (unsigned)(d * 1000 / SDL_GetPerformanceFrequency()), stage);
}

/* "Page ready" in the log: a screen that comes on top has its content once no JP_VISIBLE
 * job of its own (group = Screen.gen) is queued or running - jobs of other screens and reloads behind a shown list
 * (JP_BACKGROUND) do not count; before #521 every JP_VISIBLE job counted, so "page player ready" measured what home
 * still loaded - and is ready once no picture of the last drawn frame is loading either. Looked at after each frame
 * and in each idle pass: "page <name> content <ms> ms (jobs <max>)", then "page <name> ready <ms> ms (jobs <max>,
 * images <max>)", measured from enter (or from coming back on top); after PAGE_GIVE_UP_MS it logs what is still open
 * and stops watching. */
enum { PAGE_GIVE_UP_MS = 20000, PAGE_POLL_MS = 20 };
static struct {
    unsigned gen;
    int watching, content, back;
    Uint32 t0;
    Uint64 frame0;
    int max_jobs, max_imgs;
    const char *name;
} page;

/* Frames per page: when another screen comes on top, the one before gets
 * "frames <name>: <n>, draw avg/max <us>, present avg/max <us>, calls avg <n>". draw = CPU time of the draw pass,
 * present = SDL_RenderPresent (on the TV the GPU work and the wait for it land there). */
static struct { Uint32 n, draw_max, present_max, chained, late, heavy, texts; Uint64 draw_sum, present_sum, calls_sum; } fstat;

static void fstat_add(Uint32 draw_us, Uint32 present_us, Uint32 calls)
{
    fstat.n++;
    fstat.draw_sum += draw_us;
    fstat.present_sum += present_us;
    fstat.calls_sum += calls;
    if (draw_us > fstat.draw_max) fstat.draw_max = draw_us;
    if (present_us > fstat.present_max) fstat.present_max = present_us;
}

/* A late frame: drawn right after the one before (gap under 4 ms: an animation or a scroll) and shown more than SLOW_US
 * after it, so at least one vsync was missed. Logs "slow frame <page>: work <ms> ms (draw <us>, present <us>), gap <ms>
 * ms, uploads <n> (<KB>), textures <n>, texts <n>, glyphs <n>, decodes <n>, calls <n>": work is the time from the start
 * of the draw to the picture on screen, gap the pause before it, in which nothing had to be drawn.
 * The first SLOW_LINES a minute and page and every clearly worse one get such a line, "slow frames: <n> in 60 s, worst
 * <ms> ms in <page> (<page> <n>, ...)" counts them all. When the page goes, "frames <page>: <late> late of <n> in a
 * row, <heavy> heavy of <m> after a pause"; heavy = the first frame after a pause (a key press) with draw + present over
 * SLOW_US; texts = text textures composed inside draw passes (a warm pass composes them after the frame instead)
 *. Which of draw and present is long says little on the TV: the wait for the free buffer
 * lands in the first render target switch or in present. */
enum { SLOW_US = 22000, SLOW_LINES = 6 };
static MinuteLog slow_min = { .what = "slow frames", .lines = SLOW_LINES };

static void fstat_flush(const char *name)
{
    if (fstat.n)
        fprintf(stderr, "frames %s: %u, draw avg %u max %u us, present avg %u max %u us, calls avg %u\n", name ? name : "?",
                (unsigned)fstat.n, (unsigned)(fstat.draw_sum / fstat.n), (unsigned)fstat.draw_max,
                (unsigned)(fstat.present_sum / fstat.n), (unsigned)fstat.present_max, (unsigned)(fstat.calls_sum / fstat.n));
    if (fstat.n)
        fprintf(stderr, "frames %s: %u late of %u in a row, %u heavy of %u after a pause, %u texts composed while drawing\n",
                name ? name : "?", (unsigned)fstat.late, (unsigned)fstat.chained, (unsigned)fstat.heavy,
                (unsigned)(fstat.n - fstat.chained), (unsigned)fstat.texts);
    memset(&fstat, 0, sizeof fstat);
}

/* Nobody sees the app: another one is in front (TV, Android) or the window is minimised (Windows). Then nothing is
 * drawn, whatever asks for it (a waiting ring turned behind another app at 95-100 % of a core). */
static int out_of_sight(void)
{
#ifdef SHRUG_WINDOWS
    if (win_hidden) return 1;
#endif
    return !foreground;
}

/* In sight again: the page on top is watched like a new one, from here. "back in front: first frame after <ms> ms" and
 * "page <name> back ready <ms> ms" say how long the return took - it has to stay quick, however much memory the
 * background gave back. */
static Uint64 back_t0;

static void page_again(Uint32 now)
{
    back_t0 = SDL_GetPerformanceCounter();
    if (!page.gen) return;
    page.watching = page.back = 1;
    page.content = 0;
    page.t0 = now;
    page.frame0 = perf.frames;
    page.max_jobs = page.max_imgs = 0;
}

static void page_watch(Uint32 now, int drawn)
{
    Screen *top = nav_top();
    if (!top || out_of_sight()) return;
    if (top->gen != page.gen) {
        if (page.gen) fstat_flush(page.name);
        int fresh = (Uint32)(now - top->entered_at) < 200;
        page.gen = top->gen;
        page.watching = 1;
        page.content = page.back = 0;
        page.t0 = fresh ? top->entered_at : now;
        /* called right after a frame: that frame already showed the new screen and asked for its pictures */
        page.frame0 = drawn ? perf.frames - 1 : perf.frames;
        page.max_jobs = page.max_imgs = 0;
        page.name = top->def && top->def->name ? top->def->name : "?";
    }
    if (!page.watching || perf.frames <= page.frame0) return;
    int jobs = jobs_group_pending(top->gen, JP_VISIBLE);
    int imgs = img_waiting();
    if (jobs > page.max_jobs) page.max_jobs = jobs;
    if (imgs > page.max_imgs) page.max_imgs = imgs;
    Uint32 ms = now - page.t0;
    if (!jobs && !page.content) {
        fprintf(stderr, "page %s %scontent %u ms (jobs %d)\n", page.name, page.back ? "back " : "", (unsigned)ms,
                page.max_jobs);
        page.content = 1;
    }
    if (!jobs && !imgs) {
        fprintf(stderr, "page %s %sready %u ms (jobs %d, images %d)\n", page.name, page.back ? "back " : "", (unsigned)ms,
                page.max_jobs, page.max_imgs);
#ifdef SHRUG_DESKTOP
        if (page.back) td_metric("back_ready_ms", ms);
#endif
        page.watching = 0;
    } else if (ms >= PAGE_GIVE_UP_MS) {
        fprintf(stderr, "page %s not ready after %u ms (jobs %d, images %d open)\n", page.name, (unsigned)ms, jobs, imgs);
        page.watching = 0;
    }
}

static void run_posts(void)
{
    /* Only what was queued before this pass: a post that posts again runs in the next pass */
    SDL_LockMutex(post_lock);
    Post *p = post_head;
    post_head = post_tail = NULL;
    SDL_UnlockMutex(post_lock);
    while (p) {
        Post *next = p->next;
        if (p->is_event) {
            if (p->ev == EV_HOME_READY && boot_home_ready) { boot_home_ready = 0; boot_mark("home ready"); }
            for (int i = 0; i < LISTENERS; i++)
                if (listeners[i].handle && listeners[i].ev == p->ev) listeners[i].fn(p->ev, p->a, p->data, listeners[i].ud);
            nav_broadcast(p->ev, p->a, p->data);
            if (p->free_fn) p->free_fn(p->data);
            free(p);
        } else if (p->done) {
            SDL_LockMutex(post_lock);
            int skip = p->abandoned;
            p->begun = !skip;
            SDL_UnlockMutex(post_lock);
            if (skip) {
                SDL_DestroySemaphore(p->done);
                free(p);
            } else {
                p->fn(p->ud);
                SDL_SemPost(p->done);   /* the caller frees it, however long fn took */
            }
        } else {
            if (p->fn) p->fn(p->ud);
            free(p);
        }
        p = next;
    }
}

#ifdef SHRUG_DESKTOP
/* testdrive call_sync: fn outlasts the caller's timeout; the caller must get 0 and finished data (until 2026-12-24 it
 * got -1 and freed what fn still wrote to). And one that never starts in time is skipped. */
static struct { int started, finished, rc, seen; } cs_test;
static void cs_slow(void *ud) { (void)ud; cs_test.started++; SDL_Delay(120); cs_test.finished++; }

static int cs_caller(void *late)
{
    cs_test.rc = app_call_sync(cs_slow, NULL, late ? 10 : 60);
    cs_test.seen = cs_test.finished;
    return 0;
}

REGISTER_TD("call_sync", td_call_sync);
int td_call_sync(const char *td_args_)
{
    (void)td_args_;
    memset(&cs_test, 0, sizeof cs_test);
    SDL_Thread *t = SDL_CreateThread(cs_caller, "call_sync", NULL);
    if (!t) return 1;
    for (int i = 0; i < 50 && !cs_test.started; i++) { SDL_Delay(1); run_posts(); }
    SDL_WaitThread(t, NULL);
    int slow = cs_test.rc == 0 && cs_test.seen == 1;
    memset(&cs_test, 0, sizeof cs_test);
    t = SDL_CreateThread(cs_caller, "call_sync", &cs_test);
    if (!t) return 1;
    SDL_WaitThread(t, NULL);
    run_posts();
    int skipped = cs_test.rc == -1 && !cs_test.started;
    fprintf(stderr, "call_sync: slow %s, skipped %s\n", slow ? "ok" : "WRONG", skipped ? "ok" : "WRONG");
    return slow && skipped ? 0 : 1;
}
#endif

/* ---- lifecycle ---- */

int    app_foreground(void) { return foreground; }

static void set_foreground(int on)
{
    if (on == foreground) return;
    foreground = on;
    hidden_since = on ? 0 : app_now();
    if (!on) keys_reset_all();   /* a release in the background never arrives */
    else page_again(app_now());
    membudget_foreground(on);
    app_emit(EV_FOREGROUND, on, NULL, NULL);
    app_dirty();
}

#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
/* Only the app in front gets keys. On the TV every return brought the window's "shown" so far (9 of 9 in the logs of
 * 2026-12-13 to 2026-12-21); should it ever be missing, a key press ends the blindness instead of leaving a dead
 * picture. Not right after hiding: the Home key that did it is still on its way then. */
static void key_means_front(const SDL_Event *e)
{
    if (foreground || e->key.repeat || app_now() - hidden_since < 1500) return;
    fprintf(stderr, "lifecycle: a key while hidden, the app is in front\n");
    set_foreground(1);
}
#endif

void app_restart_ui(void)
{
    ASSERT_MAIN();
    while (nav_depth() > 0) nav_pop();
    nav_go(NAV_HOME, NULL);
}

/* ---- threads ---- */

int app_is_main_thread(void) { return main_tid && SDL_ThreadID() == main_tid; }

void app_thread_violation(const char *file, int line)
{
    fprintf(stderr, "app: main-thread-only call from another thread at %s:%d\n", file, line);
    fflush(stderr);
#if defined(SHRUG_DESKTOP) && !defined(SHRUG_WINDOWS)
    abort();
#endif
}

/* ---- perf ---- */

/* Resident memory for the stats overlay and the debug page; was never filled, so they showed 0 MB */
static void sample_rss(void)
{
    static Uint32 at;
    Uint32 now = SDL_GetTicks();
    if (at && now - at < 1000) return;
    at = now;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) perf.rss_bytes = pmc.WorkingSetSize;
#else
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return;
    unsigned long size = 0, resident = 0;
    if (fscanf(f, "%lu %lu", &size, &resident) == 2) perf.rss_bytes = (size_t)resident * (size_t)sysconf(_SC_PAGESIZE);
    fclose(f);
#endif
}

const PerfStats *app_perf(void)
{
    sample_rss();
    return &perf;
}
PerfStats *app_perf_mut(void) { return &perf; }

void app_perf_add(Uint64 *counter, Uint64 n)
{
    SDL_AtomicLock(&perf_lock);
    *counter += n;
    SDL_AtomicUnlock(&perf_lock);
}

/* ---- the loop ---- */

/* A hang outside the draw pass: "slow frame" only sees draw and present, so a step of the loop
 * that blocks the main thread (a pump, a timer, a post) was invisible - the splash then closes late without a trace.
 * "stall <step>: <ms> ms at boot <ms> ms" for the first STALL_LINES a minute and step and every clearly worse one;
 * "stalls: <n> in 60 s, worst <ms> ms in <step> (<step> <n>, ...)" counts them all. */
enum { STALL_MS = 50, STALL_LINES = 6 };
static MinuteLog stall_min = { .what = "stalls", .lines = STALL_LINES };

static void stall_check(Uint64 *t, const char *step)
{
    Uint64 now = SDL_GetPerformanceCounter(), fq = SDL_GetPerformanceFrequency();
    Uint32 ms = (Uint32)((now - *t) * 1000 / fq);
    if (ms >= STALL_MS && minutelog_add(&stall_min, now_ms(), step, ms))
        fprintf(stderr, "stall %s: %u ms at boot %u ms\n", step, (unsigned)ms, (unsigned)((now - boot_t0) * 1000 / fq));
    *t = now;
}

static void minutes_look(Uint32 now, int quit)
{
    char line[400];
    if (minutelog_sum(&slow_min, now, quit, line, sizeof line)) fprintf(stderr, "%s\n", line);
    if (minutelog_sum(&stall_min, now, quit, line, sizeof line)) fprintf(stderr, "%s\n", line);
}

#ifdef SHRUG_WINDOWS
/* The player's screen is on top: a video, not a page with a preview or the mini player */
static int video_on_top(void)
{
    Screen *t = nav_top();
    return t && t->def && (t->def->flags & SCR_VIDEO);
}

/* A double click on the picture in the player, beside its buttons: full screen on or off.
 * The first click went on as OK (the bar), the second one goes nowhere else. */
static int double_click_video(const SDL_Event *e)
{
    if (e->button.button != SDL_BUTTON_LEFT || e->button.clicks != 2 || e->button.which == SDL_TOUCH_MOUSEID) return 0;
    return video_on_top() && !focus_hit_at((float)e->button.x, (float)e->button.y, NULL, NULL);
}
#endif

/* ---- the diagnostic log ----
 * The setting "Detailed log" switches every area to debug; SHRUG_LOG goes on top ("trace", "media=trace,net=debug",
 * log.h log_configure). While an area is at debug: memory once a minute (mem), the media state and picture of both
 * players on change (media), every window event (window). Off, none of this runs: one byte compare per loop pass. */
static AppTimer mem_timer;

static void mem_line(void *ud)
{
    (void)ud;
    const PerfStats *p = app_perf();
    LOGAD(LA_MEM, "rss %lu kB, textures %lu kB, texts %lu kB, pictures %lu kB, layers %lu kB, glyphs %lu kB, frames %llu",
          (unsigned long)(p->rss_bytes >> 10), (unsigned long)(p->tex_bytes >> 10), (unsigned long)(p->text_bytes >> 10),
          (unsigned long)(p->img_bytes >> 10), (unsigned long)(p->layer_bytes >> 10),
          (unsigned long)(p->glyph_bytes >> 10), (unsigned long long)p->frames);
}

static void log_apply_settings(void)
{
    log_reset_levels();
    if (pref_bool(PREF_pref_verbose_log)) log_configure("debug");
    const char *env = getenv("SHRUG_LOG");
    int bad = env && *env ? log_configure(env) : 0;
    char lv[160];
    log_levels_text(lv, sizeof lv);
    fprintf(stderr, "log: %s%s%s\n", lv, env && *env ? " (SHRUG_LOG)" : "", bad ? ", SHRUG_LOG had words not understood" : "");
    int want = LOG_ON(LA_MEM, LOG_DEBUG);
    if (want && !mem_timer) mem_timer = app_every(60000, mem_line, NULL);
    else if (!want && mem_timer) { app_timer_cancel(mem_timer); mem_timer = 0; }
}

static void on_log_pref(const char *key, void *ud)
{
    (void)key;
    (void)ud;
    log_apply_settings();
}

static const char *media_state_name(int st)
{
    static const char *const N[] = { "idle", "loading", "playing", "error", "paused", "ended" };
    return st >= 0 && st < (int)(sizeof N / sizeof N[0]) ? N[st] : "?";
}

/* Media state and picture of both players, logged when they change (all platforms, one place) */
static void media_watch(void)
{
    static int st1 = -1, pic1 = -1, st2 = -1;
    log_media_flush();
    int a = media_state(), p = media_has_picture(), b = media2_supported() ? media2_state() : MEDIA_IDLE;
    if (a == st1 && p == pic1 && b == st2) return;
    const char *err = a == MEDIA_ERROR ? media_error() : NULL;
    LOGAD(LA_MEDIA, "player 1 %s%s%s, picture %s, slot %d; player 2 %s", media_state_name(a), err ? ": " : "",
          err ? err : "", p ? "yes" : "no", ps_current_slot(), media_state_name(b));
    st1 = a;
    pic1 = p;
    st2 = b;
}

static void window_log(const SDL_Event *e)
{
    static const char *const N[] = { "none", "shown", "hidden", "exposed", "moved", "resized", "size changed",
                                     "minimized", "maximized", "restored", "mouse in", "mouse out", "focus gained",
                                     "focus lost", "close", "take focus", "hit test" };
    int ev = e->window.event;
    const char *name = ev >= 0 && ev < (int)(sizeof N / sizeof N[0]) ? N[ev] : "?";
    /* exposed and the mouse crossing come in bursts: trace */
    int lv = ev == SDL_WINDOWEVENT_EXPOSED || ev == SDL_WINDOWEVENT_ENTER || ev == SDL_WINDOWEVENT_LEAVE ||
             ev == SDL_WINDOWEVENT_MOVED ? LOG_TRACE : LOG_DEBUG;
    if (!LOG_ON(LA_WINDOW, lv)) return;
    int w = 0, h = 0, ow = 0, oh = 0;
    if (app_win) SDL_GetWindowSize(app_win, &w, &h);
    if (renderer) SDL_GetRendererOutputSize(renderer, &ow, &oh);
    Screen *t = nav_top();
    log_area(LA_WINDOW, lv, "%s (%d, %d), window %dx%d, output %dx%d, page %s", name, (int)e->window.data1,
             (int)e->window.data2, w, h, ow, oh, t && t->def ? t->def->name : "-");
}

static void handle_event(const SDL_Event *e)
{
#ifdef SHRUG_WINDOWS
    winapp_event(app_win, e);
#endif
    switch (e->type) {
    case SDL_QUIT: quitting = 1; break;
    case SDL_KEYDOWN: case SDL_KEYUP:
#ifdef SHRUG_WINDOWS
        if (e->key.keysym.sym == SDLK_F11 || (e->key.keysym.sym == SDLK_RETURN && (e->key.keysym.mod & KMOD_ALT))) {
            if (e->type == SDL_KEYDOWN && !e->key.repeat)
                winapp_toggle_fullscreen(app_win);
            break;
        }
        if (winmedia_key(e)) break;
#endif
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
        if (e->type == SDL_KEYDOWN) key_means_front(e);
#endif
        keys_feed_sdl(e);
        break;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEWHEEL:
    case SDL_MOUSEMOTION:
        if (e->type == SDL_MOUSEBUTTONDOWN)
            LOGAT(LA_INPUT, "mouse button %d down at %d,%d, clicks %d", (int)e->button.button, (int)e->button.x,
                  (int)e->button.y, (int)e->button.clicks);
#ifdef SHRUG_WINDOWS
        if (winapp_mouse(app_win, e)) break;   /* the own title bar */
        if (e->type == SDL_MOUSEBUTTONDOWN && double_click_video(e)) {
            winapp_toggle_fullscreen(app_win);
            break;
        }
#endif
        keys_feed_sdl(e);
        break;
    case SDL_TEXTINPUT: {
        unsigned bytes = (unsigned)strlen(e->text.text);
        LOGAT(LA_INPUT, "text input, %u bytes", bytes);   /* never the text itself */
        nav_text(e->text.text);
        break;
    }
    case SDL_WINDOWEVENT:
        window_log(e);
        /* the releases of keys held now go to another window */
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST || e->window.event == SDL_WINDOWEVENT_HIDDEN ||
            e->window.event == SDL_WINDOWEVENT_MINIMIZED)
            keys_reset_all();
#ifdef SHRUG_WINDOWS
        if (e->window.event == SDL_WINDOWEVENT_HIDDEN || e->window.event == SDL_WINDOWEVENT_MINIMIZED) win_hidden = 1;
        else if (e->window.event == SDL_WINDOWEVENT_SHOWN || e->window.event == SDL_WINDOWEVENT_RESTORED ||
                 e->window.event == SDL_WINDOWEVENT_MAXIMIZED) {
            if (win_hidden) page_again(app_now());
            win_hidden = 0;
        }
        if (e->window.event == SDL_WINDOWEVENT_HIDDEN || e->window.event == SDL_WINDOWEVENT_MINIMIZED ||
            e->window.event == SDL_WINDOWEVENT_SHOWN || e->window.event == SDL_WINDOWEVENT_RESTORED ||
            e->window.event == SDL_WINDOWEVENT_MAXIMIZED)   /*: a standing picture began here */
            fprintf(stderr, "window: %s\n", win_hidden ? "hidden, nothing drawn" : "shown");
#else
        if (e->window.event == SDL_WINDOWEVENT_HIDDEN || e->window.event == SDL_WINDOWEVENT_MINIMIZED) set_foreground(0);
        else if (e->window.event == SDL_WINDOWEVENT_SHOWN || e->window.event == SDL_WINDOWEVENT_RESTORED) set_foreground(1);
#endif
        app_dirty();
        break;
    case SDL_APP_WILLENTERBACKGROUND: LOGAD(LA_WINDOW, "app goes to the background"); set_foreground(0); break;
    case SDL_APP_DIDENTERFOREGROUND: LOGAD(LA_WINDOW, "app back in the foreground"); set_foreground(1); break;
    case SDL_APP_LOWMEMORY: membudget_low(); break;
    case SDL_RENDER_TARGETS_RESET: case SDL_RENDER_DEVICE_RESET:
        LOGAI(LA_WINDOW, "renderer %s reset", e->type == SDL_RENDER_DEVICE_RESET ? "device" : "targets");
        app_dirty();
        break;
    default: break;
    }
}

/* Frame time for the budgets of the drive scripts (frame_us, max_frame_us). With SHRUG_FRAME_CLOCK=cpu (build.py drive
 * sets it when it runs scripts side by side) it counts only the cycles this thread ran, so the
 * other app instances on the PC do not make a frame look slow; otherwise wall time as before. The cycles per
 * microsecond come from the fastest of a few short busy samples, where the thread was not preempted. */
#ifdef _WIN32
#include <windows.h>
static int frame_cpu = -1;
static double cyc_per_us;
static Uint64 frame_clock(void)
{
    if (frame_cpu < 0) {
        const char *e = getenv("SHRUG_FRAME_CLOCK");
        frame_cpu = e && !strcmp(e, "cpu");
        for (int i = 0; frame_cpu && i < 8; i++) {
            ULONG64 c0, c1;
            Uint64 t0 = SDL_GetPerformanceCounter(), t1;
            QueryThreadCycleTime(GetCurrentThread(), &c0);
            do t1 = SDL_GetPerformanceCounter(); while ((t1 - t0) * 1000000 / SDL_GetPerformanceFrequency() < 2000);
            QueryThreadCycleTime(GetCurrentThread(), &c1);
            double r = (double)(c1 - c0) / ((double)(t1 - t0) * 1000000.0 / (double)SDL_GetPerformanceFrequency());
            if (r > cyc_per_us) cyc_per_us = r;
        }
        if (cyc_per_us <= 0) frame_cpu = 0;
    }
    if (!frame_cpu) return SDL_GetPerformanceCounter() * 1000000 / SDL_GetPerformanceFrequency();
    ULONG64 c;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return (Uint64)((double)c / cyc_per_us);
}
#else
static Uint64 frame_clock(void) { return SDL_GetPerformanceCounter() * 1000000 / SDL_GetPerformanceFrequency(); }
#endif

static void draw_frame(void)
{
    static Uint64 last_present;
    Uint64 t0 = SDL_GetPerformanceCounter(), f0 = frame_clock();
    PerfStats before = perf;
    in_draw = 1;
#ifdef SHRUG_WINDOWS
    winapp_layout(app_win, renderer, video_on_top());
#endif
    accent_frame();                  /* the stream accent ends with its page */
    gfx_begin_frame();
    nav_draw();
    keyhints_draw();                 /* over the page, under the mini player and the toasts */
    mini_draw();
    toast_draw();
#ifdef SHRUG_DESKTOP
    focus_draw_tip();                /* mouse mode: the tooltip of a symbol-only button */
#endif
#ifdef SHRUG_WINDOWS
    winapp_draw_bar(renderer);
#endif
    gfx_end_frame();
    in_draw = 0;
    Uint32 us = (Uint32)(frame_clock() - f0);
    perf.last_frame_us = us;
    if (us > perf.max_frame_us) perf.max_frame_us = us;
#ifdef SHRUG_WINDOWS
    media_compose();
#endif
#ifdef SHRUG_DESKTOP
    td_after_draw(renderer);
#endif
    Uint64 tp = SDL_GetPerformanceCounter();
    SDL_RenderPresent(renderer);
    Uint64 tend = SDL_GetPerformanceCounter();
    Uint32 pus = (Uint32)((tend - tp) * 1000000 / SDL_GetPerformanceFrequency());
    fstat_add(us, pus, perf.frame_draw_calls);
    Uint64 fq = SDL_GetPerformanceFrequency();
    Uint32 gap_us = last_present ? (Uint32)((t0 - last_present) * 1000000 / fq) : 1000000;
    Uint32 step_us = last_present ? (Uint32)((tend - last_present) * 1000000 / fq) : 0;
    int chained = gap_us < 4000;     /* drawn right after the frame before: an animation or a scroll */
    if (chained) fstat.chained++;
    fstat.texts += (Uint32)(perf.text_renders - before.text_renders);
    /* after a pause nothing waits for a vsync before the draw: a draw + present over SLOW_US is work alone, the first
     * frame after a key press shows that late */
    int heavy = !chained && us + pus > SLOW_US;
    if (heavy) fstat.heavy++;
    int late = chained && step_us > SLOW_US;
    if (late) fstat.late++;
    late |= heavy;
    Screen *top = late ? nav_top() : NULL;
    const char *page_name = top && top->def && top->def->name ? top->def->name : "?";
    Uint32 work_ms = (Uint32)((tend - t0) * 1000 / fq);   /* wall time; draw may be CPU time (frame_clock) */
    if (late && minutelog_add(&slow_min, now_ms(), page_name, work_ms)) {
        fprintf(stderr, "slow frame %s: work %u ms (draw %u, present %u us), gap %u ms, uploads %u (%u KB), textures %u, "
                "texts %u, glyphs %u, decodes %u, calls %u\n", page_name, (unsigned)work_ms, (unsigned)us,
                (unsigned)pus, last_present ? (unsigned)((t0 - last_present) * 1000 / SDL_GetPerformanceFrequency()) : 0,
                (unsigned)(perf.tex_uploads - before.tex_uploads),
                (unsigned)((perf.tex_upload_bytes - before.tex_upload_bytes) / 1024),
                (unsigned)(perf.tex_creations - before.tex_creations),
                (unsigned)(perf.text_renders - before.text_renders),
                (unsigned)(perf.glyph_renders - before.glyph_renders),
                (unsigned)(perf.img_decodes - before.img_decodes), (unsigned)perf.frame_draw_calls);
    }
    last_present = tend;
    perf.frames++;
    if (nav_cover_only()) perf.cover_frames++;
    if (boot_first_frame) {
        boot_first_frame = 0;
        boot_mark("first frame");
#ifdef SHRUG_WINDOWS
        winapp_drawn();
#endif
    }
    if (back_t0) {
        Uint32 ms = (Uint32)((tend - back_t0) * 1000 / fq);
        back_t0 = 0;
        fprintf(stderr, "back in front: first frame after %u ms\n", (unsigned)ms);
#ifdef SHRUG_DESKTOP
        td_metric("back_ms", ms);
#endif
    }
    text_trim();
    /* a frame of the splash alone must not forget the focus of home below: its button grew in again with every warm
     * pass, and that kept the hidden home drawing 20 times a second until the splash went */
    if (!nav_cover_only()) focus_gc();
}

static void loop(void)
{
    while (!quitting) {
        Uint32 now = now_ms();
        /* texts of a warm pass that are not composed yet: at rest a slice of 2 ms per pass, no frame (text.c) */
        int texts = text_warm_waiting() && !out_of_sight();
        Uint32 timeout = dirty || animating || texts ? 0 : next_deadline(now, MAX_SLEEP_MS);
        /* The TV's media answers (load, loadCompleted, playing) arrive in media_pump, and nothing wakes the loop for
         * them: while a stream loads, look every 10 ms instead of sleeping up to a second */
        if (timeout > 10 && media_state() == MEDIA_LOADING) timeout = 10;
        /* With a medium open the answers go on (endOfStream, bufferingStart, error, currentTime): at most 100 ms late
         * instead of waiting for the next 1 s timer when the picture rests (point 7) */
        else if (timeout > MEDIA_POLL_MS && media_state() != MEDIA_IDLE) timeout = MEDIA_POLL_MS;
        /* a page being watched: look often enough that its "ready" time is right to about a frame */
        if (page.watching && timeout > PAGE_POLL_MS && !out_of_sight()) timeout = PAGE_POLL_MS;
#ifdef SHRUG_DESKTOP
        if (td_active()) timeout = td_sleep(timeout);
#endif
        SDL_Event e;
        crash_loop_mark(0);   /* the freeze watchdog (crashwatch.c): waiting is not hanging */
        int have = timeout ? SDL_WaitEventTimeout(&e, (int)timeout) : SDL_PollEvent(&e);
        crash_loop_mark(1);
        perf.loops++;
        now_cached = now = now_ms();
        Uint64 st = SDL_GetPerformanceCounter();
        while (have) {
            handle_event(&e);
            have = SDL_PollEvent(&e);
        }
        stall_check(&st, "events");
#ifdef SHRUG_DESKTOP
        if (td_active()) {
            int q = 0;
            td_step(&q);
            if (q) quitting = 1;
        }
        st = SDL_GetPerformanceCounter();   /* a script's own steps (shots, waits) are not the app's */
#endif
        run_posts();
        stall_check(&st, "posts");
        jobs_pump();
        stall_check(&st, "jobs_pump");
        img_pump();
        stall_check(&st, "img_pump");
        media_pump();
        if (LOG_ON(LA_MEDIA, LOG_DEBUG)) media_watch();
        stall_check(&st, "media_pump");
        run_timers(now);
        stall_check(&st, "timers");
#ifdef SHRUG_WINDOWS
        winapp_tick(app_win, now, !win_hidden && video_on_top() && media_state() == MEDIA_PLAYING);
#endif
        keys_tick(now);
        if (nav_tick(now)) dirty = 1;
        stall_check(&st, "screen ticks");
        if (toast_tick(now)) dirty = 1;
        if (keyhints_tick(now)) dirty = 1;
        if (ps_tick(now)) dirty = 1;
        if (preview_tick(now)) dirty = 1;
        stall_check(&st, "toast, playstart");
        minutes_look(now, 0);
        if (dirty_at && due(now, dirty_at)) { dirty = 1; dirty_at = 0; }
        if (redraw_at && due(now, redraw_at)) { dirty = 1; redraw_at = 0; }
        if (!nav_depth()) quitting = 1;   /* the last screen closed: like Android finishing the activity */
        int want = dirty || animating;
        if (want && !quitting && out_of_sight()) want = dirty = anim_req = animating = 0;   /* the return draws it */
#ifdef SHRUG_DESKTOP
        if (td_wants_frame()) want = 1;
#endif
        if (!want || quitting) {
            if (texts && !quitting) text_trim();
            page_watch(now, 0);
            continue;
        }
        dirty = 0;
        redraw_at = 0;            /* what this frame shows asks anew */
        anim_req = 0;
        draw_frame();
        animating = anim_req || anim_active();
        page_watch(now_ms(), 1);
    }
    minutes_look(now_ms(), 1);
}

static void boot_inits(void)
{
    for (int i = 0; i < reg_n_inits; i++) {
        if (reg_inits[i].fn() != 0) {
            fprintf(stderr, "app: init %s failed\n", reg_inits[i].name);
            exit(1);
        }
    }
}

/* ---- boot ----
 * Plain data the first frames need, read by a thread while settings, media, window and renderer come up (about 60-80 ms
 * on the C3): the Inter fonts (fonts.c), the emoji index (emoji.c) and, only into the system's file cache, the saved home
 * screen and the logo. No SDL object is made there. Declared here: text.h is P04's contract. */
void fonts_preload(void);
void emoji_preload(void);

static void read_ahead(const char *path)
{
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    if (!rw) return;
    static char buf[64 * 1024];
    while (SDL_RWread(rw, buf, 1, sizeof buf) == sizeof buf) {}
    SDL_RWclose(rw);
}

static int boot_preload(void *ud)
{
    (void)ud;
    Uint64 t0 = SDL_GetPerformanceCounter();
    char p[800];
    snprintf(p, sizeof p, "%sicons/shrugtv_logo_320.png", app_asset_dir());   /* the splash's logo (icons.c) */
    read_ahead(p);
    snprintf(p, sizeof p, "%shome.bin", app_data_dir());                     /* the saved home screen (store.c) */
    read_ahead(p);
    fonts_preload();
    emoji_preload();
    fprintf(stderr, "boot: preload thread done in %u ms\n",
            (unsigned)((SDL_GetPerformanceCounter() - t0) * 1000 / SDL_GetPerformanceFrequency()));
    return 0;
}

/* Milliseconds from the process start to now, -1 when unknown: the loader and the C runtime before app_run (TV:
 * /proc/self/stat starttime against /proc/uptime, 10 ms steps) */
static long since_process_start(void)
{
#ifdef _WIN32
    FILETIME c, x, k, u, now;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &x, &k, &u)) return -1;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a, b;
    a.LowPart = c.dwLowDateTime; a.HighPart = c.dwHighDateTime;
    b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    return b.QuadPart >= a.QuadPart ? (long)((b.QuadPart - a.QuadPart) / 10000) : -1;
#else
    char buf[1024];
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char *p = strrchr(buf, ')');          /* comm may hold spaces: count the fields after it */
    if (!p) return -1;
    unsigned long long start = 0;
    int field = 2;
    for (p++; *p && field < 22; p++)
        if (*p == ' ') {
            field++;
            if (field == 22) start = strtoull(p + 1, NULL, 10);
        }
    if (field != 22) return -1;
    double up = 0;
    f = fopen("/proc/uptime", "r");
    if (!f) return -1;
    int ok = fscanf(f, "%lf", &up) == 1;
    fclose(f);
    long hz = sysconf(_SC_CLK_TCK);
    if (!ok || hz <= 0) return -1;
    double ms = up * 1000.0 - (double)start * 1000.0 / (double)hz;
    return ms < 0 ? 0 : (long)ms;
#endif
}

/* argv[1] of app_run: the launch parameters webOS hands a native app (cr_P16.md 2; P37 measures the TV side) */
static const char *launch_params;

const char *app_launch_params(void) { return launch_params; }

/* ---- relaunch ----
 * Registered with the system (media_webos.c), the app is no longer killed on a new launch, but the system does not
 * bring its window back either: it stays behind the launcher (measured on the C3, 2026-12-11). The app raises itself. */

static void raise_on_launch(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data; (void)ud;
    if (!app_win) return;
#ifdef SHRUG_WINDOWS
    winapp_raise(app_win);
#else
    SDL_ShowWindow(app_win);
    SDL_RestoreWindow(app_win);
    SDL_RaiseWindow(app_win);
#endif
    fprintf(stderr, "lifecycle: window raised\n");
}

/* ---- quit watchdog ----
 * The way out after the loop logs each step with its time; a step that takes over QUIT_LIMIT_MS ends the process
 * hard with its name in the log, so a stuck shutdown never keeps the app (or a test drive) alive. */
enum { QUIT_LIMIT_MS = 8000 };
static const char *volatile quit_at;
static volatile Uint32 quit_since, quit_t0;

static int quit_watch(void *ud)
{
    (void)ud;
    for (;;) {
        SDL_Delay(100);
        const char *at = quit_at;
        if (!at) return 0;
        if (SDL_GetTicks() - quit_since > QUIT_LIMIT_MS) {
            fprintf(stderr, "quit: stuck in %s for %u ms, ending hard\n", at, (unsigned)(SDL_GetTicks() - quit_since));
            fflush(stderr);
            _Exit(3);
        }
    }
}

static void quit_step(const char *name)
{
    Uint32 now = SDL_GetTicks();
    if (quit_at && now - quit_since >= 50)
        fprintf(stderr, "quit: %s took %u ms\n", quit_at, (unsigned)(now - quit_since));
    if (!name) fprintf(stderr, "quit: done in %u ms\n", (unsigned)(now - quit_t0));
    quit_since = now;
    quit_at = name;
}

static void quit_watch_start(void)
{
    quit_t0 = quit_since = SDL_GetTicks();
    quit_at = "start";
    SDL_Thread *t = SDL_CreateThread(quit_watch, "quitwatch", NULL);
    if (t) SDL_DetachThread(t);
}

/* ---- the run's log ----
 * stderr into <dir>/shrugtv.log; the runs before it move to <dir>/logs/shrugtv.<1..runs>.log (1 = the last one). The
 * first line names the run: "run start <UTC time> version <v> pid <n>". */
#if !defined(SHRUG_DESKTOP) || defined(SHRUG_WINDOWS)
#ifdef _WIN32
static int wide(const char *s, wchar_t *w) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 700) > 0; }
static void log_move(const char *from, const char *to)
{
    wchar_t a[700], b[700];
    if (wide(from, a) && wide(to, b)) MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
}
static void log_drop(const char *path)
{
    wchar_t a[700];
    if (wide(path, a)) DeleteFileW(a);
}
#else
static void log_move(const char *from, const char *to) { rename(from, to); }
static void log_drop(const char *path) { remove(path); }
#endif

static void log_open(const char *dir, int runs)
{
    if (!dir) return;
    char log_path[700], a[760], b[760];
    const char *sep = dir[0] && (dir[strlen(dir) - 1] == '/' || dir[strlen(dir) - 1] == '\\') ? "" : "/";
    snprintf(log_path, sizeof log_path, "%s%sshrugtv.log", dir, sep);
    snprintf(a, sizeof a, "%s%slogs", dir, sep);
    fs_mkdirs(a);
    for (int i = runs; i >= 1; i--) {
        snprintf(a, sizeof a, "%s%slogs/shrugtv.%d.log", dir, sep, i);
        if (i == runs) { log_drop(a); continue; }
        snprintf(b, sizeof b, "%s%slogs/shrugtv.%d.log", dir, sep, i + 1);
        log_move(a, b);
    }
    snprintf(a, sizeof a, "%s%slogs/shrugtv.1.log", dir, sep);
    log_move(log_path, a);
    time_t t = time(NULL);
    struct tm tm;
    char when[32];
#ifdef _WIN32
    wchar_t wl[700];
    /* Windows' stdio buffers fully even when asked for lines: unbuffered, as before */
    if (wide(log_path, wl) && _wfreopen(wl, L"w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
    gmtime_s(&tm, &t);
    int pid = (int)GetCurrentProcessId();
#else
    if (freopen(log_path, "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 0);
    gmtime_r(&t, &tm);
    int pid = (int)getpid();
#endif
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm);
    fprintf(stderr, "run start %s version %s pid %d\n", when, app_version(), pid);
}
#endif

int app_run(int argc, char **argv)
{
    boot_t0 = SDL_GetPerformanceCounter();
    long pre_ms = since_process_start();   /* first, so the log rotation below does not count */
    launch_params = argc > 1 && argv[1] && argv[1][0] ? argv[1] : NULL;
    main_tid = SDL_ThreadID();
    log_set_main_thread();
    SDL_SetMainReady();
#ifndef SHRUG_DESKTOP
    /* The TV sends a native app's output to /dev/null: keep the run's in HOME/shrugtv.log, and the runs before it in
     * HOME/logs/shrugtv.<1..30>.log (1 = the last one), for tools/tvdiag.py */
    {
        const char *home = getenv("HOME") ? getenv("HOME") : "/tmp";
        log_open(home, 30);
        tvdiag_trim_logs(home);
    }
    heap_setup();
#endif
#ifdef SHRUG_WINDOWS
    if (winapp_handed_over(launch_params)) return 0;
    /* no console (subsystem windows): keep the run's output like the TV does, the last 10 runs in <data>\logs\
     *; a start that hands its link over (above) leaves the log alone */
    if (!GetStdHandle(STD_ERROR_HANDLE)) log_open(app_data_dir(), 10);
    winapp_start();
    winapp_cache_dir();             /* made once here, read by worker threads later */
    winapp_drop_old_caches();
#endif
    if (pre_ms >= 0) fprintf(stderr, "boot -%ld ms: process start (before app_run)\n", pre_ms);
    post_lock = SDL_CreateMutex();
    log_init(app_data_dir());
    (void)now_ms();
    /* from here on app_asset_dir and app_data_dir are filled (their static buffers are not filled twice from two
     * threads) */
    char ca[800];
    snprintf(ca, sizeof ca, "%scacert.pem", app_asset_dir());
    {
        SDL_Thread *bt = SDL_CreateThread(boot_preload, "bootload", NULL);
        if (bt) SDL_DetachThread(bt);
    }
    /* LG: a copy of the data outside the app folder, restored after an uninstall */
    datamirror_init(app_data_dir(), NULL);
    prefs_load(app_data_dir());
    log_apply_settings();
    prefs_listen("pref_verbose_log", on_log_pref, NULL);
    boot_mark("settings");
#ifdef SHRUG_WINDOWS
    net_start(ca);                  /* on a thread, */
#else
    net_init(ca);
#endif
    jobs_init();
    boot_mark("net, jobs");
    launch_early(launch_params);

#if defined(SHRUG_ANDROID)
    /* Android: SDL's GLES2 renderer is the default; Back arrives as SDLK_AC_BACK. SDL would keep
     * the screen on for good; ShrugPlayer does it while a picture plays */
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
#elif !defined(SHRUG_DESKTOP)
    SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_BACK, "true");
#else
    /* OpenGL is closest to the TV's GLES; Windows' default Direct3D 9 drew only black here (measured 2026-11-30) */
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
#endif
#ifdef SHRUG_WINDOWS
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
    /* Before SDL: only a luna handle under the app's own id may talk to com.webos.media, and SDL takes that name
     * for itself when it starts first (measured on the C3, 2026-11-30). media_init also loads the bridge
     * (bridge_init) on the TV. */
    media_init(APP_ID);
    boot_mark("media");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    wake_event = SDL_RegisterEvents(1);
    if (wake_event == (Uint32)-1) wake_event = 0;
    boot_mark("SDL");
#ifdef SHRUG_DESKTOP
    /* PC test build: a window at two thirds of the TV's size, the picture scaled down; with a test script hidden and
     * at full size, drawn by SDL_RENDER_DRIVER (default software) so screenshots read back reliably (cr_P00a.md 2) */
    int scripted = td_init();
    if (scripted) {
        const char *drv = getenv("SDL_RENDER_DRIVER");
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, drv && *drv ? drv : "software");
    }
#ifdef SHRUG_WINDOWS
    /* where the UI punches alpha 0 the video is drawn behind it (media_windows.c) */
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    if (scripted) SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
    SDL_Window *win = winapp_window();
#else
    SDL_Window *win = scripted
        ? SDL_CreateWindow("ShrugTV (test)", 0, 0, SCREEN_W, SCREEN_H, SDL_WINDOW_HIDDEN)
        : SDL_CreateWindow("ShrugTV (PC test)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                           SDL_WINDOW_RESIZABLE);
#endif
#else
#ifdef SHRUG_ANDROID
    /* An alpha channel: where the core punches alpha 0 the video surface under SDL's shows through (media_android.c) */
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
#endif
    SDL_Window *win = SDL_CreateWindow("ShrugTV", 0, 0, SCREEN_W, SCREEN_H, SDL_WINDOW_FULLSCREEN);
#endif
    if (!win) { fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }
    boot_mark("window");
    renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) { fprintf(stderr, "SDL renderer: %s\n", SDL_GetError()); return 1; }
    boot_mark("renderer");
    SDL_RenderSetLogicalSize(renderer, SCREEN_W, SCREEN_H);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    TTF_Init();
    IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG);
    gfx_init(renderer);
#ifdef SHRUG_WINDOWS
    media_windows_bind(win, renderer);
#endif
    boot_mark("fonts, pictures, shapes");
    app_win = win;
    app_listen(EV_LAUNCH, raise_on_launch, NULL);
    boot_inits();
    boot_mark("inits");

    now_cached = now_ms();
    nav_go(NAV_SPLASH, NULL);
    dirty = 1;
    loop();

    quit_watch_start();
#ifdef SHRUG_WINDOWS
    winapp_save(app_win);
    SDL_HideWindow(app_win);
#endif
    quit_step("quit hooks");
    for (int i = 0; i < reg_n_quits; i++) reg_quits[i].fn();
    quit_step("screens");
    while (nav_depth() > 0) nav_pop();
    quit_step("ps_stop");
    ps_stop();
    /* A screen that closes saves its last state (the recording's position): the quit hooks above wrote the stores
     * before that, and the debounce timer never fires after the loop */
    quit_step("store_flush");
    store_flush();
    quit_step("media_quit");
    media_quit();
    quit_step("prefs_flush");
    prefs_flush();
    quit_step("jobs_quit");
    jobs_quit();
    quit_step(NULL);                /* before SDL_Quit: it resets SDL_GetTicks */
    SDL_Quit();
    /* Everything is on disk now (store_flush, prefs_flush, io_quit in jobs_quit). Leave without exit(): its atexit
     * handlers (libcurl, OpenSSL, the C runtime) would run while detached workers may still sit in a request, and a
     * PC test drive once hung there for 15 h after PASS. */
    fflush(stdout);
    fflush(stderr);
    _Exit(0);
}
