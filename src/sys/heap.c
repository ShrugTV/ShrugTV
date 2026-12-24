/*
 * The process heap (heap.h).
 *
 * Measured on the C3 (2026-12-21, 85 min with a lot of zapping): malloc went from 44 to 122 MB in use and from 21 to
 * 90 MB free inside its arenas; all of it counts in RSS, and nothing ever handed the free part back. Two means:
 *
 * - malloc_trim(0) gives the free pages inside the arenas back. It locks one arena after the other, so it runs on the
 *   io thread and, in front, only while the screen rests. Asked for behind another app and after a player closed
 *   (membudget.c), and when more than 40 MB lie free (heap_look). The accounting of free bytes does not shrink with it
 *   (the blocks stay in malloc's lists, only their pages are gone), so another trim needs 16 MB of growth since the
 *   last one. "heap: trim (<why>) rss <a> -> <b> kB, malloc <used> free <free> kB, <n> ms" tells what it brought.
 * - glibc raises its mmap threshold to the largest block freed so far (up to 512 KB on the 32-bit TV), after which
 *   picture buffers of 128 to 512 KB stay in the arenas for good. A fixed threshold of 128 KB keeps them on pages of
 *   their own, which go back when they are freed; the trim threshold gets the 1 MB it would have had by then.
 *   Tried with glibc 2.31 on the PC (2026-12-23, three threads, buffers of 130 to 500 KB, small blocks kept between
 *   them): malloc's own settings left 36 MB free in the arenas (RSS 42 MB, a trim took 2-3 ms to 9 MB), the fixed
 *   threshold none (RSS 6 MB). The price: fresh pages for every such buffer, 0.13-0.16 ms for one of 436 KB instead of
 *   0.005. Mostly the threads that load pictures pay it; on the main thread a large shape or a long text, once when it
 *   is baked.
 *
 * To compare on the TV (same zap script, one restart each) <data dir>/heap_ab may hold 0 = malloc's own settings,
 * 1 = the fixed threshold (as without the file), 2 = also at most two arenas. The start logs which one it is.
 *
 * Android: bionic has no malloc_trim; mallopt(M_PURGE) does the same (Android 9 and newer).
 */
#include "heap.h"

#include "app.h"
#include "jobs.h"

#include <stdio.h>
#include <stdlib.h>
#ifndef SHRUG_DESKTOP
#include <dlfcn.h>
#include <unistd.h>
#endif

enum { FREE_KB = 40 * 1024, GROWN_KB = 16 * 1024, APART_MS = 5 * 60000, QUIET_MS = 1000, QUIET_TRIES = 60 };

static volatile long rss_after;      /* kB after the last trim (io thread) */
static Uint32 trimmed_at;
static int trims;
static struct { AppTimer t; Uint64 frames; int tries; const char *why; } ask;

/* ---- what malloc offers here ---- */

#ifndef SHRUG_DESKTOP
struct heap_info { size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost; };
static struct heap_info (*info)(void);
static int (*opt)(int, int);
#ifndef SHRUG_ANDROID
static int (*trim)(size_t);
#endif

static long rss_kb(void)
{
    long pages = -1, skip;
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return -1;
    if (fscanf(f, "%ld %ld", &skip, &pages) != 2) pages = -1;
    fclose(f);
    return pages < 0 ? -1 : pages * (sysconf(_SC_PAGESIZE) / 1024);
}

/* Looked up at run time: mallinfo2 needs glibc 2.33 (the C3 has 2.39), so a build against an older libc still links */
void heap_setup(void)
{
    *(void **)&info = dlsym(RTLD_DEFAULT, "mallinfo2");
    *(void **)&opt = dlsym(RTLD_DEFAULT, "mallopt");
#ifdef SHRUG_ANDROID
    if (!info) *(void **)&info = dlsym(RTLD_DEFAULT, "mallinfo");    /* bionic's has size_t fields as well */
#else
    *(void **)&trim = dlsym(RTLD_DEFAULT, "malloc_trim");
    int step = 1;
    char path[600];
    snprintf(path, sizeof path, "%sheap_ab", app_data_dir());
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%d", &step) != 1) step = 1;
        fclose(f);
    }
    if (!opt) step = 0;
    if (step >= 1) {
        opt(-3, 128 * 1024);          /* M_MMAP_THRESHOLD */
        opt(-1, 1024 * 1024);         /* M_TRIM_THRESHOLD */
    }
    if (step >= 2) opt(-8, 2);        /* M_ARENA_MAX */
    fprintf(stderr, "heap: %s, malloc_trim %s\n", step >= 2 ? "blocks from 128 kB on their own pages, two arenas"
            : step == 1 ? "blocks from 128 kB on their own pages" : "malloc's own settings", trim ? "yes" : "missing");
#endif
}

int heap_kb(long *used, long *freed, long *mapped)
{
    if (!info) return -1;
    struct heap_info m = info();
    *used = (long)(m.uordblks / 1024);
    *freed = (long)(m.fordblks / 1024);
    *mapped = (long)(m.hblkhd / 1024);
    return 0;
}

static void run(void *ud)            /* io thread */
{
    long used = -1, freed = -1, mapped = -1, before = rss_kb();
    heap_kb(&used, &freed, &mapped);
    Uint32 t0 = SDL_GetTicks();
#ifdef SHRUG_ANDROID
    int done = opt && opt(-101, 0);   /* M_PURGE */
#else
    int done = trim != NULL;
    if (trim) trim(0);
#endif
    Uint32 ms = SDL_GetTicks() - t0;
    rss_after = rss_kb();
    fprintf(stderr, "heap: trim (%s) rss %ld -> %ld kB, malloc %ld free %ld kB, %u ms%s\n", (const char *)ud, before,
            rss_after, used, freed, (unsigned)ms, done ? "" : ", not offered here");
}
#else
void heap_setup(void) {}
int  heap_kb(long *used, long *freed, long *mapped) { (void)used; (void)freed; (void)mapped; return -1; }
static void run(void *ud) { fprintf(stderr, "heap: trim (%s), nothing to do in this build\n", (const char *)ud); }
int  heap__trims(void) { return trims; }
#endif

/* ---- when ---- */

int heap_trim_due(long free_kb, long rss_kb_now, long rss_after_kb, Uint32 since_ms)
{
    if (free_kb < FREE_KB) return 0;
    if (rss_after_kb <= 0) return 1;
    return since_ms >= APART_MS && rss_kb_now >= rss_after_kb + GROWN_KB;
}

static void go(void)
{
    const char *why = ask.why;
    trims++;
    trimmed_at = app_now();
    io_submit(run, (void *)(uintptr_t)why);
}

static void look(void *ud)
{
    (void)ud;
    ask.t = 0;
    Uint64 f = app_perf()->frames;
    if (app_foreground() && f != ask.frames && ++ask.tries < QUIET_TRIES) {
        ask.frames = f;
        ask.t = app_timer(QUIET_MS, look, NULL);
        return;
    }
    go();
}

void heap_trim(const char *why)
{
    ASSERT_MAIN();
    ask.why = why;
    if (!app_foreground()) {
        if (ask.t) app_timer_cancel(ask.t);
        ask.t = 0;
        go();
    } else if (!ask.t) {
        ask.frames = app_perf()->frames;
        ask.tries = 0;
        ask.t = app_timer(QUIET_MS, look, NULL);
    }
}

void heap_look(long free_kb, long rss_kb_now)
{
    if (!ask.t && heap_trim_due(free_kb, rss_kb_now, rss_after, app_now() - trimmed_at)) heap_trim("free pages");
}
