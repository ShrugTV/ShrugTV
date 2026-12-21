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
 *  - emoji (Noto Color Emoji, emoji.c) are clusters with their own advance, drawn untinted over the white texture.
 * The white texture is keyed on (string, style, box, theme_font_gen(), fallback order), so colours and skins never
 * re-render text and a language change does (CJK glyph forms follow the UI language). The texture is composed at the
 * window scale (gfx_px_scale, Windows only); an entry composed at another scale composes again.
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
 * glyph, the primary draws its .notdef box (tofu) and *slot = TX_NO_GLYPH. */
#define TX_NO_GLYPH (-3)
TxFace *fonts_face_for(const TxFont *f, uint32_t cp, int *slot);
int     fonts_slot_bundled(int slot);   /* the slot of the last fonts_face_for call is an app font, not a system one */
float   fonts_advance(TxFace *face, uint32_t cp);           /* px, unhinted when the face has a metrics file */
float   fonts_kern(TxFace *face, uint32_t left, uint32_t right);   /* px */
int     fonts_has_glyph(uint32_t cp);                        /* any font of the default chain */
int     fonts_family_available(int family);
/* Changes whenever the fallback order changes (the UI language orders the CJK faces): part of the text cache key, so
 * a language change composes CJK text again in the glyph forms of the new language. */
int     fonts_order_key(void);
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
int   emoji_count(void);

#endif /* SHRUG_TEXT_PRIVATE */

#ifndef TEXT_PRIVATE_ONLY

#include "app.h"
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

/* ------------------------------------------------------------------ UTF-8 */

static uint32_t next_cp(const char *s, int len, int *i)
{
    const unsigned char *u = (const unsigned char *)s;
    int k = *i;
    uint32_t c = u[k];
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!n || k + n > len) { *i = k + 1; return 0xFFFD; }
    if (n == 1) { *i = k + 1; return c; }
    c &= 0x7Fu >> n;
    for (int j = 1; j < n; j++) {
        if ((u[k + j] & 0xC0) != 0x80) { *i = k + 1; return 0xFFFD; }
        c = (c << 6) | (u[k + j] & 0x3F);
    }
    *i = k + n;
    return c;
}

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

/* Zero-width characters: no advance, nothing drawn (stray variation selectors, ZWJ/ZWNJ, ZWSP, soft hyphen). */
static int zero_width(uint32_t c)
{
    return c == 0x200B || c == 0x200C || c == 0x200D || c == 0x2060 || c == 0xFEFF || c == 0xAD ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0000 && c <= 0xE007F) || c == '\r';
}

/* ------------------------------------------------------------------ items: glyphs and emoji clusters */

typedef struct {
    int      byte, nbytes;
    uint32_t cp;                  /* first code point */
    TxFace  *face;                /* NULL for an emoji or a zero-width character */
    int      slot;                /* fonts_face_for slot, -1 emoji, -2 zero width */
    int      emoji;
    float    adv;                 /* advance incl. tracking */
    float    kern;                /* kerning against the previous item of the same face (applied before it) */
    int      brk_before;          /* a line may break before this item */
    int      space, newline;
} Item;

static Item *items;
static int n_items, cap_items;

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

/* Splits utf8[0..len) into items with advances; keeps the scratch arrays (no allocation per frame once grown). */
static void itemize(const char *s, int len, const TxFont *f)
{
    n_items = 0;
    int i = 0;
    TxFace *prev_face = NULL;
    uint32_t prev_cp = 0;
    while (i < len) {
        int start = i, nb = 0, text_default = 0;
        Item *it = push_item();
        if (!it) return;
        it->byte = start;
        int em = emoji_match(s + i, len - i, &nb, &text_default);
        uint32_t c = next_cp(s, len, &i);
        int slot = 0;
        TxFace *face = NULL;
        if (em >= 0 && text_default) {
            face = fonts_face_for(f, c, &slot);
            /* an app font has it: text presentation (no U+FE0F). Android's chain has the emoji font before the
               symbol fonts, so a glyph only a system font has (a heart in Segoe UI Symbol) stays an emoji. */
            if (slot != TX_NO_GLYPH && fonts_slot_bundled(slot)) em = -1;
            else face = NULL;
        }
        it->cp = c;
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
            if (!face) face = fonts_face_for(f, g, &slot);
            it->face = face;
            it->slot = slot == TX_NO_GLYPH ? 0 : slot;
            it->adv = fonts_advance(face, g) + f->tracking;
            if (face == prev_face) it->kern = fonts_kern(face, prev_cp, g);
            it->space = is_space(c);
            prev_face = face;
            prev_cp = g;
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
        b->brk_before = brk;
    }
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

/* Places items [a, b) as one line at baseline `base`; with ell appends U+2026 in its own face. */
static void place_line(TxLayout *L, const TxFont *f, int a, int b, float base, int ell)
{
    TxLine *ln = push_line(L);
    if (!ln) return;
    int line = L->lines - 1;
    ln->baseline = base;
    float pen = 0, end = 0;
    for (int k = a; k < b; k++) {
        Item *it = &items[k];
        if (it->newline) break;
        if (k > a) pen += it->kern;
        if (it->slot == -1) {
            float adv, w, h, bx, by;
            emoji_metrics(it->emoji, (float)f->px, &adv, &w, &h, &bx, &by);
            TxGlyph *g = push_glyph(L);
            if (!g) return;
            g->line = line;
            g->emoji = it->emoji;
            g->x = pen + f->tracking * 0.5f + bx;
            g->y = base - by;
            g->w = w;
            g->h = h;
            g->cp = it->cp;
        } else if (it->face && !it->space) {
            TxGlyph *g = push_glyph(L);
            if (!g) return;
            g->line = line;
            g->face = it->face;
            g->cp = it->cp == '\t' ? ' ' : it->cp;
            g->x = pen + f->tracking * 0.5f;
            g->y = base;
        }
        pen += it->adv;
        if (!it->space) end = pen;
    }
    if (ell) {
        /* StaticLayout keeps the spaces before the cut: the ellipsis follows the pen, not the last glyph */
        int slot;
        TxFace *face = fonts_face_for(f, ELLIPSIS, &slot);
        TxGlyph *g = push_glyph(L);
        if (!g) return;
        g->line = line;
        g->face = face;
        g->cp = ELLIPSIS;
        g->x = pen + f->tracking * 0.5f;
        g->y = base;
        end = pen + fonts_advance(face, ELLIPSIS) + f->tracking;
    }
    ln->w = end;
}

static void layout(const char *s, int len, const TxFont *f, const TextBox *box, int underline, int strike)
{
    TxLayout *L = &lay;
    L->n = L->lines = 0;
    L->w = L->h = 0;
    L->truncated = 0;
    L->font = f;
    L->underline = underline;
    L->strike = strike;
    itemize(s, len, f);
    float max_w = box && box->max_w > 0 ? box->max_w : 0;
    int max_lines = box && box->max_lines > 0 ? box->max_lines : 0;
    if (!max_w && !max_lines) max_lines = 0;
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
        if (max_w > 0 && !last) {
            float w = 0;
            int brk = -1;
            for (int j = k; j < hard; j++) {
                if (j > k && items[j].brk_before) brk = j;
                float nw = w + (j > k ? items[j].kern : 0) + items[j].adv;
                if (nw > max_w + 0.01f && !items[j].space && j > k) {
                    end = brk > k ? brk : j;
                    break;
                }
                w = nw;
            }
        }
        int more = end < n_items;    /* text after this line (incl. a pending '\n') */
        if (last && more && (end < hard || hard < n_items)) {
            /* the rest of the text on one line, cut to fit with the ellipsis */
            int slot;
            float ell = fonts_advance(fonts_face_for(f, ELLIPSIS, &slot), ELLIPSIS) + f->tracking;
            float avail = (max_w > 0 ? max_w : 1e9f) - ell;
            int cut = k;
            float w = 0;
            for (int j = k; j < hard; j++) {
                float nw = w + (j > k ? items[j].kern : 0) + items[j].adv;
                if (nw > avail + 0.01f) break;
                w = nw;
                cut = j + 1;
            }
            place_line(L, f, k, cut, base, 1);
            L->truncated = 1;
            break;
        }
        if (last && max_w > 0 && run_width(k, hard) > max_w + 0.01f) {
            /* last line, nothing after it, but too wide: ellipsize too */
            int slot;
            float ell = fonts_advance(fonts_face_for(f, ELLIPSIS, &slot), ELLIPSIS) + f->tracking;
            int cut = k;
            float w = 0;
            for (int j = k; j < hard; j++) {
                float nw = w + (j > k ? items[j].kern : 0) + items[j].adv;
                if (nw > max_w - ell + 0.01f) break;
                w = nw;
                cut = j + 1;
            }
            place_line(L, f, k, cut, base, 1);
            L->truncated = 1;
            break;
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
} Entry;

#define CAP 4096                  /* open addressing, kept below 3/4 full */
static Entry tab[CAP];
static int n_entries;
static Uint32 use_clock;
static size_t total_bytes;

static int make_key(const TextStyle *st, const TextBox *box, unsigned char key[48])
{
    memset(key, 0, 48);
    int v[12];
    v[0] = (int)lroundf(st->sp * 100);
    v[1] = st->px;
    v[2] = st->weight;
    v[3] = st->family;
    v[4] = (int)lroundf(st->tracking * 100);
    v[5] = (int)lroundf(st->line_h * 100);
    v[6] = st->italic | st->underline << 1 | st->strike << 2;
    v[7] = box ? (int)lroundf(box->max_w * 100) : 0;
    v[8] = box ? box->max_lines : 0;
    v[9] = box ? (int)box->align : 0;
    v[10] = (int)theme_font_gen();
    v[11] = fonts_order_key();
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
    int i = (int)(h & (CAP - 1));
    for (; tab[i].live; i = (i + 1) & (CAP - 1)) {
        Entry *e = &tab[i];
        if (e->hash == h && e->len == len && !memcmp(e->key, key, 48) && !memcmp(e->s, s, (size_t)len)) {
            e->used = ++use_clock;
            if (compose && e->composed && e->rs != gfx_px_scale()) uncompose(e);
            if (!compose || e->composed) {
                if (compose) app_perf_mut()->text_cache_hits++;
                return e;
            }
            break;
        }
    }
    Entry *e = tab[i].live ? &tab[i] : NULL;
    TxFont f;
    fonts_resolve(st, &f);
    layout(s, len, &f, box, st->underline, st->strike);
    if (!e) {
        while (n_entries >= CAP * 3 / 4) evict_lru(0);
        i = (int)(h & (CAP - 1));
        while (tab[i].live) i = (i + 1) & (CAP - 1);
        e = &tab[i];
        e->s = malloc((size_t)len + 1);
        if (!e->s) return NULL;
        memcpy(e->s, s, (size_t)len);
        e->s[len] = 0;
        e->len = len;
        e->hash = h;
        memcpy(e->key, key, 48);
        e->live = 1;
        n_entries++;
        metrics_of(&lay, &f, &e->m);
    }
    e->used = ++use_clock;
    if (compose) {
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

/* ---- warm pass (gfx_warm_begin): texts about to scroll in are composed after a frame ----
 * Measured on the C3: a row scrolling in composed 10-21 texts in one frame and missed a vsync. A warm pass lays the
 * text out (metrics, cheap) and queues it; text_trim composes queued texts after the frame for at most WARM_US. */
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

/* ---- frame budget ----
 * A page change composed every new text in its first frame: clips 87-235 ms (57 texts), settings 62-76 ms, channel
 * 44 ms on the C3. Once the texts composed inside one frame took FRAME_US, a text without a texture is laid out
 * (its metrics are returned, so the layout does not move), put into the warm queue and left out of this frame;
 * text_trim asks for the next frame, which draws it (the warm pass composed it, or the next frame's budget does).
 * Never inside a render target: a cached layer is drawn once and would keep the gap. SHRUG_TEXT_BUDGET=0 switches it
 * off (A/B on the TV). */
enum { FRAME_US = 8000 };
static unsigned long long frame_us;     /* composing inside draw passes since the last text_trim */
static int frame_deferred;              /* texts left out of this frame */

static int budget_spent(void)
{
    static int off = -1;
    if (off < 0) { const char *v = getenv("SHRUG_TEXT_BUDGET"); off = v && *v == '0'; }
    if (off || frame_us < FRAME_US) return 0;
    SDL_Renderer *r = gfx_renderer();
    return !r || !SDL_GetRenderTarget(r);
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
    Entry *e = NULL;
    if (budget_spent() || gfx_deferring()) {
        Entry *w = find(utf8, len, st, box, 0);
        if (!w) return none;
        if (!w->composed) {
            warm_queue(w, utf8, len, st, box);
            frame_deferred++;
            return w->m;
        }
        if (w->rs != gfx_px_scale()) {   /* composed at the old window scale: drawn scaled now, again next frame */
            e = w;
            frame_deferred++;
        }
    }
    if (!e) {
        Uint64 renders = app_perf_mut()->text_renders;
        unsigned long long t0 = warm_us();
        e = find(utf8, len, st, box, 1);
        if (app_perf_mut()->text_renders != renders) frame_us += warm_us() - t0;
        if (!e) return none;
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

int text_has_glyph(uint32_t cp)
{
    int nb, td;
    char buf[4];
    int n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    uint32_t c = cp;
    for (int i = n - 1; i > 0; i--) { buf[i] = (char)(0x80 | (c & 0x3F)); c >>= 6; }
    buf[0] = (char)(n == 1 ? c : (n == 2 ? 0xC0 : n == 3 ? 0xE0 : 0xF0) | c);
    if (fonts_has_glyph(cp)) return 1;
    return emoji_match(buf, n, &nb, &td) >= 0 && nb == n;
}

int text_family_available(int family)
{
    return fonts_family_available(family);
}

void text_trim(void)
{
    warm_pump();
    if (frame_deferred) app_dirty();    /* the texts left out of this frame come in the next one */
    frame_us = 0;
    frame_deferred = 0;
    /* textures and glyphs at the window scale take scale^2 the bytes: the budgets grow with it (Windows only) */
    float s = gfx_px_scale();
    double grow = s > 1.0f ? (double)s * s : 1.0;
    size_t budget = (size_t)(BUDGET_TEXT * grow);
    while (total_bytes > budget && n_entries) {
        size_t before = total_bytes;
        evict_lru(1);
        if (total_bytes == before) break;
    }
    app_perf_mut()->text_bytes = total_bytes;
    fonts_trim_to((size_t)(BUDGET_GLYPH * grow));
    emoji_trim();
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

void text_draw_run(const TextRun *r, const TextStyle *st, float x, float y, Argb color)
{
    static char *buf;
    static int cap;
    if (!r || r->len <= 0) return;
    if (r->len + 1 > cap) {
        char *nb = realloc(buf, (size_t)r->len + 1);
        if (!nb) return;
        buf = nb;
        cap = r->len + 1;
    }
    memcpy(buf, r->s, (size_t)r->len);
    buf[r->len] = 0;
    text_draw(buf, st, NULL, x, y, color);
}

float text_space_width(const TextStyle *st)
{
    TxFont f;
    fonts_resolve(st, &f);
    int slot;
    return fonts_advance(fonts_face_for(&f, ' ', &slot), ' ') + f.tracking;
}

#endif /* TEXT_PRIVATE_ONLY */
