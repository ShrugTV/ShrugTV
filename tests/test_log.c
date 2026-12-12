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

    printf("test_log: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
