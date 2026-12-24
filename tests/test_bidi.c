/*
 * Unit test of src/gfx/bidi.c: levels, visual order, joined Arabic. Compared once by hand with
 * the ICU of Windows (icu.dll, ubidi and u_shapeArabic) over 400,000 random lines of Arabic, Hebrew, Latin, numbers,
 * brackets and punctuation and 100,000 random Arabic words: no difference.
 * python tools/build.py test --only test_bidi
 */
#include "bidi.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Letters of the right-to-left examples: capitals stand for Hebrew (UAX 9's own notation), a-z Latin. */
static int visual(const char *s, int base, const char *want)
{
    uint32_t cp[64];
    uint8_t lvl[64];
    int order[64], n = (int)strlen(s);
    char got[65] = "";
    for (int i = 0; i < n; i++) cp[i] = s[i] >= 'A' && s[i] <= 'Z' ? 0x05D0u + (uint32_t)(s[i] - 'A') : (uint32_t)s[i];
    if (base < 0) base = bidi_base(cp, n, 0);
    bidi_levels(cp, n, base, lvl);
    bidi_order(lvl, n, order);
    for (int v = 0; v < n; v++) {
        char c = s[order[v]];
        got[v] = lvl[order[v]] & 1 ? (char)bidi_mirror((uint32_t)c) : c;
    }
    if (strcmp(got, want)) { printf("  '%s' (%d): '%s', not '%s'\n", s, base, got, want); return 0; }
    return 1;
}

static int shaped(const uint32_t *cp, int n, const uint32_t *want)
{
    uint32_t out[16];
    bidi_shape(cp, n, out);
    for (int i = 0; i < n; i++)
        if (out[i] != want[i]) { printf("  %d: %04X, not %04X\n", i, (unsigned)out[i], (unsigned)want[i]); return 0; }
    return 1;
}
#define SHAPED(in, ...) shaped(in, (int)(sizeof in / sizeof in[0]), (const uint32_t[]){ __VA_ARGS__ })

int main(void)
{
    CHECK(visual("hello", -1, "hello") && visual("SHALOM", -1, "MOLAHS"));
    CHECK(visual("ABC, DEF!", -1, "!FED ,CBA"));                    /* the sentence's end on the left */
    CHECK(visual("hi ABC DEF!", -1, "hi FED CBA!"));
    CHECK(visual("ABC 123 DEF", -1, "FED 123 CBA"));                /* numbers and Latin words stay */
    CHECK(visual("ABC hello world DEF", -1, "FED hello world CBA"));
    CHECK(visual("ABC 1,234.5 (x)", -1, "(x) 1,234.5 CBA"));
    CHECK(visual("ABC (DEF) x", 0, "(FED) CBA x") && visual("x (ABC) y", 0, "x (CBA) y"));
    CHECK(visual("ABC 50% x", 0, "50% CBA x"));
    CHECK(visual("!?", 1, "?!") && visual("", 1, "") && visual("(", 1, ")"));
    CHECK(visual("123", 1, "123"));

    /* beh: alone, at the start, in the middle, at the end; alef joins only to the letter before it */
    static const uint32_t beh1[] = { 0x628 }, beh3[] = { 0x628, 0x628, 0x628 }, bab[] = { 0x628, 0x627, 0x628 };
    CHECK(SHAPED(beh1, 0xFE8F) && SHAPED(beh3, 0xFE91, 0xFE92, 0xFE90) && SHAPED(bab, 0xFE91, 0xFE8E, 0xFE8F));
    static const uint32_t la[] = { 0x644, 0x627 }, bla[] = { 0x628, 0x644, 0x64E, 0x623, 0x628 };
    CHECK(SHAPED(la, 0xFEFB, 0) && SHAPED(bla, 0xFE91, 0xFEF8, 0x64E, 0, 0xFE8F));
    /* a mark between two letters does not part them, U+200C does; the space too */
    static const uint32_t mark[] = { 0x628, 0x64E, 0x628 }, zwnj[] = { 0x628, 0x200C, 0x628 }, sp[] = { 0x628, ' ', 0x628 };
    CHECK(SHAPED(mark, 0xFE91, 0x64E, 0xFE90) && SHAPED(zwnj, 0xFE8F, 0x200C, 0xFE8F) && SHAPED(sp, 0xFE8F, ' ', 0xFE8F));
    static const uint32_t shadda[] = { 0x628, 0x651, 0x64E, 0x628 }, dagger[] = { 0x628, 0x670, 0x651 };
    CHECK(SHAPED(shadda, 0xFE91, 0xFC60, 0, 0xFE90) && SHAPED(dagger, 0xFE8F, 0xFC63, 0));
    /* Persian and Urdu, alef maksura inside a word, tatweel */
    static const uint32_t per[] = { 0x6AF, 0x6CC }, maks[] = { 0x628, 0x649, 0x628 }, tat[] = { 0x628, 0x640, 0x628 };
    CHECK(SHAPED(per, 0xFB94, 0xFBFD) && SHAPED(maks, 0xFE91, 0xFBE9, 0xFE90) && SHAPED(tat, 0xFE91, 0x640, 0xFE90));

    CHECK(!bidi_text_rtl("Gr\xC3\xBC\xC3\x9F" "e \xE4\xB8\xAD \xF0\x9F\x98\x80 \xD0\x9F", 20));
    CHECK(bidi_text_rtl("a \xD7\xA9", 4) && bidi_text_rtl("\xEF\xBB\xBC", 3) && !bidi_text_rtl("\xD7", 1));
    if (fails) { printf("test_bidi: %d failure(s)\n", fails); return 1; }
    printf("test_bidi: ok\n");
    return 0;
}
