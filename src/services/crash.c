/*
 * Crash file (P31; login_misc.md 10, login_misc-23; Android telemetry/CrashReporter.kt).
 *
 * A fatal signal (SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT) writes <data dir>/last_crash.txt and then dies with the
 * same signal (the default handler runs, as Android passes on to the previous handler). Like Android's file:
 *   Time: 2026-12-07T10:15:30Z          (UTC instant)
 *   Version: 0.6.0                      (Android adds the version code; there is none here)
 *   Build: 48177b8c1d                   (the commit, "+<stamp>" for a build with open edits; names the symbol map)
 *   Device: LG webOS TV / PC            (Android: manufacturer, model, SDK)
 *   Thread: main / worker               (worker = any thread but the main one)
 *   <blank line>
 *   Signal 11 (SIGSEGV)
 *   Fault address: 0x00000109           (TV: si_addr)
 *   Registers: r0=0x... ... pc=0x... cpsr=0x...   (TV, ARM: the interrupted context)
 *   then the stack (TV: glibc backtrace_symbols_fd; the binary is stripped, so frames are module+offset or a bare
 *   address; PC: none), and on the TV "Maps:" with the executable mappings of /proc/self/maps.
 * The registers and maps exist for: a crash in a leaf function of a library without unwind info
 * (libcurl) ends the backtrace at the fault, and only lr says who called it. tools/crash_resolve.py turns the file
 * into function names (dist/symbols/shrugtv-<version>-<build>.sym, written by tools/build.py).
 * Only the last crash is kept (overwritten) and nothing reads it, as on Android (lastCrashReport has no caller). Only
 * async-signal-safe calls in the handler: the path and the fixed lines are prepared at start; the time is formatted
 * by hand from time(); /proc/self/maps is copied with open/read/write. Nothing is sent anywhere.
 */
#include "livecard.h"

#include "app.h"
#include "fsutil.h"
#include "reg.h"

#include <fcntl.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if !defined(SHRUG_DESKTOP) && defined(__GLIBC__)
#include <execinfo.h>
#define CRASH_BACKTRACE 1
#endif
#if !defined(SHRUG_DESKTOP) && defined(__linux__)
#define CRASH_SIGINFO 1
#if defined(__arm__) && defined(__GLIBC__)
#include <ucontext.h>
#define CRASH_ARM_REGS 1
#endif
#endif
#ifndef SHRUG_BUILD_ID
#define SHRUG_BUILD_ID "unknown"      /* tools/build.py sets it for the TV build */
#endif
#ifdef SHRUG_DESKTOP
#include <io.h>
#endif

static char crash_path[600];
static char crash_head[256];          /* "Version: ...\nBuild: ...\nDevice: ...\n" */
static volatile sig_atomic_t in_crash;
static const int SIGS[] = { SIGSEGV, SIGFPE, SIGILL, SIGABRT,
#ifdef SIGBUS
                            SIGBUS,
#endif
};

static size_t put(char *b, size_t o, size_t n, const char *s)
{
    while (*s && o + 1 < n) b[o++] = *s++;
    b[o] = 0;
    return o;
}

static size_t put_num(char *b, size_t o, size_t n, long long v, int width)
{
    char t[24];
    int k = 0;
    if (v < 0) v = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 23);
    while (k < width && k < 23) t[k++] = '0';
    while (k && o + 1 < n) b[o++] = t[--k];
    b[o] = 0;
    return o;
}

/* civil date from days since 1970-01-01 (H. Hinnant's algorithm), safe in a signal handler */
static void civil(long long z, long long *y, int *m, int *d)
{
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2);
}

/* "Time: 2026-12-07T10:15:30Z\n" (Instant.toString without fraction) */
size_t crash_format_time(long long epoch_s, char *b, size_t n)
{
    long long days = epoch_s >= 0 ? epoch_s / 86400 : -((-epoch_s + 86399) / 86400);
    long long rem = epoch_s - days * 86400, y;
    int m, d;
    civil(days, &y, &m, &d);
    size_t o = put(b, 0, n, "Time: ");
    o = put_num(b, o, n, y, 4); o = put(b, o, n, "-");
    o = put_num(b, o, n, m, 2); o = put(b, o, n, "-");
    o = put_num(b, o, n, d, 2); o = put(b, o, n, "T");
    o = put_num(b, o, n, rem / 3600, 2); o = put(b, o, n, ":");
    o = put_num(b, o, n, rem / 60 % 60, 2); o = put(b, o, n, ":");
    o = put_num(b, o, n, rem % 60, 2);
    return put(b, o, n, "Z\n");
}

static const char *sig_name(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGFPE: return "SIGFPE";
    case SIGILL: return "SIGILL";
    case SIGABRT: return "SIGABRT";
#ifdef SIGBUS
    case SIGBUS: return "SIGBUS";
#endif
    default: return "?";
    }
}

/* "0x" and 8 hex digits (ARM is 32 bit; a wider value keeps all its digits) */
size_t crash_put_hex(char *b, size_t o, size_t n, unsigned long long v)
{
    static const char hex[] = "0123456789abcdef";
    char t[17];
    int k = 0;
    do { t[k++] = hex[v & 15]; v >>= 4; } while (v && k < 16);
    while (k < 8) t[k++] = '0';
    o = put(b, o, n, "0x");
    while (k && o + 1 < n) b[o++] = t[--k];
    b[o] = 0;
    return o;
}

/* Copies the lines of a /proc/<pid>/maps text whose permissions contain 'x' (the code of the binary and of every
 * library: enough to turn pc, lr and bare frame addresses into module+offset). Fed in chunks; line and len carry an
 * unfinished line from one chunk to the next. Returns the bytes written to out. Signal-safe, used by the handler and
 * by tests. */
size_t crash_maps_filter(const char *chunk, size_t n, char *line, size_t cap, size_t *len, char *out, size_t out_cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char ch = chunk[i];
        if (*len + 1 < cap) line[(*len)++] = ch;
        if (ch != '\n') continue;
        if (line[*len - 1] != '\n') line[*len - 1] = '\n';   /* an overlong line keeps its start */
        /* "start-end perms offset dev inode path": perms are the second field */
        size_t p = 0;
        while (p < *len && line[p] != ' ') p++;
        if (p + 4 < *len && line[p + 3] == 'x' && o + *len <= out_cap) {
            memcpy(out + o, line, *len);
            o += *len;
        }
        *len = 0;
    }
    return o;
}

static void wr(int fd, const char *s, size_t n)
{
    while (n > 0) {
        long w = (long)write(fd, s, (unsigned)n);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}

#ifdef CRASH_SIGINFO
static void copy_maps(int fd)
{
    int m = open("/proc/self/maps", O_RDONLY);
    if (m < 0) return;
    static char chunk[1024], line[320], out[1400];   /* static: no stack growth inside the handler */
    size_t len = 0;
    wr(fd, "\nMaps:\n", 7);
    for (;;) {
        long r = (long)read(m, chunk, sizeof chunk);
        if (r <= 0) break;
        size_t o = crash_maps_filter(chunk, (size_t)r, line, sizeof line, &len, out, sizeof out);
        wr(fd, out, o);
    }
    close(m);
}
#endif

#ifdef CRASH_SIGINFO
static void on_signal(int sig, siginfo_t *si, void *ucv)
#else
static void on_signal(int sig)
#endif
{
    if (!in_crash) {
        in_crash = 1;
#ifdef SHRUG_DESKTOP
        int fd = _open(crash_path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0644);
#else
        int fd = open(crash_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
        if (fd >= 0) {
            char b[160];
            size_t o = crash_format_time((long long)time(NULL), b, sizeof b);
            wr(fd, b, o);
            wr(fd, crash_head, strlen(crash_head));
            o = put(b, 0, sizeof b, "Thread: ");
            o = app_is_main_thread() ? put(b, o, sizeof b, "main") : put(b, o, sizeof b, "worker");
            o = put(b, o, sizeof b, "\n\nSignal ");
            o = put_num(b, o, sizeof b, sig, 1);
            o = put(b, o, sizeof b, " (");
            o = put(b, o, sizeof b, sig_name(sig));
            o = put(b, o, sizeof b, ")\n");
            wr(fd, b, o);
#ifdef CRASH_SIGINFO
            if (si) {
                o = put(b, 0, sizeof b, "Fault address: ");
                o = crash_put_hex(b, o, sizeof b, (unsigned long long)(uintptr_t)si->si_addr);
                o = put(b, o, sizeof b, "\n");
                wr(fd, b, o);
            }
#ifdef CRASH_ARM_REGS
            if (ucv) {
                const mcontext_t *mc = &((const ucontext_t *)ucv)->uc_mcontext;
                const unsigned long v[] = { mc->arm_r0, mc->arm_r1, mc->arm_r2, mc->arm_r3, mc->arm_r4, mc->arm_r5,
                                            mc->arm_r6, mc->arm_r7, mc->arm_r8, mc->arm_r9, mc->arm_r10, mc->arm_fp,
                                            mc->arm_ip, mc->arm_sp, mc->arm_lr, mc->arm_pc, mc->arm_cpsr };
                static const char *const nm[] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10",
                                                  "fp", "ip", "sp", "lr", "pc", "cpsr" };
                wr(fd, "Registers:", 10);
                for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
                    o = put(b, 0, sizeof b, " ");
                    o = put(b, o, sizeof b, nm[i]);
                    o = put(b, o, sizeof b, "=");
                    o = crash_put_hex(b, o, sizeof b, v[i]);
                    wr(fd, b, o);
                }
                wr(fd, "\n", 1);
            }
#endif
#endif
#ifdef CRASH_BACKTRACE
            void *frames[64];
            int nf = backtrace(frames, 64);
            backtrace_symbols_fd(frames, nf, fd);
#endif
#ifdef CRASH_SIGINFO
            copy_maps(fd);
#endif
#ifdef SHRUG_DESKTOP
            _close(fd);
#else
            fsync(fd);
            close(fd);
#endif
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

REGISTER_INIT(crash_init, 1);
int crash_init(void)
{
    fs_join(crash_path, sizeof crash_path, app_data_dir(), "last_crash.txt");
    snprintf(crash_head, sizeof crash_head, "Version: %s\nBuild: %s\nDevice: %s\n", app_version(), SHRUG_BUILD_ID,
             app_is_tv() ? "LG webOS TV" : "PC");
#ifdef CRASH_BACKTRACE
    void *warm[1];
    backtrace(warm, 1);               /* loads libgcc_s now: the first call may allocate, not allowed in the handler */
#endif
    for (size_t i = 0; i < sizeof SIGS / sizeof SIGS[0]; i++) {
#ifdef SHRUG_DESKTOP
        signal(SIGS[i], on_signal);
#else
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
#ifdef CRASH_SIGINFO
        sa.sa_sigaction = on_signal;
        sa.sa_flags = SA_RESETHAND | SA_SIGINFO;
#else
        sa.sa_handler = on_signal;
        sa.sa_flags = SA_RESETHAND;
#endif
        sigemptyset(&sa.sa_mask);
        sigaction(SIGS[i], &sa, NULL);
#endif
    }
    return 0;
}

#ifdef SHRUG_DESKTOP
const char *crash__path(void) { return crash_path; }
#endif
