/* Tests for src/base/fsutil.c in a fresh folder under the system temp dir: python tools/build.py test */
#include "fsutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    char base[600], dir[700], path[800], other[800], j[64];
    const char *tmp = getenv("TEMP");
    if (!tmp || !*tmp) tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(base, sizeof base, "%s/shrug_test_fsutil_%ld", tmp, (long)time(NULL));

    /* join */
    CHECK(!strcmp(fs_join(j, sizeof j, "a", "b"), "a/b"));
    CHECK(!strcmp(fs_join(j, sizeof j, "a/", "b"), "a/b"));
    CHECK(!strcmp(fs_join(j, sizeof j, "a\\", "b"), "a\\b"));
    CHECK(!strcmp(fs_join(j, sizeof j, "", "b"), "b"));
    CHECK(!strcmp(fs_join(j, sizeof j, NULL, "b"), "b"));

    /* mkdir -p, also with a non-ASCII name (UTF-8 path through the wide API on Windows) */
    snprintf(dir, sizeof dir, "%s/x/\xc3\xa4\xc3\xb6/", base);
    CHECK(!fs_exists(base));
    CHECK(fs_mkdirs(dir) == 0);
    CHECK(fs_exists(dir));
    CHECK(fs_mkdirs(dir) == 0);   /* again: already there */

    /* atomic write, read back, overwrite with a shorter text, no .tmp left */
    fs_join(path, sizeof path, dir, "prefs.json");
    CHECK(fs_read_all(path, NULL) == NULL);
    CHECK(fs_write_atomic(path, "{\"a\":1234567890}", 16) == 0);
    size_t n = 0;
    char *b = fs_read_all(path, &n);
    CHECK(b && n == 16 && !strcmp(b, "{\"a\":1234567890}"));
    free(b);
    CHECK(fs_write_atomic(path, "{}", 2) == 0);
    b = fs_read_all(path, &n);
    CHECK(b && n == 2 && !strcmp(b, "{}"));
    free(b);
    snprintf(other, sizeof other, "%s.tmp", path);
    CHECK(!fs_exists(other));

    /* empty file and a large one (more than the 4 KiB first read) */
    CHECK(fs_write_atomic(path, "", 0) == 0);
    b = fs_read_all(path, &n);
    CHECK(b && n == 0 && b[0] == 0);
    free(b);
    size_t big = 300000;
    char *data = malloc(big);
    for (size_t i = 0; i < big; i++) data[i] = (char)(i * 7);
    CHECK(fs_write_atomic(path, data, big) == 0);
    b = fs_read_all(path, &n);
    CHECK(b && n == big && !memcmp(b, data, big));
    free(b);
    free(data);

    /* a write into a missing folder fails and leaves nothing */
    snprintf(other, sizeof other, "%s/missing/f.json", base);
    CHECK(fs_write_atomic(other, "x", 1) != 0);
    CHECK(!fs_exists(other));

    /* remove */
    CHECK(fs_remove(path) == 0);
    CHECK(!fs_exists(path));
    CHECK(fs_remove(path) == 0);   /* not there: still ok */

    /* clean up the test folders */
    snprintf(other, sizeof other, "%s/x/\xc3\xa4\xc3\xb6", base);
    CHECK(fs_remove(other) == 0);
    snprintf(other, sizeof other, "%s/x", base);
    CHECK(fs_remove(other) == 0);
    CHECK(fs_remove(base) == 0);

    printf("test_fsutil: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
