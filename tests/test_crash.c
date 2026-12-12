/* Unit test of the crash file's signal-safe helpers (src/services/crash.c, P31): the hex
 * formatter for fault address and registers, and the /proc/self/maps filter that keeps the executable mappings, fed
 * in chunks of every size so a line split across two reads comes out whole. The handler itself needs a real signal
 * on the TV. python tools/build.py test --pkg P31 --only test_crash */
#define SDL_MAIN_HANDLED
#include <stdio.h>
#include <string.h>

size_t crash_put_hex(char *b, size_t o, size_t n, unsigned long long v);
size_t crash_maps_filter(const char *chunk, size_t n, char *line, size_t cap, size_t *len, char *out, size_t out_cap);
size_t crash_format_time(long long epoch_s, char *b, size_t n);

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

    printf("test_crash: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
