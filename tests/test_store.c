/* LINK: store_vod.c store_stats.c prefs.c prefs_migrate.c prefs_schema_gen.c jw.c fsutil.c clock.c utf.c unicode_tables.c */
/*
 * Unit test of src/data/store.c (P09): favourites (favorite_info), live history (LiveStreamHistory.kt, 100), clips
 * seen (ClipsSeen.kt, 500), the saved home screen, private files, the 500 ms debounce with the sequence guard,
 * unparsable files kept as .bad, the full-backup decision gate, and a kill during write (the file is always one
 * complete snapshot). Kernel fakes: tests/fixtures/P09/fakes.h.
 */
#include "fixtures/P09/fakes.h"

/* ---- favourites ---- */

static void test_favorites(void)
{
    use_dir("fav");
    boot();
    char out[8][24];
    CHECK(fav_list(out, 8) == 0 && !fav_has("9"));
    int ev = store_events[ST_FAVORITES];
    fav_set("9", 1);
    fav_set("10", 1);
    fav_set("123", 1);
    fav_set("9", 1);                                   /* again: the id set stays the same, no event */
    CHECK(store_events[ST_FAVORITES] == ev + 3);
    CHECK(fav_has("9") && fav_has("10") && !fav_has("1"));
    CHECK(fav_list(out, 8) == 3);
    CHECKS(out[0], "10"); CHECKS(out[1], "123"); CHECKS(out[2], "9");      /* String-sorted like /api/favorites */
    CHECK(fav_list(out, 2) == 2);
    CHECK(read_in("favorites.json") == NULL);          /* nothing before the 500 ms debounce */
    CHECK(timers_pending() == 1);
    for (int i = 1; i <= MAX_TIMERS; i++) if (timers[i].fn) CHECK(timers[i].ms == 500);
    settle();
    char *t = read_in("favorites.json");
    CHECKS(t, "[\"10\",\"123\",\"9\"]");
    free(t);
    fav_set("123", 0);
    fav_set("77", 0);                                  /* not there: nothing */
    settle();
    t = read_in("favorites.json");
    CHECKS(t, "[\"10\",\"9\"]");
    free(t);
    /* a file with duplicates, numbers and junk (an import, another version) */
    write_in("favorites.json", "[\"5\",5,\"5\",\"\",null,{\"x\":1},\"41\"]");
    boot();
    CHECK(fav_list(out, 8) == 2);
    CHECKS(out[0], "41"); CHECKS(out[1], "5");
    fav_set("", 1);
    fav_set(NULL, 1);
    fav_set("123456789012345678901234", 1);            /* longer than an id slot: refused */
    CHECK(fav_list(out, 8) == 2);
}

/* ---- live history in pref_live_stream_history_channel_ids ---- */

static void test_live_history(void)
{
    use_dir("hist");
    boot();
    PrefId p = P("pref_live_stream_history_channel_ids");
    char out[120][24];
    livehist_add("1");
    CHECKS(pref_str(p), "1");
    livehist_add("2");
    livehist_add("3");
    livehist_add("1");                                 /* seen again: moves to the front */
    CHECKS(pref_str(p), "1,3,2");
    CHECK(livehist_list(out, 120) == 3);
    CHECKS(out[0], "1"); CHECKS(out[2], "2");
    livehist_remove("3");
    CHECKS(pref_str(p), "1,2");
    livehist_remove("9");
    CHECKS(pref_str(p), "1,2");
    for (int i = 100; i < 205; i++) { char id[8]; snprintf(id, sizeof id, "%d", i); livehist_add(id); }
    CHECK(livehist_list(out, 120) == 100);             /* MAX_ENTRIES: the oldest are cut at the end */
    CHECKS(out[0], "204"); CHECKS(out[99], "105");
    pref_set_str(p, ",7,,8,7,");                       /* stored by another version / an import */
    CHECK(livehist_list(out, 120) == 3);
    CHECKS(out[0], "7"); CHECKS(out[1], "8"); CHECKS(out[2], "7");
    livehist_add("7");                                 /* remove() drops the first 7 only, like MutableList.remove */
    CHECKS(pref_str(p), "7,8,7");
    unsigned v = store_version(ST_LIVE_HISTORY);
    livehist_clear();
    CHECKS(pref_str(p), "");
    CHECK(store_version(ST_LIVE_HISTORY) == v + 1);
    livehist_remove("7");                              /* empty stays empty */
    CHECKS(pref_str(p), "");
    livehist_add("42");
    prefs_flush();
    io_run_all();
    boot();
    CHECK(livehist_list(out, 120) == 1);
    CHECKS(out[0], "42");
}

/* ---- clips seen ---- */

static void test_clips_seen(void)
{
    use_dir("clips");
    boot();
    clipsseen_mark("A");
    clipsseen_mark("B");
    clipsseen_mark("A");                               /* opened again: to the end */
    clipsseen_mark("");
    settle();
    char *t = read_in("clips_seen.json");
    CHECKS(t, "{\"slugs\":\"B,A\"}");
    free(t);
    CHECK(clipsseen_has("A") && clipsseen_has("B") && !clipsseen_has("C") && !clipsseen_has(""));
    for (int i = 0; i < 520; i++) { char s[16]; snprintf(s, sizeof s, "S%d", i); clipsseen_mark(s); }
    CHECK(!clipsseen_has("B") && !clipsseen_has("A") && !clipsseen_has("S19") && clipsseen_has("S20") && clipsseen_has("S519"));
    settle();
    t = read_in("clips_seen.json");
    CHECK(t && !strncmp(t, "{\"slugs\":\"S20,S21,", 18));
    CHECK(t && strstr(t, ",S519\"}") && !strstr(t, "S19,"));
    free(t);
    /* ClipsSeen.decode: empty parts and duplicates dropped, the first stays */
    write_in("clips_seen.json", "{\"slugs\":\",x,,y,x,z,\"}");
    boot();
    CHECK(clipsseen_has("x") && clipsseen_has("y") && clipsseen_has("z"));
    clipsseen_mark("y");
    settle();
    t = read_in("clips_seen.json");
    CHECKS(t, "{\"slugs\":\"x,z,y\"}");
    free(t);
}

/* ---- saved home screen ---- */

static void test_homecache(void)
{
    use_dir("home");
    boot();
    size_t n = 7;
    CHECK(homecache_load("u1", &n) == NULL && n == 0);
    CHECK(homecache_save("u1", "\x01\x00\x02rows", 7) == 0);
    void *b = homecache_load("u1", &n);
    CHECK(b && n == 7 && !memcmp(b, "\x01\x00\x02rows", 7));
    free(b);
    CHECK(homecache_load("u2", &n) == NULL);           /* another account sees nothing */
    settle();
    boot();
    b = homecache_load("u1", &n);
    CHECK(b && n == 7 && !memcmp(b, "\x01\x00\x02rows", 7));
    free(b);
    homecache_clear();
    settle();
    char p[900];
    CHECK(!fs_exists(fs_join(p, sizeof p, data_dir, "home.bin")));
    CHECK(homecache_load("u1", &n) == NULL);
    write_in("home.bin", "garbage of some length");    /* unreadable: deleted like HomeCache.load */
    boot();
    CHECK(homecache_load("u1", &n) == NULL);
    CHECK(!fs_exists(fs_join(p, sizeof p, data_dir, "home.bin")));
    CHECK(homecache_save("u1", NULL, 0) == 0);
    b = homecache_load("u1", &n);
    CHECK(b && n == 0);
    free(b);
}

/* ---- private files ---- */

static void test_priv(void)
{
    use_dir("priv");
    boot();
    char *j = (char *)1;
    CHECK(priv_read("auth", &j) == -1 && j == NULL);
    CHECK(priv_write("auth", "{\"t\":1}") == 0);
    CHECK(priv_read("auth", &j) == 0);                 /* visible at once, before the io thread wrote it */
    CHECKS(j, "{\"t\":1}");
    free(j);
    CHECK(priv_write("auth", "{\"t\":2}") == 0);
    io_run_all();
    char *f = read_in("priv/auth.json");
    CHECKS(f, "{\"t\":2}");
    free(f);
    CHECK(priv_write("../x", "{}") == -1 && priv_write("a/b", "{}") == -1 && priv_write("", "{}") == -1);
    CHECK(priv_read("..\\x", &j) == -1);
    int ev = store_events[ST_DEVICES];
    CHECK(priv_write("devices", "[]") == 0);
    CHECK(store_events[ST_DEVICES] == ev + 1);
    io_run_all();
    boot();
    CHECK(priv_read("auth", &j) == 0);
    CHECKS(j, "{\"t\":2}");
    free(j);
}

/* ---- debounce, sequence guard, .bad, decision gate ---- */

static void test_machinery(void)
{
    use_dir("mach");
    boot();
    fav_set("1", 1);
    fav_set("2", 1);
    CHECK(timers_pending() == 1);                      /* the second change restarted the one timer */
    fire_timers();                                     /* snapshot 1 ("1","2") queued on the io thread */
    fav_set("3", 1);
    store_flush();                                     /* quit: snapshot 2 written synchronously */
    io_run_all();                                      /* the older snapshot 1 arrives late: ignored */
    char *t = read_in("favorites.json");
    CHECKS(t, "[\"1\",\"2\",\"3\"]");
    free(t);
    write_in("vod.json", "{not json");
    write_in("watch_stats.json", "{\"an\":\"object\"}");
    boot();
    char p[900];
    CHECK(fs_exists(fs_join(p, sizeof p, data_dir, "vod.json.bad")));
    CHECK(fs_exists(fs_join(p, sizeof p, data_dir, "watch_stats.json.bad")));
    CHECK(!fs_exists(fs_join(p, sizeof p, data_dir, "vod.json")));
    char rep[32] = "x";
    CHECK(store_export_json(NULL, 0) == -2);
    CHECK(store_import_json(NULL, 0, rep, sizeof rep) == -2);
    CHECKS(rep, "unsupported");
}

/* ---- kill during write ---- */

static int child_main(const char *dir)
{
    snprintf(data_dir, sizeof data_dir, "%s", dir);
    boot();
    for (long long i = 1;; i++) {
        char s[64];
        for (int k = 0; k < 600; k++) { snprintf(s, sizeof s, "slug_%lld_%d_padding_padding_padding", i, k); clipsseen_mark(s); }
        store_flush();
    }
    return 0;
}

static void test_kill(const char *self)
{
    use_dir("kill");
    write_in("clips_seen.json", "{\"slugs\":\"first\"}");
    int complete = 0, runs = 16;
    for (int r = 0; r < runs; r++) {
        char cmd[1600];
        snprintf(cmd, sizeof cmd, "\"%s\" child \"%s\"", self, data_dir);
        STARTUPINFOA si = { sizeof si };
        PROCESS_INFORMATION pi;
        if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CHECK(0); return; }
        Sleep(30 + (DWORD)(r * 37 % 170));
        TerminateProcess(pi.hProcess, 9);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        char *t = read_in("clips_seen.json");
        Sj *root = t ? sj_parse(t) : NULL;
        CHECK(root && root->type == SJ_OBJ);
        const char *s = root ? sj_str(root, "slugs") : "";
        if (strcmp(s, "first")) {
            /* one complete snapshot: 500 slugs, the newest of one round at the end */
            int parts = 1;
            for (const char *q = s; *q; q++) parts += *q == ',';
            CHECK(parts == 500);
            CHECK(strstr(s, "_599_padding_padding_padding") != NULL);
            complete++;
        }
        sj_free(root);
        free(t);
    }
    printf("kill during write: %d runs, %d with a newer complete snapshot, 0 broken files\n", runs, complete);
    CHECK(complete > 0);
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "child")) return child_main(argv[2]);
    tmp_init("store");
    test_favorites();
    test_live_history();
    test_clips_seen();
    test_homecache();
    test_priv();
    test_machinery();
    char self[MAX_PATH];
    GetModuleFileNameA(NULL, self, sizeof self);
    test_kill(self);
    rm_tree(tmp_root);
    printf("test_store: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
