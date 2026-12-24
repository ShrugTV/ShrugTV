/* LINK: prefs.c prefs_schema_gen.c jw.c fsutil.c */
/* NEEDS-CONTRACT: prefs.h jw.h fsutil.h jobs.h app.h */
/*
 * Unit test of the one-time preference moves (src/data/prefs_migrate.c, P02, data-1, settings-2, login_misc-28):
 *  - prefs.txt of 0.6.x -> prefs.json with Android keys, values and types (quality, pref_chat, pref_lang, 1/0
 *    booleans, unknown keys kept), byte for byte tests/fixtures/P02/migrated.expected.json; prefs.txt stays unchanged;
 *  - every 0.6.x quality value, and the developer's real prefs.txt of 2026-11-30;
 *  - an existing prefs.json wins over prefs.txt (the migration runs once);
 *  - Android's PrefsMigration (pref_filter_predit_bots -> pref_filter_bots).
 */
#define SDL_MAIN_HANDLED
#include "prefs.h"
#include "prefs_schema.h"
#include "app.h"
#include "jobs.h"
#include "fsutil.h"


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_ ? a_ : "(null)", b_ ? b_ : "(null)")) { printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_, b_); fails++; } } while (0)

AppTimer app_timer(Uint32 ms, void (*fn)(void *), void *ud) { (void)ms; (void)fn; (void)ud; return 1; }
void app_timer_cancel(AppTimer t) { (void)t; }
void app_post(void (*fn)(void *), void *ud) { fn(ud); }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *)) { (void)ev; (void)a; if (free_fn) free_fn(data); }
void io_submit(void (*fn)(void *), void *ud) { fn(ud); }

static char tmp_root[600];

/* removes the test's own temporary folder (TEMP/shrug_test_*_<pid>) */
static void rm_tree(const char *dir)
{
    char pat[900], p[900];
    snprintf(pat, sizeof pat, "%s*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(p, sizeof p, "%s%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { strcat(p, "/"); rm_tree(p); }
            else DeleteFileA(p);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

static void fresh(const char *name, char *dir, size_t n)
{
    snprintf(dir, n, "%s%s/", tmp_root, name);
    fs_mkdirs(dir);
    char p[800];
    fs_remove(fs_join(p, sizeof p, dir, "prefs.json"));
    fs_remove(fs_join(p, sizeof p, dir, "prefs.txt"));
}

static void put_file(const char *dir, const char *name, const char *text)
{
    char p[800];
    fs_write_atomic(fs_join(p, sizeof p, dir, name), text, strlen(text));
}

static char *get_file(const char *dir, const char *name)
{
    char p[800];
    return fs_read_all(fs_join(p, sizeof p, dir, name), NULL);
}

static void check_bool(const char *key, int want)
{
    int is_bool = 0, b = -1;
    checks++;
    if (!prefs_raw_get(key, &is_bool, &b, NULL) || !is_bool || b != want) {
        printf("FAIL %s: want stored boolean %s\n", key, want ? "true" : "false");
        fails++;
    }
}

static void check_str(const char *key, const char *want)
{
    int is_bool = 1;
    const char *s = NULL;
    checks++;
    if (!prefs_raw_get(key, &is_bool, NULL, &s) || is_bool || strcmp(s, want)) {
        printf("FAIL %s: want stored string '%s', have '%s'\n", key, want, s ? s : "(none)");
        fails++;
    }
}

static void test_full(void)
{
    static const char txt[] =
        "quality=720\n"
        "pref_chat=0\r\n"
        "pref_lang=2\n"
        "pref_low_latency=1\n"
        "pref_prefetch=0\n"
        "pref_show_Followed=0\n"
        "pref_show_FollowedChannels=1\n"
        "pref_show_top_games=1\n"
        "pref_show_top_streamers=0\n"
        "pref_chat_recent_messages=1\n"
        "pref_notification_on=0\n"
        "legacy_note=a=b\n"
        "no equals sign\n"
        "=empty key\n";
    char dir[700];
    fresh("full", dir, sizeof dir);
    put_file(dir, "prefs.txt", txt);
    prefs_load(dir);
    check_str("prefs_video_quality_v3", "2");
    check_str("prefs_VOD_video_quality_v3", "2");
    CHECK(!prefs_raw_get("quality", NULL, NULL, NULL) && !prefs_raw_get("pref_chat", NULL, NULL, NULL) &&
          !prefs_raw_get("pref_lang", NULL, NULL, NULL));
    check_bool("pref_show_chat", 0);
    check_str("pref_app_language", "de");
    check_bool("pref_low_latency", 1);
    check_bool("pref_prefetch", 0);
    check_bool("pref_show_Followed", 0);
    check_bool("pref_show_FollowedChannels", 1);
    check_bool("pref_show_top_streamers", 0);
    check_bool("pref_chat_recent_messages", 1);
    check_bool("pref_notification_on", 0);
    check_str("legacy_note", "a=b");
    CHECK(pref_int(pref_id("prefs_video_quality_v3")) == 2);
    char *json = get_file(dir, "prefs.json");
    char *want = fs_read_all("tests/fixtures/P02/migrated.expected.json", NULL);
    CHECKS(json, want);
    char *left = get_file(dir, "prefs.txt");
    CHECKS(left, txt);                       /* 0.6.x keeps its file: rollback */
    free(json);
    free(want);
    free(left);
    /* once: prefs.json now wins, a changed prefs.txt is ignored */
    put_file(dir, "prefs.txt", "pref_lang=1\n");
    prefs_load(dir);
    check_str("pref_app_language", "de");
}

static void test_quality(void)
{
    static const struct { const char *in, *live; int legacy; } q[] = {
        { "0", "0", 0 }, { "1080", "1", 1080 }, { "720", "2", 720 }, { "480", "3", 480 },
        { "360", "3", 360 }, { "160", "3", 160 }, { "-1", "3", -1 },
    };
    for (size_t i = 0; i < sizeof q / sizeof q[0]; i++) {
        char dir[700], line[64];
        fresh("quality", dir, sizeof dir);
        snprintf(line, sizeof line, "quality=%s\n", q[i].in);
        put_file(dir, "prefs.txt", line);
        prefs_load(dir);
        check_str("prefs_video_quality_v3", q[i].live);
        check_str("prefs_VOD_video_quality_v3", q[i].live);
        CHECK(!!prefs_raw_get("quality", NULL, NULL, NULL) == (q[i].legacy == 360 || q[i].legacy == 160 || q[i].legacy == -1));
    }
    static const struct { const char *in, *app; } l[] = { { "0", "system" }, { "1", "en" }, { "2", "de" } };
    for (size_t i = 0; i < 3; i++) {
        char dir[700], line[64];
        fresh("lang", dir, sizeof dir);
        snprintf(line, sizeof line, "pref_lang=%s\n", l[i].in);
        put_file(dir, "prefs.txt", line);
        prefs_load(dir);
        check_str("pref_app_language", l[i].app);
    }
}

static void test_developer_file(void)
{
    /* %APPDATA%\ShrugTV\shrugtv-webos\prefs.txt of the developer's PC, 2026-11-30 (no secrets in it) */
    char dir[700];
    fresh("developer", dir, sizeof dir);
    put_file(dir, "prefs.txt", "pref_low_latency=1\npref_notification_on=0\n");
    prefs_load(dir);
    char *json = get_file(dir, "prefs.json");
    CHECKS(json, "{\n  \"pref_low_latency\": true,\n  \"pref_notification_on\": false\n}\n");
    free(json);
}

static void test_android_migration(void)
{
    char dir[700];
    fresh("android", dir, sizeof dir);
    put_file(dir, "prefs.json", "{\"pref_filter_predit_bots\":true}");
    prefs_load(dir);
    check_bool("pref_filter_bots", 1);
    CHECK(!prefs_raw_get("pref_filter_predit_bots", NULL, NULL, NULL));
    char *json = get_file(dir, "prefs.json");
    CHECK(json && !strstr(json, "predit") && strstr(json, "\"pref_filter_bots\": true"));
    free(json);
    fresh("android", dir, sizeof dir);
    put_file(dir, "prefs.json", "{\"pref_filter_predit_bots\":false}");
    prefs_load(dir);
    CHECK(!prefs_raw_get("pref_filter_bots", NULL, NULL, NULL) && !prefs_raw_get("pref_filter_predit_bots", NULL, NULL, NULL));
    fresh("android", dir, sizeof dir);
    put_file(dir, "prefs.json", "{\"pref_filter_predit_bots\":\"true\"}");   /* wrong type: Android reads false */
    prefs_load(dir);
    CHECK(!prefs_raw_get("pref_filter_bots", NULL, NULL, NULL));
    /* nothing to do: the file is not rewritten */
    fresh("android", dir, sizeof dir);
    put_file(dir, "prefs.json", "{\"pref_skin\":\"nord\"}");
    prefs_load(dir);
    json = get_file(dir, "prefs.json");
    CHECKS(json, "{\"pref_skin\":\"nord\"}");
    free(json);
}

/* the clock of the player as one list: a switched-off clock stays off, the old switches go */
static void test_clock(void)
{
    static const struct { const char *in, *want; } c[] = {
        { "{\"pref_clock_showclock\":false,\"pref_clock_time_format\":\"h:mm a\"}", "off" },
        { "{\"pref_clock_showlocal\":false}", "off" },
        { "{\"pref_clock_showclock\":true,\"pref_clock_time_format\":\"H:mm\"}", "H:mm" },
        { "{\"pref_clock_showlocal\":true}", "auto" },
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char dir[700];
        fresh("clock", dir, sizeof dir);
        put_file(dir, "prefs.json", c[i].in);
        prefs_load(dir);
        CHECKS(pref_str(pref_id("pref_clock_time_format")), c[i].want);
        CHECK(!prefs_raw_get("pref_clock_showclock", NULL, NULL, NULL) && !prefs_raw_get("pref_clock_showlocal", NULL, NULL, NULL));
        char *json = get_file(dir, "prefs.json");
        CHECK(json && !strstr(json, "showclock") && !strstr(json, "showlocal"));
        free(json);
    }
}

int main(void)
{
    const char *t = getenv("TEMP");
    snprintf(tmp_root, sizeof tmp_root, "%s/shrug_test_prefs_migrate_%lu/", t ? t : ".", (unsigned long)GetCurrentProcessId());
    fs_mkdirs(tmp_root);
    test_full();
    test_quality();
    test_developer_file();
    test_android_migration();
    test_clock();
    rm_tree(tmp_root);
    printf("test_prefs_migrate: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
