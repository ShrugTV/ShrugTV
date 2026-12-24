/*
 * A chat row with Arabic or Hebrew in it: puts the pieces of every line that cl_layout made into
 * their visual order, with pictures and highlighted words between them. Pure like chatlayout.c.
 *
 *  - A row is one or more sections, one after the other from the left: time, badges and "name: " run left to right, the
 *    message (an "isolate" of the caller) takes the direction of its first letter behind the @names. So the name
 *    stays on the left, and an Arabic sentence has its full stop at its own end.
 *  - A piece ends where the direction changes, words of one direction and style join into one piece again: a line costs
 *    one text per direction change. Each carries its direction (ClPiece.dir) for the drawing.
 *  - Lines without such characters keep their pieces. The rows call this only when bidi_text_rtl finds one.
 */
#define CHATLAYOUT_DECLS_ONLY
#include "chatlayout.c"

int cl_bidi(const ClAtom *a, int n, const char *text, const short (*iso)[2], int n_iso, const ClMeasure *m,
            ClPiece *pieces, int np, int max_pieces);

#ifndef CHATBIDI_DECLS_ONLY
#include "bidi.h"

#include <string.h>

enum { CB_ATOMS = 640, CB_CHARS = 3072, CB_PIECES = 720 };

static uint32_t cp[CB_CHARS];
static uint8_t lvl[CB_CHARS];
static short first[CB_ATOMS + 1], sect[CB_ATOMS];        /* an atom's first character; its section */
static uint8_t sect_base[CB_ATOMS];
static ClPiece out[CB_PIECES];
static struct { uint8_t lvl; float x, w, tail; } seg[CB_PIECES];     /* of out[]: tail = the spaces at its end */
static uint8_t seg_lvl[CB_PIECES];
static int order[CB_PIECES];

static int is_text(const ClAtom *t) { return t->kind == CL_TEXT || t->kind == CL_SPACE; }

/* Characters, sections and levels; 0 = more than fits here */
static int levels(const ClAtom *a, int n, const char *text, const short (*iso)[2], int n_iso)
{
    int c = 0, s = -1;
    if (n > CB_ATOMS) return 0;
    for (int i = 0; i < n; i++) {
        int in = 0, cut = i == 0 || a[i - 1].kind == CL_BREAK;
        for (int k = 0; k < n_iso; k++) {
            if (i == iso[k][0] || i == iso[k][1]) cut = 1;
            if (i >= iso[k][0] && i < iso[k][1]) in = 1;
        }
        if (cut) sect_base[++s] = (uint8_t)in;
        sect[i] = (short)s;
        first[i] = (short)c;
        if (is_text(&a[i])) {
            for (int b = 0; b < a[i].len;) {
                if (c == CB_CHARS) return 0;
                cp[c++] = bidi_next(text + a[i].off, a[i].len, &b);
            }
        } else if (a[i].kind == CL_IMAGE && a[i].over < 0) {
            if (c == CB_CHARS) return 0;
            cp[c++] = 0xFFFC;
        }
    }
    first[n] = (short)c;
    bidi_names(cp, c);
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && sect[j] == sect[i]) j++;
        int from = first[i], k = first[j] - from;
        uint8_t *base = &sect_base[sect[i]];
        int rtl = 0;
        if (*base) {
            int w = i;                                 /* the names it is addressed to do not decide (a reply) */
            while (w < j && (a[w].kind == CL_SPACE || (a[w].kind == CL_TEXT && text[a[w].off] == '@'))) w++;
            rtl = bidi_base(cp + first[w], first[j] - first[w], -1);
            if (rtl < 0) rtl = bidi_base(cp + from, k, 0);
        }
        *base = (uint8_t)rtl;
        bidi_levels(cp + from, k, *base, lvl + from);
        i = j;
    }
    return 1;
}

/* Index of the character at byte off of the row's text, which lies in atom t */
static int char_at(const ClAtom *t, int atom, const char *text, int off)
{
    int c = first[atom];
    for (int b = 0; b < off - t->off; c++) bidi_next(text + t->off, t->len, &b);
    return c;
}

int cl_bidi(const ClAtom *a, int n, const char *text, const short (*iso)[2], int n_iso, const ClMeasure *m,
            ClPiece *pieces, int np, int max_pieces)
{
    int no = 0, cap = max_pieces < CB_PIECES ? max_pieces : CB_PIECES;
    if (!levels(a, n, text, iso, n_iso)) return np;
    for (int p = 0; p < np;) {
        const ClAtom *t = &a[pieces[p].atom];
        if (t->kind == CL_IMAGE && t->over >= 0) { p++; continue; }       /* laid over its picture below */
        /* the pieces of one section on one line */
        int line = pieces[p].line, sc = sect[pieces[p].atom], e = p, from = no;
        while (e < np && pieces[e].line == line && sect[pieces[e].atom] == sc) e++;
        int last = e == np || pieces[e].line != line, stop = e, plain = !sect_base[sc];
        while (last && stop > p && a[pieces[stop - 1].atom].kind == CL_SPACE) stop--;     /* they hang, unseen */
        for (int q = p; q < stop && plain; q++) {
            t = &a[pieces[q].atom];
            if (t->kind == CL_IMAGE) continue;
            int c = char_at(t, pieces[q].atom, text, pieces[q].off);
            for (int b = 0; b < pieces[q].len; c++) {
                bidi_next(text + pieces[q].off, pieces[q].len, &b);
                if (lvl[c]) plain = 0;
            }
        }
        if (plain) stop = e;
        for (int q = p; q < stop; q++) {
            ClPiece piece = pieces[q];
            t = &a[piece.atom];
            if (t->kind == CL_IMAGE && t->over >= 0) continue;
            if (plain || t->kind == CL_IMAGE) {
                if (no == cap) return np;
                seg[no].lvl = plain ? 0 : lvl[first[piece.atom]];
                seg[no].w = piece.w;
                seg[no].tail = 0;
                out[no++] = piece;
                continue;
            }
            int c = char_at(t, piece.atom, text, piece.off);
            for (int b = 0; b < piece.len;) {
                int b0 = b, l = lvl[c];
                while (b < piece.len && lvl[c] == l) { bidi_next(text + piece.off, piece.len, &b); c++; }
                float w = b - b0 == piece.len ? piece.w : m->measure(m->ud, t->style, text + piece.off + b0, b - b0);
                ClPiece *o = no > from ? &out[no - 1] : NULL;
                if (!o || !o->dir || seg[no - 1].lvl != l || a[o->atom].style != t->style ||
                    o->off + o->len != piece.off + b0) {
                    if (no == cap) return np;
                    o = &out[no];
                    *o = piece;
                    o->off = piece.off + b0;
                    o->len = 0;
                    o->dir = (unsigned char)(1 + (l & 1));                /* TDIR_LTR, TDIR_RTL */
                    seg[no].lvl = (uint8_t)l;
                    seg[no].w = seg[no].tail = 0;
                    no++;
                }
                o->len += b - b0;
                seg[no - 1].w += w;
                seg[no - 1].tail = t->kind == CL_SPACE ? seg[no - 1].tail + w : 0;
            }
        }
        if (!plain) {
            float x = pieces[p].x;
            for (int k = from; k < no; k++) seg_lvl[k - from] = seg[k].lvl;
            bidi_order(seg_lvl, no - from, order);
            for (int v = 0; v < no - from; v++) {
                int k = from + order[v];
                ClPiece *o = &out[k];
                o->x = x;
                o->w = seg[k].w;
                x += seg[k].w;
                if (seg[k].tail > 0) {                                    /* right to left they are on its left */
                    if (o->dir == 2) o->x += seg[k].tail;
                    o->w -= seg[k].tail;
                    while (o->len > 0 && text[o->off + o->len - 1] == ' ') o->len--;
                }
            }
        }
        p = e;
    }
    /* zero-width emotes: over their picture, wherever it is now */
    for (int p = 0; p < np; p++) {
        const ClAtom *t = &a[pieces[p].atom];
        if (t->kind != CL_IMAGE || t->over < 0) continue;
        if (no == cap) return np;
        out[no] = pieces[p];
        for (int q = 0; q < no; q++)
            if (out[q].atom == t->over) out[no].x = out[q].x + (out[q].w - t->w) / 2;
        no++;
    }
    memcpy(pieces, out, (size_t)no * sizeof *out);
    return no;
}

#endif
