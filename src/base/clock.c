/*
 * Every time read of the app (clock.h). Monotonic time is SDL_GetTicks(), never frozen: the kernel's timers and the
 * 0.6.x screens that read SDL directly stay on one time base. The wall clock is real, or with SHRUG_FAKE_NOW
 * (epoch ms or RFC 3339) frozen at that instant and moved only by clock_fake_advance() (testdrive "wait"/"clock").
 * Fake local time is UTC, or the fixed offset of SHRUG_FAKE_TZ ("+01:00", "-0530", "+2", "UTC").
 * Thread-safe: one spin lock around the fake state.
 */
#include "clock.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/time.h>
#endif

static int fake = -1;           /* -1 = env not read yet */
static int64_t fake_wall;
static int fake_tz_min;         /* SHRUG_FAKE_TZ in minutes east of UTC */
static volatile int lock_word;

static void lock(void) { while (__sync_lock_test_and_set(&lock_word, 1)) { } }
static void unlock(void) { __sync_lock_release(&lock_word); }

/* days since 1970-01-01 of a proleptic Gregorian date (H. Hinnant's algorithm) */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*m <= 2));
}

int64_t parse_rfc3339_ms(const char *s)
{
    int y, mo, d, h, mi, se, n = 0;
    char sep;
    if (!s || sscanf(s, "%4d-%2d-%2d%c%2d:%2d:%2d%n", &y, &mo, &d, &sep, &h, &mi, &se, &n) != 7 || n != 19) return -1;
    if (sep != 'T' && sep != 't' && sep != ' ') return -1;
    static const int mdays[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (mo < 1 || mo > 12 || d < 1 || d > mdays[mo - 1] || h > 23 || mi > 59 || se > 60) return -1;
    const char *p = s + 19;
    int64_t ms = 0;
    if (*p == '.' || *p == ',') {
        int digits = 0;
        for (p++; *p >= '0' && *p <= '9'; p++, digits++)
            if (digits < 3) ms = ms * 10 + (*p - '0');
        if (!digits) return -1;
        for (; digits < 3; digits++) ms *= 10;
    }
    int64_t off = 0;
    if (*p == '+' || *p == '-') {
        /* +HH:MM, +HHMM or +HH */
        const char *q = p + 1;
        int oh = 0, om = 0;
        if (!isdigit((unsigned char)q[0]) || !isdigit((unsigned char)q[1])) return -1;
        oh = (q[0] - '0') * 10 + (q[1] - '0');
        q += 2;
        if (*q == ':') q++;
        if (isdigit((unsigned char)q[0]) && isdigit((unsigned char)q[1])) {
            om = (q[0] - '0') * 10 + (q[1] - '0');
            q += 2;
        }
        if (*q || oh > 23 || om > 59) return -1;
        off = (int64_t)(oh * 60 + om) * 60000 * (*p == '-' ? -1 : 1);
    } else if (*p != 'Z' && *p != 'z' && *p) {
        return -1;
    }
    int64_t t = days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400000LL + ((int64_t)h * 3600 + mi * 60 + se) * 1000 + ms;
    return t - off;
}

void fmt_rfc3339_ms(int64_t epoch_ms, int millis, char out[32])
{
    int64_t days = epoch_ms >= 0 ? epoch_ms / 86400000LL : -((-epoch_ms + 86399999LL) / 86400000LL);
    int64_t rest = epoch_ms - days * 86400000LL;
    int y, m, d;
    civil_from_days(days, &y, &m, &d);
    int h = (int)(rest / 3600000), mi = (int)(rest / 60000 % 60), se = (int)(rest / 1000 % 60), ms = (int)(rest % 1000);
    if (millis) snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", y, m, d, h, mi, se, ms);
    else snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, m, d, h, mi, se);
}

/* "+01:00", "-0530", "+2", "UTC"/"Z" -> minutes east of UTC */
static int parse_tz(const char *v)
{
    if (!v || !*v || !strcmp(v, "UTC") || !strcmp(v, "Z")) return 0;
    int sign = *v == '-' ? -1 : 1;
    if (*v == '+' || *v == '-') v++;
    int h = 0, m = 0;
    if (sscanf(v, "%2d:%2d", &h, &m) < 2 && sscanf(v, "%2d%2d", &h, &m) < 1) return 0;
    return sign * (h * 60 + m);
}

static void read_env(void)
{
    if (fake >= 0) return;
    const char *v = getenv("SHRUG_FAKE_NOW");
    fake = 0;
    fake_tz_min = parse_tz(getenv("SHRUG_FAKE_TZ"));
    if (!v || !*v) return;
    char *end;
    long long n = strtoll(v, &end, 10);
    if (!*end) fake_wall = n;
    else fake_wall = parse_rfc3339_ms(v);
    fake = fake_wall >= 0;
}

Uint32 now_ms(void) { return SDL_GetTicks(); }

static int64_t real_wall_ms(void)
{
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;   /* 100 ns since 1601-01-01 */
    return (int64_t)(t / 10000) - 11644473600000LL;
#else
    struct timeval tv;   /* not clock_gettime: glibc 2.12 of the TV has it only in librt */
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}

int64_t wall_ms(void)
{
    lock();
    read_env();
    int f = fake;
    int64_t w = fake_wall;
    unlock();
    return f ? w : real_wall_ms();
}

int clock_is_fake(void)
{
    lock();
    read_env();
    int f = fake;
    unlock();
    return f;
}

void clock_fake_advance(Uint32 ms)
{
    lock();
    read_env();
    if (fake) fake_wall += ms;
    unlock();
}

void local_time(int64_t epoch_ms, struct tm *out)
{
    memset(out, 0, sizeof *out);
    int64_t sec = epoch_ms >= 0 ? epoch_ms / 1000 : -((-epoch_ms + 999) / 1000);
    if (clock_is_fake()) {
        /* UTC plus the fixed offset, computed without the C library so it never depends on the machine's TZ */
        int64_t t = sec + (int64_t)fake_tz_min * 60;
        int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
        int64_t rest = t - days * 86400;
        int y, m, d;
        civil_from_days(days, &y, &m, &d);
        out->tm_year = y - 1900;
        out->tm_mon = m - 1;
        out->tm_mday = d;
        out->tm_hour = (int)(rest / 3600);
        out->tm_min = (int)(rest / 60 % 60);
        out->tm_sec = (int)(rest % 60);
        out->tm_wday = (int)(((days % 7) + 11) % 7);   /* 1970-01-01 was a Thursday (4) */
        out->tm_yday = (int)(days - days_from_civil(y, 1, 1));
        return;
    }
    time_t t = (time_t)sec;
#ifdef _WIN32
    localtime_s(out, &t);
#else
    localtime_r(&t, out);
#endif
}
