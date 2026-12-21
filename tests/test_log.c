/* LINK: jw.c utf.c unicode_tables.c clock.c */
/* Tests for src/base/log.c: AppLog.redact (AppLogTest.kt plus fixtures from AppLog's own patterns run by
 * java.util.regex) and the ring behind /api/log. python tools/build.py test */
#define SDL_MAIN_HANDLED
#include "log.h"
#include "clock.h"
#include "jw.h"
#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures/P06/log_cases.h"

int log_since_json(struct JsonW *w, long long after, int limit, const char *version, const char *device);   /* cr_P06.md 2 */

Uint32 SDL_GetTicks(void) { return 0; }   /* clock.c's monotonic source; tests do not link SDL */

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); \
    if (strcmp(g_, w_)) { printf("FAIL line %d:\n  got  %s\n  want %s\n", __LINE__, g_, w_); failures++; } } while (0)

static const char *red(const char *in)
{
    static char out[1024];
    log_redact(in, out, sizeof out);
    return out;
}

int main(void)
{
    /* AppLogTest.`tokens and passwords never reach the browser` */
    const char *r = red("Authorization: Bearer abcdefghijklmnop12345 refresh_token=xyz123secret password: hunter2 "
                        "/p/AbCdEfGhIjKlMnOpQrStUv");
    CHECK(!strstr(r, "abcdefghijklmnop12345") && !strstr(r, "xyz123secret") && !strstr(r, "hunter2"));
    CHECK(!strstr(r, "AbCdEfGhIjKlMnOpQrStUv") && strstr(r, "Bearer ***"));
    r = red("client_id=abcd1234efgh5678 Authorization: Basic dXNlcjpwdw== x-client-id: zzzz9999");
    CHECK(!strstr(r, "abcd1234efgh5678") && !strstr(r, "dXNlcjpwdw") && !strstr(r, "zzzz9999"));
    CHECK_STR(red("HTTP 429 code: 7 broadcaster=123"), "HTTP 429 code: 7 broadcaster=123");

    /* every fixture case byte for byte */
    for (int i = 0; i < (int)(sizeof redact_cases / sizeof redact_cases[0]); i++)
        CHECK_STR(red(redact_cases[i].in), redact_cases[i].out);

    /* ICU-only cases (the JDK engine folds only ASCII here): full case folding and \b over Unicode */
    CHECK_STR(red("acce\xc5\xbfs_token=abc"), "acce\xc5\xbfs_token=***");     /* long s folds to s */
    CHECK_STR(red("pa\xc3\x9fword=x"), "pa\xc3\x9fword=***");                 /* sharp s folds to ss */
    CHECK_STR(red("Bearer \xe2\x84\xaa" "abcdefg"), "Bearer ***");             /* Kelvin sign is in [A-Za-z] */
    CHECK_STR(red("\xc3\xa9token=abc"), "\xc3\xa9token=abc");                 /* no \b after a letter */
    CHECK_STR(red("\xe2\x80\x94token=abc"), "\xe2\x80\x94token=***");         /* em dash: boundary */
    CHECK_STR(red("token=\xc3\xa4\xc3\xb6\xc3\xbc x"), "token=*** x");
    CHECK_STR(red("token=a\xe3\x80\x80" "b"), "token=***\xe3\x80\x80" "b");   /* ideographic space is \s */

    /* the output buffer: cut, never inside a UTF-8 sequence, and never unredacted */
    char small[8];
    CHECK(log_redact("ab\xc3\xa4\xc3\xa4\xc3\xa4", small, sizeof small) == 6);
    CHECK_STR(small, "ab\xc3\xa4\xc3\xa4");
    CHECK(log_redact("token=secretvalue", small, sizeof small) == 7);
    CHECK_STR(small, "token=*");

    /* the ring: 5 000 lines, oldest dropped, /api/log shape of CompanionServer.log() */
    log_init(".");
    JsonW w;
    jw_init(&w, 0);
    CHECK(log_since_json(&w, 0, 10, "1.2.3", "TV") == 0);
    CHECK_STR(jw_cstr(&w), "{\"first\":1,\"running\":true,\"version\":\"1.2.3\",\"device\":\"TV\",\"lines\":[]}");
    jw_free(&w);
    for (int i = 1; i <= 5003; i++) log_write(i % 4, "Test", "line %d token=%d", i, i * 7);
    jw_init(&w, 0);
    CHECK(log_since_json(&w, 0, 2, "1.2.3", "TV") == 2);
    Sj *o = sj_parse(jw_cstr(&w));
    CHECK(o != NULL);
    CHECK(sj_ll(o, "first", 0) == 4);
    CHECK(sj_bool(o, "running", 0) == 1);
    Sj *lines = sj_get(o, "lines");
    CHECK(sj_len(lines) == 2);
    Sj *l = sj_at(lines, 1);
    CHECK(sj_len(l) == 7);
    CHECK(sj_at(l, 0)->num == 5003);
    CHECK(sj_at(l, 1)->type == SJ_NUM);
    CHECK(!strcmp(sj_at(l, 2)->str, "E"));        /* 5003 % 4 = 3 = LOG_ERROR */
    CHECK(!strcmp(sj_at(l, 3)->str, "Test"));
    CHECK(!strcmp(sj_at(l, 4)->str, "line 5003 token=***"));
    sj_free(o);
    jw_free(&w);
    /* lines after a sequence number; the limit keeps the newest */
    jw_init(&w, 0);
    CHECK(log_since_json(&w, 5000, 5000, "v", "d") == 3);
    jw_free(&w);
    jw_init(&w, 0);
    CHECK(log_since_json(&w, 0, 0, "v", "d") == 1);   /* limit coerced to 1..5000 */
    jw_free(&w);
    jw_init(&w, 0);
    CHECK(log_snapshot_json(&w, 0) == 5000);
    jw_free(&w);
    log_clear();
    jw_init(&w, 0);
    CHECK(log_snapshot_json(&w, 10) == 0);
    jw_free(&w);

    /* areas and levels */
    char lv[200];
    log_reset_levels();
    for (int i = 0; i < LA__N; i++) CHECK(log_min[i] == LOG_INFO);
    CHECK(!LOG_ON(LA_MEDIA, LOG_DEBUG) && LOG_ON(LA_MEDIA, LOG_INFO));
    log_levels_text(lv, sizeof lv);
    CHECK_STR(lv, "info");
    CHECK(log_configure("debug") == 0);
    log_levels_text(lv, sizeof lv);
    CHECK_STR(lv, "debug");
    CHECK(log_configure("media=trace, net=info") == 0);
    CHECK(log_min[LA_MEDIA] == LOG_TRACE && log_min[LA_NET] == LOG_INFO && log_min[LA_NAV] == LOG_DEBUG);
    log_levels_text(lv, sizeof lv);
    CHECK_STR(lv, "debug media=trace net=info");
    CHECK(log_configure("all=info,window,input=verbose bogus=debug draw=loud") == 2);
    CHECK(log_min[LA_WINDOW] == LOG_DEBUG && log_min[LA_INPUT] == LOG_TRACE && log_min[LA_DRAW] == LOG_INFO);
    CHECK(log_configure("off") == 0 && log_min[LA_INPUT] == LOG_INFO);
    CHECK(log_configure("on") == 0 && log_min[LA_IMG] == LOG_DEBUG);
    CHECK_STR(log_area_name(LA_WINDOW), "window");
    CHECK_STR(log_area_name(99), "?");

    /* gated: nothing is evaluated below the level */
    log_reset_levels();
    int evaluated = 0;
    LOGAD(LA_NET, "x %d", ++evaluated);
    CHECK(evaluated == 0);
    log_configure("net=debug");
    LOGAD(LA_NET, "x %d", ++evaluated);
    CHECK(evaluated == 1);

    /* an area line: in the ring with the area as tag, redacted like every line */
    log_clear();
    LOGAD(LA_NET, "GET usher token=abcdef123 Authorization: Bearer abcdefghijklmnop");
    LOGAT(LA_NET, "trace is still off");
    jw_init(&w, 0);
    CHECK(log_since_json(&w, 0, 10, "v", "d") == 1);
    o = sj_parse(jw_cstr(&w));
    l = sj_at(sj_get(o, "lines"), 0);
    CHECK(!strcmp(sj_at(l, 2)->str, "D") && !strcmp(sj_at(l, 3)->str, "net"));
    CHECK(!strstr(sj_at(l, 4)->str, "abcdef123") && !strstr(sj_at(l, 4)->str, "abcdefghijklmnop"));
    sj_free(o);
    jw_free(&w);

    /* the short URL: no scheme, query or fragment */
    char u[64];
    log_short_url("https://usher.ttvnw.net/api/channel/hls/foo.m3u8?sig=abc&token=xyz#t", u, sizeof u);
    CHECK_STR(u, "usher.ttvnw.net/api/channel/hls/foo.m3u8");
    log_short_url(NULL, u, sizeof u);
    CHECK_STR(u, "");

    /* the budget: past it the levels drop back to info */
    log_reset_levels();
    log_configure("debug budget=1");
    for (int i = 0; i < 2000 && LOG_ON(LA_APP, LOG_DEBUG); i++) LOGAD(LA_APP, "%0900d", i);
    CHECK(!LOG_ON(LA_APP, LOG_DEBUG) && LOG_ON(LA_APP, LOG_INFO));
    CHECK(log_configure("budget=x") == 1);
    log_reset_levels();
    log_clear();

    printf("test_log: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
