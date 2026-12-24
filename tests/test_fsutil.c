/* Tests for src/base/fsutil.c in a fresh folder under the system temp dir: python tools/build.py test */
#include "fsutil.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

extern long long fs__room;

static int hooks, failed, failed_err;
static char failed_path[900];
static void on_hook(const char *path, const void *data, size_t n, int removed)
{
    (void)path; (void)data; (void)n; (void)removed;
    hooks++;
}
static void on_fail(const char *path, int err)
{
    failed++;
    failed_err = err;
    snprintf(failed_path, sizeof failed_path, "%s", path);
}
static char *no_copy_but_this(const char *path, size_t *n) { *n = 4; return strstr(path, "prefs") ? strdup("copy") : NULL; }

static int is(const char *path, const char *want)
{
    char *b = fs_read_all(path, NULL);
    int ok = want ? b && !strcmp(b, want) : b == NULL;
    free(b);
    return ok;
}

/* a full disk, a blocked file, the write for caches, rename, the second copy */
static void test_v1_append(const char *dir)
{
    char path[800], tmp[820], to[800];
    fs_join(path, sizeof path, dir, "data.json");
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    fs_set_hook(on_hook);
    fs_set_fail(on_fail);
    CHECK(fs_write_atomic(path, "{\"a\":1}", 7) == 0 && hooks == 1 && failed == 0);
    /* full disk: the write is cut short, the old content stays, no half file is left */
    fs__room = 4;
    CHECK(fs_write_atomic(path, "{\"a\":2}", 7) == -1);
    CHECK(failed == 1 && failed_err == ENOSPC && !strcmp(failed_path, path) && hooks == 1);
    CHECK(is(path, "{\"a\":1}") && !fs_exists(tmp));
    CHECK(fs_write_cache(path, "{\"a\":2}", 7) == -1 && failed == 1);   /* a cache is silent */
    CHECK(is(path, "{\"a\":1}") && !fs_exists(tmp));
    fs__room = -1;
    /* nothing may be written there: a folder stands where the temporary file goes */
    CHECK(fs_mkdirs(tmp) == 0);
    CHECK(fs_write_atomic(path, "{\"a\":3}", 7) == -1 && failed == 2 && failed_err != 0);
    CHECK(is(path, "{\"a\":1}"));
    CHECK(fs_remove(tmp) == 0);
    CHECK(fs_write_atomic(path, "{\"a\":4}", 7) == 0 && is(path, "{\"a\":4}") && failed == 2 && hooks == 3);
    /* caches: same content, no hook */
    CHECK(fs_write_cache(path, "{\"a\":5}", 7) == 0 && is(path, "{\"a\":5}") && !fs_exists(tmp) && hooks == 3);
    fs_set_hook(NULL);
    fs_set_fail(NULL);
    /* rename replaces */
    fs_join(to, sizeof to, dir, "data.json.bad");
    CHECK(fs_write_atomic(to, "old", 3) == 0);
    CHECK(fs_rename(path, to) == 0 && is(to, "{\"a\":5}") && !fs_exists(path));
    CHECK(fs_rename(path, to) == -1);
    CHECK(fs_remove(to) == 0);
    /* the second copy */
    size_t n = 9;
    CHECK(fs_read_copy(path, &n) == NULL && n == 0);
    fs_set_copy(no_copy_but_this);
    char *c = fs_read_copy("x/prefs.json", &n);
    CHECK(c && !strcmp(c, "copy") && n == 4 && !fs_read_copy(path, &n));
    free(c);
    fs_set_copy(NULL);
}

static double ms_now(void)
{
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

/* what the fsyncs cost here (printed, not checked) */
static void time_writes(const char *dir)
{
    enum { N = 60, SIZE = 20000 };
    static char data[SIZE];
    char path[800], name[40];
    double ms[2];
    for (int k = 0; k < 2; k++) {
        double t = ms_now();
        for (int i = 0; i < N; i++) {
            snprintf(name, sizeof name, "p%d.img", i);
            fs_join(path, sizeof path, dir, name);
            CHECK((k ? fs_write_cache : fs_write_atomic)(path, data, SIZE) == 0);
        }
        ms[k] = ms_now() - t;
        for (int i = 0; i < N; i++) {
            snprintf(name, sizeof name, "p%d.img", i);
            fs_remove(fs_join(path, sizeof path, dir, name));
        }
    }
    printf("%d pictures of %d KB: durable %.0f ms, cache %.0f ms\n", N, SIZE / 1000, ms[0], ms[1]);
}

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

    test_v1_append(dir);
    time_writes(dir);

    /* clean up the test folders */
    snprintf(other, sizeof other, "%s/x/\xc3\xa4\xc3\xb6", base);
    CHECK(fs_remove(other) == 0);
    snprintf(other, sizeof other, "%s/x", base);
    CHECK(fs_remove(other) == 0);
    CHECK(fs_remove(base) == 0);

    printf("test_fsutil: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
