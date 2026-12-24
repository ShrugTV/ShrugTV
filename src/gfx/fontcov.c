/*
 * The characters of a font file (fontcov.h). Formats 4, 6, 12 and 13 of the cmap table; the others hold no Unicode or
 * only variation sequences. Every offset is checked against the table, and the work per file is bounded.
 */
#include "fontcov.h"

#include <SDL2/SDL.h>
#include <stdlib.h>
#include <string.h>

#define PAGES 0x400                       /* 256 characters each: planes 0 to 3 */
#define CMAP_MAX (4u << 20)
#define WORK_MAX (4 << 20)                /* characters looked at per table */

struct FontCov {
    uint16_t idx[PAGES];                  /* 1 + index into pg, 0 = none of the page */
    uint32_t (*pg)[8];
    int n, cap;
};

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)be16(p) << 16 | be16(p + 2); }

FontCov *fontcov_new(void) { return calloc(1, sizeof(FontCov)); }

void fontcov_free(FontCov *c)
{
    if (!c) return;
    free(c->pg);
    free(c);
}

int fontcov_has(const FontCov *c, uint32_t cp)
{
    if (!c || cp >= PAGES << 8 || !c->idx[cp >> 8]) return 0;
    return c->pg[c->idx[cp >> 8] - 1][(cp >> 5) & 7] >> (cp & 31) & 1;
}

static uint32_t *page(FontCov *c, uint32_t p)
{
    if (!c->idx[p]) {
        if (!c->pg || c->n == c->cap) {
            int nc = c->cap ? c->cap * 2 : 16;
            void *np = realloc(c->pg, (size_t)nc * sizeof *c->pg);
            if (!np) return NULL;
            c->pg = np;
            c->cap = nc;
        }
        memset(c->pg[c->n], 0, sizeof *c->pg);
        c->idx[p] = (uint16_t)++c->n;
    }
    return c->pg[c->idx[p] - 1];
}

/* 0 = no memory */
static int put(FontCov *c, uint32_t cp)
{
    if (cp >= PAGES << 8) return 1;
    uint32_t *b = page(c, cp >> 8);
    if (b) b[(cp >> 5) & 7] |= 1u << (cp & 31);
    return b != NULL;
}

/* One subtable: s points at its format, len bytes are left in the table. 0 = broken or no memory */
static int subtable(FontCov *c, const uint8_t *s, size_t len)
{
    int fmt = (int)be16(s), work = WORK_MAX;
    if (fmt == 4) {
        if (len < 16) return 0;
        size_t n = be16(s + 6) / 2;
        if (!n || 16 + 8 * n > len) return 0;
        const uint8_t *end = s + 14, *start = end + 2 * n + 2, *delta = start + 2 * n, *off = delta + 2 * n;
        for (size_t i = 0; i < n; i++) {
            uint32_t a = be16(start + 2 * i), b = be16(end + 2 * i), d = be16(delta + 2 * i), r = be16(off + 2 * i);
            if (r == 0xFFFF) continue;                          /* as FreeType: a broken last segment of old fonts */
            for (uint32_t cp = a; cp <= b && cp != 0xFFFF; cp++) {
                uint32_t g = cp;
                if (r) {
                    size_t at = (size_t)(off - s) + 2 * i + r + 2 * (cp - a);
                    if (at + 2 > len) break;
                    g = be16(s + at);
                    if (!g) continue;
                }
                if (!work--) return 1;
                if ((g + d) & 0xFFFF && !put(c, cp)) return 0;
            }
        }
        return 1;
    }
    if (fmt == 6) {
        if (len < 10) return 0;
        uint32_t a = be16(s + 6), n = be16(s + 8);
        for (uint32_t i = 0; i < n && 12 + 2 * (size_t)i <= len; i++)
            if (be16(s + 10 + 2 * i) && !put(c, a + i)) return 0;
        return 1;
    }
    if (len < 16) return 0;
    uint32_t n = be32(s + 12);                                 /* 12: groups of glyphs in a row, 13: one glyph each */
    for (uint32_t i = 0; i < n && 28 + 12 * (size_t)i <= len; i++) {
        const uint8_t *g = s + 16 + 12 * (size_t)i;
        uint32_t a = be32(g), b = be32(g + 4), first = be32(g + 8);
        if (b >= PAGES << 8) b = (PAGES << 8) - 1;
        for (uint32_t cp = a; cp <= b; cp++) {
            if (!work--) return 1;
            if ((first || (fmt == 12 && cp > a)) && !put(c, cp)) return 0;
        }
    }
    return 1;
}

FontCov *fontcov_parse(const uint8_t *t, size_t len)
{
    if (!t || len < 4) return NULL;
    size_t n = be16(t + 2), best = 0;
    int full = 0;
    for (size_t i = 0; i < n && 12 + 8 * i <= len; i++) {
        const uint8_t *r = t + 4 + 8 * i;
        unsigned plat = be16(r), enc = be16(r + 2);
        size_t off = be32(r + 4);
        if (off > len - 4) continue;
        unsigned fmt = be16(t + off);
        if (fmt != 4 && fmt != 6 && fmt != 12 && fmt != 13) continue;
        if (!full && plat == 3 && enc == 10) {
            best = off;
            full = 1;
        } else if (!best && (plat == 0 || (plat == 3 && enc < 2) || (plat == 2 && enc == 1))) {
            best = off;
        }
    }
    FontCov *c = best ? fontcov_new() : NULL;
    if (c && (!subtable(c, t + best, len - best) || !c->n)) {
        fontcov_free(c);
        c = NULL;
    }
    return c;
}

static int read_at(SDL_RWops *rw, uint32_t at, void *buf, size_t n)
{
    return SDL_RWseek(rw, (Sint64)at, RW_SEEK_SET) >= 0 && SDL_RWread(rw, buf, 1, n) == n;
}

FontCov *fontcov_read(const char *path)
{
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    if (!rw) return NULL;
    uint8_t h[16], dir[16 * 64];
    uint32_t at = 0, off = 0, len = 0;
    int ok = read_at(rw, 0, h, sizeof h), n = 0, pictures = 0;
    if (ok && !memcmp(h, "ttcf", 4)) {
        at = be32(h + 12);
        ok = read_at(rw, at, h, 12);
    }
    if (ok) {
        n = (int)SDL_min(be16(h + 4), 64u);
        ok = n > 0 && read_at(rw, at + 12, dir, (size_t)n * 16);
    }
    for (int i = 0; ok && i < n; i++) {
        const uint8_t *r = dir + 16 * i;
        if (!memcmp(r, "cmap", 4)) {
            off = be32(r + 8);
            len = be32(r + 12);
        }
        if (!memcmp(r, "CBDT", 4) || !memcmp(r, "sbix", 4) || !memcmp(r, "COLR", 4)) pictures = 1;
    }
    FontCov *c = NULL;
    uint8_t *t = ok && !pictures && len >= 4 && len <= CMAP_MAX ? malloc(len) : NULL;
    if (t && read_at(rw, off, t, len)) c = fontcov_parse(t, len);
    free(t);
    SDL_RWclose(rw);
    return c;
}

void fontcov_add(FontCov *to, const FontCov *c)
{
    if (!to || !c) return;
    for (uint32_t p = 0; p < PAGES; p++) {
        uint32_t *b = c->idx[p] ? page(to, p) : NULL;
        for (int k = 0; b && k < 8; k++) b[k] |= c->pg[c->idx[p] - 1][k];
    }
}

int fontcov_take_out(FontCov *c, const FontCov *known)
{
    int left = 0, n = 0;
    uint32_t (*np)[8] = c->n ? malloc((size_t)c->n * sizeof *np) : NULL;
    if (!np) return 0;
    for (uint32_t p = 0; p < PAGES; p++) {
        if (!c->idx[p]) continue;
        const uint32_t *b = c->pg[c->idx[p] - 1], *k = known && known->idx[p] ? known->pg[known->idx[p] - 1] : NULL;
        int chars = 0;
        for (int i = 0; i < 8; i++) {
            np[n][i] = b[i] & ~(k ? k[i] : 0);
            chars += __builtin_popcount(np[n][i]);
        }
        c->idx[p] = (uint16_t)(chars ? ++n : 0);
        left += chars;
    }
    void *fit = n ? realloc(np, (size_t)n * sizeof *np) : NULL;
    if (!n) free(np);
    free(c->pg);
    c->pg = n ? (fit ? fit : np) : NULL;
    c->n = c->cap = n;
    return left;
}
