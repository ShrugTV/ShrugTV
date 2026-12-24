/* LINK: utf.c unicode_tables.c */
/*
 * Unit test of src/screens/search/suggest.c: the remembered searches (order, the same text again,
 * the limit, long and empty texts) and which followed channels fit a typed text.
 * python tools/build.py test --pkg P23 --only test_suggest
 */
#include "suggest.h"

#include <stdio.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_, b_)) { printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_, b_); fails++; } } while (0)

static char out[SUGGEST_MAX * SUGGEST_LEN], next[SUGGEST_MAX * SUGGEST_LEN];

static void test_recent(void)
{
    char one[SUGGEST_LEN];
    CHECK(!suggest_recent(NULL, 0, one, sizeof one) && !suggest_recent("", 0, one, sizeof one));
    CHECK(suggest_recent("gta\nchess", 0, one, sizeof one));
    CHECKS(one, "gta");
    CHECK(suggest_recent("\ngta\n\nchess\n", 1, one, sizeof one));
    CHECKS(one, "chess");
    CHECK(!suggest_recent("gta\nchess\n", 2, one, sizeof one));

    suggest_remember(NULL, "gta", out, sizeof out);
    CHECKS(out, "gta");
    suggest_remember("gta", "Schach", out, sizeof out);
    CHECKS(out, "Schach\ngta");
    /* the same text again, whatever its case: to the front, as it was typed now */
    suggest_remember("Schach\n\xC3\x84pfel\ngta", "\xC3\xA4pfel", out, sizeof out);
    CHECKS(out, "\xC3\xA4pfel\nSchach\ngta");
    suggest_remember("a1\nb2\nc3\nd4\ne5\nf6\ng7\nh8", "i9", out, sizeof out);
    CHECKS(out, "i9\na1\nb2\nc3\nd4\ne5\nf6\ng7");
    suggest_remember("a1\nb2\nc3\nd4\ne5\nf6\ng7\nh8", "h8", out, sizeof out);
    CHECKS(out, "h8\na1\nb2\nc3\nd4\ne5\nf6\ng7");
    /* nothing to remember: the list stays */
    suggest_remember("gta\nchess", "", out, sizeof out);
    CHECKS(out, "gta\nchess");
    /* the longest that is kept, and one byte more */
    char text[SUGGEST_LEN + 1];
    memset(text, 'x', sizeof text);
    text[SUGGEST_LEN - 1] = 0;
    suggest_remember("gta", text, out, sizeof out);
    CHECK(strlen(out) == SUGGEST_LEN - 1 + 4 && !strcmp(out + SUGGEST_LEN - 1, "\ngta"));
    text[SUGGEST_LEN - 1] = 'x';
    text[SUGGEST_LEN] = 0;
    suggest_remember("gta", text, out, sizeof out);
    CHECKS(out, "gta");
    /* eight of the longest fit the buffer */
    out[0] = 0;
    for (int i = 0; i < 12; i++) {
        text[SUGGEST_LEN - 1] = 0;
        text[0] = (char)('a' + i);
        suggest_remember(out, text, next, sizeof next);
        memcpy(out, next, sizeof out);
    }
    int n = 0;
    while (suggest_recent(out, n, one, sizeof one)) n++;
    CHECK(n == SUGGEST_MAX);
    CHECK(suggest_recent(out, 0, one, sizeof one) && one[0] == 'l' && strlen(one) == SUGGEST_LEN - 1);
}

static void test_match(void)
{
    CHECK(suggest_match("", "handofblood", "HandOfBlood") == 2);            /* the empty field: all */
    CHECK(suggest_match("h", "handofblood", "HandOfBlood") == 2);
    CHECK(suggest_match("HAND", "handofblood", "HandOfBlood") == 2);
    CHECK(suggest_match("hand of", "handofblood", "HandOfBlood") == 2);
    CHECK(suggest_match("held der", "held_der_steine", "Held_der_Steine") == 2);
    CHECK(suggest_match("blood", "handofblood", "HandOfBlood") == 1);
    CHECK(suggest_match("b", "handofblood", "HandOfBlood") == 0);           /* one letter: only the beginning */
    CHECK(suggest_match("gta", "handofblood", "HandOfBlood") == 0);
    CHECK(suggest_match("_", "handofblood", "HandOfBlood") == 0);
    /* a display name in another script beside the login */
    CHECK(suggest_match("\xE6\x97\xA5", "nihon", "\xE6\x97\xA5\xE6\x9C\xAC") == 2);
    CHECK(suggest_match("\xE6\x9C\xAC", "nihon", "\xE6\x97\xA5\xE6\x9C\xAC") == 0);
    CHECK(suggest_match("nih", "nihon", "\xE6\x97\xA5\xE6\x9C\xAC") == 2);
    CHECK(suggest_match("\xC3\x84PF", "apfel", "\xC3\x84pfel") == 2);
    CHECK(suggest_match("x", "", "") == 0 && suggest_match("x", NULL, NULL) == 0);
}

int main(void)
{
    test_recent();
    test_match();
    printf("test_suggest: %s (%d checks)\n", fails ? "FAILED" : "ok", checks);
    return fails != 0;
}
