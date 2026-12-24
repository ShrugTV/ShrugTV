/*
 * What a picture file says about itself, read before SDL_image decodes it.
 *
 * SDL2_image 2.8.12, the last release with an SDL2 API, crashes on 36 bytes of a broken GIF (tests/test_imgcheck.c):
 * the reader's table of strings (IMG_gif.c, LWZReadByte) may point in a circle, 6 -> 7 -> 6, and then it writes behind
 * its stack without end. Every entry points to the string before it, so a circle needs a code the table does not have
 * yet: as the first code after a clear code, or one above the next free entry. Such a file is refused. To see the same
 * codes as the library, gif_ok() reads the file exactly as it does, its handling of short and stray data included.
 *
 * The sizes come from the header, before a byte is decoded: 62 KB of PNG can hold 4000 x 4000 px (122 MB in the
 * library), 236 KB of GIF 300 frames of 500 x 500 (296 MB). Other formats (the library also takes PCX, XCF, SVG, ...)
 * are refused: no server the app asks sends them, and none of the builds reads WebP.
 *
 * Costs one pass over a GIF's codes on the decoding thread, a few header bytes for the others.
 */
#include "imgcheck.h"

#include <string.h>

#define MAX_SIDE 4096
#define MAX_POINTS (4096LL * 2160)
#define MAX_ANIM_BYTES (64LL << 20)
#define FRAME_OVERHEAD 2048         /* SDL's surface and palette of a frame */
#define LIB_BUF 280                 /* the reader's own buffer */

typedef unsigned char u8;

static int size_ok(long long w, long long h)
{
    return w > 0 && h > 0 && w <= MAX_SIDE && h <= MAX_SIDE && w * h <= MAX_POINTS;
}

static int be16(const u8 *p) { return p[0] << 8 | p[1]; }
static int le16(const u8 *p) { return p[0] | p[1] << 8; }
static long long be32(const u8 *p) { return (long long)be16(p) << 16 | be16(p + 2); }

static int png_ok(const u8 *d, size_t n)
{
    return n >= 33 && !memcmp(d + 12, "IHDR", 4) && size_ok(be32(d + 16), be32(d + 20));
}

/* the segments up to the picture data, one right behind the other as IMG_isJPG wants them */
static int jpeg_ok(const u8 *d, size_t n)
{
    int sized = 0;
    for (size_t i = 2; i + 4 <= n;) {
        int m = d[i + 1];
        if (d[i] != 0xFF || m == 0xD9) return 0;                        /* D9: the end, without a picture */
        if (m == 0xFF) { i++; continue; }                               /* padding */
        if (m >= 0xD0 && m <= 0xD8) { i += 2; continue; }               /* no length */
        size_t seg = (size_t)be16(d + i + 2);
        if (seg < 2 || seg > n - i - 2) return 0;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (seg < 8 || !size_ok(be16(d + i + 7), be16(d + i + 5))) return 0;
            sized = 1;
        }
        if (m == 0xDA) return sized;
        i += 2 + seg;
    }
    return 0;
}

/* ---- GIF: the reader of SDL2_image 2.8.12, without the pixels ---- */

typedef struct {
    const u8 *d;
    size_t n, at;
    u8 buf[LIB_BUF + 2];            /* the current data block, behind the last two bytes of the one before */
    int cur, end, last, done;       /* the next bit, the end of the bits, the filled bytes, no more blocks */
    int zero;                       /* the last block was the empty one that ends the data */
    unsigned short len[4096];       /* the length of each string in the table */
} Gif;

/* n bytes (to = NULL: skipped); 0 when the file ends before, the rest is taken then as SDL's memory stream does */
static int take(Gif *g, u8 *to, size_t n)
{
    size_t have = g->n - g->at, k = n < have ? n : have;
    if (to) memcpy(to, g->d + g->at, k);
    g->at += k;
    return k == n;
}

/* one data block: its length, 0 = the empty one, -1 = the file ends */
static int block(Gif *g, u8 *to)
{
    u8 n;
    if (!take(g, &n, 1)) return -1;
    g->zero = !n;
    return n && !take(g, to, n) ? -1 : n;
}

enum { CODE_END = -1, CODE_BAD = -2 };

static int code(Gif *g, int size)
{
    if (g->cur + size >= g->end) {
        if (g->done) return CODE_END;
        if (g->last > 2) memmove(g->buf, g->buf + g->last - 2, 2);
        int k = block(g, g->buf + 2);
        if (k <= 0) {
            k = 0;
            g->done = 1;
        }
        g->last = 2 + k;
        g->cur += 16 - g->end;
        g->end = g->last * 8;
    }
    /* it reads one block per code, so many blocks of one byte lead it behind its buffer */
    if (g->cur + size > LIB_BUF * 8) return CODE_BAD;
    const u8 *p = g->buf + (g->cur >> 3);
    int v = (p[0] | p[1] << 8 | p[2] << 16) >> (g->cur & 7);
    g->cur += size;
    return v & ((1 << size) - 1);
}

/* The codes of one picture until px pixels are there or its data ends; 0 = a code that makes a circle possible. */
static int codes_ok(Gif *g, int min, long long px)
{
    const int clear = 1 << min;
    int size = min + 1, next = clear + 2, limit = 2 * clear, old = -1, first = 1;
    g->cur = g->end = g->done = 0;
    for (int i = 0; i < 4096; i++) g->len[i] = i < clear ? 1 : 2;       /* the clear and end codes read as two zeros */
    while (px > 0) {
        int c = code(g, size);
        if (c < 0) return c == CODE_END;
        if (old < 0) {                                                  /* the first code after a clear code */
            if (c == clear && first) continue;
            if (c >= next) return 0;
            old = c;
            first = 0;
            px--;
            continue;
        }
        if (c == clear) {
            size = min + 1;
            next = clear + 2;
            limit = 2 * clear;
            old = -1;
            continue;
        }
        if (c == clear + 1) {
            while (!g->zero && block(g, NULL) > 0) { }
            return 1;
        }
        if (c > next) return 0;
        int from = c == next ? old : c;
        if (from >= 4096) return 1;                                     /* 13-bit codes: the reader gives up */
        px -= g->len[from] + (c == next);
        if (next < 4096) {
            g->len[next++] = (unsigned short)(g->len[old] + 1);
            if (next >= limit && limit < 4096) {
                limit *= 2;
                size++;
            }
        }
        old = c;
    }
    return 1;
}

/* the rows the reader fills before it stops: interlaced ones in four passes, which end early in a low picture */
static long long rows_of(int h, int interlaced)
{
    static const int first[] = { 0, 4, 2, 1 }, step[] = { 8, 8, 4, 2 };
    long long rows = 0;
    if (!interlaced) return h;
    for (int pass = 0, y = 0; y < h; rows++) {
        y += step[pass];
        if (y >= h && ++pass < 4) y = first[pass];
    }
    return rows;
}

static int gif_ok(const u8 *d, size_t n, int anim)
{
    Gif g;
    u8 h[13], c;
    long long bytes = 0, canvas = 0;
    int frames = 0;
    memset(&g, 0, sizeof g);
    g.d = d;
    g.n = n;
    if (!take(&g, h, 13) || (h[4] != '7' && h[4] != '9') || h[5] != 'a') return 0;
    if (h[10] & 0x80 && !take(&g, NULL, 6u << (h[10] & 7))) return 0;
    while (take(&g, &c, 1) && c != ';') {
        if (c == '!') {
            if (!take(&g, &c, 1)) break;
            if (c == 0xF9) block(&g, NULL);
            while (block(&g, NULL) > 0) { }
            continue;
        }
        if (c != ',') continue;
        if (!take(&g, h, 9) || (h[8] & 0x80 && !take(&g, NULL, 6u << (h[8] & 7)))) break;
        int w = le16(h + 4), ht = le16(h + 6);
        if (!take(&g, &c, 1) || c > 12 || !w || !ht) continue;          /* the reader goes on behind it */
        if (!size_ok(w, ht)) return 0;
        if (!frames++) canvas = (long long)w * ht;
        bytes += (long long)w * ht + FRAME_OVERHEAD;
        if (anim && frames > 1 && bytes + frames * canvas * 4 > MAX_ANIM_BYTES) return 0;
        if (!codes_ok(&g, c, w * rows_of(ht, h[8] & 0x40))) return 0;
        if (!anim) return 1;
    }
    return frames > 0;
}

int imgcheck_ok(const void *data, size_t len, int anim)
{
    const u8 *d = data;
    if (!d || len < 12) return 0;
    if (!memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return png_ok(d, len);
    if (d[0] == 0xFF && d[1] == 0xD8) return jpeg_ok(d, len);
    return !memcmp(d, "GIF8", 4) && gif_ok(d, len, anim);
}
