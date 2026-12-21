/*
 * Freeze watchdog and the next start's look at the crash file (P31).
 *
 * Watchdog: app.c marks each pass of its loop (crash_loop_mark: 0 right before it waits for events, 1 when the wait
 * returned). A pass that has not ended after CRASH_FREEZE_MS (5 s) of watchdog time is a freeze: crash.c appends a
 * "Freeze" record with the main thread's stack, and "Freeze ended after <ms> ms" once the pass ends. A resting app
 * waits for events, so it is never "busy": no false freeze, and the watchdog then sleeps on a semaphore without a
 * timer (the resting app does not wake up for it). While a pass runs it looks once a second; each look adds at most
 * 1.5 s, so a suspend of the device in the middle of a pass is not taken for a freeze. Cost on the main thread: one
 * atomic add per call, a semaphore post only when the watchdog parked.
 * In the background it parks too: on Android SDL blocks the main thread inside SDL_PumpEvents until the app comes
 * back (SDL_HINT_ANDROID_BLOCK_ON_PAUSE, on by default), and that pump can be the SDL_PollEvent that drains the queue
 * in the middle of a pass - 5 s in the background would read as a freeze, and with the app ended there as one it never
 * came back from. An SDL event watch (app_watch) sees SDL_APP_*BACKGROUND and *FOREGROUND as they are pushed, on the
 * pushing thread, so before the main thread blocks; app.c's EV_FOREGROUND arrives through the queue, too late.
 * SHRUG_WATCHDOG_MS (or the testdrive word p31_watchdog) changes the threshold; 0 turns the watchdog off.
 *
 * Next start (on the watchdog thread, 1.5 s after start so the boot keeps the disk): <data dir>/crash_seen holds the
 * size of last_crash.txt that was looked at; what came after it is classified (crash_classify). A crash, or a freeze
 * the app never came back from, shows a quiet system toast 2.5 s later ("... ended unexpectedly last time, the report
 * is in the companion's Log tab") and logs a line; a freeze it came back from only logs. <data dir>/running is written
 * at start and removed at a clean exit: there at the next start without a record, the last run was ended from
 * outside (the system, a power cut, a kill), which is only logged - the TV and Android end apps in the background
 * all the time. Past 256 KiB the crash file moves to last_crash.txt.1. A start without crash_seen and without running
 * (the first start of a build that has this) takes the file as seen. Nothing is sent anywhere: GET /api/crash hands
 * the records to the companion (paired devices only), which shows them in its Log tab.
 */
#include "crash.h"

#include "app.h"
#include "fsutil.h"
#include "httpd.h"
#include "jw.h"
#include "reg.h"
#include "strings_ids.h"
#include "toast.h"
#include "tr.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_atomic_t seq, parked, quit_flag, background;
static SDL_sem *wake;
static SDL_atomic_t threshold;        /* ms; 0 = off */
static int start_kind = -1;           /* crash_classify of the last run, -1 = not looked yet */
static int notice_shown;              /* the hint went out (testdrive) */
static int freezes;                   /* freeze records written in this run (testdrive) */

enum { NOTICE_DELAY_MS = 2500, START_DELAY_MS = 1500, LOOK_MS = 1000, LOOK_MAX_MS = 1500, TAIL_MAX = 64 * 1024 };

void crash_loop_mark(int busy)
{
    int s = SDL_AtomicGet(&seq);
    if ((s & 1) == (busy ? 1 : 0)) return;
    SDL_AtomicIncRef(&seq);
    if (busy && SDL_AtomicGet(&parked) && SDL_AtomicCAS(&parked, 1, 0) && wake) SDL_SemPost(wake);
}

/* SDL event watch, on whichever thread pushes the event (Android: its Java thread in nativePause/nativeResume) */
static int SDLCALL app_watch(void *ud, SDL_Event *e)
{
    (void)ud;
    switch (e->type) {
    case SDL_APP_WILLENTERBACKGROUND:
    case SDL_APP_DIDENTERBACKGROUND: SDL_AtomicSet(&background, 1); break;
    case SDL_APP_WILLENTERFOREGROUND:
    case SDL_APP_DIDENTERFOREGROUND:
        if (SDL_AtomicSet(&background, 0) && SDL_AtomicCAS(&parked, 1, 0) && wake) SDL_SemPost(wake);
        break;
    default: break;
    }
    return 1;
}

/* ---- the next start ---- */

static void show_notice(void *ud)
{
    int kind = (int)(intptr_t)ud;
    toast_system(tr(kind == 2 ? S_webos_freeze_notice : S_webos_crash_notice));
    notice_shown = kind;
}

static void post_notice(void *ud) { app_timer(NOTICE_DELAY_MS, show_notice, ud); }

static void start_check(void)
{
    const char *path = crash_file_path();
    if (!path || !*path) return;
    char dir[600], seen_path[700], run_path[700];
    snprintf(dir, sizeof dir, "%s", app_data_dir());
    fs_join(seen_path, sizeof seen_path, dir, "crash_seen");
    fs_join(run_path, sizeof run_path, dir, "running");
    int was_running = fs_exists(run_path);
    fs_write_atomic(run_path, "1\n", 2);
    size_t sn = 0;
    char *sb = fs_read_all(seen_path, &sn);
    long long seen = sb ? atoll(sb) : -1;
    int sb_had = sb != NULL;
    free(sb);
    size_t n = 0;
    char *text = fs_read_all(path, &n);
    if (seen < 0 && !was_running) seen = (long long)n;      /* first start with this: what is there is old */
    if (seen < 0 || seen > (long long)n) seen = 0;          /* moved aside or replaced */
    int kind = text ? crash_classify(text + seen) : 0;
    start_kind = kind;
    if (kind == 1 || kind == 2)
        fprintf(stderr, "crash: the last run ended with %s (last_crash.txt, %lld new bytes)\n",
                kind == 1 ? "a crash" : "a freeze", (long long)n - seen);
    else if (kind == 3)
        fprintf(stderr, "crash: the last run had a freeze it came back from (last_crash.txt)\n");
    else if (was_running)
        fprintf(stderr, "crash: the last run did not end cleanly and left no record (ended from outside)\n");
    if (kind == 1 || kind == 2) app_post(post_notice, (void *)(intptr_t)kind);
    long long keep = (long long)n;
    if (n > CRASH_ROTATE_BYTES) {
        char old[700];
        snprintf(old, sizeof old, "%s.1", path);
        fs_remove(old);
        if (text && fs_write_atomic(old, text, n) == 0 && fs_remove(path) == 0) keep = 0;
    }
    free(text);
    if (keep != seen || !sb_had) {    /* unchanged: no write (an fsync of the TV's flash at every start) */
        char b[32];
        int bl = snprintf(b, sizeof b, "%lld\n", keep);
        fs_write_atomic(seen_path, b, (size_t)bl);
    }
}

/* ---- the watchdog ---- */

static void count_freeze(void *ud) { (void)ud; freezes++; }

static int watchdog(void *ud)
{
    (void)ud;
    SDL_SemWaitTimeout(wake, START_DELAY_MS);
    if (SDL_AtomicGet(&quit_flag)) return 0;
    start_check();
    int last_seq = -1, reported = 0;
    Uint32 stuck = 0, last = SDL_GetTicks();
    while (!SDL_AtomicGet(&quit_flag)) {
        int s = SDL_AtomicGet(&seq);
        if (s != last_seq) {
            if (reported) {
                crash_freeze_ended(stuck);
                fprintf(stderr, "crash: freeze ended after %u ms\n", (unsigned)stuck);
            }
            reported = 0;
            stuck = 0;
            last_seq = s;
        }
        int bg = SDL_AtomicGet(&background);
        if (!(s & 1) || !SDL_AtomicGet(&threshold) || bg) {
            /* waiting for events, off or in the background: park until the next pass begins (or the app is back) */
            if (bg) stuck = 0;        /* time in the background is no part of a freeze */
            SDL_AtomicSet(&parked, 1);
            if (SDL_AtomicGet(&seq) == s && SDL_AtomicGet(&background) == bg && !SDL_AtomicGet(&quit_flag))
                SDL_SemWait(wake);
            SDL_AtomicSet(&parked, 0);
            last = SDL_GetTicks();
            continue;
        }
        SDL_SemWaitTimeout(wake, LOOK_MS);
        Uint32 now = SDL_GetTicks(), d = now - last;
        last = now;
        if (SDL_AtomicGet(&seq) != s || SDL_AtomicGet(&background)) continue;
        stuck += d > LOOK_MAX_MS ? LOOK_MAX_MS : d;
        Uint32 limit = (Uint32)SDL_AtomicGet(&threshold);
        if (!reported && limit && stuck >= limit) {
            fprintf(stderr, "crash: freeze, the main thread has been busy for %u ms\n", (unsigned)stuck);
            crash_write_freeze(stuck);
            reported = 1;
            app_post(count_freeze, NULL);
        }
    }
    return 0;
}

REGISTER_INIT(crashwatch_init, 150);
int crashwatch_init(void)
{
    const char *env = getenv("SHRUG_WATCHDOG_MS");
    SDL_AtomicSet(&threshold, env && *env ? atoi(env) : CRASH_FREEZE_MS);
    wake = SDL_CreateSemaphore(0);
    SDL_AddEventWatch(app_watch, NULL);
    SDL_Thread *t = wake ? SDL_CreateThreadWithStackSize(watchdog, "watchdog", 64 * 1024, NULL) : NULL;
    if (t) SDL_DetachThread(t);
    else fprintf(stderr, "crash: no watchdog thread\n");
    return 0;
}

REGISTER_QUIT(crashwatch_quit, 900);
void crashwatch_quit(void)
{
    SDL_DelEventWatch(app_watch, NULL);
    SDL_AtomicSet(&quit_flag, 1);
    if (wake) SDL_SemPost(wake);
    char run_path[700];
    fs_join(run_path, sizeof run_path, app_data_dir(), "running");
    fs_remove(run_path);
}

/* ---- GET /api/crash: the newest records for the companion's Log tab ---- */

REGISTER_HTTP("GET", "/api/crash", api_crash, HTTP_AUTH);
int api_crash(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    size_t n = 0;
    char *text = fs_read_all(crash_file_path(), &n);
    size_t from = n > TAIL_MAX ? n - TAIL_MAX : 0;
    if (from) {                       /* start at a record */
        const char *r = strstr(text + from, "\nTime: ");
        from = r ? (size_t)(r - text) + 1 : from;
    }
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_key(&w, "text");
    if (text) jw_str_n(&w, text + from, n - from);
    else jw_str(&w, "");
    jw_key(&w, "bytes");
    jw_int(&w, (long long)n);
    jw_key(&w, "last_run");           /* 0 nothing, 1 crash, 2 freeze, 3 a freeze it came back from, -1 not looked */
    jw_int(&w, start_kind);
    jw_end(&w);
    free(text);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}

/* testdrive (dev_livecard.c) */
int  crashwatch__notice(void) { return notice_shown; }
int  crashwatch__start_kind(void) { return start_kind; }
int  crashwatch__freezes(void) { return freezes; }
void crashwatch__threshold(int ms) { SDL_AtomicSet(&threshold, ms); if (wake) SDL_SemPost(wake); }
