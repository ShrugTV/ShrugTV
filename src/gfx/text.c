/*
 * Text layout, the text texture cache and the public text.h API (P04; theme.md 0.1, 2; uncovered U1.5; chat.md 3).
 *
 * Layout follows Android's text stack as the app uses it (Compose Text over StaticLayout/minikin):
 *  - per code point: advance from the font's metrics file (unhinted, font units), GPOS kerning between glyphs of the
 *    same face, letter spacing like minikin (every glyph gets the full tracking, half before and half after it);
 *  - greedy line breaking at spaces, after hyphens and around CJK characters (Compose LineBreak.Simple), a word
 *    longer than the line broken by characters, hard breaks at '\n', trailing spaces hang outside the line width;
 *  - maxLines + Ellipsis: the last line takes the rest of the text and ends in U+2026 after the last glyph that
 *    still fits (TextUtils END, no space added);
 *  - line box = rounded ascent + rounded descent of the primary face (Paint.getFontMetricsInt), or the style's line
 *    height with the extra space split in proportion to ascent and descent;
 *  - emoji (Noto Color Emoji, emoji.c) are clusters with their own advance, drawn untinted over the white texture;
 *  - Arabic and Hebrew (bidi.c): letters joined before the line breaking, every line put into its
 *    visual order after it. Only a text with such characters takes that path; the block stays where the box puts it.
 * A text composed for the first time asks the frame's budget (gfx.h gfx_defer): without time
 * left text_draw returns its metrics, so nothing moves, and the next frame draws it.
 * The white texture is keyed on (string, style, box, theme_font_gen(), fallback order), so colours and skins never
 * re-render text and a language change does (CJK glyph forms follow the UI language); of the box's width only the
 * lines it gives count, so a width that animates re-renders a text only when a line breaks elsewhere. The texture is
 * composed at the window scale (gfx_px_scale, Windows only); an entry composed at another scale
 * composes again.
 *
 * The font backend (fonts.c) and the emoji atlas (emoji.c) are reached through the private interface below. There
 * is no private header in P04's file set, so fonts.c and emoji.c include this file with TEXT_PRIVATE_ONLY defined
 * and get exactly these declarations (the compiler checks both sides); tests/test_text.c fakes them.
 */
#ifndef SHRUG_TEXT_PRIVATE
#define SHRUG_TEXT_PRIVATE

#include "text.h"

typedef struct TxFace TxFace;     /* fonts.c: one font file at one pixel size with its synthetic style */

typedef struct {
    int    px;                    /* em size in px */
    int    weight;                /* requested weight: fallback faces synthesise bold from it */
    int    italic;
    TxFace *primary;
    float  tracking;              /* px added to every glyph (half before, half after) */
    float  ascent, descent;       /* px, both positive (rounded like Paint.getFontMetricsInt) */
    float  line_h;                /* line box in px */
    float  ul_pos, ul_th;         /* underline: offset below the baseline and thickness, px */
    float  st_pos, st_th;         /* strike-through: offset above the baseline and thickness, px */
} TxFont;

typedef struct {
    float    x, y;                /* glyph: pen x (tracking half included), baseline y; emoji: quad top-left */
    uint32_t cp;
    TxFace  *face;                /* NULL: emoji */
    int      emoji;               /* emoji id when face == NULL */
    float    w, h;                /* emoji quad size */
    int      line;
} TxGlyph;

typedef struct { float x, w, baseline; } TxLine;

typedef struct {
    TxGlyph *g;  int n, cap;
    TxLine  *ln; int lines, lcap;
    float w, h;                   /* widest line, lines * line_h */
    int   truncated;
    int   underline, strike;
    const TxFont *font;
} TxLayout;

/* fonts.c */
int     fonts_init(void);
void    fonts_resolve(const TextStyle *st, TxFont *out);
/* Face that draws cp for this font: the primary when it has the glyph, else the fallback chain (sans-serif, CJK in
 * language order, system fonts); *slot = 0 for the primary, 1 + n for fallback n. Never NULL: when no font has the
 * glyph, the primary draws its .notdef box (tofu) and *slot = TX_NO_GLYPH (a new emoji: an empty field); TX_PENDING
 * while a job reads or searches the font: an empty field until fonts_gen() changes. */
#define TX_NO_GLYPH (-3)
#define TX_PENDING (-4)
TxFace *fonts_face_for(const TxFont *f, uint32_t cp, int *slot);
/* The ink of a character of face, left and right of the pen, px (marks are set over the middle of their letter). */
void    fonts_ink(TxFace *face, uint32_t cp, float *x0, float *x1);
int     fonts_app_has(const TxFont *f, uint32_t cp);   /* an app font has cp; never reads or searches fonts */
unsigned fonts_gen(void);               /* changes when characters left out so far can be drawn */
float   fonts_advance(TxFace *face, uint32_t cp);           /* px, unhinted when the face has a metrics file */
float   fonts_kern(TxFace *face, uint32_t left, uint32_t right);   /* px */
int     fonts_has_glyph(uint32_t cp);                        /* any font of the default chain */
int     fonts_family_available(int family);
/* Changes whenever the fallback order changes (the UI language orders the CJK faces): part of the text cache key, so
 * a language change composes CJK text again in the glyph forms of the new language. */
int     fonts_order_key(void);
/* The glyph bitmaps L needs, one by one within the frame's budget (gfx.h gfx_defer): 1 = all there, 0 = no time left,
 * the next frame goes on. A long title in a size not seen before needs 20 to 40. */
int     fonts_prepare(const TxLayout *L, float scale);
/* Rasterises the glyphs of L into one white texture at `scale` device px per layout px (gfx_px_scale; the glyphs at
 * px * scale, positions scaled): ox, oy = texture top-left relative to the layout origin, ox, oy, tw, th in device px. */
SDL_Texture *fonts_compose(const TxLayout *L, float scale, int *ox, int *oy, int *tw, int *th, size_t *bytes);
void    fonts_trim_to(size_t glyph_budget);
void    fonts_clear(void);

/* emoji.c */
/* Emoji sequence at s (ZWJ, skin tones, keycaps, flags, tags; U+FE0F ignored): id >= 0 and *nbytes, or -1.
 * *text_default = 1 for a single code point without U+FE0F that has text presentation by default (digits, (c), ...):
 * the caller then prefers a text font that has the glyph. */
int   emoji_match(const char *s, int len, int *nbytes, int *text_default);
/* At font size px: advance, quad size and bearings (x right of the pen, y above the baseline). */
void  emoji_metrics(int id, float px, float *adv, float *w, float *h, float *bx, float *by);
void  emoji_draw(int id, Rectf dst, Uint8 alpha);
void  emoji_trim(void);

#endif /* SHRUG_TEXT_PRIVATE */

#ifndef TEXT_PRIVATE_ONLY

#include "app.h"
#include "bidi.h"
#include "gfx.h"
#include "reg.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define ELLIPSIS 0x2026u

/* ------------------------------------------------------------------ character classes for line breaking */

/* Break-opening spaces (U+00A0 is a glyph that never breaks). */
static int is_space(uint32_t c) { return c == ' ' || c == '\t' || c == 0x3000; }

static int is_cjk(uint32_t c)
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) ||
           (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF) || (c >= 0x1100 && c <= 0x11FF);
}

/* Closing punctuation and small kana: no line may start with them (kinsoku, ICU line break class CL/NS). */
static int no_line_start(uint32_t c)
{
    static const uint32_t set[] = { 0x3001, 0x3002, 0xFF0C, 0xFF0E, 0x30FB, 0xFF1A, 0xFF1B, 0xFF1F, 0xFF01, 0x30FC,
                                    0x300D, 0x300F, 0xFF09, 0x3011, 0x3015, 0x3009, 0x300B, 0x309D, 0x309E, 0x3005,
                                    0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085, 0x3087, 0x308E,
                                    0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30EE,
                                    0x30F5, 0x30F6, ')', ']', '}', ',', '.', '!', '?', ':', ';', 0x2026 };
    for (int i = 0; i < COUNT_OF(set); i++)
        if (set[i] == c) return 1;
    return 0;
}

static int no_line_end(uint32_t c)
{
    return c == 0x300C || c == 0x300E || c == 0xFF08 || c == 0x3010 || c == 0x3014 || c == 0x3008 || c == 0x300A ||
           c == '(' || c == '[' || c == '{';
}

/* The blocks Unicode puts new emoji in: one no font has is newer than the emoji atlas. */
static int emoji_block(uint32_t c)
{
    return (c >= 0x1F300 && c <= 0x1F6FF) || (c >= 0x1F900 && c <= 0x1F9FF) || (c >= 0x1FA70 && c <= 0x1FAFF);
}

/* Zero-width characters: no advance, nothing drawn (stray variation selectors, ZWJ/ZWNJ, ZWSP, soft hyphen,
 * direction marks). */
static int zero_width(uint32_t c)
{
    if (c < 0xAD) return c == '\r';
    return c == 0x200B || c == 0x200C || c == 0x200D || c == 0x2060 || c == 0xFEFF || c == 0xAD ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0000 && c <= 0xE007F) || bidi_control(c);
}

/* ------------------------------------------------------------------ items: glyphs and emoji clusters */

typedef struct {
    int      byte, nbytes;
    uint32_t cp;                  /* first code point */
    TxFace  *face;                /* NULL for an emoji, a zero-width character or an empty field */
    int      slot;                /* fonts_face_for slot, -1 emoji, -2 zero width */
    int      emoji;
    float    adv;                 /* advance incl. tracking */
    float    kern;                /* kerning against the previous item of the same face (applied before it) */
    unsigned char brk_before;     /* a line may break before this item */
    unsigned char space, newline;
    /* right-to-left texts only */
    unsigned char lvl, base;      /* embedding level, the paragraph's */
    unsigned char joined, mark;   /* a letter of a joined script: no tracking; a mark over the letter before it */
    float    x;                   /* pen in its line */
} Item;

static Item *items;
static int n_items, cap_items;
static int items_miss;            /* a character no font has, or not yet (TX_PENDING) */
static int items_rtl;             /* Arabic or Hebrew among them */

static Item *push_item(void)
{
    if (n_items == cap_items) {
        int nc = cap_items ? cap_items * 2 : 256;
        Item *ni = realloc(items, (size_t)nc * sizeof *ni);
        if (!ni) return NULL;
        items = ni;
        cap_items = nc;
    }
    Item *it = &items[n_items++];
    memset(it, 0, sizeof *it);
    return it;
}

/* Scratch for right-to-left texts, as large as items; grown when the first one comes. */
static uint32_t *r_cp, *r_out;
static uint8_t *r_lvl;
static int *r_ord, r_cap;

static int rtl_room(void)
{
    if (r_cap >= n_items) return 1;
    int nc = cap_items;
    free(r_cp);
    r_cap = 0;
    r_cp = malloc((size_t)nc * (sizeof *r_cp + sizeof *r_out + sizeof *r_ord + sizeof *r_lvl));
    if (!r_cp) return 0;
    r_out = r_cp + nc;
    r_ord = (int *)(r_out + nc);
    r_lvl = (uint8_t *)(r_ord + nc);
    r_cap = nc;
    return 1;
}

static uint32_t rtl_cp(const Item *it) { return it->slot == -1 ? 0xFFFCu : it->cp; }

/* Joined forms of the Arabic letters, marks without an advance. A font without a form keeps the plain letter. */
static void shape_items(const TxFont *f)
{
    if (!rtl_room()) { items_rtl = 0; return; }
    for (int k = 0; k < n_items; k++) r_cp[k] = rtl_cp(&items[k]);
    bidi_shape(r_cp, n_items, r_out);
    Item *lig = NULL;                                  /* the glyph the next dropped character went into */
    int lig_ok = 0;
    for (int k = 0; k < n_items; k++) {
        Item *it = &items[k];
        if (it->slot < 0) continue;
        it->joined = (unsigned char)bidi_joins(it->cp);
        it->mark = (unsigned char)bidi_mark(it->cp);
        if (!r_out[k]) {
            if (lig && lig_ok) {
                it->face = NULL;
                it->slot = -2;
                it->adv = it->kern = 0;
            }
        } else if (r_out[k] != it->cp) {
            lig = NULL;
            if (!it->face) continue;                   /* still read: laid out again */
            int slot;
            TxFace *face = fonts_face_for(f, r_out[k], &slot);
            if (slot >= 0) {
                it->cp = r_out[k];
                it->face = face;
                it->slot = slot;
            }
            lig = it;
            lig_ok = slot >= 0;
        }
        if (it->face) it->adv = it->mark ? 0 : fonts_advance(it->face, it->cp) + (it->joined ? 0 : f->tracking);
        if (it->joined || it->mark) it->kern = 0;
    }
}

/* Splits utf8[0..len) into items with advances; keeps the scratch arrays (no allocation per frame once grown). */
static void itemize(const char *s, int len, const TxFont *f)
{
    n_items = items_miss = items_rtl = 0;
    int i = 0;
    TxFace *prev_face = NULL;
    uint32_t prev_cp = 0;
    while (i < len) {
        int start = i, nb = 0, text_default = 0;
        Item *it = push_item();
        if (!it) return;
        it->byte = start;
        int em = emoji_match(s + i, len - i, &nb, &text_default);
        uint32_t c = (unsigned char)s[i] < 0x80 ? (unsigned char)s[i++] : bidi_next(s, len, &i);
        /* an app font has it: text presentation (no U+FE0F). Android's chain has the emoji font before the symbol
           fonts, so a glyph only a system font has (a smiley in Segoe UI Symbol) stays an emoji. */
        if (em >= 0 && text_default && fonts_app_has(f, c)) em = -1;
        /* the arrows of the app's own texts ("< > moves the row") are never pictures, whatever the skin's font has: Nord
           and Retro lack them and showed orange boxes */
        if (em >= 0 && text_default && (c == 0x25C0 || c == 0x25B6)) em = -1;
        it->cp = c;
        if (c >= 0x0590 && bidi_rtl(c)) items_rtl = 1;
        if (em >= 0) {
            float adv, w, h, bx, by;
            emoji_metrics(em, (float)f->px, &adv, &w, &h, &bx, &by);
            it->emoji = em;
            it->slot = -1;
            it->adv = adv + f->tracking;
            i = start + nb;
            prev_face = NULL;
        } else if (c == '\n') {
            it->newline = 1;
            it->slot = -2;
            prev_face = NULL;
        } else if (zero_width(c)) {
            it->slot = -2;
        } else {
            uint32_t g = c == '\t' ? ' ' : c;
            int slot = 0;
            TxFace *face = fonts_face_for(f, g, &slot);
            if (slot < 0) items_miss = 1;
            int new_emoji = emoji_block(c);             /* the atlas does not have it */
            if (slot == TX_PENDING || (slot == TX_NO_GLYPH && new_emoji)) {     /* an empty field, not a box */
                it->adv = (float)f->px * (is_cjk(c) ? 1.0f : 0.5f) + f->tracking;
                prev_face = NULL;
                int k = i;
                uint32_t tone = new_emoji && i < len ? bidi_next(s, len, &k) : 0;
                if (tone >= 0x1F3FB && tone <= 0x1F3FF) i = k;      /* its skin tone goes with it */
            } else {
                it->face = face;
                it->slot = slot == TX_NO_GLYPH ? 0 : slot;
                it->adv = fonts_advance(face, g) + f->tracking;
                if (face == prev_face) it->kern = fonts_kern(face, prev_cp, g);
                it->space = (unsigned char)is_space(c);
                prev_face = face;
                prev_cp = g;
            }
        }
        it->nbytes = i - start;
    }
    /* break opportunities (UAX 14 simplified: spaces, hyphens, CJK, kinsoku) */
    for (int k = 1; k < n_items; k++) {
        Item *a = &items[k - 1], *b = &items[k];
        int brk = 0;
        if (a->space && !b->space) brk = 1;
        else if ((a->cp == '-' || a->cp == 0x2010 || a->cp == 0x2013 || a->cp == 0x2014) && !b->space &&
                 !(b->cp >= '0' && b->cp <= '9')) brk = k > 1 && !items[k - 2].space;
        else if ((is_cjk(a->cp) || is_cjk(b->cp) || a->slot == -1 || b->slot == -1) && !b->space)
            brk = !no_line_start(b->cp) && !no_line_end(a->cp);
        b->brk_before = (unsigned char)brk;
    }
    if (items_rtl) shape_items(f);
}

/* ------------------------------------------------------------------ layout */

static TxLayout lay;              /* scratch, reused */

static TxGlyph *push_glyph(TxLayout *L)
{
    if (L->n == L->cap) {
        int nc = L->cap ? L->cap * 2 : 256;
        TxGlyph *ng = realloc(L->g, (size_t)nc * sizeof *ng);
        if (!ng) return NULL;
        L->g = ng;
        L->cap = nc;
    }
    TxGlyph *g = &L->g[L->n++];
    memset(g, 0, sizeof *g);
    return g;
}

static TxLine *push_line(TxLayout *L)
{
    if (L->lines == L->lcap) {
        int nc = L->lcap ? L->lcap * 2 : 16;
        TxLine *nl = realloc(L->ln, (size_t)nc * sizeof *nl);
        if (!nl) return NULL;
        L->ln = nl;
        L->lcap = nc;
    }
    TxLine *l = &L->ln[L->lines++];
    memset(l, 0, sizeof *l);
    return l;
}

/* Width of items [a, b) on one line, trailing spaces excluded; kerning at a is ignored (line start). */
static float run_width(int a, int b)
{
    float w = 0, end = 0;
    for (int k = a; k < b; k++) {
        if (items[k].newline) break;
        w += (k > a ? items[k].kern : 0) + items[k].adv;
        if (!items[k].space) end = w;
    }
    return end;
}

/* The drawn thing of item it at pen x, if it has one; 0 = no memory */
static int emit(TxLayout *L, const TxFont *f, const Item *it, float pen, float base)
{
    if (it->slot != -1 && (!it->face || it->space)) return 1;
    TxGlyph *g = push_glyph(L);
    if (!g) return 0;
    g->line = L->lines - 1;
    if (it->slot == -1) {
        float adv, w, h, bx, by;
        emoji_metrics(it->emoji, (float)f->px, &adv, &w, &h, &bx, &by);
        g->emoji = it->emoji;
        g->x = pen + f->tracking * 0.5f + bx;
        g->y = base - by;
        g->w = w;
        g->h = h;
        g->cp = it->cp;
    } else {
        g->face = it->face;
        g->cp = it->cp == '\t' ? ' ' : it->cp;
        g->x = pen + (it->joined || it->mark ? 0 : f->tracking * 0.5f);
        g->y = base;
    }
    return 1;
}

/* The ellipsis at pen; returns the pen after it. */
static float emit_ellipsis(TxLayout *L, const TxFont *f, float pen, float base)
{
    int slot;
    TxFace *face = fonts_face_for(f, ELLIPSIS, &slot);
    TxGlyph *g = push_glyph(L);
    if (!g) return pen;
    g->line = L->lines - 1;
    g->face = face;
    g->cp = ELLIPSIS;
    g->x = pen + f->tracking * 0.5f;
    g->y = base;
    return pen + fonts_advance(face, ELLIPSIS) + f->tracking;
}

/* Levels of every paragraph (dir: 0 by its first strong character, 1 left to right, 2 right to left), mirrored
 * brackets; kerning stays between neighbours that run left to right. */
static void level_items(const TxFont *f, int dir)
{
    if (!rtl_room()) { items_rtl = 0; return; }
    for (int k = 0; k < n_items; k++) r_cp[k] = rtl_cp(&items[k]);
    bidi_names(r_cp, n_items);
    for (int p = 0; p < n_items;) {
        int e = p;
        while (e < n_items && !items[e].newline) e++;
        int base = dir ? dir - 1 : bidi_base(r_cp + p, e - p, 0);
        bidi_levels(r_cp + p, e - p, base, r_lvl + p);
        if (e < n_items) r_lvl[e++] = (uint8_t)base;
        for (int k = p; k < e; k++) {
            Item *it = &items[k];
            it->lvl = r_lvl[k];
            it->base = (unsigned char)base;
            if (!(it->lvl & 1)) {
                if (k > p && items[k - 1].lvl != it->lvl) it->kern = 0;
                continue;
            }
            it->kern = 0;
            uint32_t m = it->face ? bidi_mirror(it->cp) : it->cp;
            if (m == it->cp) continue;
            int slot;
            TxFace *face = fonts_face_for(f, m, &slot);
            if (slot < 0) continue;
            it->cp = m;
            it->face = face;
            it->adv = fonts_advance(face, m) + f->tracking;
        }
        p = e;
    }
}

/* place_line for a text with right-to-left characters: the same width, the items in their visual order. Spaces at the
 * end hang on the side the paragraph ends on, a mark sits over the middle of its letter. */
static void place_rtl(TxLayout *L, const TxFont *f, int a, int b, float base, int ell)
{
    TxLine *ln = &L->ln[L->lines - 1];
    int e = a, right = a < n_items && items[a].base;
    while (e < b && !items[e].newline) e++;
    int t = e;
    while (t > a && items[t - 1].space) items[--t].lvl = (unsigned char)right;
    if (right && !ell) e = t;
    float pen = 0, end = 0;
    if (ell && right) pen = emit_ellipsis(L, f, 0, base);
    for (int k = a; k < e; k++) r_lvl[k - a] = items[k].lvl;
    bidi_order(r_lvl, e - a, r_ord);
    for (int v = 0; v < e - a; v++) {
        Item *it = &items[a + r_ord[v]];
        if (r_ord[v]) pen += it->kern;
        it->x = pen;
        pen += it->adv;
        if (!it->space || right) end = pen;
    }
    const Item *letter = NULL;
    for (int k = a; k < e; k++) {
        const Item *it = &items[k];
        float x = it->x;
        if (it->mark && it->face && letter) {
            float l0, l1, m0, m1;
            fonts_ink(letter->face, letter->cp, &l0, &l1);
            fonts_ink(it->face, it->cp, &m0, &m1);
            x = letter->x + (letter->joined ? 0 : f->tracking * 0.5f);
            if (it->cp == 0x05C1) x += l1 - m1;                       /* the dots of shin and sin: right, left */
            else if (it->cp == 0x05C2) x += l0 - m0;
            else x += (l0 + l1 - m0 - m1) * 0.5f;
        } else if (it->face && !it->mark) {
            letter = it->space ? NULL : it;
        }
        if (!emit(L, f, it, x, base)) return;
    }
    if (ell && !right) end = emit_ellipsis(L, f, pen, base);
    ln->w = ell && right ? pen : end;
}

/* Places items [a, b) as one line at baseline `base`; with ell appends U+2026 in its own face. */
static void place_line(TxLayout *L, const TxFont *f, int a, int b, float base, int ell)
{
    TxLine *ln = push_line(L);
    if (!ln) return;
    ln->baseline = base;
    if (items_rtl) { place_rtl(L, f, a, b, base, ell); return; }
    float pen = 0, end = 0;
    for (int k = a; k < b; k++) {
        const Item *it = &items[k];
        if (it->newline) break;
        if (k > a) pen += it->kern;
        if (!emit(L, f, it, pen, base)) return;
        pen += it->adv;
        if (!it->space) end = pen;
    }
    /* StaticLayout keeps the spaces before the cut: the ellipsis follows the pen, not the last glyph */
    if (ell) end = emit_ellipsis(L, f, pen, base);
    ln->w = end;
}

/* The box widths that give the lines of the last layout: lay_lo <= width < lay_hi, both compared with SLACK added to
 * the box. While a width animates (the settings' list makes room for the preview) a text keeps
 * its entry until a line really changes; with the width in the key every frame composed a dozen texts anew, 10 ms on
 * the TV. */
#define SLACK 0.01f
static float lay_lo, lay_hi;
static void fits(float w) { if (w > lay_lo) lay_lo = w; }
static void misses(float w) { if (w < lay_hi) lay_hi = w; }
static float box_width(const TextBox *box) { return (box && box->max_w > 0 ? box->max_w : 1e9f) + SLACK; }

static void layout(const char *s, int len, const TxFont *f, const TextBox *box, const TextStyle *st)
{
    TxLayout *L = &lay;
    L->n = L->lines = 0;
    L->w = L->h = 0;
    L->truncated = 0;
    L->font = f;
    L->underline = st->underline;
    L->strike = st->strike;
    itemize(s, len, f);
    if (st->dir == TDIR_RTL) items_rtl = 1;            /* also brackets and punctuation alone */
    if (items_rtl) level_items(f, st->dir);
    float max_w = box_width(box);
    lay_lo = 0;
    lay_hi = 1e30f;
    int max_lines = box && box->max_lines > 0 ? box->max_lines : 0;
    float nat = f->ascent + f->descent;
    float base_off = f->ascent + (f->line_h - nat) * (nat > 0 ? f->ascent / nat : 0);
    int k = 0;
    do {
        float base = L->lines * f->line_h + base_off;
        int last = max_lines && L->lines == max_lines - 1;
        /* end of this line: greedy fit up to the next forced break */
        int hard = k;
        while (hard < n_items && !items[hard].newline) hard++;
        int end = hard;
        if (!last) {
            float w = 0, seg = 0;                     /* seg: up to the last character before j */
            int brk = -1;
            for (int j = k; j < hard; j++) {
                if (j > k && items[j].brk_before) {
                    if (end < hard) break;            /* the part that did not fit is over: seg is what it needs */
                    brk = j;
                    fits(seg);
                }
                w += (j > k ? items[j].kern : 0) + items[j].adv;
                if (items[j].space || j == k) continue;
                if (end == hard && w > max_w) {
                    if (brk < 0) { end = j; misses(w); break; }       /* a word longer than the line */
                    end = brk;
                }
                if (w > seg) seg = w;
            }
            if (end == brk) misses(seg);
            else fits(seg);
        } else {
            /* the last line: a '\n' after it or too wide: cut to fit with the ellipsis */
            float all = run_width(k, hard);
            if (hard < n_items || all > max_w) {
                if (hard == n_items) misses(all);
                int slot;
                float ell = fonts_advance(fonts_face_for(f, ELLIPSIS, &slot), ELLIPSIS) + f->tracking;
                int cut = k;
                float w = 0;
                for (int j = k; j < hard; j++) {
                    float nw = w + (j > k ? items[j].kern : 0) + items[j].adv;
                    if (nw + ell > max_w) { misses(nw + ell); break; }
                    w = nw;
                    cut = j + 1;
                }
                if (cut > k) fits(w + ell);
                place_line(L, f, k, cut, base, 1);
                L->truncated = 1;
                break;
            }
            fits(all);
        }
        place_line(L, f, k, end, base, 0);
        k = end;
        if (k < n_items && items[k].newline) {
            k++;
            if (k == n_items) {                 /* trailing '\n': an empty last line, like StaticLayout */
                if (max_lines && L->lines >= max_lines) { L->truncated = 1; break; }
                place_line(L, f, k, k, (L->lines) * f->line_h + base_off, 0);
                break;
            }
        } else {
            while (k < n_items && items[k].space) k++;   /* spaces at a soft break hang */
        }
    } while (k < n_items);
    if (!L->lines) push_line(L)->baseline = base_off;
    for (int i = 0; i < L->lines; i++)
        if (L->ln[i].w > L->w) L->w = L->ln[i].w;
    L->h = L->lines * f->line_h;
    /* alignment of each line inside the block (the block itself is placed in the box by text_draw) */
    TextAlign al = box ? box->align : TXT_LEFT;
    if (al != TXT_LEFT) {
        float k = al == TXT_CENTER ? 0.5f : 1.0f;
        for (int i = 0; i < L->lines; i++) L->ln[i].x = (L->w - L->ln[i].w) * k;
        for (int i = 0; i < L->n; i++) L->g[i].x += L->ln[L->g[i].line].x;
    }
}

/* ------------------------------------------------------------------ cache */

typedef struct { int id; float x, y, w, h; } EmojiQuad;

typedef struct Entry {
    uint64_t hash;
    char *s; int len;
    unsigned char key[48];
    SDL_Texture *tex; int ox, oy, tw, th, composed, warm_queued;   /* ox..th in device px of scale rs */
    float rs;                     /* gfx_px_scale the texture was composed at */
    TextMetrics m;
    EmojiQuad *em; int n_em;
    size_t bytes;
    Uint32 used;
    int live;
    int miss; unsigned gen;       /* a character had no font at fonts_gen() gen: laid out again when that changes */
    float lo, hi;                 /* the box widths it holds for (lay_lo, lay_hi) */
} Entry;

#define CAP 4096                  /* open addressing, kept below 3/4 full */
static Entry tab[CAP];
static int n_entries;
static Uint32 use_clock;
static size_t total_bytes;

static int make_key(const TextStyle *st, const TextBox *box, unsigned char key[48])
{
    memset(key, 0, 48);
    int v[11];
    v[0] = (int)lroundf(st->sp * 100);
    v[1] = st->px;
    v[2] = st->weight;
    v[3] = st->family;
    v[4] = (int)lroundf(st->tracking * 100);
    v[5] = (int)lroundf(st->line_h * 100);
    v[6] = st->italic | st->underline << 1 | st->strike << 2 | st->dir << 3;
    v[7] = box ? box->max_lines : 0;
    v[8] = box ? (int)box->align : 0;
    v[9] = (int)theme_font_gen();
    v[10] = fonts_order_key();
    memcpy(key, v, sizeof v);
    return (int)sizeof v;
}

static uint64_t hash_of(const char *s, int len, const unsigned char *key)
{
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < len; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
    for (int i = 0; i < 48; i++) h = (h ^ key[i]) * 1099511628211ULL;
    return h ? h : 1;
}

static void drop(Entry *e)
{
    if (e->tex) gfx_destroy_texture(e->tex, e->bytes);
    total_bytes -= e->bytes;
    free(e->s);
    free(e->em);
    memset(e, 0, sizeof *e);
    n_entries--;
}

/* Gives the texture back (the window scale changed): the metrics stay, the next draw composes again. */
static void uncompose(Entry *e)
{
    if (e->tex) gfx_destroy_texture(e->tex, e->bytes);
    total_bytes -= e->bytes;
    free(e->em);
    e->tex = NULL;
    e->em = NULL;
    e->n_em = 0;
    e->bytes = 0;
    e->composed = 0;
}

/* Removes the entry at slot i and re-inserts the cluster after it (linear probing deletion). */
static void remove_at(int i)
{
    drop(&tab[i]);
    for (int j = (i + 1) & (CAP - 1); tab[j].live; j = (j + 1) & (CAP - 1)) {
        Entry e = tab[j];
        memset(&tab[j], 0, sizeof tab[j]);
        int k = (int)(e.hash & (CAP - 1));
        while (tab[k].live) k = (k + 1) & (CAP - 1);
        tab[k] = e;
    }
}

static void evict_lru(int want_texture)
{
    int best = -1;
    for (int i = 0; i < CAP; i++)
        if (tab[i].live && (!want_texture || tab[i].tex) && (best < 0 || tab[i].used < tab[best].used)) best = i;
    if (best >= 0) remove_at(best);
}

static void metrics_of(const TxLayout *L, const TxFont *f, TextMetrics *m)
{
    m->w = L->w;
    m->h = L->h;
    m->lines = L->lines;
    m->truncated = L->truncated;
    m->ascent = f->ascent;
    m->baseline = L->lines ? L->ln[0].baseline : f->ascent;
}

static Entry *find(const char *s, int len, const TextStyle *st, const TextBox *box, int compose)
{
    unsigned char key[48];
    make_key(st, box, key);
    uint64_t h = hash_of(s, len, key);
    float bw = box_width(box);
    int i = (int)(h & (CAP - 1)), stale = 0;
    for (; tab[i].live; i = (i + 1) & (CAP - 1)) {
        Entry *e = &tab[i];
        if (e->hash == h && e->len == len && e->lo <= bw && bw < e->hi && !memcmp(e->key, key, 48) &&
            !memcmp(e->s, s, (size_t)len)) {
            if (e->miss && e->gen != fonts_gen()) {
                remove_at(i);
                stale = 1;
                break;
            }
            e->used = ++use_clock;
            if (!compose || (e->composed && e->rs == gfx_px_scale())) {
                if (compose) app_perf_mut()->text_cache_hits++;
                return e;
            }
            if (gfx_defer()) return e;      /* no time left: metrics only, or still the old window scale's texture */
            break;
        }
    }
    Entry *e = tab[i].live && !stale ? &tab[i] : NULL;
    TxFont f;
    fonts_resolve(st, &f);
    layout(s, len, &f, box, st);
    if (!e) {
        while (n_entries >= CAP * 3 / 4) evict_lru(0);
        i = (int)(h & (CAP - 1));
        while (tab[i].live) i = (i + 1) & (CAP - 1);
        e = &tab[i];
        e->s = malloc((size_t)len + 1);
        if (!e->s) return NULL;   /* NOLINT(clang-analyzer-core.StackAddressEscape) the next layout() sets it anew */
        memcpy(e->s, s, (size_t)len);
        e->s[len] = 0;
        e->len = len;
        e->hash = h;
        memcpy(e->key, key, 48);
        e->live = 1;
        e->miss = items_miss;
        e->gen = fonts_gen();
        e->lo = lay_lo;
        e->hi = lay_hi;
        n_entries++;
        metrics_of(&lay, &f, &e->m);
    }
    e->used = ++use_clock;
    if (compose && fonts_prepare(&lay, gfx_px_scale()) && !gfx_defer()) {
        if (e->composed) uncompose(e);
        int n_em = 0;
        for (int k = 0; k < lay.n; k++) n_em += lay.g[k].face == NULL;
        if (n_em) {
            e->em = malloc((size_t)n_em * sizeof *e->em);
            if (e->em) {
                for (int k = 0; k < lay.n; k++)
                    if (!lay.g[k].face) {
                        EmojiQuad *q = &e->em[e->n_em++];
                        q->id = lay.g[k].emoji;
                        q->x = lay.g[k].x;
                        q->y = lay.g[k].y;
                        q->w = lay.g[k].w;
                        q->h = lay.g[k].h;
                    }
            }
        }
        size_t bytes = 0;
        e->rs = gfx_px_scale();
        e->tex = fonts_compose(&lay, e->rs, &e->ox, &e->oy, &e->tw, &e->th, &bytes);
        e->bytes = bytes;
        total_bytes += bytes;
        e->composed = 1;
        PerfStats *p = app_perf_mut();
        p->text_renders++;
        p->text_bytes = total_bytes;
    }
    return e;
}

/* ------------------------------------------------------------------ public API */

int text_init(void)
{
    return fonts_init();
}
REGISTER_INIT(text_init, INIT_TEXT);

int text_px(const TextStyle *st)
{
    TxFont f;
    fonts_resolve(st, &f);
    return f.px;
}

float text_line_height(const TextStyle *st)
{
    TxFont f;
    fonts_resolve(st, &f);
    return f.line_h;
}

TextMetrics text_measure(const char *utf8, const TextStyle *st, const TextBox *box)
{
    TextMetrics m;
    memset(&m, 0, sizeof m);
    if (!utf8 || !st) return m;
    ASSERT_MAIN();
    Entry *e = find(utf8, (int)strlen(utf8), st, box, 0);
    return e ? e->m : m;
}

static float block_dx(const TextBox *box, float w)
{
    if (!box || box->max_w <= 0) return 0;
    if (box->align == TXT_CENTER) return (box->max_w - w) * 0.5f;
    if (box->align == TXT_RIGHT) return box->max_w - w;
    return 0;
}

float text_caret_x(const char *utf8, int byte, const TextStyle *st)
{
    if (!utf8 || !st || !*utf8) return 0;
    int len = (int)strlen(utf8);
    byte = byte < 0 ? 0 : byte > len ? len : byte;
    if (!bidi_text_rtl(utf8, len)) {
        static char *pre;
        static int cap;
        if (byte + 1 > cap) {
            char *np = realloc(pre, (size_t)byte + 1);
            if (!np) return 0;
            pre = np;
            cap = byte + 1;
        }
        memcpy(pre, utf8, (size_t)byte);
        pre[byte] = 0;
        return text_measure(pre, st, NULL).w;
    }
    TxFont f;
    fonts_resolve(st, &f);
    layout(utf8, len, &f, NULL, st);
    int k = 0;
    while (k < n_items && items[k].byte + items[k].nbytes <= byte) k++;
    const Item *it = &items[k ? k - 1 : 0];            /* behind the character before it, or before the first one */
    int right = it->lvl & 1;
    if (it->space && it->byte + it->nbytes == len && it->base) return 0;     /* a space at the end hangs on the left */
    return it->x + ((k > 0) != right ? it->adv : 0);
}

/* ---- warm pass (gfx_warm_begin): texts about to scroll in are composed after a frame ----
 * Measured on the C3: a row scrolling in composed 10-21 texts in one frame and missed a vsync. A warm pass lays the
 * text out (metrics, cheap) and queues it; text_trim composes queued texts after the frame for at most WARM_US,
 * and what is left between two passes of the resting loop (app.c), without a frame: it waited for the next one before
 * and then cost that one its time. */
enum { WARM_Q = 48, WARM_US = 2000 };
static struct { char *s; int len; TextStyle st; TextBox box; int has_box; } warmq[WARM_Q];
static int warm_n;

static void warm_queue(Entry *e, const char *s, int len, const TextStyle *st, const TextBox *box)
{
    static int off = -1;               /* SHRUG_WARM=0 switches it off (A/B on the TV) */
    if (off < 0) { const char *v = getenv("SHRUG_WARM"); off = v && *v == '0'; }
    if (off || e->composed || e->warm_queued || warm_n >= WARM_Q) return;
    char *c = malloc((size_t)len + 1);
    if (!c) return;
    memcpy(c, s, (size_t)len);
    c[len] = 0;
    warmq[warm_n].s = c;
    warmq[warm_n].len = len;
    warmq[warm_n].st = *st;
    warmq[warm_n].has_box = box != NULL;
    if (box) warmq[warm_n].box = *box;
    warm_n++;
    e->warm_queued = 1;
}

/* own clock: the text tests link this file without SDL's timer */
static unsigned long long warm_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (unsigned long long)(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ULL + (unsigned long long)ts.tv_nsec / 1000ULL;
#endif
}

static void warm_pump(void)
{
    if (!warm_n) return;
    unsigned long long t0 = warm_us();
    int i = 0;
    /* the first one always, so the queue moves even when a single text costs more than the budget */
    for (; i < warm_n && (i == 0 || warm_us() - t0 < WARM_US); i++) {
        Entry *e = find(warmq[i].s, warmq[i].len, &warmq[i].st, warmq[i].has_box ? &warmq[i].box : NULL, 1);
        if (e) e->warm_queued = 0;
        free(warmq[i].s);
    }
    memmove(warmq, warmq + i, (size_t)(warm_n - i) * sizeof warmq[0]);
    warm_n -= i;
}

TextMetrics text_draw(const char *utf8, const TextStyle *st, const TextBox *box, float x, float y, Argb color)
{
    TextMetrics none;
    memset(&none, 0, sizeof none);
    if (!utf8 || !st) return none;
    ASSERT_MAIN();
    if (!*utf8) return text_measure(utf8, st, box);
    int len = (int)strlen(utf8);
    if (gfx_warming()) {
        Entry *w = find(utf8, len, st, box, 0);
        if (!w) return none;
        warm_queue(w, utf8, len, st, box);
        return w->m;
    }
    Entry *e = find(utf8, len, st, box, 1);
    if (!e) return none;
    if (!e->composed) {                /* left out of this frame (gfx.h gfx_defer): the next one draws it */
        warm_queue(e, utf8, len, st, box);
        return e->m;
    }
    float bx = x + block_dx(box, e->m.w);
    if (e->tex) {
        if (e->rs == 1.0f || e->rs <= 0)
            gfx_tex(e->tex, NULL, rectf(bx + (float)e->ox, y + (float)e->oy, (float)e->tw, (float)e->th), color);
        else
            gfx_tex_px(e->tex, rectf(bx + (float)e->ox / e->rs, y + (float)e->oy / e->rs, (float)e->tw / e->rs,
                                     (float)e->th / e->rs), color);
    }
    for (int i = 0; i < e->n_em; i++) {
        EmojiQuad *q = &e->em[i];
        emoji_draw(q->id, rectf(bx + q->x, y + q->y, q->w, q->h), ARGB_A(color));
    }
    gfx_drawlog_note("text", rectf(bx, y, e->m.w, e->m.h), color, utf8);
    return e->m;
}

unsigned text_gen(void) { return fonts_gen(); }

int text_family_available(int family)
{
    return fonts_family_available(family);
}

static size_t text_budget = BUDGET_TEXT, glyph_budget = BUDGET_GLYPH;

static void to_budget(void)
{
    /* textures and glyphs at the window scale take scale^2 the bytes: the budgets grow with it (Windows only) */
    float s = gfx_px_scale();
    double grow = s > 1.0f ? (double)s * s : 1.0;
    size_t budget = (size_t)((double)text_budget * grow);
    while (total_bytes > budget && n_entries) {
        size_t before = total_bytes;
        evict_lru(1);
        if (total_bytes == before) break;
    }
    app_perf_mut()->text_bytes = total_bytes;
    fonts_trim_to((size_t)((double)glyph_budget * grow));
    emoji_trim();
}

void text_trim(void)
{
    warm_pump();
    to_budget();
}

int text_warm_waiting(void) { return warm_n > 0; }

void text_set_budget(size_t texts, size_t glyphs)
{
    ASSERT_MAIN();
    text_budget = texts;
    glyph_budget = glyphs;
    to_budget();
}

void text_cache_clear(void)
{
    for (int i = 0; i < warm_n; i++) free(warmq[i].s);
    warm_n = 0;
    for (int i = 0; i < CAP; i++)
        if (tab[i].live) drop(&tab[i]);
    n_entries = 0;
    total_bytes = 0;
    app_perf_mut()->text_bytes = 0;
    fonts_clear();
}

void text_cache_stats(int *entries, size_t *bytes)
{
    if (entries) *entries = n_entries;
    if (bytes) *bytes = total_bytes;
}

/* ------------------------------------------------------------------ rich text for the chat layout */

int text_runs(const char *utf8, int len, const TextStyle *st, TextRun *out, int max)
{
    if (!utf8 || !st || max <= 0) return 0;
    if (len < 0) len = (int)strlen(utf8);
    TxFont f;
    fonts_resolve(st, &f);
    itemize(utf8, len, &f);
    int n = 0;
    for (int k = 0; k < n_items; k++) {
        Item *it = &items[k];
        if (it->slot == -2 && n) {           /* zero width and '\n' join the run before */
            out[n - 1].len += it->nbytes;
            continue;
        }
        int slot = it->slot == -2 ? 0 : it->slot;
        if (n && out[n - 1].font_slot == slot && slot != -1) {
            out[n - 1].len += it->nbytes;
            out[n - 1].w += it->kern + it->adv;
            continue;
        }
        if (n == max) break;
        out[n].s = utf8 + it->byte;
        out[n].len = it->nbytes;
        out[n].font_slot = slot;
        out[n].w = it->adv;
        n++;
    }
    return n;
}

int text_fit(const char *utf8, int len, const TextStyle *st, float max_w, int break_at_space)
{
    if (!utf8 || !st) return 0;
    if (len < 0) len = (int)strlen(utf8);
    TxFont f;
    fonts_resolve(st, &f);
    itemize(utf8, len, &f);
    float w = 0;
    int fit = 0, last_space = -1;
    for (int k = 0; k < n_items; k++) {
        Item *it = &items[k];
        float nw = w + (k ? it->kern : 0) + it->adv;
        if (nw > max_w + 0.01f && !it->space) break;
        if (it->space) last_space = it->byte;
        w = nw;
        fit = it->byte + it->nbytes;
    }
    if (fit < len && break_at_space && last_space > 0) return last_space;
    return fit;
}

float text_space_width(const TextStyle *st)
{
    TxFont f;
    fonts_resolve(st, &f);
    int slot;
    return fonts_advance(fonts_face_for(&f, ' ', &slot), ' ') + f.tracking;
}

#endif /* TEXT_PRIVATE_ONLY */
