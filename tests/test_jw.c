/* Tests for the JSON writer (src/base/jw.c) against Gson 2.15.0 and JSON.stringify fixtures: python tools/build.py test */
#include "jw.h"
#include "sj.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures/P06/gson_cases.h"
#include "fixtures/P06/js_cases.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); \
    if (strcmp(g_, w_)) { printf("FAIL line %d:\n  got  %s\n  want %s\n", __LINE__, g_, w_); failures++; } } while (0)

int main(void)
{
    JsonW w;

    /* Gson escaping of string values and keys */
    for (int i = 0; i < (int)(sizeof gson_str / sizeof gson_str[0]); i++) {
        jw_init(&w, 0);
        jw_obj(&w);
        jw_kstr(&w, "s", gson_str[i].in);
        jw_end(&w);
        CHECK_STR(jw_cstr(&w), gson_str[i].gson);
        jw_free(&w);
    }
    for (int i = 0; i < (int)(sizeof gson_key / sizeof gson_key[0]); i++) {
        jw_init(&w, 0);
        jw_obj(&w);
        jw_kint(&w, gson_key[i].key, 1);
        jw_end(&w);
        CHECK_STR(jw_cstr(&w), gson_key[i].gson);
        jw_free(&w);
    }

    /* Gson numbers: Double.toString for doubles, plain digits for longs */
    for (int i = 0; i < (int)(sizeof gson_num / sizeof gson_num[0]); i++) {
        jw_init(&w, 0);
        jw_num(&w, gson_num[i].v);
        CHECK_STR(jw_cstr(&w), gson_num[i].gson);
        jw_free(&w);
    }
    for (int i = 0; i < (int)(sizeof gson_long / sizeof gson_long[0]); i++) {
        jw_init(&w, 0);
        jw_int(&w, gson_long[i].v);
        CHECK_STR(jw_cstr(&w), gson_long[i].gson);
        jw_free(&w);
    }

    /* Nested object with nulls (the null rule of companion.md 1.1: addProperty(x, null) writes "x":null) */
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "s", NULL);
    jw_knull(&w, "n");
    jw_kint(&w, "x", 1);
    jw_key(&w, "a");
    jw_arr(&w);
    jw_int(&w, 1);
    jw_str(&w, "two");
    jw_bool(&w, 1);
    jw_null(&w);
    jw_obj(&w);
    jw_end(&w);
    jw_arr(&w);
    jw_end(&w);
    jw_end(&w);
    jw_key(&w, "o");
    jw_raw(&w, "{\"k\":\"v\"}");
    jw_end(&w);
    CHECK_STR(jw_cstr(&w), gson_nested);
    CHECK(w.depth == 0);
    jw_free(&w);

    /* JSON.stringify(x, null, 2): numbers and the whole export shape */
    for (int i = 0; i < (int)(sizeof js_num / sizeof js_num[0]); i++) {
        jw_init(&w, 2);
        jw_num(&w, js_num[i].v);
        CHECK_STR(jw_cstr(&w), js_num[i].js);
        jw_free(&w);
    }
    jw_init(&w, 2);
    jw_obj(&w);
    jw_kstr(&w, "app", "ShrugTV");
    jw_kint(&w, "version", 3);
    jw_kstr(&w, "exported", "2026-12-01T01:02:03.456Z");
    jw_key(&w, "settings");
    jw_obj(&w);
    jw_kbool(&w, "a", 1);
    jw_kstr(&w, "b", "x\xe2\x80\xa8y\xe2\x80\xa9\x7f\"\\/\n\x01\xc3\xa4\xf0\x9f\x98\x80");
    jw_key(&w, "c");
    jw_arr(&w);
    jw_end(&w);
    jw_key(&w, "d");
    jw_obj(&w);
    jw_end(&w);
    jw_key(&w, "e");
    jw_arr(&w);
    jw_int(&w, 1);
    jw_str(&w, "two");
    jw_null(&w);
    jw_obj(&w);
    jw_kbool(&w, "f", 0);
    jw_end(&w);
    jw_end(&w);
    jw_key(&w, "g");
    jw_obj(&w);
    jw_key(&w, "h");
    jw_arr(&w);
    jw_arr(&w);
    jw_end(&w);
    jw_end(&w);
    jw_end(&w);
    jw_end(&w);
    jw_end(&w);
    CHECK_STR(jw_cstr(&w), js_pretty);

    /* Round trip through the reader */
    Sj *o = sj_parse(jw_cstr(&w));
    CHECK(o != NULL);
    Sj *st = sj_get(o, "settings");
    CHECK(!strcmp(sj_str(st, "b"), "x\xe2\x80\xa8y\xe2\x80\xa9\x7f\"\\/\n\x01\xc3\xa4\xf0\x9f\x98\x80"));
    CHECK(sj_len(sj_get(st, "e")) == 4);
    sj_free(o);
    size_t len = 0;
    char *taken = jw_take(&w, &len);
    CHECK(taken && len == strlen(js_pretty));
    CHECK(w.buf == NULL && w.len == 0);
    free(taken);

    /* Invalid UTF-8 becomes U+FFFD, a string cut inside a sequence too; jw_str_n stops at n */
    jw_init(&w, 0);
    jw_str(&w, "a\xff" "b\xc3");
    CHECK_STR(jw_cstr(&w), "\"a\xef\xbf\xbd" "b\xef\xbf\xbd\"");
    jw_free(&w);
    jw_init(&w, 0);
    jw_str(&w, "\xed\xa0\x80\xc0\xaf");   /* an encoded surrogate and an overlong '/' */
    CHECK_STR(jw_cstr(&w), "\"\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\"");
    jw_free(&w);
    jw_init(&w, 0);
    jw_str_n(&w, "abc\"def", 4);
    CHECK_STR(jw_cstr(&w), "\"abc\\\"\"");
    jw_free(&w);

    /* Empty writer: "" and a freeable empty string */
    jw_init(&w, 0);
    CHECK_STR(jw_cstr(&w), "");
    taken = jw_take(&w, &len);
    CHECK(taken && !taken[0] && len == 0);
    free(taken);

    /* A long string grows the buffer */
    char big[5000];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < 20; i++) jw_str(&w, big);
    jw_end(&w);
    CHECK(w.len == 2 + 20 * (sizeof big - 1 + 2) + 19);
    jw_free(&w);

    printf("test_jw: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
