/* Tests for src/base/clock.c: RFC 3339, the fake clock and fake local time. python tools/build.py test
 * Tests do not link SDL: the monotonic source SDL_GetTicks() is provided here. */
#define SDL_MAIN_HANDLED
#include "clock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Uint32 fake_ticks = 1234;
Uint32 SDL_GetTicks(void) { return fake_ticks; }

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("FAIL line %d: %s = %lld, want %lld\n", __LINE__, #got, g_, w_); failures++; } } while (0)

static void set_env(const char *k, const char *v)
{
#ifdef _WIN32
    char b[128];
    snprintf(b, sizeof b, "%s=%s", k, v);
    _putenv(b);
#else
    setenv(k, v, 1);
#endif
}

int main(void)
{
    /* the fake clock reads its env once, on the first call */
    set_env("SHRUG_FAKE_NOW", "2026-11-30T18:04:11.532Z");
    set_env("SHRUG_FAKE_TZ", "+01:00");

    /* RFC 3339 as Twitch sends it */
    CHECK_EQ(parse_rfc3339_ms("1970-01-01T00:00:00Z"), 0);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04:11Z"), 1796061851000LL);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04:11.532Z"), 1796061851532LL);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04:11.5321987Z"), 1796061851532LL);   /* nanoseconds: cut */
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04:11.5Z"), 1796061851500LL);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T19:04:11+01:00"), 1796061851000LL);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T13:34:11-0430"), 1796061851000LL);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30t18:04:11z"), 1796061851000LL);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30 18:04:11"), 1796061851000LL);              /* no zone: UTC */
    CHECK_EQ(parse_rfc3339_ms("2024-02-29T00:00:00Z"), 1709164800000LL);
    CHECK_EQ(parse_rfc3339_ms("1969-12-31T23:59:59Z"), -1000);
    CHECK_EQ(parse_rfc3339_ms("2026-13-01T00:00:00Z"), -1);
    CHECK_EQ(parse_rfc3339_ms("2026-04-31T00:00:00Z"), -1);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04Z"), -1);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04:11.Z"), -1);
    CHECK_EQ(parse_rfc3339_ms("2026-11-30T18:04:11Q"), -1);
    CHECK_EQ(parse_rfc3339_ms(""), -1);
    CHECK_EQ(parse_rfc3339_ms(NULL), -1);

    char b[32];
    fmt_rfc3339_ms(1796061851532LL, 1, b);
    CHECK(!strcmp(b, "2026-11-30T18:04:11.532Z"));
    fmt_rfc3339_ms(1796061851532LL, 0, b);
    CHECK(!strcmp(b, "2026-11-30T18:04:11Z"));
    fmt_rfc3339_ms(0, 1, b);
    CHECK(!strcmp(b, "1970-01-01T00:00:00.000Z"));
    fmt_rfc3339_ms(-1, 1, b);
    CHECK(!strcmp(b, "1969-12-31T23:59:59.999Z"));
    fmt_rfc3339_ms(951782400000LL, 0, b);
    CHECK(!strcmp(b, "2000-02-29T00:00:00Z"));
    for (long long t = -86400000LL * 800; t < 86400000LL * 40000; t += 86400000LL * 37 + 12345) {
        fmt_rfc3339_ms(t, 1, b);
        if (parse_rfc3339_ms(b) != t) { printf("FAIL round trip %lld %s\n", t, b); failures++; break; }
    }

    /* fake wall clock: frozen, moved only by clock_fake_advance; monotonic time stays SDL's */
    CHECK(clock_is_fake());
    CHECK_EQ(wall_ms(), 1796061851532LL);
    fake_ticks += 5000;
    CHECK_EQ(wall_ms(), 1796061851532LL);
    clock_fake_advance(2500);
    CHECK_EQ(wall_ms(), 1796061854032LL);
    CHECK_EQ(now_ms(), 6234);

    /* fake local time: UTC + SHRUG_FAKE_TZ, independent of the machine's zone */
    struct tm tm;
    local_time(1796061851532LL, &tm);
    CHECK(tm.tm_year == 126 && tm.tm_mon == 10 && tm.tm_mday == 30);
    CHECK(tm.tm_hour == 19 && tm.tm_min == 4 && tm.tm_sec == 11);
    CHECK(tm.tm_wday == 1);    /* a Monday */
    CHECK(tm.tm_yday == 333);
    local_time(1767221999000LL, &tm);   /* 2025-12-31T22:59:59Z -> 23:59:59 local */
    CHECK(tm.tm_year == 125 && tm.tm_mon == 11 && tm.tm_mday == 31 && tm.tm_hour == 23 && tm.tm_yday == 364);
    local_time(1767222000000LL, &tm);   /* one second later: new year */
    CHECK(tm.tm_year == 126 && tm.tm_mon == 0 && tm.tm_mday == 1 && tm.tm_hour == 0 && tm.tm_wday == 4);

    printf("test_clock: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
