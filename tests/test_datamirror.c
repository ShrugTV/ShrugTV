/* LINK: store.c store_vod.c store_stats.c prefs.c prefs_migrate.c prefs_schema_gen.c jw.c fsutil.c clock.c utf.c unicode_tables.c */
/*
 * Unit test of the second copy of the data (src/data/datamirror.c) with the
 * real settings and stores: what is written also lands in the copy; a missing, damaged or cut file comes back from it,
 * file by file, and never rolls the intact ones back; an outdated copy is refreshed and a damaged file never replaces a
 * good one; the data survives an uninstall. Kernel fakes: tests/fixtures/P09/fakes.h.
 */
#include "fixtures/P09/fakes.h"
#include "datamirror.h"

int  datamirror_start(void);
void datamirror__open_dir(const char *dir);

static char mir[700];

static void use(const char *name)
{
    char sub[100];
    datamirror_reset();
    use_dir(name);
    snprintf(sub, sizeof sub, "%s_copy", name);
    snprintf(mir, sizeof mir, "%s%s/", tmp_root, sub);
    rm_tree(mir);
}

/* an app start: mirror, settings, stores, the first tick of the io thread */
static void start(void)
{
    CHECK(datamirror_init(data_dir, mir) == 1);
    boot();
    datamirror_start();
    io_run_all();
}

static int is(const char *dir, const char *name, const char *want)
{
    char p[900];
    char *b = fs_read_all(fs_join(p, sizeof p, dir, name), NULL);
    int ok = want ? b && !strcmp(b, want) : b == NULL;
    if (!ok) printf("     %s%s: %.120s\n", dir, name, b ? b : "(missing)");
    free(b);
    return ok;
}

/* past the hook: what a power cut, a flash error or a hand does to a file */
static void spoil(const char *dir, const char *name, const char *text)
{
    char p[900];
    fs_join(p, sizeof p, dir, name);
    if (!text) { DeleteFileA(p); return; }
    HANDLE h = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD done = 0;
    CHECK(h != INVALID_HANDLE_VALUE);
    WriteFile(h, text, (DWORD)strlen(text), &done, NULL);
    CloseHandle(h);
}

/* the file cut in half */
static void cut(const char *dir, const char *name)
{
    char p[900], *b = fs_read_all(fs_join(p, sizeof p, dir, name), NULL);
    CHECK(b && strlen(b) > 4);
    if (!b) return;
    b[strlen(b) / 2] = 0;
    spoil(dir, name, b);
    free(b);
}

static void fill(void)
{
    pref_set_str(P("pref_skin"), "nord");
    fav_set("41", 1);
    clipsseen_mark("slugA");
    WatchSession w = { .id = 1764435600000LL, .channel_id = "7", .played_sec = 600, .day = "2026-11-29", .hour = 18 };
    stats_upsert(&w);
    priv_write("auth", "{\"t\":1}");
    priv_write("tour", "{\"seen\":4}");
    settle();
    prefs_flush();
}

static int sessions(void)
{
    WatchSession *r;
    int n = stats_range("2000-01-01", "2099-12-31", &r);
    free(r);
    return n;
}

static int priv_is(const char *name, const char *want)
{
    char *j = NULL;
    int ok = priv_read(name, &j) == 0 && !strcmp(j, want);
    free(j);
    return ok;
}

static void test_writes(void)
{
    use("writes");
    CHECK(datamirror_init(data_dir, NULL) == 0);        /* the PC test build has none of its own */
    boot();
    fav_set("1", 1);
    settle();
    CHECK(!fs_exists(mir));
    /* the first start with a copy: what is there goes over, caches do not */
    write_in("home.bin", "cache");
    start();
    CHECK(is(mir, "favorites.json", "[\"1\"]"));
    CHECK(is(mir, "home.bin", NULL));
    fav_set("2", 1);
    priv_write("tour", "{\"seen\":4}");
    priv_write("companion_devices", "[]");
    priv_write("input", "{\"colour_keys\":1}");
    priv_write("update", "{\"x\":1}");
    settle();
    CHECK(is(mir, "favorites.json", "[\"1\",\"2\"]"));
    CHECK(is(mir, "priv/tour.json", "{\"seen\":4}") && is(mir, "priv/companion_devices.json", "[]"));
    CHECK(is(mir, "priv/input.json", "{\"colour_keys\":1}"));
    CHECK(is(mir, "priv/update.json", NULL));           /* not a listed file */
    char p[900];
    fs_remove(fs_join(p, sizeof p, data_dir, "favorites.json"));
    CHECK(is(mir, "favorites.json", NULL));
    CHECK(datamirror_init(data_dir, data_dir) == 0);    /* the same folder twice: no copy */
}

/* Android from 11 on: what holds no secret lies in a folder adb can read, the rest stays inside the app */
static void test_open_folder(void)
{
    char open_[750], p[900];
    use("open");
    snprintf(open_, sizeof open_, "%sopen_shared/", tmp_root);
    rm_tree(open_);
    fs_mkdirs(open_);
    CHECK(datamirror_init(data_dir, mir) == 1);
    datamirror__open_dir(open_);
    boot();
    fill();
    CHECK(is(open_, "favorites.json", "[\"41\"]") && is(mir, "favorites.json", NULL));
    CHECK(fs_exists(fs_join(p, sizeof p, open_, "prefs.json")));
    CHECK(is(mir, "priv/auth.json", "{\"t\":1}") && is(open_, "priv/auth.json", NULL) && is(open_, "auth.json", NULL));
    cut(data_dir, "favorites.json");
    spoil(data_dir, "priv/auth.json", "");
    boot();
    CHECK(fav_has("41") && priv_is("auth", "{\"t\":1}"));
    fs_remove(fs_join(p, sizeof p, data_dir, "favorites.json"));
    CHECK(is(open_, "favorites.json", NULL));
}

/* one file is damaged: it comes back, the others keep their newer content */
static void test_damaged(void)
{
    use("damaged");
    start();
    fill();
    datamirror_reset();                                 /* newer than their copies: the copy folder was full */
    fav_set("42", 1);
    pref_set_str(P("pref_skin"), "ocean");
    settle();
    prefs_flush();
    cut(data_dir, "prefs.json");
    start();
    CHECKS(pref_str(P("pref_skin")), "nord");           /* the older copy, not the defaults */
    CHECK(fav_has("41") && fav_has("42"));              /* and favorites.json is not rolled back */
    CHECK(is(mir, "favorites.json", "[\"41\",\"42\"]"));   /* the outdated copy followed */
    char p[900];
    CHECK(fs_exists(fs_join(p, sizeof p, data_dir, "prefs.json.bad")));
    char *t = read_in("prefs.json");
    CHECK(t && strstr(t, "\"nord\""));                  /* written back at once */
    free(t);

    cut(data_dir, "favorites.json");
    spoil(data_dir, "clips_seen.json", "");             /* a power cut's empty file */
    spoil(data_dir, "priv/auth.json", "{\"t\":");
    start();
    CHECK(fav_has("41") && fav_has("42") && clipsseen_has("slugA") && priv_is("auth", "{\"t\":1}"));
    io_run_all();
    CHECK(is(data_dir, "priv/auth.json", "{\"t\":1}") && is(data_dir, "favorites.json", "[\"41\",\"42\"]"));
    CHECK(fs_exists(fs_join(p, sizeof p, data_dir, "favorites.json.bad")));
    CHECK(!fs_exists(fs_join(p, sizeof p, data_dir, "priv/auth.json.bad")));
}

/* one file is missing */
static void test_missing(void)
{
    use("missing");
    start();
    fill();
    spoil(data_dir, "watch_stats.json", NULL);
    spoil(data_dir, "priv/tour.json", NULL);
    start();
    CHECK(sessions() == 1 && priv_is("tour", "{\"seen\":4}"));
    io_run_all();
    CHECK(is(data_dir, "priv/tour.json", "{\"seen\":4}"));
    char *t = read_in("watch_stats.json");
    CHECK(t && strstr(t, "\"played_sec\":600"));
    free(t);
}

/* neither copy is any good: empty, and the damaged file does not spread */
static void test_both_bad(void)
{
    use("both");
    start();
    fill();
    cut(data_dir, "favorites.json");
    cut(mir, "favorites.json");
    cut(mir, "clips_seen.json");
    cut(mir, "prefs.json");
    spoil(mir, "priv/auth.json", "{\"t\":");
    start();
    CHECK(!fav_has("41") && clipsseen_has("slugA") && priv_is("auth", "{\"t\":1}"));
    CHECKS(pref_str(P("pref_skin")), "nord");
    CHECK(is(mir, "clips_seen.json", "{\"slugs\":\"slugA\"}") && is(mir, "priv/auth.json", "{\"t\":1}"));   /* mended */
    /* a damaged data file does not go over its good copy, whoever is first */
    cut(data_dir, "clips_seen.json");
    CHECK(datamirror_sync() == 0);
    CHECK(is(mir, "clips_seen.json", "{\"slugs\":\"slugA\"}"));
}

/* uninstall: the app's folder is gone, everything comes back */
static void test_uninstall(void)
{
    use("gone");
    start();
    fill();
    rm_tree(data_dir);
    fs_mkdirs(data_dir);
    start();
    CHECKS(pref_str(P("pref_skin")), "nord");
    CHECK(fav_has("41") && clipsseen_has("slugA") && sessions() == 1);
    CHECK(priv_is("auth", "{\"t\":1}") && priv_is("tour", "{\"seen\":4}"));
    /* a sign-out reaches the copy: the tokens do not come back */
    priv_write("auth", "{}");
    settle();
    rm_tree(data_dir);
    fs_mkdirs(data_dir);
    start();
    CHECK(priv_is("auth", "{}"));
}

int main(void)
{
    _putenv("SHRUG_FAKE_NOW=2026-11-30T18:04:11Z");
    tmp_init("datamirror");
    test_writes();
    test_open_folder();
    test_damaged();
    test_missing();
    test_both_bad();
    test_uninstall();
    datamirror_reset();
    rm_tree(tmp_root);
    printf("test_datamirror: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
