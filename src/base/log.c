/*
 * App log (log.h): stderr plus an in-memory ring of the last 5 000 lines for the companion's /api/log, with the
 * redaction of the Android app's AppLog (companion-13). The ring holds only redacted text.
 *
 * AppLog.redact runs five ICU regexes in this order; each is ported below by hand with the same semantics:
 *   1 (?i)(bearer|oauth)[ :]+[A-Za-z0-9._~+/=-]{8,}                                                       -> $1 ***
 *   2 (?i)\b(access_token|refresh_token|client_secret|password|passwd|token)(["']?\s*[=:]\s*["']?)[^\s"'&,;}]+
 *                                                                                                          -> $1$2***
 *   3 (?i)\b(client[_-]?id|authorization)(["']?\s*[=:]\s*["']?)(?!bearer)(?:(?:basic|digest|token)\s+)?[^\s"'&,;}]+
 *                                                                                                          -> $1$2***
 *   4 (?i)(shrugtv_sid=)[^;\s]+                                                                            -> $1***
 *   5 (?i)(/p/)[A-Za-z0-9_-]{16,}                                                                          -> $1***
 * ICU details kept: (?i) compares full case foldings (so U+017F and U+212A match 's' and 'k'), and a case-insensitive
 * [A-Za-z] class also holds U+017F and U+212A; \s is White_Space; \b is ICU's word boundary (utf.c).
 * Areas and levels: log_area writes "<L>/<area> [<s>.<ms> <thread>] <msg>" when the area's level
 * lets it through (log.h LOGA checks before anything is formatted); debug and trace lines count against a budget per run.
 * Backtracking: in 2 and 3 only the greedy choice of the optional quote and the \s* runs can lead to a match, because
 * every shorter choice leaves a quote or a space in front of the value, which the value class excludes.
 */
#include "log.h"
#include "clock.h"
#include "jw.h"
#include "utf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#ifndef SHRUG_VERSION
#define SHRUG_VERSION "3.7.1"          /* the builds pass pkg/appinfo.json's version */
#endif

/* from utf.c (cr_P06.md 1) */
int utf8_literal_fold(const char *s, int pos, const char *needle);
int utf8_word_boundary(const char *s, int pos);

#define LOG_MAX_LINES 5000   /* AppLog.MAX_LINES */
#define LOG_MAX_MSG 2000     /* longer messages are cut (a logcat line is at most ~4 000 bytes) */

typedef struct {
    long long seq;
    int64_t time_ms;
    char level;
    int pid, tid;
    char *tag, *msg;
} Line;

static Line ring[LOG_MAX_LINES];
static int ring_start, ring_count;
static long long next_seq = 1;
#ifdef _WIN32
static SRWLOCK ring_lock = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&ring_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&ring_lock); }
#else
static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&ring_lock); }
static void unlock(void) { pthread_mutex_unlock(&ring_lock); }
#endif

/* ---- growable output ---- */

typedef struct { char *b; size_t len, cap; int oom; } Buf;

static void buf_add(Buf *o, const char *s, size_t n)
{
    if (o->oom) return;
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 256;
        while (o->len + n + 1 > cap) cap *= 2;
        char *b = realloc(o->b, cap);
        if (!b) { o->oom = 1; return; }
        o->b = b;
        o->cap = cap;
    }
    memcpy(o->b + o->len, s, n);
    o->len += n;
    o->b[o->len] = 0;
}

/* ---- character classes ---- */

static int cp_at(const char *s, int pos, int *next)
{
    const char *p = s + pos;
    if (!*p) { *next = pos; return -1; }
    int c = utf8_next(&p);
    *next = (int)(p - s);
    return c;
}

static int is_space(int c)   /* ICU \s = White_Space */
{
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* [A-Za-z] under (?i): the ASCII letters plus U+017F (folds to s) and U+212A (folds to k) */
static int is_alpha_i(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == 0x17F || c == 0x212A; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }

static int is_token_char(int c) { return is_alpha_i(c) || is_digit(c) || (c > 0 && c < 0x80 && strchr("._~+/=-", c)); }
static int is_path_char(int c) { return is_alpha_i(c) || is_digit(c) || c == '_' || c == '-'; }
static int is_value_char(int c) { return c > 0 && !is_space(c) && !(c < 0x80 && strchr("\"'&,;}", c)); }
static int is_sid_char(int c) { return c > 0 && c != ';' && !is_space(c); }

/* Run of chars of a class from pos: returns the end, *count = code points */
static int run(const char *s, int pos, int (*cls)(int), int *count)
{
    int n = 0, next;
    for (;;) {
        int c = cp_at(s, pos, &next);
        if (c < 0 || !cls(c)) break;
        pos = next;
        n++;
    }
    if (count) *count = n;
    return pos;
}

static int is_quote(int c) { return c == '"' || c == '\''; }
static int is_sep(int c) { return c == ' ' || c == ':'; }
static int is_assign(int c) { return c == '=' || c == ':'; }

static int opt(const char *s, int pos, int (*cls)(int))
{
    int next, c = cp_at(s, pos, &next);
    return c >= 0 && cls(c) ? next : pos;
}

/* First alternative of alts (NULL-terminated) that matches at pos, case-insensitively; returns its end or -1 */
static int alt(const char *s, int pos, const char *const *alts)
{
    for (int i = 0; alts[i]; i++) {
        int e = utf8_literal_fold(s, pos, alts[i]);
        if (e >= 0) return e;
    }
    return -1;
}

/* (["']?\s*[=:]\s*["']?) greedy; -1 when [=:] is missing */
static int group2(const char *s, int pos)
{
    pos = opt(s, pos, is_quote);
    pos = run(s, pos, is_space, NULL);
    int next, c = cp_at(s, pos, &next);
    if (c < 0 || !is_assign(c)) return -1;
    pos = run(s, next, is_space, NULL);
    return opt(s, pos, is_quote);
}

/* ---- the five patterns: match at pos, *keep = end of the kept groups, returns the match end or -1 ---- */

static int p1(const char *s, int pos, int *keep)
{
    static const char *const a[] = { "bearer", "oauth", NULL };
    int e = alt(s, pos, a), n;
    if (e < 0) return -1;
    int q = run(s, e, is_sep, &n);
    if (!n) return -1;
    int end = run(s, q, is_token_char, &n);
    if (n < 8) return -1;
    *keep = e;
    return end;
}

static int p2(const char *s, int pos, int *keep)
{
    static const char *const a[] = { "access_token", "refresh_token", "client_secret", "password", "passwd", "token",
                                     NULL };
    if (!utf8_word_boundary(s, pos)) return -1;
    for (int i = 0; a[i]; i++) {
        int e = utf8_literal_fold(s, pos, a[i]), n;
        if (e < 0) continue;
        int g = group2(s, e);
        if (g < 0) continue;
        int end = run(s, g, is_value_char, &n);
        if (!n) continue;
        *keep = g;
        return end;
    }
    return -1;
}

/* client[_-]?id */
static int client_id(const char *s, int pos)
{
    int e = utf8_literal_fold(s, pos, "client");
    if (e < 0) return -1;
    int next, c = cp_at(s, e, &next);
    if (c == '_' || c == '-') {
        int f = utf8_literal_fold(s, next, "id");
        if (f >= 0) return f;
    }
    return utf8_literal_fold(s, e, "id");
}

static int p3(const char *s, int pos, int *keep)
{
    static const char *const auth[] = { "authorization", NULL };
    static const char *const scheme[] = { "basic", "digest", "token", NULL };
    if (!utf8_word_boundary(s, pos)) return -1;
    for (int i = 0; i < 2; i++) {
        int e = i == 0 ? client_id(s, pos) : alt(s, pos, auth), n;
        if (e < 0) continue;
        int g = group2(s, e);
        if (g < 0) continue;
        if (utf8_literal_fold(s, g, "bearer") >= 0) continue;   /* (?!bearer) */
        int v = alt(s, g, scheme);
        if (v >= 0) {
            int w = run(s, v, is_space, &n);
            if (n) {
                int end = run(s, w, is_value_char, &n);
                if (n) { *keep = g; return end; }
            }
        }
        int end = run(s, g, is_value_char, &n);
        if (!n) continue;
        *keep = g;
        return end;
    }
    return -1;
}

static int p4(const char *s, int pos, int *keep)
{
    int e = utf8_literal_fold(s, pos, "shrugtv_sid="), n;
    if (e < 0) return -1;
    int end = run(s, e, is_sid_char, &n);
    if (!n) return -1;
    *keep = e;
    return end;
}

static int p5(const char *s, int pos, int *keep)
{
    int e = utf8_literal_fold(s, pos, "/p/"), n;
    if (e < 0) return -1;
    int end = run(s, e, is_path_char, &n);
    if (n < 16) return -1;
    *keep = e;
    return end;
}

/* Regex.replace: every non-overlapping match from left to right, kept groups + suffix */
static char *replace_all(const char *s, int (*pat)(const char *, int, int *), const char *suffix)
{
    Buf o = { 0 };
    int pos = 0, copied = 0;
    while (s[pos]) {
        if (((unsigned char)s[pos] & 0xC0) == 0x80) { pos++; continue; }
        int keep, end = pat(s, pos, &keep);
        if (end < 0) { pos++; continue; }
        buf_add(&o, s + copied, (size_t)(keep - copied));
        buf_add(&o, suffix, strlen(suffix));
        pos = copied = end;
    }
    buf_add(&o, s + copied, strlen(s + copied));
    if (o.oom) { free(o.b); return NULL; }
    if (!o.b) o.b = calloc(1, 1);
    return o.b;
}

/* The whole redaction into a malloc'ed string (NULL when out of memory) */
static char *redact_dup(const char *in)
{
    static int (*const pats[])(const char *, int, int *) = { p1, p2, p3, p4, p5 };
    static const char *const suffix[] = { " ***", "***", "***", "***", "***" };
    char *cur = malloc(strlen(in) + 1);
    if (!cur) return NULL;
    strcpy(cur, in);
    for (int i = 0; i < 5 && cur; i++) {
        char *next = replace_all(cur, pats[i], suffix[i]);
        free(cur);
        cur = next;
    }
    return cur;
}

int log_redact(const char *in, char *out, size_t n)
{
    if (!n) return 0;
    char *r = redact_dup(in ? in : "");
    if (!r) {   /* never hand back unredacted text */
        out[0] = 0;
        return 0;
    }
    size_t len = strlen(r);
    if (len >= n) {
        len = n - 1;
        while (len > 0 && ((unsigned char)r[len] & 0xC0) == 0x80) len--;   /* not inside a UTF-8 sequence */
    }
    memcpy(out, r, len);
    out[len] = 0;
    free(r);
    return (int)len;
}

/* ---- the ring ---- */

void log_init(const char *data_dir)
{
    (void)data_dir;   /* the ring lives in memory like Android's; the TV's stderr already goes to HOME/shrugtv.log */
}

static int thread_id(void)
{
#ifdef _WIN32
    return (int)GetCurrentThreadId();
#elif defined(SYS_gettid)
    return (int)syscall(SYS_gettid);
#else
    return (int)getpid();
#endif
}

/* Into the ring (takes red and t, frees what falls out) */
static void ring_add(char lv, char *t, char *red)
{
    Line l = { 0, wall_ms(), lv, (int)getpid(), thread_id(), t, red };
    Line old = { 0 };
    lock();
    l.seq = next_seq++;
    if (ring_count == LOG_MAX_LINES) {
        old = ring[ring_start];
        ring[ring_start] = l;
        ring_start = (ring_start + 1) % LOG_MAX_LINES;
    } else {
        ring[(ring_start + ring_count) % LOG_MAX_LINES] = l;
        ring_count++;
    }
    unlock();
    free(old.tag);
    free(old.msg);
}

static char *dup_str(const char *s)
{
    char *t = malloc(strlen(s) + 1);
    if (t) strcpy(t, s);
    return t;
}

void log_write(int level, const char *tag, const char *fmt, ...)
{
    static const char L[] = "DIWE";
    char msg[LOG_MAX_MSG];
    va_list ap;
    msg[0] = 0;
    if (fmt) {
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
    }
    char lv = level >= 0 && level <= 3 ? L[level] : level == LOG_TRACE ? 'V' : 'I';
    char *red = redact_dup(msg);
    if (!red) return;
    fprintf(stderr, "%c/%s: %s\n", lv, tag ? tag : "", red);
    char *t = dup_str(tag ? tag : "");
    if (!t) { free(red); return; }
    ring_add(lv, t, red);
}

/* ---- areas and levels ---- */

#define LOG_BUDGET_DEFAULT (64LL << 20)

signed char log_min[LA__N] = { [0 ... LA__N - 1] = LOG_INFO };   /* GNU range: every area, however many */
static const char *const AREA[LA__N] = { "app", "nav", "draw", "input", "media", "net", "chat", "img", "window", "mem" };
static long long budget = LOG_BUDGET_DEFAULT, verbose_bytes;
static int main_tid;

const char *log_area_name(int area) { return area >= 0 && area < LA__N ? AREA[area] : "?"; }

void log_set_main_thread(void) { main_tid = thread_id(); }

void log_reset_levels(void)
{
    for (int i = 0; i < LA__N; i++) log_min[i] = LOG_INFO;
    lock();
    budget = LOG_BUDGET_DEFAULT;
    unlock();
}

static int level_by_name(const char *s, size_t n)
{
    static const struct { const char *name; int level; } T[] = {
        { "trace", LOG_TRACE }, { "verbose", LOG_TRACE }, { "debug", LOG_DEBUG }, { "on", LOG_DEBUG },
        { "1", LOG_DEBUG }, { "info", LOG_INFO }, { "off", LOG_INFO }, { "0", LOG_INFO }, { "warn", LOG_WARN },
        { "error", LOG_ERROR },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        if (strlen(T[i].name) == n && !strncmp(T[i].name, s, n)) return T[i].level;
    return -9;
}

static int area_by_name(const char *s, size_t n)
{
    for (int i = 0; i < LA__N; i++)
        if (strlen(AREA[i]) == n && !strncmp(AREA[i], s, n)) return i;
    return -1;
}

int log_configure(const char *spec)
{
    int bad = 0;
    const char *p = spec ? spec : "";
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == ';') p++;
        if (!*p) break;
        size_t len = strcspn(p, ", ;");
        const char *eq = memchr(p, '=', len);
        size_t klen = eq ? (size_t)(eq - p) : len;
        const char *v = eq ? eq + 1 : NULL;
        size_t vlen = eq ? len - klen - 1 : 0;
        if (eq && klen == 6 && !strncmp(p, "budget", 6)) {
            long mb = strtol(v, NULL, 10);
            if (mb > 0 && vlen) { lock(); budget = (long long)mb << 20; unlock(); }
            else bad++;
        } else if (!eq && level_by_name(p, len) != -9) {
            int lv = level_by_name(p, len);
            for (int i = 0; i < LA__N; i++) log_min[i] = (signed char)lv;
        } else {
            int lv = eq ? level_by_name(v, vlen) : LOG_DEBUG;
            int a = klen == 3 && !strncmp(p, "all", 3) ? LA__N : area_by_name(p, klen);
            if (lv == -9 || a < 0) bad++;
            else if (a == LA__N) for (int i = 0; i < LA__N; i++) log_min[i] = (signed char)lv;
            else log_min[a] = (signed char)lv;
        }
        p += len;
    }
    return bad;
}

static const char *level_name(int lv)
{
    return lv <= LOG_TRACE ? "trace" : lv == LOG_DEBUG ? "debug" : lv == LOG_INFO ? "info" : lv == LOG_WARN ? "warn"
                                                                                                          : "error";
}

int log_levels_text(char *out, size_t n)
{
    if (!n) return 0;
    /* the most common level first, then the areas that differ */
    int count[5] = { 0 }, best = LOG_INFO;
    for (int i = 0; i < LA__N; i++) count[log_min[i] - LOG_TRACE]++;
    for (int lv = LOG_TRACE; lv <= LOG_ERROR; lv++)
        if (count[lv - LOG_TRACE] > count[best - LOG_TRACE]) best = lv;
    int len = snprintf(out, n, "%s", level_name(best));
    for (int i = 0; i < LA__N && len >= 0 && (size_t)len < n; i++)
        if (log_min[i] != best) len += snprintf(out + len, n - (size_t)len, " %s=%s", AREA[i], level_name(log_min[i]));
    return len;
}

void log_area(int area, int level, const char *fmt, ...)
{
    static const char L[] = "VDIWE";
    if (area < 0 || area >= LA__N) area = LA_APP;
    if (level < LOG_TRACE) level = LOG_TRACE;
    if (level > LOG_ERROR) level = LOG_ERROR;
    char msg[LOG_MAX_MSG];
    va_list ap;
    msg[0] = 0;
    if (fmt) {
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
    }
    char *red = redact_dup(msg);
    if (!red) return;
    int tid = thread_id();
    char who[16];
    if (tid == main_tid) snprintf(who, sizeof who, "main");
    else snprintf(who, sizeof who, "t%d", tid);
    Uint32 ms = now_ms();
    char lv = L[level - LOG_TRACE];
    int over = 0;
    if (level <= LOG_DEBUG) {
        lock();
        verbose_bytes += (long long)strlen(red) + 32;
        over = verbose_bytes > budget;
        unlock();
    }
    if (over) {
        free(red);
        int was = 0;
        for (int i = 0; i < LA__N; i++)
            if (log_min[i] < LOG_INFO) { log_min[i] = LOG_INFO; was = 1; }
        if (was)
            fprintf(stderr, "W/app [%u.%03u %s] log: the detailed log passed %lld MB in this run, back to info\n",
                    (unsigned)(ms / 1000), (unsigned)(ms % 1000), who, budget >> 20);
        return;
    }
    fprintf(stderr, "%c/%s [%u.%03u %s] %s\n", lv, AREA[area], (unsigned)(ms / 1000), (unsigned)(ms % 1000), who, red);
    char *t = dup_str(AREA[area]);
    if (!t) { free(red); return; }
    ring_add(lv, t, red);
}

void log_short_url(const char *url, char *out, size_t n)
{
    if (!n) return;
    const char *s = url ? strstr(url, "://") : NULL;
    s = s ? s + 3 : url ? url : "";
    size_t len = strcspn(s, "?#");
    if (len > 60) len = 60;
    if (len >= n) len = n - 1;
    memcpy(out, s, len);
    out[len] = 0;
}

/* Declared in log.h once cr_P06.md 2 is applied: the /api/log answer of CompanionServer.log() - lines after `after`
 * (sequence number), at most `limit` (coerced to 1..5000, the last ones), as
 * {"first":<oldest seq or next seq>,"running":true,"version":...,"device":...,"lines":[[seq,ms,"L","tag","msg",pid,tid],...]}.
 * Returns the number of lines written. */
int log_since_json(struct JsonW *w, long long after, int limit, const char *version, const char *device)
{
    if (limit < 1) limit = 1;
    if (limit > LOG_MAX_LINES) limit = LOG_MAX_LINES;
    lock();
    long long first = ring_count ? ring[ring_start].seq : next_seq;
    int from = ring_count;   /* index (0 = oldest) of the first line after `after` */
    for (int i = 0; i < ring_count; i++)
        if (ring[(ring_start + i) % LOG_MAX_LINES].seq > after) { from = i; break; }
    if (ring_count - from > limit) from = ring_count - limit;
    jw_obj(w);
    jw_kint(w, "first", first);
    jw_kbool(w, "running", 1);
    jw_kstr(w, "version", version);
    jw_kstr(w, "device", device);
    jw_key(w, "lines");
    jw_arr(w);
    int n = 0;
    for (int i = from; i < ring_count; i++, n++) {
        const Line *l = &ring[(ring_start + i) % LOG_MAX_LINES];
        char lv[2] = { l->level, 0 };
        jw_arr(w);
        jw_int(w, l->seq);
        jw_int(w, l->time_ms);
        jw_str(w, lv);
        jw_str(w, l->tag);
        jw_str(w, l->msg);
        jw_int(w, l->pid);
        jw_int(w, l->tid);
        jw_end(w);
    }
    jw_end(w);
    jw_end(w);
    unlock();
    return n;
}

int log_snapshot_json(struct JsonW *w, int max_lines)
{
#ifdef SHRUG_WINDOWS
    const char *device = "Windows";
#elif defined(SHRUG_DESKTOP)
    const char *device = "PC";
#else
    const char *device = "webOS";
#endif
    return log_since_json(w, 0, max_lines <= 0 ? LOG_MAX_LINES : max_lines, SHRUG_VERSION, device);
}

void log_clear(void)
{
    lock();
    for (int i = 0; i < ring_count; i++) {
        Line *l = &ring[(ring_start + i) % LOG_MAX_LINES];
        free(l->tag);
        free(l->msg);
        l->tag = l->msg = NULL;
    }
    ring_start = ring_count = 0;
    next_seq = 1;
    unlock();
}

void log_media_call(const char *what, const char *url, int slot, long arg)
{
    char u[64] = "", sl[16] = "", a[24] = "";
    if (url) log_short_url(url, u, sizeof u);
    if (slot >= 0) snprintf(sl, sizeof sl, " slot %d", slot);
    if (arg >= 0) snprintf(a, sizeof a, " %ld", arg);
    log_area(LA_MEDIA, LOG_DEBUG, "media %s%s%s%s%s", what ? what : "?", sl, a, u[0] ? " " : "", u);
}

/* An animated window (the chat panel sliding in) moves the rectangle every frame: the first change is logged at once,
 * changes within MEDIA_WIN_QUIET_MS of the last line wait, and log_media_flush writes the rectangle it settled on */
#define MEDIA_WIN_QUIET_MS 150
static float win_logged[4] = { -1, -1, -1, -1 }, win_pending[4] = { -1, -1, -1, -1 };
static Uint32 win_logged_at, win_pending_at;

static void win_write(void)
{
    memcpy(win_logged, win_pending, sizeof win_logged);
    win_logged_at = now_ms();
    log_area(LA_MEDIA, LOG_DEBUG, "media window %.0f,%.0f %.0fx%.0f", win_pending[0], win_pending[1], win_pending[2],
             win_pending[3]);
}

void log_media_window(float x, float y, float w, float h)
{
    float r[4] = { x, y, w, h };
    if (!memcmp(r, win_pending, sizeof r)) return;
    memcpy(win_pending, r, sizeof r);
    win_pending_at = now_ms();
    if (win_pending_at - win_logged_at >= MEDIA_WIN_QUIET_MS) win_write();
}

void log_media_flush(void)
{
    if (memcmp(win_pending, win_logged, sizeof win_logged) && now_ms() - win_pending_at >= MEDIA_WIN_QUIET_MS) win_write();
}
