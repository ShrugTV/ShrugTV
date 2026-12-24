/*
 * Crash file (P31; login_misc.md 10, login_misc-23; Android telemetry/CrashReporter.kt;,
 * #600).
 *
 * A fatal signal (SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT; TV and Android), an unhandled exception or abort()
 * (Windows) appends a record to <data dir>/last_crash.txt, and so does crashwatch.c's watchdog for a main thread that
 * hangs. A record:
 *   Time: 2026-12-07T10:15:30Z          (UTC instant; every record starts with this line)
 *   Version: 0.6.0
 *   Build: 48177b8c1d                   (the commit, "+<stamp>" for a build with open edits; names the symbol map)
 *   Device: LG webOS TV / Android TV / Windows PC / PC
 *   Thread: main (shrugtv, tid 812)     (main or worker, then the kernel's thread name and id where there are some)
 *   <blank line>
 *   Signal 11 (SIGSEGV)  |  Exception 0xc0000005 (ACCESS_VIOLATION)  |  Freeze: main thread busy for 5012 ms
 *   Fault address: 0x00000109
 *   Registers: r0=0x... ... pc=0x... cpsr=0x...   (ARM, AArch64, x86-64 Windows: the interrupted context)
 *   then the stack: glibc backtrace_symbols_fd on the TV (module+offset or a bare address), the unwound frames on
 *   Windows ("module(+0xrva) [0xabs]"), none on Android (bionic has no backtrace before API 33; debuggerd writes its
 *   tombstone after us, see below),
 *   Scan: 0x... 0x...                   (stack words from sp that point into the app's own code: return address
 *                                        candidates when the unwinder stops, e.g. in a leaf of libcurl)
 *   Maps:                               (the executable mappings: TV/Android /proc/self/maps, Windows the modules)
 * A freeze the app came back from gets "Freeze ended after <ms> ms" appended.
 *
 * Hardening: the old handler of every signal is kept and the signal goes on to it after the
 * record, not to SIG_DFL, so Android's debuggerd still writes its tombstone and the logcat backtrace; a fault returns
 * and faults again for it, abort() and raise() are raised again. SA_ONSTACK with an alternate stack on the main thread
 * (here) and on the long-lived threads (crash_thread_enter(), crash.h): a stack overflow still writes. RLIMIT_CORE = 0:
 * no core file fills the TV's storage. Records are appended; the file moves to last_crash.txt.1 past 256 KiB
 * (crashwatch.c at start). A second crashing thread waits up to 2 s for the first record.
 *
 * Only async-signal-safe calls in the handlers: the paths and the fixed lines are prepared at start; the time is
 * formatted by hand from time(); /proc/self/maps is read with open/read. Windows: an exception filter runs on the
 * crashing thread (SetThreadStackGuarantee leaves it 32 KiB after a stack overflow) and unwinds with
 * RtlVirtualUnwind. Nothing is sent anywhere; tools/crash_resolve.py names the functions.
 */
#include "crash.h"

#include "app.h"
#include "fsutil.h"
#include "reg.h"

#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define CRASH_WIN 1
#include <windows.h>
#else
#define CRASH_POSIX 1
#include <errno.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__linux__)
#define CRASH_LINUX 1
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>
#endif
#if defined(__GLIBC__)
#include <execinfo.h>
#define CRASH_BACKTRACE 1
#endif
#endif
#ifndef SHRUG_BUILD_ID
#define SHRUG_BUILD_ID "unknown"      /* tools/build.py sets it for the TV build */
#endif

static char crash_path[600];
static char crash_head[256];          /* "Version: ...\nBuild: ...\nDevice: ...\n" */
static volatile long in_crash, crash_done;
static long long main_tid;            /* the kernel's id of the main thread (Linux gettid, Windows thread id) */

/* ---------------------------------------------------------------- pure helpers */

static size_t put(char *b, size_t o, size_t n, const char *s)
{
    while (*s && o + 1 < n) b[o++] = *s++;
    if (o < n) b[o] = 0;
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
    if (o < n) b[o] = 0;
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

/* 8 hex digits at least, no "0x" */
static size_t put_hex_bare(char *b, size_t o, size_t n, unsigned long long v)
{
    static const char hex[] = "0123456789abcdef";
    char t[17];
    int k = 0;
    do { t[k++] = hex[v & 15]; v >>= 4; } while (v && k < 16);
    while (k < 8) t[k++] = '0';
    while (k && o + 1 < n) b[o++] = t[--k];
    if (o < n) b[o] = 0;
    return o;
}

/* "0x" and 8 hex digits (ARM is 32 bit; a wider value keeps all its digits) */
size_t crash_put_hex(char *b, size_t o, size_t n, unsigned long long v)
{
    return put_hex_bare(b, put(b, o, n, "0x"), n, v);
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

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void crash_maps_find(const char *chunk, size_t n, char *line, size_t cap, size_t *len, uintptr_t addr,
                     uintptr_t *lo, uintptr_t *hi)
{
    for (size_t i = 0; i < n; i++) {
        char ch = chunk[i];
        if (*len + 1 < cap) line[(*len)++] = ch;
        if (ch != '\n') continue;
        unsigned long long a = 0, b = 0;
        size_t p = 0;
        int v;
        while (p < *len && (v = hexval(line[p])) >= 0) { a = a * 16 + (unsigned)v; p++; }
        if (p < *len && line[p] == '-') {
            p++;
            size_t q = p;
            while (p < *len && (v = hexval(line[p])) >= 0) { b = b * 16 + (unsigned)v; p++; }
            /* only a readable mapping counts: a thread stack's guard page (---p) holds sp after an overflow, and
             * scanning from there would fault inside the handler and kill the process before pass_on() */
            if (p > q && a <= addr && addr < b && p + 1 < *len && line[p] == ' ' && line[p + 1] == 'r') {
                *lo = (uintptr_t)a;
                *hi = (uintptr_t)b;
            }
        }
        *len = 0;
    }
}

size_t crash_scan(const uintptr_t *words, size_t n, uintptr_t lo, uintptr_t hi, uintptr_t *out, size_t max)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k < max; i++)
        if (words[i] >= lo && words[i] < hi) out[k++] = words[i];
    return k;
}

/* "Signal"/"Exception" lines make a crash; "Freeze:" opens a freeze, "Freeze ended" closes it (crash.h) */
int crash_classify(const char *text)
{
    if (!text || !*text) return 0;
    int crash = 0, open_freeze = 0, any_freeze = 0;
    for (const char *p = text; p && *p; ) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if ((n > 7 && !strncmp(p, "Signal ", 7)) || (n > 10 && !strncmp(p, "Exception ", 10))) crash = 1;
        else if (n > 7 && !strncmp(p, "Freeze:", 7)) { open_freeze = 1; any_freeze = 1; }
        else if (n > 13 && !strncmp(p, "Freeze ended ", 13)) open_freeze = 0;
        p = nl ? nl + 1 : NULL;
    }
    return crash ? 1 : open_freeze ? 2 : any_freeze ? 3 : 0;
}

/* ---------------------------------------------------------------- writing */

#ifdef CRASH_WIN
typedef HANDLE CFd;
#define CFD_BAD INVALID_HANDLE_VALUE
static wchar_t crash_wpath[600];
static void wr(CFd fd, const char *s, size_t n)
{
    while (n > 0) {
        DWORD w = 0;
        if (!WriteFile(fd, s, (DWORD)n, &w, NULL) || !w) return;
        s += w;
        n -= w;
    }
}
static CFd open_append(void)
{
    return crash_wpath[0] ? CreateFileW(crash_wpath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : CFD_BAD;
}
static void close_fd(CFd fd) { FlushFileBuffers(fd); CloseHandle(fd); }
#else
typedef int CFd;
#define CFD_BAD (-1)
static void wr(CFd fd, const char *s, size_t n)
{
    while (n > 0) {
        long w = (long)write(fd, s, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}
static CFd open_append(void) { return crash_path[0] ? open(crash_path, O_WRONLY | O_CREAT | O_APPEND, 0644) : -1; }
static void close_fd(CFd fd) { fsync(fd); close(fd); }
#endif

static void wrs(CFd fd, const char *s) { wr(fd, s, strlen(s)); }

/* Time, the fixed head, "Thread: main (name, tid n)\n\n" */
static void write_head(CFd fd, int main_thread)
{
    char b[200];
    size_t o = crash_format_time((long long)time(NULL), b, sizeof b);
    wr(fd, "\n", 1);                  /* a blank line between records */
    wr(fd, b, o);
    wrs(fd, crash_head);
    o = put(b, 0, sizeof b, "Thread: ");
    o = put(b, o, sizeof b, main_thread ? "main" : "worker");
#if defined(CRASH_LINUX)
    char name[17] = "";
    if (main_thread != 2) prctl(PR_GET_NAME, (unsigned long)name, 0, 0, 0);   /* 2 = written by the watchdog */
    o = put(b, o, sizeof b, " (");
    if (name[0]) { o = put(b, o, sizeof b, name); o = put(b, o, sizeof b, ", "); }
    o = put(b, o, sizeof b, "tid ");
    o = put_num(b, o, sizeof b, main_thread == 2 ? main_tid : (long long)syscall(SYS_gettid), 1);
    o = put(b, o, sizeof b, ")");
#elif defined(CRASH_WIN)
    o = put(b, o, sizeof b, " (tid ");
    o = put_num(b, o, sizeof b, main_thread == 2 ? main_tid : (long long)GetCurrentThreadId(), 1);
    o = put(b, o, sizeof b, ")");
#endif
    o = put(b, o, sizeof b, "\n\n");
    wr(fd, b, o);
}

__attribute__((unused))           /* the emulator (x86) shows no registers */
static void write_regs(CFd fd, const char *const *nm, const unsigned long long *v, size_t n)
{
    char b[48];
    wr(fd, "Registers:", 10);
    for (size_t i = 0; i < n; i++) {
        size_t o = put(b, 0, sizeof b, " ");
        o = put(b, o, sizeof b, nm[i]);
        o = put(b, o, sizeof b, "=");
        o = crash_put_hex(b, o, sizeof b, v[i]);
        wr(fd, b, o);
    }
    wr(fd, "\n", 1);
}

static void write_scan_line(CFd fd, const uintptr_t *words, size_t n, uintptr_t lo, uintptr_t hi)
{
    static uintptr_t got[48];         /* static: no stack growth inside the handler */
    size_t k = crash_scan(words, n, lo, hi, got, sizeof got / sizeof got[0]);
    if (!k) return;
    char b[24];
    wr(fd, "Scan:", 5);
    for (size_t i = 0; i < k; i++) {
        size_t o = put(b, 0, sizeof b, " ");
        o = crash_put_hex(b, o, sizeof b, got[i]);
        wr(fd, b, o);
    }
    wr(fd, "\n", 1);
}

enum { SCAN_BYTES = 64 * 1024 };      /* stack read from sp upwards at most */

/* ---------------------------------------------------------------- TV, Android */

#ifdef CRASH_POSIX
static const int SIGS[] = { SIGSEGV, SIGFPE, SIGILL, SIGABRT, SIGBUS };
#define N_SIGS (sizeof SIGS / sizeof SIGS[0])
static struct sigaction old_sa[N_SIGS];
static int dump_sig_ok;               /* SIGUSR2 was free and is ours: the watchdog asks the main thread for its stack */
static volatile CFd dump_fd = -1;
static volatile long dump_state;      /* 0 idle, 1 asked, 2 writing, 3 done */

static const char *sig_name(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGFPE: return "SIGFPE";
    case SIGILL: return "SIGILL";
    case SIGABRT: return "SIGABRT";
    case SIGBUS: return "SIGBUS";
    default: return "?";
    }
}

#ifdef CRASH_LINUX
/* The executable mappings, then the stack mapping around sp and the app's own code mapping in one more pass. */
static void copy_maps(CFd fd)
{
    int m = open("/proc/self/maps", O_RDONLY);
    if (m < 0) return;
    static char chunk[1024], line[320], out[1400];   /* static: no stack growth inside the handler */
    size_t len = 0;
    wr(fd, "\nMaps:\n", 7);
    for (;;) {
        long r = (long)read(m, chunk, sizeof chunk);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        size_t o = crash_maps_filter(chunk, (size_t)r, line, sizeof line, &len, out, sizeof out);
        wr(fd, out, o);
    }
    close(m);
}

static void scan_stack(CFd fd, uintptr_t sp)
{
    if (!sp) return;
    int m = open("/proc/self/maps", O_RDONLY);
    if (m < 0) return;
    static char chunk[1024], l1[320], l2[320], l3[320];
    size_t n1 = 0, n2 = 0, n3 = 0;
    uintptr_t slo = 0, shi = 0, clo = 0, chi = 0, glo = 0, ghi = 0, code = (uintptr_t)&crash_put_hex;
    uintptr_t above = (sp | 4095u) + 1;   /* the page above sp: the stack itself when sp sits in a 4 KiB guard page */
    for (;;) {
        long r = (long)read(m, chunk, sizeof chunk);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        crash_maps_find(chunk, (size_t)r, l1, sizeof l1, &n1, sp, &slo, &shi);
        crash_maps_find(chunk, (size_t)r, l2, sizeof l2, &n2, code & ~(uintptr_t)1, &clo, &chi);
        if (above) crash_maps_find(chunk, (size_t)r, l3, sizeof l3, &n3, above, &glo, &ghi);
    }
    close(m);
    uintptr_t from = sp & ~(uintptr_t)(sizeof(uintptr_t) - 1);
    /* sp in no readable mapping (crash_maps_find skips ---p): after a stack overflow on a thread it sits in the guard
     * page; scan the stack from just above it, never the unreadable page itself */
    if (!shi && ghi && glo == above) { from = glo; shi = ghi; }
    if (!shi || !chi) return;
    uintptr_t to = shi;
    if (to - from > SCAN_BYTES) to = from + SCAN_BYTES;
    write_scan_line(fd, (const uintptr_t *)from, (to - from) / sizeof(uintptr_t), clo, chi);
}

/* Registers of the interrupted context; returns its sp (0 when unknown) */
static uintptr_t regs_of(CFd fd, void *ucv)
{
    if (!ucv) return 0;
#if defined(__arm__)
    const mcontext_t *mc = &((const ucontext_t *)ucv)->uc_mcontext;
    const unsigned long long v[] = { mc->arm_r0, mc->arm_r1, mc->arm_r2, mc->arm_r3, mc->arm_r4, mc->arm_r5,
                                     mc->arm_r6, mc->arm_r7, mc->arm_r8, mc->arm_r9, mc->arm_r10, mc->arm_fp,
                                     mc->arm_ip, mc->arm_sp, mc->arm_lr, mc->arm_pc, mc->arm_cpsr };
    static const char *const nm[] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10",
                                      "fp", "ip", "sp", "lr", "pc", "cpsr" };
    write_regs(fd, nm, v, sizeof v / sizeof v[0]);
    return (uintptr_t)mc->arm_sp;
#elif defined(__aarch64__)
    const mcontext_t *mc = &((const ucontext_t *)ucv)->uc_mcontext;
    static const char *const nm[] = { "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                                      "x13", "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21", "x22", "x23",
                                      "x24", "x25", "x26", "x27", "x28", "fp", "lr", "sp", "pc", "pstate" };
    unsigned long long v[34];
    for (int i = 0; i < 31; i++) v[i] = mc->regs[i];
    v[31] = mc->sp;
    v[32] = mc->pc;
    v[33] = mc->pstate;
    write_regs(fd, nm, v, 34);
    return (uintptr_t)mc->sp;
#elif defined(__x86_64__) && defined(REG_RSP)
    const greg_t *g = ((const ucontext_t *)ucv)->uc_mcontext.gregs;
    static const char *const nm[] = { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10",
                                      "r11", "r12", "r13", "r14", "r15", "rip" };
    const unsigned long long v[] = { g[REG_RAX], g[REG_RBX], g[REG_RCX], g[REG_RDX], g[REG_RSI], g[REG_RDI],
                                     g[REG_RBP], g[REG_RSP], g[REG_R8], g[REG_R9], g[REG_R10], g[REG_R11],
                                     g[REG_R12], g[REG_R13], g[REG_R14], g[REG_R15], g[REG_RIP] };
    write_regs(fd, nm, v, sizeof v / sizeof v[0]);
    return (uintptr_t)g[REG_RSP];
#else
    (void)fd;
    return 0;
#endif
}
#endif

static int sig_index(int sig)
{
    for (size_t i = 0; i < N_SIGS; i++)
        if (SIGS[i] == sig) return (int)i;
    return -1;
}

/* After the record: the old handler gets the signal (debuggerd on Android, SIG_DFL on the TV). A fault the kernel
 * raised returns and faults again with its real siginfo; abort(), raise() and kill() are raised again. */
static void pass_on(int sig, const siginfo_t *si)
{
    int k = sig_index(sig);
    struct sigaction sa;
    if (k >= 0) sa = old_sa[k];
    if (k < 0 || (!(sa.sa_flags & SA_SIGINFO) && sa.sa_handler == SIG_IGN)) {
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
    }
    sigaction(sig, &sa, NULL);
    if (si && si->si_code > 0 && sig != SIGABRT) return;
    raise(sig);                       /* blocked in here: delivered to the old handler when this one returns */
}

static void on_fatal(int sig, siginfo_t *si, void *ucv)
{
    int saved = errno;
    if (!__sync_lock_test_and_set(&in_crash, 1)) {
        CFd fd = open_append();
        if (fd >= 0) {
            char b[160];
            write_head(fd, app_is_main_thread());
            size_t o = put(b, 0, sizeof b, "Signal ");
            o = put_num(b, o, sizeof b, sig, 1);
            o = put(b, o, sizeof b, " (");
            o = put(b, o, sizeof b, sig_name(sig));
            o = put(b, o, sizeof b, ")\n");
            wr(fd, b, o);
            if (si && si->si_code > 0) {     /* raise()/kill() carry a pid there, no address */
                o = put(b, 0, sizeof b, "Fault address: ");
                o = crash_put_hex(b, o, sizeof b, (unsigned long long)(uintptr_t)si->si_addr);
                o = put(b, o, sizeof b, "\n");
                wr(fd, b, o);
            }
#ifdef CRASH_LINUX
            uintptr_t sp = regs_of(fd, ucv);
#endif
#ifdef CRASH_BACKTRACE
            void *frames[64];
            int nf = backtrace(frames, 64);
            backtrace_symbols_fd(frames, nf, fd);
#endif
#ifdef CRASH_LINUX
            scan_stack(fd, sp);
            copy_maps(fd);
#else
            (void)ucv;
#endif
            close_fd(fd);
        }
        crash_done = 1;
    } else {
        /* another thread writes its record: give it up to 2 s before this signal ends the process */
        for (int i = 0; i < 200 && !crash_done; i++) {
            struct timespec ts = { 0, 10 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
    }
    pass_on(sig, si);
    errno = saved;
}

/* SIGUSR2 from the watchdog: the main thread writes its own registers, backtrace and scan into dump_fd */
static void on_dump(int sig, siginfo_t *si, void *ucv)
{
    (void)sig;
    (void)si;
    int saved = errno;
    if (__sync_bool_compare_and_swap(&dump_state, 1, 2)) {
        CFd fd = dump_fd;
#ifdef CRASH_LINUX
        uintptr_t sp = regs_of(fd, ucv);
#else
        (void)ucv;
#endif
#ifdef CRASH_BACKTRACE
        void *frames[64];
        int nf = backtrace(frames, 64);
        backtrace_symbols_fd(frames, nf, fd);
#endif
#ifdef CRASH_LINUX
        scan_stack(fd, sp);
#endif
        dump_state = 3;
    }
    errno = saved;
}

static void freeze_stack(CFd fd)
{
#ifdef CRASH_LINUX
    if (!dump_sig_ok || !main_tid) return;
    dump_fd = fd;
    dump_state = 1;
    if (syscall(SYS_tgkill, (long)getpid(), (long)main_tid, SIGUSR2) != 0) { dump_state = 0; return; }
    for (int i = 0; i < 200 && dump_state != 3; i++) {       /* up to 2 s */
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
        if (i == 99 && __sync_bool_compare_and_swap(&dump_state, 1, 0)) break;   /* not taken within 1 s */
    }
    if (dump_state == 0) wrs(fd, "(the main thread did not take the signal within 1 s)\n");
    dump_state = 0;
#else
    (void)fd;
#endif
}

static void install(void)
{
    struct rlimit rl = { 0, 0 };
    setrlimit(RLIMIT_CORE, &rl);      /* no core file on the TV's storage */
    crash_thread_enter();             /* the main thread's alternate stack */
    for (size_t i = 0; i < N_SIGS; i++) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_fatal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGS[i], &sa, &old_sa[i]) != 0) memset(&old_sa[i], 0, sizeof old_sa[i]);
    }
    struct sigaction cur;
    if (sigaction(SIGUSR2, NULL, &cur) == 0 && !(cur.sa_flags & SA_SIGINFO) && cur.sa_handler == SIG_DFL) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_dump;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        dump_sig_ok = sigaction(SIGUSR2, &sa, NULL) == 0;
    }
#ifdef CRASH_LINUX
    main_tid = (long long)syscall(SYS_gettid);
#endif
}

static void write_maps(CFd fd)
{
#ifdef CRASH_LINUX
    copy_maps(fd);
#else
    (void)fd;
#endif
}
#endif /* CRASH_POSIX */

/* ---------------------------------------------------------------- Windows */

#ifdef CRASH_WIN
static HANDLE main_thread;            /* a real handle (suspend, context) for the watchdog */
static DWORD64 main_stack_base;
static uintptr_t text_lo, text_hi;    /* the exe's .text */
static LPTOP_LEVEL_EXCEPTION_FILTER old_filter;
static void (*old_abort)(int);
static _Alignas(16) CONTEXT ctx_copy; /* static: no 1.2 KB on an overflowed stack; one record at a time */
static uintptr_t stack_copy[SCAN_BYTES / sizeof(uintptr_t)];
static struct { uintptr_t base, size; char name[96]; } mods[16];
static int n_mods;

static void exe_text(void)
{
    const unsigned char *base = (const unsigned char *)GetModuleHandleW(NULL);
    if (!base) return;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!memcmp(s->Name, ".text", 6)) {
            text_lo = (uintptr_t)base + s->VirtualAddress;
            text_hi = text_lo + s->Misc.VirtualSize;
        }
    }
}

/* The module holding addr into mods[] (once each); its index, -1 when none */
static int module_of(uintptr_t addr)
{
    for (int i = 0; i < n_mods; i++)
        if (addr >= mods[i].base && addr < mods[i].base + mods[i].size) return i;
    HMODULE h = NULL;
    if (n_mods >= 16 || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &h) || !h)
        return -1;
    const unsigned char *base = (const unsigned char *)h;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    wchar_t w[MAX_PATH];
    DWORD n = GetModuleFileNameW(h, w, MAX_PATH);
    const wchar_t *slash = w;
    for (DWORD i = 0; i < n; i++)
        if (w[i] == L'\\' || w[i] == L'/') slash = w + i + 1;
    int k = n_mods++;
    mods[k].base = (uintptr_t)base;
    mods[k].size = nt->OptionalHeader.SizeOfImage;
    if (WideCharToMultiByte(CP_UTF8, 0, slash, -1, mods[k].name, sizeof mods[k].name, NULL, NULL) <= 0)
        put(mods[k].name, 0, sizeof mods[k].name, "?");
    return k;
}

static void write_frame(CFd fd, uintptr_t pc)
{
    char b[160];
    int k = module_of(pc);
    size_t o = put(b, 0, sizeof b, k >= 0 ? mods[k].name : "?");
    if (k >= 0) {
        o = put(b, o, sizeof b, "(+");
        o = crash_put_hex(b, o, sizeof b, pc - mods[k].base);
        o = put(b, o, sizeof b, ")");
    }
    o = put(b, o, sizeof b, " [");
    o = crash_put_hex(b, o, sizeof b, pc);
    o = put(b, o, sizeof b, "]\n");
    wr(fd, b, o);
}

/* "start-end r-xp 00000000 00:00 0 name" like a maps line, so crash_resolve.py reads both */
static void write_mods(CFd fd)
{
    char b[200];
    if (text_lo) module_of(text_lo);
    wr(fd, "\nMaps:\n", 7);
    for (int i = 0; i < n_mods; i++) {
        size_t o = put_hex_bare(b, 0, sizeof b, mods[i].base);
        o = put(b, o, sizeof b, "-");
        o = put_hex_bare(b, o, sizeof b, mods[i].base + mods[i].size);
        o = put(b, o, sizeof b, " r-xp 00000000 00:00 0 ");
        o = put(b, o, sizeof b, mods[i].name);
        o = put(b, o, sizeof b, "\n");
        wr(fd, b, o);
    }
}

static void win_regs(CFd fd, const CONTEXT *c)
{
    static const char *const nm[] = { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10",
                                      "r11", "r12", "r13", "r14", "r15", "rip", "eflags" };
    const unsigned long long v[] = { c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp, c->R8, c->R9,
                                     c->R10, c->R11, c->R12, c->R13, c->R14, c->R15, c->Rip, c->EFlags };
    write_regs(fd, nm, v, sizeof v / sizeof v[0]);
}

/* Unwinds ctx_copy on this thread's own stack: RtlVirtualUnwind where the function has unwind data, a leaf pops its
 * return address */
static void win_unwind(CFd fd)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    DWORD64 lo = (DWORD64)tib->StackLimit, hi = (DWORD64)tib->StackBase;
    for (int i = 0; i < 64 && ctx_copy.Rip; i++) {
        DWORD64 pc = ctx_copy.Rip, base = 0;
        write_frame(fd, (uintptr_t)pc);
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(pc, &base, NULL);
        if (f) {
            PVOID hd = NULL;
            DWORD64 est = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, pc, f, &ctx_copy, &hd, &est, NULL);
        } else {
            if (ctx_copy.Rsp < lo || ctx_copy.Rsp + 8 > hi) break;
            ctx_copy.Rip = *(DWORD64 *)ctx_copy.Rsp;
            ctx_copy.Rsp += 8;
        }
        if (ctx_copy.Rsp < lo || ctx_copy.Rsp >= hi) break;
    }
}

static void win_scan(CFd fd, DWORD64 rsp)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    DWORD64 hi = (DWORD64)tib->StackBase;
    if (rsp < (DWORD64)tib->StackLimit || rsp >= hi) return;
    DWORD64 from = rsp & ~7ull, to = hi - from > SCAN_BYTES ? from + SCAN_BYTES : hi;
    write_scan_line(fd, (const uintptr_t *)from, (size_t)(to - from) / 8, text_lo, text_hi);
}

static const char *exc_name(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "ACCESS_VIOLATION";
    case EXCEPTION_STACK_OVERFLOW: return "STACK_OVERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_IN_PAGE_ERROR: return "IN_PAGE_ERROR";
    case EXCEPTION_PRIV_INSTRUCTION: return "PRIV_INSTRUCTION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "DATATYPE_MISALIGNMENT";
    case 0xC0000409: return "STACK_BUFFER_OVERRUN";
    case 0xC0000374: return "HEAP_CORRUPTION";
    default: return "?";
    }
}

static void win_record(const char *what_line, const EXCEPTION_RECORD *er, const CONTEXT *c)
{
    CFd fd = open_append();
    if (fd == CFD_BAD) return;
    char b[160];
    write_head(fd, app_is_main_thread());
    wrs(fd, what_line);
    if (er) {
        uintptr_t fa = (uintptr_t)er->ExceptionAddress;
        if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
            fa = (uintptr_t)er->ExceptionInformation[1];
        size_t o = put(b, 0, sizeof b, "Fault address: ");
        o = crash_put_hex(b, o, sizeof b, fa);
        if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
            o = put(b, o, sizeof b, er->ExceptionInformation[0] == 1 ? " (write)" : er->ExceptionInformation[0] == 8 ?
                    " (execute)" : " (read)");
        o = put(b, o, sizeof b, "\n");
        wr(fd, b, o);
    }
    ctx_copy = *c;
    win_regs(fd, &ctx_copy);
    win_unwind(fd);
    win_scan(fd, c->Rsp);
    write_mods(fd);
    close_fd(fd);
}

static LONG WINAPI on_exception(EXCEPTION_POINTERS *ep)
{
    if (!InterlockedExchange(&in_crash, 1)) {
        char b[96];
        DWORD code = ep->ExceptionRecord->ExceptionCode;
        size_t o = put(b, 0, sizeof b, "Exception ");
        o = crash_put_hex(b, o, sizeof b, code);
        o = put(b, o, sizeof b, " (");
        o = put(b, o, sizeof b, exc_name(code));
        o = put(b, o, sizeof b, ")\n");
        win_record(b, ep->ExceptionRecord, ep->ContextRecord);
        crash_done = 1;
    } else {
        for (int i = 0; i < 200 && !crash_done; i++) Sleep(10);
    }
    return old_filter ? old_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

static void on_abort(int sig)
{
    if (!InterlockedExchange(&in_crash, 1)) {
        CONTEXT c;
        RtlCaptureContext(&c);
        win_record("Signal 22 (SIGABRT)\n", NULL, &c);
        crash_done = 1;
    }
    signal(sig, old_abort && old_abort != SIG_ERR && old_abort != SIG_IGN ? old_abort : SIG_DFL);
    raise(sig);
}

static void freeze_stack(CFd fd)
{
    if (!main_thread) return;
    ctx_copy.ContextFlags = CONTEXT_FULL;
    size_t nw = 0;
    /* Between suspend and resume: no lock, no allocation (the main thread may hold the heap lock) - only the copy */
    if (SuspendThread(main_thread) == (DWORD)-1) return;
    if (GetThreadContext(main_thread, &ctx_copy) && ctx_copy.Rsp < main_stack_base) {
        DWORD64 from = ctx_copy.Rsp & ~7ull, to = main_stack_base - from > SCAN_BYTES ? from + SCAN_BYTES :
                                                                                       main_stack_base;
        nw = (size_t)(to - from) / 8;
        memcpy(stack_copy, (const void *)from, nw * 8);
    } else {
        ctx_copy.Rip = 0;
    }
    ResumeThread(main_thread);
    if (!ctx_copy.Rip) return;
    win_regs(fd, &ctx_copy);
    write_frame(fd, (uintptr_t)ctx_copy.Rip);
    write_scan_line(fd, stack_copy, nw, text_lo, text_hi);
}

static void install(void)
{
    MultiByteToWideChar(CP_UTF8, 0, crash_path, -1, crash_wpath, (int)(sizeof crash_wpath / sizeof crash_wpath[0]));
    exe_text();
    main_tid = (long long)GetCurrentThreadId();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &main_thread,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    main_stack_base = (DWORD64)((NT_TIB *)NtCurrentTeb())->StackBase;
    ULONG guarantee = 32 * 1024;      /* room for the filter after a stack overflow */
    SetThreadStackGuarantee(&guarantee);
    old_filter = SetUnhandledExceptionFilter(on_exception);
    old_abort = signal(SIGABRT, on_abort);
}

static void write_maps(CFd fd) { write_mods(fd); }
#endif /* CRASH_WIN */

/* ---------------------------------------------------------------- the watchdog's records (crashwatch.c) */

void crash_write_freeze(unsigned stuck_ms)
{
    CFd fd = open_append();
    if (fd == CFD_BAD) return;
    char b[120];
    write_head(fd, 2);
    size_t o = put(b, 0, sizeof b, "Freeze: main thread busy for ");
    o = put_num(b, o, sizeof b, stuck_ms, 1);
    o = put(b, o, sizeof b, " ms\n");
    wr(fd, b, o);
    freeze_stack(fd);
    write_maps(fd);
    close_fd(fd);
}

void crash_freeze_ended(unsigned stuck_ms)
{
    CFd fd = open_append();
    if (fd == CFD_BAD) return;
    char b[80];
    size_t o = put(b, 0, sizeof b, "Freeze ended after ");
    o = put_num(b, o, sizeof b, stuck_ms, 1);
    o = put(b, o, sizeof b, " ms\n");
    wr(fd, b, o);
    close_fd(fd);
}

const char *crash_file_path(void) { return crash_path; }

REGISTER_INIT(crash_init, 1);
int crash_init(void)
{
    fs_join(crash_path, sizeof crash_path, app_data_dir(), "last_crash.txt");
    snprintf(crash_head, sizeof crash_head, "Version: %s\nBuild: %s\nDevice: %s\n", app_version(), SHRUG_BUILD_ID,
#if defined(SHRUG_WINDOWS)
             "Windows PC");                   /* */
#elif defined(__ANDROID__)
             "Android TV");
#else
             app_is_tv() ? "LG webOS TV" : "PC");
#endif
#ifdef CRASH_BACKTRACE
    void *warm[1];
    backtrace(warm, 1);               /* loads libgcc_s now: the first call may allocate, not allowed in the handler */
#endif
    install();
    return 0;
}

#ifdef SHRUG_DESKTOP
#endif
