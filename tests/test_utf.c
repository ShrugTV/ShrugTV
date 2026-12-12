/* LINK: unicode_tables.c */
/* Tests for src/base/utf.c: Kotlin string arithmetic and ICU regex semantics (\w, \b, case folding).
 * The Unicode tables themselves were checked against node's ICU for every assigned code point (docs/arch/P06.md). */
#include "utf.h"

#include <stdio.h>
#include <string.h>

int utf8_find_whole(const char *hay, const char *needle, int casefold);   /* cr_P06.md 1 */
int uni_is_alnum(uint32_t cp);

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("FAIL line %d: %s = %lld, want %lld\n", __LINE__, #got, g_, w_); failures++; } } while (0)

static int next_of(const char *s, int *len)
{
    const char *p = s;
    int cp = utf8_next(&p);
    *len = (int)(p - s);
    return cp;
}

int main(void)
{
    int n;
    /* decoding: invalid bytes are U+FFFD and consume one byte */
    CHECK_EQ(next_of("\xc3\xa4", &n), 0xE4); CHECK_EQ(n, 2);
    CHECK_EQ(next_of("\xf0\x9f\x98\x80", &n), 0x1F600); CHECK_EQ(n, 4);
    CHECK_EQ(next_of("\xc3(", &n), 0xFFFD); CHECK_EQ(n, 1);
    CHECK_EQ(next_of("\xed\xa0\x80", &n), 0xFFFD); CHECK_EQ(n, 1);        /* encoded surrogate */
    CHECK_EQ(next_of("\xc0\xaf", &n), 0xFFFD); CHECK_EQ(n, 1);            /* overlong */
    CHECK_EQ(next_of("\xf4\x90\x80\x80", &n), 0xFFFD); CHECK_EQ(n, 1);    /* above U+10FFFF */
    CHECK_EQ(next_of("\xe2\x82", &n), 0xFFFD); CHECK_EQ(n, 1);            /* cut by the NUL */
    CHECK_EQ(next_of("", &n), -1);
    char e[4];
    CHECK_EQ(utf8_encode(0x1F600, e), 4);
    CHECK(!memcmp(e, "\xf0\x9f\x98\x80", 4));
    CHECK_EQ(utf8_encode(0xD800, e), 3);
    CHECK(!memcmp(e, "\xef\xbf\xbd", 3));
    CHECK(utf8_valid("\xc3\xa4\xf0\x9f\x98\x80\xef\xbf\xbd", 9));
    CHECK(!utf8_valid("\xc3\xa4", 1));
    CHECK(!utf8_valid("a\xff", 2));
    CHECK(utf8_valid("", 0));

    /* UTF-16 lengths and indices (Kotlin String.length, emote ranges of the chat mirror) */
    const char *s = "a\xf0\x9f\x98\x80" "b\xc3\xa4";   /* a 😀 b ä */
    CHECK_EQ(utf16_len(s, -1), 5);
    CHECK_EQ(utf16_len(s, 5), 3);
    CHECK_EQ(utf16_len(s, 1), 1);
    CHECK_EQ(utf8_offset_of_utf16(s, 0), 0);
    CHECK_EQ(utf8_offset_of_utf16(s, 1), 1);
    CHECK_EQ(utf8_offset_of_utf16(s, 3), 5);
    CHECK_EQ(utf8_offset_of_utf16(s, 2), 5);    /* inside the pair: after it */
    CHECK_EQ(utf8_offset_of_utf16(s, 99), 8);
    CHECK_EQ(utf16_index_of_utf8(s, 5), 3);
    CHECK_EQ(utf16_index_of_utf8(s, 6), 4);
    char t[16];
    strcpy(t, s);
    CHECK_EQ(utf8_truncate_u16(t, 2), 1);       /* never half a surrogate pair */
    CHECK(!strcmp(t, "a"));
    strcpy(t, s);
    CHECK_EQ(utf8_truncate_u16(t, 3), 5);
    strcpy(t, s);
    CHECK_EQ(utf8_truncate_u16(t, 50), 8);

    /* java.lang.String.hashCode */
    CHECK_EQ(java_string_hash("hello"), 99162322);
    CHECK_EQ(java_string_hash(""), 0);
    CHECK_EQ(java_string_hash("\xf0\x9f\x98\x80"), 31 * 0xD83D + 0xDE00);
    CHECK_EQ(java_string_hash("The quick brown fox"), (int32_t)0x9853d6a3u);   /* wraps like Java int */

    /* ICU \w: Alphabetic, marks, decimal digits, connector punctuation, ZWNJ/ZWJ */
    CHECK(uni_is_word('a') && uni_is_word('Z') && uni_is_word('5') && uni_is_word('_'));
    CHECK(!uni_is_word('-') && !uni_is_word(' ') && !uni_is_word(':'));
    CHECK(uni_is_word(0xE4) && uni_is_word(0x4E2D) && uni_is_word(0x0301) && uni_is_word(0x0663));
    CHECK(uni_is_word(0x2160));                 /* Roman numeral one, Nl */
    CHECK(uni_is_word(0x24B6));                 /* circled A: Other_Alphabetic */
    CHECK(uni_is_word(0x200C) && uni_is_word(0x200D) && uni_is_word(0x203F));
    CHECK(!uni_is_word(0xB2));                  /* superscript two, No */
    CHECK(!uni_is_word(0x1F600) && !uni_is_word(0x2028) && !uni_is_word(0xA0));
    CHECK(uni_is_alnum(0xB2) && uni_is_alnum('x') && !uni_is_alnum('_') && !uni_is_alnum(0x0301));

    /* simple case folding (CaseFolding.txt C + S) */
    CHECK_EQ(uni_casefold('A'), 'a');
    CHECK_EQ(uni_casefold(0x1E9E), 0xDF);       /* capital sharp s -> sharp s (S line) */
    CHECK_EQ(uni_casefold(0xDF), 0xDF);         /* sharp s has only a full folding */
    CHECK_EQ(uni_casefold(0x212A), 'k');        /* Kelvin sign */
    CHECK_EQ(uni_casefold(0x3A3), 0x3C3);
    CHECK_EQ(uni_casefold(0x3C2), 0x3C3);       /* final sigma */
    CHECK_EQ(uni_casefold(0x13F8), 0x13F0);     /* Cherokee folds to upper case */
    CHECK_EQ(uni_casefold(0x130), 0x130);       /* dotted capital I: Turkic only */
    char f[64];
    CHECK_EQ(utf8_casefold("\xc3\x84\xc3\x96 \xe1\xba\x9e \xce\xa3x", f, sizeof f), 11);
    CHECK(!strcmp(f, "\xc3\xa4\xc3\xb6 \xc3\x9f \xcf\x83x"));
    CHECK_EQ(utf8_casefold("ABCDEF", f, 4), 3);  /* cut, still terminated */
    CHECK(!strcmp(f, "abc"));

    /* \bneedle\b (emote matching, EmoteManager.buildEmotePattern) */
    CHECK_EQ(utf8_find_word("lol Kappa!", "Kappa", 0), 4);
    CHECK_EQ(utf8_find_word("xKappa Kappa", "Kappa", 0), 7);
    CHECK_EQ(utf8_find_word("Kappa123", "Kappa", 0), -1);
    CHECK_EQ(utf8_find_word("kappa", "Kappa", 0), -1);
    CHECK_EQ(utf8_find_word("\xc3\xa4Kappa", "Kappa", 0), -1);           /* ä is a word character */
    CHECK_EQ(utf8_find_word("Kappa\xe4\xb8\xad", "Kappa", 0), -1);
    CHECK_EQ(utf8_find_word("Kappa\xcc\x81 Kappa", "Kappa", 0), 8);     /* a combining mark is never a boundary */
    CHECK_EQ(utf8_find_word("e\xcc\x81Kappa", "Kappa", 0), -1);          /* look back skips the mark: 'e' */
    CHECK_EQ(utf8_find_word("-\xcc\x81Kappa", "Kappa", 0), 3);           /* ... and '-' before it */
    CHECK_EQ(utf8_find_word("Kappa\xe2\x80\x8d", "Kappa", 0), -1);       /* ZWJ (Cf) */
    CHECK_EQ(utf8_find_word("Kappa\xf0\x9f\x98\x80", "Kappa", 0), 0);    /* emoji is not \w */
    CHECK_EQ(utf8_find_word("hi :)", ":)", 0), -1);                      /* \b needs a word char on one side */
    CHECK_EQ(utf8_find_word("a<3 x", "<3", 0), 1);
    CHECK_EQ(utf8_find_word("c++ rocks", "c++", 0), -1);
    CHECK_EQ(utf8_find_word("", "a", 0), -1);
    CHECK_EQ(utf8_find_word("a", "", 0), -1);

    /* CASE_INSENSITIVE: full case folding, a match never ends inside one character's folding */
    CHECK_EQ(utf8_find_word("STRASSE ok", "stra\xc3\x9f" "e", 1), 0);
    CHECK_EQ(utf8_find_word("die stra\xc3\x9f" "e", "STRASSE", 1), 4);
    CHECK_EQ(utf8_find_word("Stra\xc3\x9f" "enbahn", "strasse", 1), -1);
    CHECK_EQ(utf8_find_word("\xc3\x9f x", "s", 1), -1);
    CHECK_EQ(utf8_find_word("\xe1\xba\x9e", "\xc3\x9f", 1), 0);
    CHECK_EQ(utf8_find_word("200 \xe2\x84\xaa", "k", 1), 4);
    CHECK_EQ(utf8_find_word("\xce\xa3\xce\x9f\xce\xa6\xce\x9f\xce\xa3", "\xcf\x83\xce\xbf\xcf\x86\xce\xbf\xcf\x82", 1), 0);
    CHECK_EQ(utf8_find_word("lol KAPPA", "Kappa", 1), 4);

    /* (?<![\p{L}\p{N}_])needle(?![\p{L}\p{N}_]) (blocked words, mentions) */
    CHECK_EQ(utf8_find_whole("hi @Gabriel!", "gabriel", 1), 4);
    CHECK_EQ(utf8_find_whole("hi gabriels", "gabriel", 1), -1);
    CHECK_EQ(utf8_find_whole("x_gabriel", "gabriel", 1), -1);
    CHECK_EQ(utf8_find_whole("gabriel\xcc\x81", "gabriel", 1), 0);       /* a mark is not L/N: unlike \b */
    CHECK_EQ(utf8_find_whole("c++ rocks", "c++", 1), 0);
    CHECK_EQ(utf8_find_whole("x2c++", "c++", 1), -1);
    CHECK_EQ(utf8_find_whole("bad\xc2\xb2", "bad", 1), -1);              /* superscript two is N */
    CHECK_EQ(utf8_find_whole("BAD word", "bad", 0), -1);

    /* font helpers */
    CHECK(uni_is_cjk(0x4E2D) && uni_is_cjk(0x3042) && uni_is_cjk(0xAC00) && !uni_is_cjk('a'));
    CHECK(uni_is_emoji(0x1F600) && !uni_is_emoji('a'));

    printf("test_utf: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
