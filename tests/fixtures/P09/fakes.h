/* Shared by the P09 unit tests (tests/test_store*.c, tests/test_filter.c): fakes of the kernel around store*.c,
 * filter.c and prefs.c, plus a temporary data directory under %TEMP%. Included once per test program. */
#ifndef P09_FAKES_H
#define P09_FAKES_H

#define SDL_MAIN_HANDLED
#include "app.h"
#include "clock.h"
#include "events.h"
#include "fsutil.h"
#include "jobs.h"
#include "prefs.h"
#include "sj.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define P09_UNUSED __attribute__((unused))

void store_flush(void);
void store__reset_all(void);
void livehist_remove(const char *user_id);

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_ ? a_ : "(null)", b_ ? b_ : "(null)")) { printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_, b_); fails++; } } while (0)

/* ---- kernel fakes ---- */
Uint32 SDL_GetTicks(void) { return 0; }   /* tests do not link SDL (clock.c's monotonic source) */
static char data_dir[700];
const char *app_data_dir(void) { return data_dir; }

#define MAX_TIMERS 32
static struct { void (*fn)(void *); void *ud; Uint32 ms; } timers[MAX_TIMERS + 1];
static int timers_started;
AppTimer app_timer(Uint32 ms, void (*fn)(void *), void *ud)
{
    for (int i = 1; i <= MAX_TIMERS; i++)
        if (!timers[i].fn) { timers[i].fn = fn; timers[i].ud = ud; timers[i].ms = ms; timers_started++; return i; }
    return 0;
}
void app_timer_cancel(AppTimer t) { if (t > 0 && t <= MAX_TIMERS) timers[t].fn = NULL; }
static P09_UNUSED int timers_pending(void) { int n = 0; for (int i = 1; i <= MAX_TIMERS; i++) n += timers[i].fn != NULL; return n; }
static P09_UNUSED void fire_timers(void)
{
    for (int i = 1; i <= MAX_TIMERS; i++)
        if (timers[i].fn) { void (*f)(void *) = timers[i].fn; void *ud = timers[i].ud; timers[i].fn = NULL; f(ud); }
}
void app_post(void (*fn)(void *), void *ud) { fn(ud); }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); }

static int store_events[ST_DEVICES + 1];
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    if (ev == EV_STORE && a >= 0 && a <= ST_DEVICES) store_events[a]++;
    if (free_fn) free_fn(data);
}

static struct { void (*fn)(void *); void *ud; } io_q[256];
static int n_io;
void io_submit(void (*fn)(void *), void *ud)
{
    if (n_io < 256) { io_q[n_io].fn = fn; io_q[n_io].ud = ud; n_io++; }
    else fn(ud);
}
static P09_UNUSED void io_run_all(void) { for (int i = 0; i < n_io; i++) if (io_q[i].fn) { io_q[i].fn(io_q[i].ud); io_q[i].fn = NULL; } n_io = 0; }

/* timers then io: what the app does 500 ms after a change */
static P09_UNUSED void settle(void) { fire_timers(); io_run_all(); }

/* ---- files ---- */
static char tmp_root[600];

static P09_UNUSED void rm_tree(const char *dir)
{
    char pat[900], p[900];
    snprintf(pat, sizeof pat, "%s*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(p, sizeof p, "%s%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { strcat(p, "/"); rm_tree(p); }
            else DeleteFileA(p);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

static P09_UNUSED void tmp_init(const char *test)
{
    const char *t = getenv("TEMP");
    snprintf(tmp_root, sizeof tmp_root, "%s/shrug_test_%s_%lu/", t ? t : ".", test, (unsigned long)GetCurrentProcessId());
    fs_mkdirs(tmp_root);
}

/* a fresh, empty data directory <tmp>/<name>/ that becomes app_data_dir() */
static P09_UNUSED void use_dir(const char *name)
{
    snprintf(data_dir, sizeof data_dir, "%s%s/", tmp_root, name);
    rm_tree(data_dir);
    fs_mkdirs(data_dir);
}

static P09_UNUSED char *read_in(const char *name)
{
    char p[900];
    return fs_read_all(fs_join(p, sizeof p, data_dir, name), NULL);
}

static P09_UNUSED void write_in(const char *name, const char *text)
{
    char p[900];
    fs_write_atomic(fs_join(p, sizeof p, data_dir, name), text, strlen(text));
}

/* the stores and prefs of the current data_dir, as at app start */
static P09_UNUSED void boot(void)
{
    for (int i = 1; i <= MAX_TIMERS; i++) timers[i].fn = NULL;
    io_run_all();
    prefs_load(data_dir);
    store_init();
}

static P09_UNUSED PrefId P(const char *key)
{
    PrefId id = pref_id(key);
    if (id == PREF_NONE) { printf("FAIL no schema key %s\n", key); fails++; }
    return id;
}

#endif
