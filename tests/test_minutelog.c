/*
 * Unit test of src/base/minutelog.c: the first lines of a minute, a clearly worse one, the
 * summary only when something was left out, a new minute, more names than there is room for, and the shape of a message.
 */
#include "minutelog.h"

#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    char out[256];
    MinuteLog m = { .what = "slow frames", .lines = 2 };
    CHECK(!minutelog_sum(&m, 5000, 1, out, sizeof out), "an empty minute has a summary");

    /* two lines per name, then only what is a quarter worse */
    CHECK(minutelog_add(&m, 1000, "home", 30) == 1, "first");
    CHECK(minutelog_add(&m, 1100, "home", 31) == 1, "second");
    CHECK(minutelog_add(&m, 1200, "home", 32) == 0, "third");
    CHECK(minutelog_add(&m, 1300, "home", 48) == 1, "much worse");
    CHECK(minutelog_add(&m, 1400, "home", 50) == 0, "a little worse");
    CHECK(minutelog_add(&m, 1500, "player", 25) == 1, "another page has its own lines");
    CHECK(!minutelog_sum(&m, 60999, 0, out, sizeof out), "not over yet");
    CHECK(minutelog_sum(&m, 61000, 0, out, sizeof out), "over");
    CHECK(!strcmp(out, "slow frames: 6 in 60 s, worst 50 ms in home (home 5, player 1)"), "%s", out);

    /* the next minute starts with its first event and is quiet: all of it was written, no summary */
    CHECK(minutelog_add(&m, 500000, "home", 23) == 1, "new minute");
    CHECK(!minutelog_sum(&m, 559999, 0, out, sizeof out) && m.n == 1, "over too soon");
    CHECK(!minutelog_sum(&m, 560000, 0, out, sizeof out) && m.n == 0, "a summary of what the log has already");

    /* the way out: what is open is written */
    for (int i = 0; i < 5; i++) minutelog_add(&m, 600000 + (uint32_t)i * 1000, "home", 30);
    CHECK(minutelog_sum(&m, 604000, 1, out, sizeof out) &&
          !strcmp(out, "slow frames: 5 in 4 s, worst 30 ms in home (home 5)"), "%s", out);

    /* the loop's clock was read before the event: still the same minute */
    minutelog_add(&m, 700010, "home", 30);
    CHECK(!minutelog_sum(&m, 700000, 0, out, sizeof out) && m.n == 1, "ended by an older clock");
    CHECK(!minutelog_sum(&m, 700000, 1, out, sizeof out) && m.n == 0, "nothing to say, but forgotten");

    /* the clock of SDL wraps after 49 days */
    minutelog_add(&m, 0xFFFFFF00u, "home", 30);
    CHECK(!minutelog_sum(&m, 0x100, 0, out, sizeof out) && m.n == 1, "wrapped too early");
    CHECK(!minutelog_sum(&m, 60000, 0, out, sizeof out) && m.n == 0, "wrapped, never over");

    /* messages without a length, more names than slots */
    MinuteLog f = { .what = "ffmpeg", .lines = 1 };
    char name[8];
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 8; i++) {
            snprintf(name, sizeof name, "m%d", i);
            minutelog_add(&f, 10, name, 0);
        }
    CHECK(minutelog_sum(&f, 70000, 0, out, sizeof out) &&
          !strcmp(out, "ffmpeg: 16 in 70 s (m0 2, m1 2, m2 2, m3 2, m4 2, others 6)"), "%s", out);
    /* a small buffer cuts, nothing runs over */
    char small[24];
    memset(small, 'x', sizeof small);
    for (int i = 0; i < 3; i++) minutelog_add(&f, 10, "a long name of a message", 0);
    CHECK(minutelog_sum(&f, 70000, 0, small, 16) && strlen(small) == 15 && small[16] == 'x', "cut: %.16s", small);

    minutelog_shape("Packet duration: -61 / dts: 1226700 is out of range\n", out, sizeof out);
    CHECK(!strcmp(out, "Packet duration: -N / dts: N is out of range"), "%s", out);
    minutelog_shape("N 12 x3", out, sizeof out);
    CHECK(!strcmp(out, "N N xN"), "%s", out);
    minutelog_shape("12345", out, 3);
    CHECK(!strcmp(out, "N"), "%s", out);
    printf("test_minutelog: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
