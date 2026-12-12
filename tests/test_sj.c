/* Tests for the JSON reader (src/base/sj.c): python tools/build.py test */
#include "sj.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    /* A Helix answer: array of objects, numbers, nested object */
    Sj *o = sj_parse("{\"data\":[{\"user_login\":\"bonjwa\",\"viewer_count\":3331,\"is_mature\":false},"
                     "{\"user_login\":\"grubby\",\"viewer_count\":2412}],\"pagination\":{\"cursor\":\"abc\"}}");
    CHECK(o != NULL);
    Sj *data = sj_get(o, "data");
    CHECK(sj_len(data) == 2);
    CHECK(!strcmp(sj_str(sj_at(data, 1), "user_login"), "grubby"));
    CHECK(sj_num(sj_at(data, 0), "viewer_count") == 3331);
    CHECK(sj_num(sj_at(data, 0), "is_mature") == 0);
    CHECK(!strcmp(sj_str(sj_get(o, "pagination"), "cursor"), "abc"));
    CHECK(sj_str(o, "missing")[0] == 0);
    CHECK(sj_at(data, 5) == NULL);
    CHECK(sj_at(data, -1) == NULL);
    sj_free(o);

    /* Escapes and \u sequences, incl. a surrogate pair (an emoji in a stream title) */
    o = sj_parse("{\"t\":\"a\\\"b\\\\c\\n\\u00e4\\ud83d\\ude00\"}");
    CHECK(o != NULL);
    CHECK(!strcmp(sj_str(o, "t"), "a\"b\\c\n\xc3\xa4\xf0\x9f\x98\x80"));
    sj_free(o);

    /* A lone surrogate reads as U+FFFD (Java writes it so as UTF-8) */
    o = sj_parse("[\"\\ud83dx\",\"\\ude00\",\"\\ud83d\\u0041\"]");
    CHECK(o != NULL);
    CHECK(!strcmp(sj_at(o, 0)->str, "\xef\xbf\xbdx"));
    CHECK(!strcmp(sj_at(o, 1)->str, "\xef\xbf\xbd"));
    CHECK(!strcmp(sj_at(o, 2)->str, "\xef\xbf\xbd" "A"));
    sj_free(o);

    /* Broken input gives NULL instead of a half tree */
    CHECK(sj_parse("{\"a\":") == NULL);
    CHECK(sj_parse("{\"a\":1,}") == NULL);
    CHECK(sj_parse("[1 2]") == NULL);
    CHECK(sj_parse("") == NULL);
    CHECK(sj_parse(NULL) == NULL);
    CHECK(sj_parse("[1.]") == NULL);
    CHECK(sj_parse("[-]") == NULL);
    CHECK(sj_parse("[-Infinity]") == NULL);
    CHECK(sj_parse("[1e]") == NULL);

    /* Gson: the LAST member of a duplicate key wins (data-17) */
    o = sj_parse("{\"k\":1,\"x\":true,\"k\":\"two\"}");
    CHECK(o != NULL);
    CHECK(!strcmp(sj_str(o, "k"), "two"));
    CHECK(sj_get(o, "k")->type == SJ_STR);
    sj_free(o);

    /* Numbers keep their source text; 64-bit ids are exact */
    o = sj_parse("{\"id\":9007199254740993,\"neg\":-42,\"f\":1.5e3,\"g\":-0.25,\"big\":123456789012345678901234,"
                 "\"s\":\"9007199254740993\",\"bad\":\"12a\",\"sf\":\"2.5\",\"n\":null,\"t\":true,\"lz\":007}");
    CHECK(o != NULL);
    CHECK(!strcmp(sj_get(o, "id")->str, "9007199254740993"));
    CHECK(sj_num(o, "id") == 9007199254740993LL);
    CHECK(sj_ll(o, "id", 0) == 9007199254740993LL);
    CHECK(sj_ll(o, "neg", 0) == -42);
    CHECK(sj_ll(o, "f", 0) == 1500);
    CHECK(sj_ll(o, "g", 7) == 0);
    CHECK(sj_ll(o, "big", 0) == 9223372036854775807LL);   /* saturates (Java would keep the low 64 bits) */
    CHECK(sj_ll(o, "s", 0) == 9007199254740993LL);        /* a string holding an integer */
    CHECK(sj_ll(o, "bad", -1) == -1);
    CHECK(sj_ll(o, "sf", -1) == -1);                      /* Long.parseLong("2.5") fails */
    CHECK(sj_ll(o, "n", -2) == -2);
    CHECK(sj_ll(o, "missing", -3) == -3);
    CHECK(sj_ll(o, "lz", 0) == 7);
    CHECK(sj_dbl(o, "f", 0) == 1500.0);
    CHECK(sj_dbl(o, "g", 0) == -0.25);
    CHECK(sj_dbl(o, "sf", 0) == 2.5);
    CHECK(sj_dbl(o, "bad", 9) == 9);
    CHECK(sj_dbl(o, "t", 9) == 9);
    CHECK(sj_bool(o, "t", 0) == 1);
    CHECK(sj_bool(o, "n", 5) == 5);
    CHECK(sj_bool(o, "s", 5) == 5);
    CHECK(sj_has(o, "n") && sj_is_null(o, "n"));
    CHECK(sj_has(o, "t") && !sj_is_null(o, "t"));
    CHECK(!sj_has(o, "missing") && !sj_is_null(o, "missing"));
    CHECK(sj_str_or_null(o, "n") == NULL);
    CHECK(sj_str_or_null(o, "id") == NULL);
    CHECK(sj_str_or_null(o, "missing") == NULL);
    CHECK(!strcmp(sj_str_or_null(o, "s"), "9007199254740993"));
    sj_free(o);

    /* sj_parse_n: a window of a larger buffer, and no NUL inside */
    const char buf[] = "{\"a\":[1,2]}trailing";
    o = sj_parse_n(buf, 11);
    CHECK(o != NULL && sj_len(sj_get(o, "a")) == 2);
    sj_free(o);
    CHECK(sj_parse_n(buf, 12) == NULL);
    CHECK(sj_parse_n("[1]\0", 4) == NULL);
    CHECK(sj_parse_n(NULL, 0) == NULL);

    /* Accessors on NULL and on the wrong type */
    CHECK(sj_get(NULL, "a") == NULL && sj_len(NULL) == 0 && sj_str(NULL, "a")[0] == 0);
    o = sj_parse("[1]");
    CHECK(sj_get(o, "a") == NULL && sj_bool(o, "a", 3) == 3);
    sj_free(o);

    /* Writing a JSON string back */
    char out[64];
    sj_escape("say \"hi\"\\\n", out, sizeof out);
    CHECK(!strcmp(out, "say \\\"hi\\\"\\\\\\u000a"));

    printf("test_sj: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
