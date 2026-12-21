/* Unit test of the crash file's signal-safe helpers (src/services/crash.c, P31): the
 * hex formatter for fault address and registers, the /proc/self/maps filter that keeps the executable mappings and
 * the range finder for the stack scan, both fed in chunks of every size so a line split across two reads comes out
 * whole, the scan itself and the classification of new records at the next start. The handlers need a real signal
 * or exception: tools/test_crash_live.py. python tools/build.py test --pkg P31 --only test_crash */
#define SDL_MAIN_HANDLED
#include "crash.h"

#include <stdio.h>
#include <string.h>

/* what crash.c takes from the app (app.h, fsutil.h) */
const char *app_data_dir(void) { return "./"; }
const char *app_version(void) { return "0.0.0"; }
int app_is_tv(void) { return 0; }
int app_is_main_thread(void) { return 1; }
char *fs_join(char *out, size_t n, const char *dir, const char *name)
{
    snprintf(out, n, "%s%s", dir, name);
    return out;
}

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static const char MAPS[] =
    "00008000-002e1000 r-xp 00000000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv\n"
    "002e9000-002f0000 rw-p 002d9000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv\n"
    "f6dff000-f6e5c000 r-xp 00000000 b3:02 555        /usr/lib/libcurl.so.4.8.0\n"
    "f6e5c000-f6e6c000 ---p 0005d000 b3:02 555        /usr/lib/libcurl.so.4.8.0\n"
    "f7954000-f7a8a000 r-xp 00000000 b3:02 77         /usr/lib/libc-2.31.so\n"
    "ffff0000-ffff1000 r-xp 00000000 00:00 0          [vectors]\n";

static const char WANT[] =
    "00008000-002e1000 r-xp 00000000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv\n"
    "f6dff000-f6e5c000 r-xp 00000000 b3:02 555        /usr/lib/libcurl.so.4.8.0\n"
    "f7954000-f7a8a000 r-xp 00000000 b3:02 77         /usr/lib/libc-2.31.so\n"
    "ffff0000-ffff1000 r-xp 00000000 00:00 0          [vectors]\n";

int main(void)
{
    char b[64];
    CHECK(crash_put_hex(b, 0, sizeof b, 0x109) == 10 && !strcmp(b, "0x00000109"));
    CHECK(crash_put_hex(b, 0, sizeof b, 0) == 10 && !strcmp(b, "0x00000000"));
    CHECK(crash_put_hex(b, 0, sizeof b, 0xf6e31fe0u) == 10 && !strcmp(b, "0xf6e31fe0"));
    CHECK(crash_put_hex(b, 0, sizeof b, 0x123456789abULL) && !strcmp(b, "0x123456789ab"));
    CHECK(crash_put_hex(b, 0, 6, 0xdeadbeef) == 5 && !strcmp(b, "0xdea"));   /* cut, still terminated */

    /* every chunk size from 1 byte to the whole text gives the same lines */
    size_t total = strlen(MAPS);
    int same = 1;
    for (size_t step = 1; step <= total; step++) {
        char line[320], out[2048], got[2048];
        size_t len = 0, g = 0;
        for (size_t i = 0; i < total; i += step) {
            size_t n = total - i < step ? total - i : step;
            size_t o = crash_maps_filter(MAPS + i, n, line, sizeof line, &len, out, sizeof out);
            memcpy(got + g, out, o);
            g += o;
        }
        got[g] = 0;
        if (strcmp(got, WANT)) { same = 0; printf("step %u:\n%s", (unsigned)step, got); break; }
    }
    CHECK(same);

    /* an overlong line keeps its start and its newline; a full output buffer drops the line instead of a part */
    {
        char longl[600], line[64], out[256];
        memset(longl, 'a', sizeof longl);
        memcpy(longl, "00010000-00020000 r-xp ", 23);
        longl[sizeof longl - 1] = '\n';
        size_t len = 0;
        size_t o = crash_maps_filter(longl, sizeof longl, line, sizeof line, &len, out, sizeof out);
        CHECK(o == 63 && out[62] == '\n' && !memcmp(out, "00010000-00020000 r-xp ", 23));
        len = 0;
        o = crash_maps_filter(MAPS, total, line, sizeof line, &len, out, 10);
        CHECK(o == 0 && len == 0);
    }

    CHECK(crash_format_time(0, b, sizeof b) && !strcmp(b, "Time: 1970-01-01T00:00:00Z\n"));
    CHECK(crash_format_time(1796804371LL, b, sizeof b) && !strcmp(b, "Time: 2026-12-09T08:19:31Z\n"));

    /* the mapping around an address, every chunk size; the last line has no newline yet and must not count */
    {
        int ok = 1;
        for (size_t step = 1; step <= total; step++) {
            char line[320];
            size_t len = 0;
            uintptr_t lo = 0, hi = 0;
            for (size_t i = 0; i < total; i += step) {
                size_t n = total - i < step ? total - i : step;
                crash_maps_find(MAPS + i, n, line, sizeof line, &len, (uintptr_t)0xf6e31fe0u, &lo, &hi);
            }
            if (lo != (uintptr_t)0xf6dff000u || hi != (uintptr_t)0xf6e5c000u) { ok = 0; break; }
        }
        CHECK(ok);
        char line[320];
        size_t len = 0;
        uintptr_t lo = 1, hi = 2;
        crash_maps_find(MAPS, total, line, sizeof line, &len, (uintptr_t)0x1000, &lo, &hi);
        CHECK(lo == 1 && hi == 2);        /* no mapping: left alone */
        len = 0;
        crash_maps_find(MAPS, total, line, sizeof line, &len, (uintptr_t)0xf6e5d000u, &lo, &hi);
        CHECK(lo == 1 && hi == 2);        /* guard page (---p): not readable, left alone */
        len = 0;
        crash_maps_find(MAPS, total, line, sizeof line, &len, (uintptr_t)0x002ea000u, &lo, &hi);
        CHECK(lo == 0x2e9000 && hi == 0x2f0000);   /* rw-p counts */
        lo = 1, hi = 2;
        len = 0;
        crash_maps_find("00010000-00020000 r-xp 0 0 0 x", 30, line, sizeof line, &len, (uintptr_t)0x10010, &lo, &hi);
        CHECK(lo == 1 && len == 30);      /* no newline yet */
        crash_maps_find("\n", 1, line, sizeof line, &len, (uintptr_t)0x10010, &lo, &hi);
        CHECK(lo == 0x10000 && hi == 0x20000);
    }

    /* the scan keeps stack order, the Thumb bit and the cap */
    {
        const uintptr_t words[] = { 5, 0x8001, 0x7fff, 0x8000, 0x9000, 0x8ffe, 0, 0x8f01 };
        uintptr_t out[8];
        size_t k = crash_scan(words, 8, 0x8000, 0x9000, out, 8);
        CHECK(k == 4 && out[0] == 0x8001 && out[1] == 0x8000 && out[2] == 0x8ffe && out[3] == 0x8f01);
        CHECK(crash_scan(words, 8, 0x8000, 0x9000, out, 2) == 2 && out[1] == 0x8000);
        CHECK(crash_scan(words, 0, 0x8000, 0x9000, out, 8) == 0);
    }

    /* the next start: what the new records say */
    CHECK(crash_classify(NULL) == 0);
    CHECK(crash_classify("") == 0);
    CHECK(crash_classify("Time: x\nVersion: 1\nThread: main\n\nSignal 11 (SIGSEGV)\nFault address: 0x0\n") == 1);
    CHECK(crash_classify("\nTime: x\n\nException 0xc0000005 (ACCESS_VIOLATION)\n") == 1);
    CHECK(crash_classify("\nTime: x\n\nFreeze: main thread busy for 5000 ms\nScan: 0x1\n") == 2);
    CHECK(crash_classify("\nTime: x\n\nFreeze: main thread busy for 5000 ms\nMaps:\nFreeze ended after 7000 ms\n") == 3);
    CHECK(crash_classify("Freeze: a\nFreeze ended after 1 ms\nFreeze: b\n") == 2);
    CHECK(crash_classify("Freeze: a\nFreeze ended after 1 ms\nSignal 6 (SIGABRT)\n") == 1);
    CHECK(crash_classify("Freeze ended after 1 ms") == 0);   /* the end of a freeze already reported */
    CHECK(crash_classify("  Signal 11 in a line that is no record\n") == 0);

    printf("test_crash: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
