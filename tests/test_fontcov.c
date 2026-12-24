/* NEEDS-CONTRACT: text.h */
/*
 * Unit test of the font coverage reader (src/gfx/fontcov.c): the cmap formats, the choice of the
 * table, broken tables, the set operations, and the fonts of the app. Compared once by hand with SDL_ttf's
 * TTF_GlyphIsProvided32 over all bundled fonts and the 150 of a Windows 11 installation: no difference.
 * python tools/build.py test --only test_fontcov
 */
#define SDL_MAIN_HANDLED
#include "fontcov.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* SDL's file access as far as fontcov_read uses it: the tests link no SDL */
SDL_RWops *SDL_RWFromFile(const char *path, const char *mode) { return (SDL_RWops *)fopen(path, mode); }
size_t SDL_RWread(SDL_RWops *rw, void *to, size_t size, size_t count) { return fread(to, size, count, (FILE *)rw); }
int SDL_RWclose(SDL_RWops *rw) { return fclose((FILE *)rw); }
Sint64 SDL_RWseek(SDL_RWops *rw, Sint64 at, int whence)
{
    return fseek((FILE *)rw, (long)at, whence) ? -1 : (Sint64)ftell((FILE *)rw);
}

static uint8_t t[4096];
static size_t n;

static void w16(unsigned v) { t[n++] = (uint8_t)(v >> 8); t[n++] = (uint8_t)v; }
static void w32(uint32_t v) { w16(v >> 16); w16(v & 0xFFFF); }

/* a table with one subtable (plat, enc) that starts at 12 */
static void begin(unsigned plat, unsigned enc)
{
    n = 0;
    w16(0); w16(1);
    w16(plat); w16(enc); w32(12);
}

/* segments A-C (delta), 0x4E00-0x4E02 (glyph array: 7, 0, 9), 0xFFFF */
static void fmt4(void)
{
    w16(4); w16(0); w16(0); w16(6); w16(0); w16(0); w16(0);
    w16('C'); w16(0x4E02); w16(0xFFFF);
    w16(0);
    w16('A'); w16(0x4E00); w16(0xFFFF);
    w16((unsigned)(65536 - 'A' + 1)); w16(1); w16(1);
    w16(0); w16(4); w16(0);
    w16(7); w16(0); w16(9);
}

/* a copy of exactly len bytes, so a read past the end is one past the block */
static FontCov *parse(size_t len)
{
    uint8_t *b = malloc(len ? len : 1);
    memcpy(b, t, len);
    FontCov *c = fontcov_parse(b, len);
    free(b);
    return c;
}

int main(void)
{
    begin(3, 1);
    fmt4();
    FontCov *c = parse(n);
    CHECK(c && fontcov_has(c, 'A') && fontcov_has(c, 'C') && !fontcov_has(c, 'D') && !fontcov_has(c, '@'));
    CHECK(fontcov_has(c, 0x4E00) && !fontcov_has(c, 0x4E01) && fontcov_has(c, 0x4E02) && !fontcov_has(c, 0xFFFF));
    CHECK(!fontcov_has(c, 0x10FFFF) && !fontcov_has(NULL, 'A'));
    fontcov_free(c);
    for (size_t k = 0; k < n; k++) fontcov_free(parse(k));       /* cut off anywhere: no read past the end */

    begin(0, 4);                                                 /* format 12: glyph 0 is no glyph; planes above 3 */
    w16(12); w16(0); w32(0); w32(0); w32(3);
    w32(0x20); w32(0x22); w32(0);
    w32(0x1F600); w32(0x1F602); w32(5);
    w32(0x3FFFF); w32(0xFFFFFFFF); w32(9);
    c = parse(n);
    CHECK(c && !fontcov_has(c, 0x20) && fontcov_has(c, 0x21) && fontcov_has(c, 0x1F602) && fontcov_has(c, 0x3FFFF));
    CHECK(!fontcov_has(c, 0x1F603) && !fontcov_has(c, 0x40000));
    fontcov_free(c);
    for (size_t k = 0; k < n; k++) fontcov_free(parse(k));

    begin(3, 10);                                                /* format 13: one glyph for a whole range */
    w16(13); w16(0); w32(0); w32(0); w32(2);
    w32(0x100); w32(0x1FF); w32(0);
    w32(0x300); w32(0x3FF); w32(4);
    c = parse(n);
    CHECK(c && !fontcov_has(c, 0x120) && fontcov_has(c, 0x300) && fontcov_has(c, 0x3FF));
    fontcov_free(c);

    begin(3, 0);                                                 /* format 6 */
    w16(6); w16(0); w16(0); w16(0x2660); w16(3); w16(1); w16(0); w16(2);
    c = parse(n);
    CHECK(c && fontcov_has(c, 0x2660) && !fontcov_has(c, 0x2661) && fontcov_has(c, 0x2662));
    fontcov_free(c);

    begin(1, 0);                                                 /* a Mac table is not Unicode */
    fmt4();
    CHECK(!parse(n));
    begin(0, 5);                                                 /* variation sequences (format 14) are no characters */
    w16(14); w32(0); w32(0); w32(0);
    CHECK(!parse(n));

    n = 0;                                                       /* 3/10 wins over the first one */
    w16(0); w16(2);
    w16(3); w16(1); w32(20);
    w16(3); w16(10); w32(34);
    w16(6); w16(0); w16(0); w16('A'); w16(1); w16(1); w16(0);
    w16(12); w16(0); w32(0); w32(0); w32(1); w32('B'); w32('B'); w32(1);
    c = parse(n);
    CHECK(c && !fontcov_has(c, 'A') && fontcov_has(c, 'B'));

    FontCov *k = fontcov_new();                                  /* the set operations */
    fontcov_add(k, c);
    fontcov_add(k, NULL);
    CHECK(fontcov_has(k, 'B') && fontcov_take_out(c, k) == 0 && !fontcov_has(c, 'B'));
    fontcov_free(c);

    CHECK(!fontcov_read("assets/fonts/no_such_font.ttf") && !fontcov_read("assets/emoji/index.txt"));
    FontCov *in = fontcov_read("assets/inter_regular.ttf"), *ro = fontcov_read("assets/fonts/roboto_400.ttf");
    FontCov *sc = fontcov_read("assets/fonts/cjk_sc.otf"), *jp = fontcov_read("assets/fonts/cjk_jp.otf");
    FontCov *kr = fontcov_read("assets/fonts/cjk_kr.otf");
    CHECK(in && ro && sc && jp && kr);
    CHECK(fontcov_has(in, 'a') && fontcov_has(in, 0x1F852) && !fontcov_has(in, 0x4E2D) && fontcov_has(ro, 0x305));
    CHECK(fontcov_has(sc, 0x4E2D) && !fontcov_has(sc, 0x0E20) && fontcov_has(jp, 0x3042) && fontcov_has(kr, 0xAC00));
    CHECK(!fontcov_has(sc, 0x263A) && !fontcov_has(jp, 0x263A) && !fontcov_has(kr, 0x263A));   /* a plain smiley */
    fontcov_add(k, sc);
    int left = fontcov_take_out(jp, k);
    CHECK(left > 100 && left < 4255 && !fontcov_has(jp, 0x4E2D) && !fontcov_has(jp, 0x3042));  /* SC has the kana too */
    fontcov_free(in);
    fontcov_free(ro);
    fontcov_free(sc);
    fontcov_free(jp);
    fontcov_free(kr);
    fontcov_free(k);

    if (fails) { printf("test_fontcov: %d failure(s)\n", fails); return 1; }
    printf("test_fontcov: ok\n");
    return 0;
}
