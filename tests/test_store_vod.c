/* LINK: store.c store_stats.c prefs.c prefs_migrate.c prefs_schema_gen.c jw.c fsutil.c clock.c utf.c unicode_tables.c */
/*
 * Unit test of src/data/store_vod.c (P09): vod_info as vod.json. VodProgressStore.save rules, resume position, the
 * 90 % rule of VodSeen/Movie.resumeProgressPercent, the history order of getHistory + continueWatching, clearing the
 * history, and MainApp's pruning at start (200 history rows, then 200 rows by id). Clock: SHRUG_FAKE_NOW.
 */
#include "fixtures/P09/fakes.h"

static Item vod(const char *id, const char *login)
{
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_VOD;
    it.offset_s = -1;
    it.progress_pct = -1;
    snprintf(it.id, sizeof it.id, "%s", id);
    snprintf(it.user_id, sizeof it.user_id, "123");
    snprintf(it.login, sizeof it.login, "%s", login);
    snprintf(it.name, sizeof it.name, "Näme");
    snprintf(it.title, sizeof it.title, "Title \"quoted\" <b>");
    snprintf(it.game, sizeof it.game, "Just Chatting");
    snprintf(it.thumb, sizeof it.thumb, "https://x/thumb-%%{width}x%%{height}.jpg");
    snprintf(it.avatar, sizeof it.avatar, "https://x/a.png");
    return it;
}

static void test_save_rules(void)
{
    use_dir("save");
    boot();
    Item v = vod("2310000000", "login");
    Item s = v; s.kind = IT_STREAM;
    Item c = v; c.kind = IT_CLIP; c.vod_id = 2310000000LL;
    progress_save(&s, 60000, 120000);                  /* a stream: never */
    progress_save(&c, 60000, 120000);                  /* a clip: never (its vod_id is the source recording) */
    progress_save(&v, 999, 120000);                    /* under 1 s: never */
    Item z = v; snprintf(z.id, sizeof z.id, "abc"); z.vod_id = 0;
    progress_save(&z, 60000, 120000);                  /* no video id */
    CHECK(progress_position_ms(2310000000LL) == 0 && progress_percent(2310000000LL, 7200) == -1);
    CHECK(store_version(ST_PROGRESS) == 0);

    progress_save(&v, 61500, 7200400);                 /* new row: every column */
    CHECK(progress_position_ms(2310000000LL) == 61000);
    settle();
    char *t = read_in("vod.json");
    CHECKS(t, "[{\"id\":1,\"broadcast_id\":2310000000,\"position\":61,\"last_access\":\"2026-11-30T18:04:11.532Z\","
              "\"published_date\":null,\"video_thumbnail\":\"https://x/thumb-800x450.jpg\",\"logo_image\":\"https://x/a.png\","
              "\"vod_legth\":7200,\"channel_name\":\"Näme\",\"category_name\":\"Just Chatting\","
              "\"title\":\"Title \\\"quoted\\\" <b>\",\"channel_id\":123,\"channel_name_english\":\"login\"}]");
    free(t);

    clock_fake_advance(468);                           /* a whole second: Instant.toString drops the fraction */
    Item v2 = v;
    snprintf(v2.title, sizeof v2.title, "changed");    /* an existing row keeps its metadata */
    progress_save(&v2, 3000000, 0);                    /* unknown duration: the length stays */
    settle();
    t = read_in("vod.json");
    CHECK(t && strstr(t, "\"position\":3000,\"last_access\":\"2026-11-30T18:04:12Z\""));
    CHECK(t && strstr(t, "\"vod_legth\":7200") && strstr(t, "\"title\":\"Title"));
    free(t);
    progress_save(&v2, 3000000, 3600000);
    CHECK(progress_percent(2310000000LL, 3600) == 83); /* 3000 * 100 / 3600, integer division */

    /* the id comes from vod_id first, else from the first run of digits of id ("v123" style) */
    Item w = vod("v42abc7", "other");
    progress_save(&w, 5000, 10000);
    CHECK(progress_position_ms(42) == 5000);
}

static void test_percent(void)
{
    use_dir("pct");
    boot();
    Item v = vod("77", "l");
    progress_save(&v, 6480000, 7200000);
    CHECK(progress_percent(77, 7200) == 90);           /* watched (VodSeen.WATCHED_PERCENT) */
    progress_save(&v, 6479000, 7200000);
    CHECK(progress_percent(77, 7200) == 89);           /* not yet */
    CHECK(progress_percent(77, 0) == 0);               /* unknown duration */
    CHECK(progress_percent(78, 7200) == -1);           /* no row */
    progress_save(&v, 7200000, 7200000);
    CHECK(progress_percent(77, 7200) == 100);
    /* duplicate rows (an import): the position comes from the first, the list percentage from the last */
    write_in("vod.json", "[{\"id\":4,\"broadcast_id\":5,\"position\":10},{\"id\":9,\"broadcast_id\":5,\"position\":50}]");
    boot();
    CHECK(progress_position_ms(5) == 10000);
    CHECK(progress_percent(5, 100) == 50);
}

static void row(char *buf, size_t n, int id, long long bid, const char *access, const char *login)
{
    char a[64], l[64];
    if (access) snprintf(a, sizeof a, "\"%s\"", access); else snprintf(a, sizeof a, "null");
    if (login) snprintf(l, sizeof l, "\"%s\"", login); else snprintf(l, sizeof l, "null");
    size_t k = strlen(buf);
    snprintf(buf + k, n - k, "%s{\"id\":%d,\"broadcast_id\":%lld,\"position\":%d,\"last_access\":%s,\"vod_legth\":100,"
             "\"channel_name\":\"N\",\"title\":\"T%d\",\"channel_id\":%d,\"channel_name_english\":%s}",
             k > 1 ? "," : "", id, bid, id, a, id, id, l);
}

static void test_history(void)
{
    use_dir("hist");
    static char buf[200000];
    snprintf(buf, sizeof buf, "[");
    row(buf, sizeof buf, 1, 101, "2026-11-29T10:00:00Z", "a");
    row(buf, sizeof buf, 2, 102, "2026-11-29T10:30:00.000Z", "b");
    row(buf, sizeof buf, 3, 103, "2026-11-29T12:00:00.000+0100", "c");  /* old row form: 11:00 UTC */
    row(buf, sizeof buf, 4, 104, NULL, "d");                              /* not in the history */
    row(buf, sizeof buf, 5, 105, "2026-11-30T09:00:00Z", NULL);           /* no login: not in the history */
    row(buf, sizeof buf, 6, 106, "2026-11-29T10:30:00Z", "f");            /* same instant as 2, text sorts after it */
    strcat(buf, "]");
    write_in("vod.json", buf);
    boot();
    VodRow out[10];
    int n = vodhist_list(out, 10);
    CHECK(n == 4);
    /* text DESC: 3 ("...12:00..."), 6 ("10:30:00Z" > "10:30:00.000Z"), 2, 1; then by time: 3 (11:00), 6, 2, 1 */
    CHECK(n == 4 && out[0].broadcast_id == 103 && out[1].broadcast_id == 106 && out[2].broadcast_id == 102 &&
          out[3].broadcast_id == 101);
    CHECKS(out[0].channel_name_english, "c");
    CHECKS(out[0].title, "T3");
    CHECKS(out[0].channel_id, "3");
    CHECK(out[0].position_s == 3 && out[0].vod_legth_s == 100);
    CHECK(vodhist_list(out, 2) == 2);
    vodhist_clear();                                   /* "Clear recording history": positions stay */
    CHECK(vodhist_list(out, 10) == 0);
    CHECK(progress_position_ms(103) == 3000);
    settle();
    char *t = read_in("vod.json");
    CHECK(t && !strstr(t, "\"last_access\":\"") && strstr(t, "\"position\":3,"));
    free(t);
    /* an unparsable time empties the row (continueWatching's catch) */
    write_in("vod.json", "[{\"id\":1,\"broadcast_id\":1,\"position\":5,\"last_access\":\"yesterday\",\"channel_name_english\":\"x\"},"
                          "{\"id\":2,\"broadcast_id\":2,\"position\":5,\"last_access\":\"2026-11-29T10:00:00Z\",\"channel_name_english\":\"y\"}]");
    boot();
    CHECK(vodhist_list(out, 10) == 0);
    CHECK(progress_position_ms(2) == 5000);
}

static void test_prune(void)
{
    use_dir("prune");
    static char buf[400000];
    /* 250 history rows (ids 1..250, newest = highest id except the first ten, which are the newest of all) */
    snprintf(buf, sizeof buf, "[");
    for (int i = 1; i <= 250; i++) {
        char a[40];
        if (i <= 10) snprintf(a, sizeof a, "2026-11-30T%02d:00:00Z", i);
        else snprintf(a, sizeof a, "2026-%02d-%02dT00:00:00Z", 1 + (i - 11) / 28, 1 + (i - 11) % 28);
        row(buf, sizeof buf, i, 1000 + i, a, "l");
    }
    strcat(buf, "]");
    write_in("vod.json", buf);
    boot();                                            /* store_init prunes like MainApp at start */
    VodRow *out = malloc(300 * sizeof *out);
    int n = vodhist_list(out, 300);
    CHECK(n == 200);
    CHECK(out[0].broadcast_id == 1010 && out[9].broadcast_id == 1001);   /* the ten newest of all stay */
    CHECK(progress_position_ms(1011) == 0 && progress_position_ms(1060) == 0);  /* the 50 oldest went (11..60) */
    CHECK(progress_position_ms(1061) == 61000 && progress_position_ms(1250) == 250000);
    settle();
    char *t = read_in("vod.json");
    Sj *root = t ? sj_parse(t) : NULL;
    CHECK(root && sj_len(root) == 200);
    sj_free(root);
    free(t);

    /* the table rule: 120 history rows + 150 rows without history = 270 > 200 -> the 200 highest ids stay */
    snprintf(buf, sizeof buf, "[");
    for (int i = 1; i <= 270; i++) row(buf, sizeof buf, i, 5000 + i, i % 2 ? NULL : "2026-11-30T10:00:00Z", "l");
    strcat(buf, "]");
    write_in("vod.json", buf);
    boot();
    CHECK(progress_position_ms(5070) == 0 && progress_position_ms(5071) == 71000 && progress_position_ms(5270) == 270000);
    n = vodhist_list(out, 300);
    CHECK(n == 100);                                   /* the even ids 72..270 */
    free(out);

    /* below the limits nothing changes and nothing is written */
    use_dir("prune_small");
    write_in("vod.json", "[{\"id\":3,\"broadcast_id\":9,\"position\":1}]");
    unsigned v0 = store_version(ST_PROGRESS);
    boot();
    CHECK(store_version(ST_PROGRESS) == v0 && timers_pending() == 0);
    /* a new row after a load gets the next id after the highest */
    Item v = vod("10", "l");
    progress_save(&v, 2000, 0);
    settle();
    t = read_in("vod.json");
    CHECK(t && strstr(t, "{\"id\":4,\"broadcast_id\":10,"));
    free(t);
}

int main(void)
{
    _putenv("SHRUG_FAKE_NOW=2026-11-30T18:04:11.532Z");
    tmp_init("store_vod");
    test_save_rules();
    test_percent();
    test_history();
    test_prune();
    rm_tree(tmp_root);
    printf("test_store_vod: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
