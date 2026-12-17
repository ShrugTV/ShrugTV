/* LINK: fsutil.c */
/* Tests for src/data/datamirror.c in fresh folders under the system temp dir */
#include "datamirror.h"
#include "fsutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static int has(const char *dir, const char *name, const char *want)
{
    char p[900];
    fs_join(p, sizeof p, dir, name);
    char *b = fs_read_all(p, NULL);
    int ok = want ? b && !strcmp(b, want) : b == NULL;
    free(b);
    return ok;
}

static void put(const char *dir, const char *name, const char *text)
{
    char p[900];
    fs_join(p, sizeof p, dir, name);
    fs_write_atomic(p, text, strlen(text));
}

int main(void)
{
    char base[600], data[700], mir[700], priv[800];
    const char *tmp = getenv("TEMP");
    if (!tmp || !*tmp) tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(base, sizeof base, "%s/shrug_test_datamirror_%ld_%d", tmp, (long)time(NULL), rand());
    snprintf(data, sizeof data, "%s/app/", base);
    snprintf(mir, sizeof mir, "%s/mirror", base);   /* without a trailing slash on purpose */
    snprintf(priv, sizeof priv, "%spriv/", data);
    fs_mkdirs(priv);

    /* desktop build: no default mirror dir, nothing happens */
    CHECK(datamirror_init(data, NULL) == 0);
    put(data, "prefs.json", "{\"a\":1}");
    CHECK(!fs_exists(mir));

    /* first start with a mirror: existing files are copied, caches are not */
    put(data, "home.bin", "cache");
    put(data, "priv/auth.json", "{\"t\":1}");
    CHECK(datamirror_init(data, mir) == 0);
    CHECK(has(mir, "prefs.json", "{\"a\":1}"));
    CHECK(has(mir, "priv/auth.json", "{\"t\":1}"));
    CHECK(has(mir, "home.bin", NULL));

    /* later writes and removals follow; other files do not */
    put(data, "prefs.json", "{\"a\":2}");
    put(data, "favorites.json", "[\"1\"]");
    put(data, "vod.json.tmp", "x");
    put(data, "logs/x.log", "x");
    CHECK(has(mir, "prefs.json", "{\"a\":2}"));
    CHECK(has(mir, "favorites.json", "[\"1\"]"));
    CHECK(has(mir, "vod.json.tmp", NULL));
    char p[900];
    fs_remove(fs_join(p, sizeof p, data, "priv/auth.json"));   /* sign-out */
    CHECK(has(mir, "priv/auth.json", NULL));
    put(data, "priv/auth.json", "{\"t\":2}");
    CHECK(has(mir, "priv/auth.json", "{\"t\":2}"));

    /* a normal start with data present: no restore, mirror kept */
    CHECK(datamirror_init(data, mir) == 0);
    CHECK(has(data, "prefs.json", "{\"a\":2}"));

    /* uninstall: data folder gone; the next start restores from the mirror */
    datamirror_reset();
    fs_remove(fs_join(p, sizeof p, data, "prefs.json"));
    fs_remove(fs_join(p, sizeof p, data, "favorites.json"));
    fs_remove(fs_join(p, sizeof p, data, "priv/auth.json"));
    CHECK(has(mir, "prefs.json", "{\"a\":2}"));   /* the hook was off: the mirror stayed */
    CHECK(datamirror_init(data, mir) == 3);
    CHECK(has(data, "prefs.json", "{\"a\":2}"));
    CHECK(has(data, "favorites.json", "[\"1\"]"));
    CHECK(has(data, "priv/auth.json", "{\"t\":2}"));

    /* a prefs.json that is no JSON object counts as missing: the mirror's copy comes back */
    datamirror_reset();
    put(data, "prefs.json", "{\"a\":");
    CHECK(datamirror_init(data, mir) == 3);
    CHECK(has(data, "prefs.json", "{\"a\":2}"));
    /* and a broken mirror copy is never restored over a fresh start */
    datamirror_reset();
    fs_remove(fs_join(p, sizeof p, data, "prefs.json"));
    put(mir, "prefs.json", "garbage");
    CHECK(datamirror_init(data, mir) == 0);
    CHECK(!fs_exists(fs_join(p, sizeof p, data, "prefs.json")));

    /* same dir for both: no mirror */
    CHECK(datamirror_init(data, data) == 0);
    datamirror_reset();

    printf("test_datamirror: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
