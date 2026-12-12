/* LINK: store.c store_vod.c prefs.c prefs_migrate.c prefs_schema_gen.c jw.c fsutil.c clock.c utf.c unicode_tables.c */
/*
 * Unit test of src/data/store_stats.c (P09): watch_session as watch_stats.json. Upsert by id (REPLACE), the range
 * query (day text compare, ORDER BY id), MIN(day) through LocalDate.parse, clear, and the pruning at start by
 * pref_stats_keep_months (12/25/60, else 25; LocalDate.minusMonths clamps the day). Clock: SHRUG_FAKE_NOW (UTC).
 */
#include "fixtures/P09/fakes.h"

static WatchSession ws(long long id, const char *day, int hour, long long played)
{
    WatchSession w;
    memset(&w, 0, sizeof w);
    w.id = id;
    snprintf(w.channel_id, sizeof w.channel_id, "123");
    snprintf(w.channel_login, sizeof w.channel_login, "login");
    snprintf(w.channel_name, sizeof w.channel_name, "Näme");
    snprintf(w.category, sizeof w.category, "Just Chatting");
    snprintf(w.day, sizeof w.day, "%s", day);
    w.hour = hour;
    w.played_sec = played;
    return w;
}

static void test_upsert_range(void)
{
    use_dir("range");
    boot();
    WatchSession a = ws(1764435600000LL, "2026-11-29", 18, 60);
    stats_upsert(&a);
    a.played_sec = 1800;                                /* checkpoint: the same row again */
    a.is_vod = 1;
    stats_upsert(&a);
    WatchSession b = ws(1764400000000LL, "2026-11-29", 8, 120);
    b.is_vod = 1; b.is_clip = 1;
    stats_upsert(&b);
    WatchSession c = ws(1764500000000LL, "2026-11-30", 11, 300);
    stats_upsert(&c);
    WatchSession *r;
    int n = stats_range("2026-11-29", "2026-11-29", &r);
    CHECK(n == 2);
    CHECK(n == 2 && r[0].id == 1764400000000LL && r[1].id == 1764435600000LL);   /* ORDER BY id */
    CHECK(n == 2 && r[1].played_sec == 1800 && r[1].is_vod && !r[1].is_clip && r[0].is_clip);
    free(r);
    n = stats_range("2026-11-01", "2026-12-31", &r);
    CHECK(n == 3);
    free(r);
    n = stats_range("2026-12-01", "2026-12-31", &r);
    CHECK(n == 0 && r == NULL);
    char day[11];
    CHECK(stats_oldest_day(day) == 1);
    CHECKS(day, "2026-11-29");
    settle();
    char *t = read_in("watch_stats.json");
    CHECKS(t, "[{\"id\":1764400000000,\"channel_id\":123,\"channel_login\":\"login\",\"channel_name\":\"Näme\","
              "\"category\":\"Just Chatting\",\"is_vod\":true,\"is_clip\":true,\"played_sec\":120,\"day\":\"2026-11-29\",\"hour\":8},"
              "{\"id\":1764435600000,\"channel_id\":123,\"channel_login\":\"login\",\"channel_name\":\"Näme\","
              "\"category\":\"Just Chatting\",\"is_vod\":true,\"is_clip\":false,\"played_sec\":1800,\"day\":\"2026-11-29\",\"hour\":18},"
              "{\"id\":1764500000000,\"channel_id\":123,\"channel_login\":\"login\",\"channel_name\":\"Näme\","
              "\"category\":\"Just Chatting\",\"is_vod\":false,\"is_clip\":false,\"played_sec\":300,\"day\":\"2026-11-30\",\"hour\":11}]");
    free(t);
    boot();                                            /* read back */
    n = stats_range("2026-11-29", "2026-11-30", &r);
    CHECK(n == 3 && r[0].is_clip && r[2].hour == 11);
    CHECKS(n == 3 ? r[0].channel_name : "", "Näme");
    free(r);
    stats_clear();
    CHECK(stats_oldest_day(day) == 0 && day[0] == 0);
    settle();
    t = read_in("watch_stats.json");
    CHECKS(t, "[]");
    free(t);
    /* Room 0/1 columns, null strings and a missing day are read too; an unparsable minimum day is "no data" */
    write_in("watch_stats.json", "[{\"id\":5,\"channel_id\":7,\"channel_login\":null,\"is_vod\":1,\"is_clip\":0,"
                                 "\"played_sec\":61,\"day\":null,\"hour\":3},{\"id\":6,\"day\":\"2026-13-01\"}]");
    boot();
    n = stats_range("0000-00-00", "9999-99-99", &r);
    CHECK(n == 1 && r[0].id == 6);
    free(r);
    CHECK(stats_oldest_day(day) == 0);
}

static void put_days(const char **days, int n)
{
    for (int i = 0; i < n; i++) { WatchSession w = ws(1000 + i, days[i], 0, 60); stats_upsert(&w); }
}

static int count_all(void)
{
    WatchSession *r;
    int n = stats_range("0000", "9999", &r);
    free(r);
    return n;
}

static void test_prune(void)
{
    /* today = 2026-11-30 (fake clock); default 25 months -> keep from 2024-10-30 on */
    use_dir("prune");
    boot();
    const char *days[] = { "2024-10-29", "2024-10-30", "2025-01-01", "2026-11-30" };
    put_days(days, 4);
    stats_prune();
    CHECK(count_all() == 3);
    char day[11];
    CHECK(stats_oldest_day(day) && !strcmp(day, "2024-10-30"));

    PrefId k = P("pref_stats_keep_months");
    pref_set_str(k, "12");                             /* keep from 2025-11-30 */
    stats_prune();
    CHECK(count_all() == 1);
    stats_clear();
    put_days(days, 4);
    pref_set_str(k, "13");                             /* not a choice: 25 */
    stats_prune();
    CHECK(count_all() == 3);
    pref_set_str(k, "+60");                            /* Kotlin toIntOrNull accepts the sign: 60 -> from 2021-11-30 */
    stats_clear();
    put_days(days, 4);
    stats_prune();
    CHECK(count_all() == 4);
    pref_set_str(k, " 12");                            /* not a number: 25, so 2024-10-29 goes */
    stats_prune();
    CHECK(count_all() == 3);

    /* LocalDate.minusMonths clamps the day: on 2027-03-31, 25 months back is "2025-02-31" -> 2025-02-28 */
    use_dir("prune_clamp");
    boot();
    pref_remove(k);
    for (int i = 0; i < 121; i++) clock_fake_advance(86400000u);   /* 2026-11-30 -> 2027-03-31 */
    const char *d2[] = { "2025-02-27", "2025-02-28", "2025-03-01" };
    put_days(d2, 3);
    stats_prune();
    CHECK(count_all() == 2);
    CHECK(stats_oldest_day(day) && !strcmp(day, "2025-02-28"));
    pref_set_str(k, "12");                             /* 2026-03-31: no clamp */
    const char *d3[] = { "2026-03-30", "2026-03-31" };
    stats_clear();
    put_days(d3, 2);
    stats_prune();
    CHECK(count_all() == 1);
    store_flush();
    io_run_all();
}

int main(void)
{
    _putenv("SHRUG_FAKE_NOW=2026-11-30T18:04:11Z");
    tmp_init("store_stats");
    test_upsert_range();
    test_prune();
    rm_tree(tmp_root);
    printf("test_store_stats: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
