/*
 * Chat line layout (P28, chat-4, chat-v3): one chat row broken into lines the way Android's StaticLayout breaks the
 * TextView of ChatPanel.kt (chat.md 1.3-1.5). Pure: no SDL, no fonts; the caller measures text through ClMeasure, so
 * test_chatlayout.c runs it with a fake font.
 *
 *  - Atoms: text, space, image, forced break. Breaks are allowed after a space and before/after an image (an image is
 *    U+FFFC on Android, line break class CB), never between two text atoms (the bold name and its ": " stay together).
 *  - Spaces at the end of a line hang (they never push a word to the next line); the next line starts with the word.
 *  - A word longer than the line is broken inside (desperate break: as many characters as fit, at least one).
 *  - Line metrics follow StaticLayout with includeFontPadding: per line the lowest ascent and the highest descent of
 *    its pieces; an image is centred on the middle of the base font (CenteredImageSpan, integer maths) and stretches
 *    the line; the first line uses the font's top, the last its bottom; every line but the last gets
 *    round((below - above) * (spacing - 1)) extra below it (lineSpacingMultiplier 1.15, compact 1.0).
 *  - Zero-width emotes (StackedDrawable) take no width; they are drawn centred over their base image.
 *
 * Font metrics of Inter (FontMetricsInt at px p): ascent ceil(0.969 p), descent ceil(0.2415 p), top ceil(1.17 p),
 * bottom ceil(0.31 p). Ascent/descent are the hhea values; top/bottom are calibrated on reference shot 86 (28 px:
 * one text line = 42 px between the row paddings, a line with a 50 px emote = 50 px, baseline pitch 41/40 px), the
 * values Skia reports from the font's bounding box [measured on the shot, not read from the font file].
 *
 * The package owns no header (tools/packages.json): the declarations below are the module's interface. Other P28
 * files include this file with CHATLAYOUT_DECLS_ONLY defined (docs/arch/P28.md, "Interfaces").
 */
#ifndef CHATLAYOUT_DECLS
#define CHATLAYOUT_DECLS

enum { CL_TEXT, CL_SPACE, CL_IMAGE, CL_BREAK };

typedef struct {
    unsigned char kind;     /* CL_* */
    short style;            /* the caller's style index (font size, weight, colour) */
    int off, len;           /* CL_TEXT / CL_SPACE: bytes of the row's text */
    float w;                /* measured width (text, space) or the image's width */
    float h;                /* CL_TEXT/CL_SPACE: the font px of the style; CL_IMAGE: the image's height */
    int over;               /* CL_IMAGE: index of the base image a zero-width emote is drawn over, else -1 */
} ClAtom;

typedef struct {
    int atom;               /* index into the atoms */
    int off, len;           /* text pieces: the bytes placed here (a part when a long word was broken) */
    float x, w;             /* x from the row's text start */
    int line;
    unsigned char dir;      /* 0, or set by cl_bidi (chatbidi.c): TDIR_* of the text, drawn as a run of its own */
} ClPiece;

typedef struct {
    float top;              /* from the row's text top */
    float baseline;         /* from the row's text top */
    float h;                /* the line's height including the spacing extra */
} ClLine;

typedef struct {
    /* Width of bytes s[0..len) in style; never called with len 0 */
    float (*measure)(void *ud, int style, const char *s, int len);
    /* Bytes of s[0..len) that fit into max_w in style (break inside a word); at least one character */
    int (*fit)(void *ud, int style, const char *s, int len, float max_w);
    void *ud;
    float font_px;          /* the TextView's text size: image centring, first/last line padding */
    float spacing;          /* line spacing multiplier: 1.15 or 1.0 (compact) */
} ClMeasure;

typedef struct { int asc, desc, top, bottom; } ClFontMetrics;   /* positive magnitudes */
ClFontMetrics cl_font_metrics(float px);

/* Lays out n atoms into max_w; pieces and lines out (capacities max_pieces/max_lines; the rest is dropped).
 * Returns the height of the text block (sum of the line heights), *npieces and *nlines the counts. */
float cl_layout(const ClAtom *a, int n, const char *text, float max_w, const ClMeasure *m,
                ClPiece *pieces, int max_pieces, int *npieces, ClLine *lines, int max_lines, int *nlines);

/* Vertical position of an image of height h on a line with that baseline (CenteredImageSpan.draw) */
float cl_image_top(float baseline, float font_px, float h);

#endif

#ifndef CHATLAYOUT_DECLS_ONLY

#include <math.h>
#include <string.h>

ClFontMetrics cl_font_metrics(float px)
{
    ClFontMetrics f;
    f.asc = (int)ceilf(px * 0.96875f - 0.001f);
    f.desc = (int)ceilf(px * 0.2415f - 0.001f);
    f.top = (int)ceilf(px * 1.17f - 0.001f);
    f.bottom = (int)ceilf(px * 0.31f - 0.001f);
    return f;
}

/* CenteredImageSpan.getSize: mid = ascent + (descent - ascent) / 2 (ints, ascent negative), half = h / 2 */
static void image_extent(float font_px, float h, int *above, int *below)
{
    ClFontMetrics f = cl_font_metrics(font_px);
    int mid = -f.asc + (f.desc + f.asc) / 2;
    int half = (int)h / 2;
    *above = mid - half;
    *below = mid + half;
}

float cl_image_top(float baseline, float font_px, float h)
{
    /* transY = y + descent - (descent - ascent) / 2 - h / 2 */
    ClFontMetrics f = cl_font_metrics(font_px);
    return baseline + (float)(f.desc - (f.desc + f.asc) / 2 - (int)h / 2);
}

typedef struct {
    const ClAtom *a;
    const char *text;
    const ClMeasure *m;
    float max_w;
    ClPiece *pieces;
    int max_pieces, np;
    int line;               /* current line */
    float x;
} Ctx;

static void put(Ctx *c, int atom, int off, int len, float x, float w)
{
    if (c->np >= c->max_pieces) return;
    ClPiece *p = &c->pieces[c->np++];
    p->atom = atom;
    p->off = off;
    p->len = len;
    p->x = x;
    p->w = w;
    p->line = c->line;
    p->dir = 0;
}

static void new_line(Ctx *c)
{
    c->line++;
    c->x = 0;
}

/* A word = atoms [i, j): text atoms without a break opportunity between them, or one image */
static int word_end(const ClAtom *a, int n, int i)
{
    if (a[i].kind == CL_IMAGE) return i + 1;
    int j = i;
    while (j < n && a[j].kind == CL_TEXT) j++;
    return j;
}

/* Places a text atom that does not fit on an empty line: broken inside, as many characters per line as fit */
static void place_broken(Ctx *c, int k)
{
    const ClAtom *t = &c->a[k];
    int off = t->off, left = t->len;
    while (left > 0) {
        float room = c->max_w - c->x;
        float w = c->m->measure(c->m->ud, t->style, c->text + off, left);
        if (w <= room + 0.01f) {
            put(c, k, off, left, c->x, w);
            c->x += w;
            return;
        }
        int fit = room > 0 ? c->m->fit(c->m->ud, t->style, c->text + off, left, room) : 0;
        if (fit <= 0 && c->x > 0) {
            new_line(c);
            continue;
        }
        if (fit <= 0) {
            /* one character even when it does not fit (StaticLayout never leaves a line empty) */
            fit = 1;
            while (fit < left && ((unsigned char)c->text[off + fit] & 0xC0) == 0x80) fit++;
        }
        if (fit > left) fit = left;
        float fw = c->m->measure(c->m->ud, t->style, c->text + off, fit);
        put(c, k, off, fit, c->x, fw);
        off += fit;
        left -= fit;
        new_line(c);
    }
}

float cl_layout(const ClAtom *a, int n, const char *text, float max_w, const ClMeasure *m,
                ClPiece *pieces, int max_pieces, int *npieces, ClLine *lines, int max_lines, int *nlines)
{
    Ctx c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.text = text;
    c.m = m;
    c.max_w = max_w > 1 ? max_w : 1;
    c.pieces = pieces;
    c.max_pieces = max_pieces;
    int i = 0;
    while (i < n) {
        const ClAtom *t = &a[i];
        if (t->kind == CL_BREAK) {
            new_line(&c);
            i++;
            continue;
        }
        if (t->kind == CL_SPACE) {
            /* spaces stay on the line they follow, even past its end (they hang) */
            put(&c, i, t->off, t->len, c.x, t->w);
            c.x += t->w;
            i++;
            continue;
        }
        if (t->kind == CL_IMAGE && t->over >= 0) {
            /* zero-width overlay: centred over its base, no width of its own */
            put(&c, i, 0, 0, 0, t->w);
            i++;
            continue;
        }
        int j = word_end(a, n, i);
        float w = 0;
        for (int k = i; k < j; k++) w += a[k].w;
        /* trailing zero-width overlays and the spaces after the word do not count for the fit */
        if (c.x > 0 && c.x + w > c.max_w + 0.01f) new_line(&c);
        if (c.x + w <= c.max_w + 0.01f || t->kind == CL_IMAGE) {
            for (int k = i; k < j; k++) {
                put(&c, k, a[k].off, a[k].len, c.x, a[k].w);
                c.x += a[k].w;
            }
        } else {
            /* longer than a whole line: atom by atom, text broken inside */
            for (int k = i; k < j; k++) {
                if (c.x + a[k].w <= c.max_w + 0.01f) {
                    put(&c, k, a[k].off, a[k].len, c.x, a[k].w);
                    c.x += a[k].w;
                } else {
                    place_broken(&c, k);
                }
            }
        }
        i = j;
    }
    int nl = c.np ? c.pieces[c.np - 1].line + 1 : 0;
    if (c.line + 1 > nl) nl = c.line + 1;
    if (n == 0) nl = 0;

    /* zero-width overlays: x = centre of the base piece */
    for (int p = 0; p < c.np; p++) {
        const ClAtom *t = &a[pieces[p].atom];
        if (t->kind != CL_IMAGE || t->over < 0) continue;
        for (int q = 0; q < c.np; q++)
            if (pieces[q].atom == t->over) {
                pieces[p].x = pieces[q].x + (pieces[q].w - t->w) / 2;
                pieces[p].line = pieces[q].line;
                break;
            }
    }

    /* line metrics */
    ClFontMetrics base = cl_font_metrics(m->font_px);
    float y = 0;
    int out_lines = 0;
    for (int l = 0; l < nl; l++) {
        int above = 0, below = 0, have = 0;
        for (int p = 0; p < c.np; p++) {
            if (pieces[p].line != l) continue;
            const ClAtom *t = &a[pieces[p].atom];
            int ab, be;
            if (t->kind == CL_IMAGE) {
                if (t->over >= 0) continue;
                image_extent(m->font_px, t->h, &ab, &be);
            } else {
                ClFontMetrics f = cl_font_metrics(t->h > 0 ? t->h : m->font_px);
                ab = -f.asc;
                be = f.desc;
            }
            if (!have || ab < above) above = ab;
            if (!have || be > below) below = be;
            have = 1;
        }
        if (!have) {
            /* an empty line (a forced break with nothing after it) has the base font's height */
            above = -base.asc;
            below = base.desc;
        }
        if (l == 0 && -base.top < above) above = -base.top;
        int last = l == nl - 1;
        if (last && base.bottom > below) below = base.bottom;
        int extra = 0;
        if (!last && m->spacing != 1.0f) {
            double ex = (double)(below - above) * (m->spacing - 1.0);
            extra = ex >= 0 ? (int)(ex + 0.5) : -(int)(-ex + 0.5);
        }
        float h = (float)(below - above + extra);
        if (out_lines < max_lines) {
            lines[out_lines].top = y;
            lines[out_lines].baseline = y - (float)above;
            lines[out_lines].h = h;
            out_lines++;
        }
        y += h;
    }
    *npieces = c.np;
    *nlines = out_lines;
    return y;
}

#endif
