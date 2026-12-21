/* Crash and freeze reports (P31; src/services/crash.c, src/services/crashwatch.c).
 *
 * crash.c writes a record into <data dir>/last_crash.txt on a fatal signal (TV, Android), an unhandled exception or
 * abort() (Windows), and for a main thread that hangs (crashwatch.c's watchdog). crashwatch.c looks at the file on
 * the next start and shows a quiet hint; GET /api/crash hands the records to the companion's Log tab.
 *
 * crash_thread_enter() gives a long-lived thread of its own an alternate signal stack, so a stack overflow there
 * still writes its record (SA_ONSTACK). Inline and without crash.c, so jobs.c, img.c and io.c keep linking into
 * the unit tests alone. A thread that ends calls crash_thread_leave(), or its 16 KiB stay allocated. No-op on
 * Windows (the unhandled exception filter gets its room from SetThreadStackGuarantee on the main thread). */
#ifndef SHRUG_CRASH_H
#define SHRUG_CRASH_H

#include <stddef.h>
#include <stdint.h>

#if !defined(_WIN32)
#include <signal.h>
#include <stdlib.h>
#endif

enum { CRASH_ALTSTACK = 16384, CRASH_ROTATE_BYTES = 256 * 1024, CRASH_FREEZE_MS = 5000 };

static inline void crash_thread_enter(void)
{
#if !defined(_WIN32)
    stack_t ss;
    if (sigaltstack(NULL, &ss) == 0 && !(ss.ss_flags & SS_DISABLE)) return;   /* has one */
    ss.ss_sp = malloc(CRASH_ALTSTACK);
    if (!ss.ss_sp) return;
    ss.ss_size = CRASH_ALTSTACK;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) free(ss.ss_sp);
#endif
}

static inline void crash_thread_leave(void)
{
#if !defined(_WIN32)
    stack_t ss, off;
    if (sigaltstack(NULL, &ss) != 0 || (ss.ss_flags & (SS_DISABLE | SS_ONSTACK))) return;
    off.ss_sp = NULL;
    off.ss_size = 0;
    off.ss_flags = SS_DISABLE;
    if (sigaltstack(&off, NULL) == 0) free(ss.ss_sp);
#endif
}

/* ---- crash.c ---- */
const char *crash_file_path(void);            /* <data dir>/last_crash.txt (set by crash_init) */
/* The watchdog's record: "Freeze: the main thread has not come back for <ms> ms", the main thread's registers and
 * stack words (TV/Android: through a signal to it; Windows: suspended for the copy) and the executable mappings.
 * Watchdog thread only. */
void crash_write_freeze(unsigned stuck_ms);
void crash_freeze_ended(unsigned stuck_ms);   /* appends "Freeze ended after <ms> ms" */

/* pure, signal-safe helpers (tests/test_crash.c) */
size_t crash_put_hex(char *b, size_t o, size_t n, unsigned long long v);
size_t crash_format_time(long long epoch_s, char *b, size_t n);
size_t crash_maps_filter(const char *chunk, size_t n, char *line, size_t cap, size_t *len, char *out, size_t out_cap);
/* Streams a maps text like crash_maps_filter and sets lo/hi of the readable mapping that holds addr (left alone
 * when none or when that mapping is not readable, e.g. a stack guard page) */
void   crash_maps_find(const char *chunk, size_t n, char *line, size_t cap, size_t *len, uintptr_t addr,
                       uintptr_t *lo, uintptr_t *hi);
/* Stack words that point into [lo, hi) (the app's own code), at most max, in stack order: return address candidates
 * when the unwinder has none (bionic, a leaf without unwind info). Thumb bit kept. */
size_t crash_scan(const uintptr_t *words, size_t n, uintptr_t lo, uintptr_t hi, uintptr_t *out, size_t max);
/* What records say (the part of last_crash.txt past the size the last start looked at): 0 nothing, 1 a crash, 2 a
 * freeze the app never came back from (ended by the user or the system), 3 only freezes it came back from. */
int    crash_classify(const char *text);

/* ---- crashwatch.c ---- */
/* The main loop (app.c) around its wait: busy = 1 after the wait returned, 0 right before the next wait. Costs one
 * atomic add per call; wakes the parked watchdog only when it parked. */
void crash_loop_mark(int busy);

#endif
