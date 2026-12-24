/*
 * Right-to-left text without a shaping library (bidi.h).
 *  - Order: the Unicode bidirectional algorithm (UAX 9) with one embedding level per paragraph: weak types W1 to W7,
 *    bracket pairs N0, neutrals N1/N2, levels I1/I2, order L2, mirrored characters L4. Embedding and isolate characters
 *    are ignored (chat text hardly has any).
 *  - Arabic: every letter becomes one of its up to four presentation forms, lam + alef the ligature. The Arabic fonts of
 *    Windows (Arial, Segoe UI) and Android (Noto Naskh Arabic) have all of them; letters without such forms (a few of
 *    Kurdish and Sindhi) stay as they are and unjoined.
 */
#include "bidi.h"

#include <string.h>

uint32_t bidi_next(const char *s, int len, int *i)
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

/* ------------------------------------------------------------------ character classes */

int bidi_rtl(uint32_t c)
{
    if (c < 0x0590) return 0;
    return c <= 0x08FF || c == 0x200F || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC) ||
           (c >= 0x10800 && c <= 0x10FFF) || (c >= 0x1E800 && c <= 0x1EFFF);
}

int bidi_text_rtl(const char *s, int len)
{
    for (int i = 0; i < len;) {
        if ((unsigned char)s[i] < 0xD6) { i++; continue; }      /* below U+0580 or the middle of a character */
        if (bidi_rtl(bidi_next(s, len, &i))) return 1;
    }
    return 0;
}

int bidi_mark(uint32_t c)
{
    if (c < 0x0591 || c > 0xFC63) return 0;
    return c <= 0x05BD || c == 0x05BF || c == 0x05C1 || c == 0x05C2 || c == 0x05C4 || c == 0x05C5 || c == 0x05C7 ||
           (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) || c == 0x0670 ||
           (c >= 0x06D6 && c <= 0x06ED && c != 0x06DD && c != 0x06DE && c != 0x06E5 && c != 0x06E6 && c != 0x06E9) ||
           c == 0x0711 || (c >= 0x0730 && c <= 0x074A) || (c >= 0x07A6 && c <= 0x07B0) ||
           (c >= 0x08CA && c <= 0x08FF && c != 0x08E2) || c == 0xFB1E || c >= 0xFC5E;
}

int bidi_control(uint32_t c)
{
    return c == 0x061C || c == 0x200E || c == 0x200F || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

enum { T_L, T_R, T_AL, T_EN, T_AN, T_ES, T_ET, T_CS, T_ON, T_NSM };

static int type_of(uint32_t c)
{
    if (c < 0x80) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return T_L;
        if (c >= '0' && c <= '9') return T_EN;
        if (c == '+' || c == '-') return T_ES;
        if (c == '#' || c == '$' || c == '%') return T_ET;
        if (c == ',' || c == '.' || c == '/' || c == ':') return T_CS;
        return T_ON;
    }
    if (c < 0x0590) {
        if (c == 0xB2 || c == 0xB3 || c == 0xB9) return T_EN;
        if ((c >= 0xA2 && c <= 0xA5) || c == 0xB0 || c == 0xB1) return T_ET;
        if (c == 0xA0) return T_CS;
        if (c >= 0x0300 && c <= 0x036F) return T_NSM;
        return c < 0xC0 ? (c == 0xAA || c == 0xB5 || c == 0xBA ? T_L : T_ON) : c == 0xD7 || c == 0xF7 ? T_ON : T_L;
    }
    if (bidi_rtl(c)) {
        if (c >= 0xFC5E && c <= 0xFC63) return T_AL;
        if (bidi_mark(c)) return T_NSM;
        if (c == 0x200F) return T_R;
        if (c >= 0x06F0 && c <= 0x06F9) return T_EN;
        if (c <= 0x0605 && c >= 0x0600) return T_AN;
        if ((c >= 0x0660 && c <= 0x0669) || c == 0x066B || c == 0x066C || c == 0x06DD || c == 0x08E2) return T_AN;
        if (c == 0x066A || c == 0x0609 || c == 0x060A) return T_ET;
        if (c == 0x060C) return T_CS;
        if (c == 0x0606 || c == 0x0607 || c == 0x060E || c == 0x060F || c == 0x06DE || c == 0x06E9 || c == 0xFD3E ||
            c == 0xFD3F) return T_ON;
        return (c >= 0x0600 && c <= 0x07BF) || (c >= 0x0860 && c <= 0x08FF) || (c >= 0xFB50 && c <= 0xFEFC) ? T_AL : T_R;
    }
    if (c == 0x200E) return T_L;
    if ((c >= 0x200B && c <= 0x200D) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF ||
        (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xFE20 && c <= 0xFE2F)) return T_NSM;
    if (c == 0x2070 || (c >= 0x2074 && c <= 0x2079) || (c >= 0x2080 && c <= 0x2089) || (c >= 0xFF10 && c <= 0xFF19))
        return T_EN;
    if (c == 0x2212 || c == 0xFF0B || c == 0xFF0D) return T_ES;
    if ((c >= 0x2030 && c <= 0x2034) || (c >= 0x20A0 && c <= 0x20CF) || c == 0x2213 || (c >= 0xFF03 && c <= 0xFF05))
        return T_ET;
    if (c == 0x202F || c == 0x2044 || c == 0xFF0C || c == 0xFF0E || c == 0xFF0F || c == 0xFF1A) return T_CS;
    if ((c >= 0x2000 && c <= 0x205F) || (c >= 0x2190 && c <= 0x2BFF && !(c >= 0x2336 && c <= 0x237A)) ||
        (c >= 0x3000 && c <= 0x3004) || (c >= 0x3008 && c <= 0x3020) || c == 0x30FB || c == 0x2116 || c == 0x2122 ||
        (c >= 0xFF01 && c <= 0xFF20) || (c >= 0xFF3B && c <= 0xFF40) || (c >= 0xFF5B && c <= 0xFF65) ||
        (c >= 0xFFE0 && c <= 0xFFFD) || (c >= 0x1F000 && c <= 0x1FAFF)) return T_ON;
    return T_L;
}

static const uint16_t MIRROR[][2] = { { '(', ')' }, { '[', ']' }, { '{', '}' }, { '<', '>' }, { 0xAB, 0xBB },
    { 0x2039, 0x203A }, { 0x2264, 0x2265 }, { 0x3008, 0x3009 }, { 0x300A, 0x300B }, { 0x300C, 0x300D },
    { 0x300E, 0x300F }, { 0x3010, 0x3011 } };
#define N_MIRROR ((int)(sizeof MIRROR / sizeof MIRROR[0]))

uint32_t bidi_mirror(uint32_t cp)
{
    for (int i = 0; i < N_MIRROR; i++) {
        if (MIRROR[i][0] == cp) return MIRROR[i][1];
        if (MIRROR[i][1] == cp) return MIRROR[i][0];
    }
    return cp;
}

/* ------------------------------------------------------------------ levels and order */

int bidi_base(const uint32_t *cp, int n, int none)
{
    for (int i = 0; i < n; i++) {
        int t = type_of(cp[i]);
        if (t == T_L) return 0;
        if (t == T_R || t == T_AL) return 1;
    }
    return none;
}

void bidi_names(uint32_t *cp, int n)
{
    for (int i = 0; i + 1 < n; i++)
        if ((cp[i] == '@' || cp[i] == '#') && type_of(cp[i + 1]) == T_L) cp[i] = 0x200E;
}

/* the direction a resolved character counts as next to a neutral: numbers as right to left */
static int side(int t) { return t == T_L ? T_L : T_R; }
static int strong(int t) { return t == T_L || t == T_R || t == T_EN || t == T_AN; }

/* N0: a pair of brackets goes with the text inside it */
static void brackets(const uint32_t *cp, uint8_t *t, int n, int e)
{
    struct { int a, b; } pair[64];
    struct { uint32_t close; int at; } open[32];
    int np = 0, no = 0;
    for (int i = 0; i < n; i++) {
        if (t[i] != T_ON) continue;
        for (int m = 0; m < N_MIRROR; m++) {
            if ((m >= 3 && m <= 6)) continue;                    /* < > and the quotes are no brackets */
            if (cp[i] == MIRROR[m][0] && no < 32) {
                open[no].close = MIRROR[m][1];
                open[no++].at = i;
            } else if (cp[i] == MIRROR[m][1]) {
                int k = no - 1;
                while (k >= 0 && open[k].close != cp[i]) k--;
                if (k < 0) continue;
                if (np < 64) {
                    int at = np++;
                    for (; at > 0 && pair[at - 1].a > open[k].at; at--) pair[at] = pair[at - 1];
                    pair[at].a = open[k].at;
                    pair[at].b = i;
                }
                no = k;
            }
        }
    }
    for (int p = 0; p < np; p++) {
        int same = 0, other = 0;
        for (int i = pair[p].a + 1; i < pair[p].b; i++)
            if (strong(t[i])) { if (side(t[i]) == e) same = 1; else other = 1; }
        if (!same && !other) continue;
        int d = e;
        if (!same) {
            int k = pair[p].a - 1;
            while (k >= 0 && !strong(t[k])) k--;
            d = k >= 0 ? side(t[k]) : e;
        }
        t[pair[p].a] = t[pair[p].b] = (uint8_t)d;
    }
}

void bidi_levels(const uint32_t *cp, int n, int base, uint8_t *t)
{
    int e = base ? T_R : T_L, prev = e;
    for (int i = 0; i < n; i++) {                                 /* W1 */
        int c = type_of(cp[i]);
        if (c == T_NSM) c = prev;
        t[i] = (uint8_t)c;
        prev = c;
    }
    int last = e;                                                 /* W2, W3 */
    for (int i = 0; i < n; i++) {
        if (t[i] == T_L || t[i] == T_R || t[i] == T_AL) last = t[i];
        else if (t[i] == T_EN && last == T_AL) t[i] = T_AN;
    }
    for (int i = 0; i < n; i++)
        if (t[i] == T_AL) t[i] = T_R;
    for (int i = 1; i + 1 < n; i++)                               /* W4 */
        if (t[i - 1] == t[i + 1] && ((t[i - 1] == T_EN && (t[i] == T_ES || t[i] == T_CS)) ||
                                     (t[i - 1] == T_AN && t[i] == T_CS))) t[i] = t[i - 1];
    for (int i = 0; i < n;) {                                     /* W5 */
        if (t[i] != T_ET) { i++; continue; }
        int j = i;
        while (j < n && t[j] == T_ET) j++;
        if ((i > 0 && t[i - 1] == T_EN) || (j < n && t[j] == T_EN)) memset(t + i, T_EN, (size_t)(j - i));
        i = j;
    }
    last = e;                                                     /* W6, W7 */
    for (int i = 0; i < n; i++) {
        if (t[i] == T_ES || t[i] == T_ET || t[i] == T_CS) t[i] = T_ON;
        if (t[i] == T_L || t[i] == T_R) last = t[i];
        else if (t[i] == T_EN && last == T_L) t[i] = T_L;
    }
    brackets(cp, t, n, e);
    for (int i = 0; i < n;) {                                     /* N1, N2 */
        if (t[i] != T_ON) { i++; continue; }
        int j = i;
        while (j < n && t[j] == T_ON) j++;
        int a = i ? side(t[i - 1]) : e, b = j < n ? side(t[j]) : e;
        memset(t + i, a == b ? a : e, (size_t)(j - i));
        i = j;
    }
    for (int i = 0; i < n; i++) t[i] = (uint8_t)(t[i] == T_R ? 1 : t[i] == T_L ? (base ? 2 : 0) : 2);   /* I1, I2 */
}

void bidi_order(const uint8_t *lvl, int n, int *order)
{
    int max = 0;
    for (int i = 0; i < n; i++) {
        order[i] = i;
        if (lvl[i] > max) max = lvl[i];
    }
    for (int l = max; l >= 1; l--)
        for (int i = 0; i < n;) {
            if (lvl[order[i]] < l) { i++; continue; }
            int j = i;
            while (j < n && lvl[order[j]] >= l) j++;
            for (int a = i, b = j - 1; a < b; a++, b--) {
                int x = order[a];
                order[a] = order[b];
                order[b] = x;
            }
            i = j;
        }
}

/* ------------------------------------------------------------------ Arabic */

/* letter, its isolated form, number of forms: 1 isolated, 2 also final, 4 also initial and medial (in this order).
 * From Unicode's decompositions <isolated>, <final>, <initial>, <medial>; U+06D5 (Kurdish, Uyghur e) looks like heh. */
static const struct { uint16_t cp, iso; uint8_t forms; } FORMS[] = {
    { 0x0621, 0xFE80, 1 }, { 0x0622, 0xFE81, 2 }, { 0x0623, 0xFE83, 2 }, { 0x0624, 0xFE85, 2 }, { 0x0625, 0xFE87, 2 },
    { 0x0626, 0xFE89, 4 }, { 0x0627, 0xFE8D, 2 }, { 0x0628, 0xFE8F, 4 }, { 0x0629, 0xFE93, 2 }, { 0x062A, 0xFE95, 4 },
    { 0x062B, 0xFE99, 4 }, { 0x062C, 0xFE9D, 4 }, { 0x062D, 0xFEA1, 4 }, { 0x062E, 0xFEA5, 4 }, { 0x062F, 0xFEA9, 2 },
    { 0x0630, 0xFEAB, 2 }, { 0x0631, 0xFEAD, 2 }, { 0x0632, 0xFEAF, 2 }, { 0x0633, 0xFEB1, 4 }, { 0x0634, 0xFEB5, 4 },
    { 0x0635, 0xFEB9, 4 }, { 0x0636, 0xFEBD, 4 }, { 0x0637, 0xFEC1, 4 }, { 0x0638, 0xFEC5, 4 }, { 0x0639, 0xFEC9, 4 },
    { 0x063A, 0xFECD, 4 }, { 0x0641, 0xFED1, 4 }, { 0x0642, 0xFED5, 4 }, { 0x0643, 0xFED9, 4 }, { 0x0644, 0xFEDD, 4 },
    { 0x0645, 0xFEE1, 4 }, { 0x0646, 0xFEE5, 4 }, { 0x0647, 0xFEE9, 4 }, { 0x0648, 0xFEED, 2 }, { 0x0649, 0xFEEF, 4 },
    { 0x064A, 0xFEF1, 4 }, { 0x0671, 0xFB50, 2 }, { 0x0677, 0xFBDD, 1 }, { 0x0679, 0xFB66, 4 }, { 0x067A, 0xFB5E, 4 },
    { 0x067B, 0xFB52, 4 }, { 0x067E, 0xFB56, 4 }, { 0x067F, 0xFB62, 4 }, { 0x0680, 0xFB5A, 4 }, { 0x0683, 0xFB76, 4 },
    { 0x0684, 0xFB72, 4 }, { 0x0686, 0xFB7A, 4 }, { 0x0687, 0xFB7E, 4 }, { 0x0688, 0xFB88, 2 }, { 0x068C, 0xFB84, 2 },
    { 0x068D, 0xFB82, 2 }, { 0x068E, 0xFB86, 2 }, { 0x0691, 0xFB8C, 2 }, { 0x0698, 0xFB8A, 2 }, { 0x06A4, 0xFB6A, 4 },
    { 0x06A6, 0xFB6E, 4 }, { 0x06A9, 0xFB8E, 4 }, { 0x06AD, 0xFBD3, 4 }, { 0x06AF, 0xFB92, 4 }, { 0x06B1, 0xFB9A, 4 },
    { 0x06B3, 0xFB96, 4 }, { 0x06BA, 0xFB9E, 2 }, { 0x06BB, 0xFBA0, 4 }, { 0x06BE, 0xFBAA, 4 }, { 0x06C0, 0xFBA4, 2 },
    { 0x06C1, 0xFBA6, 4 }, { 0x06C5, 0xFBE0, 2 }, { 0x06C6, 0xFBD9, 2 }, { 0x06C7, 0xFBD7, 2 }, { 0x06C8, 0xFBDB, 2 },
    { 0x06C9, 0xFBE2, 2 }, { 0x06CB, 0xFBDE, 2 }, { 0x06CC, 0xFBFC, 4 }, { 0x06D0, 0xFBE4, 4 }, { 0x06D2, 0xFBAE, 2 },
    { 0x06D3, 0xFBB0, 2 }, { 0x06D5, 0xFEE9, 2 } };

static int form_index(uint32_t cp)
{
    int lo = 0, hi = (int)(sizeof FORMS / sizeof FORMS[0]) - 1;
    if (cp < FORMS[0].cp || cp > FORMS[hi].cp) return -1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (FORMS[m].cp == cp) return m;
        if (FORMS[m].cp < cp) lo = m + 1;
        else hi = m - 1;
    }
    return -1;
}

#define TATWEEL 0x0640u
#define ZWJ 0x200Du

int bidi_joins(uint32_t cp)
{
    return cp == TATWEEL || form_index(cp) >= 0 || (cp >= 0xFB50 && cp <= 0xFBFF) || (cp >= 0xFE80 && cp <= 0xFEFC);
}

/* what stands between two letters without parting them: marks and invisible characters, not U+200C (made to part) */
static int transparent(uint32_t cp)
{
    return bidi_mark(cp) || bidi_control(cp) || cp == 0x200B || cp == 0x2060 || cp == 0xFEFF ||
           (cp >= 0xFE00 && cp <= 0xFE0F);
}

static int joins_next(uint32_t cp)                     /* to the letter after it */
{
    int f = form_index(cp);
    return cp == TATWEEL || cp == ZWJ || (f >= 0 && FORMS[f].forms == 4);
}

static int joins_prev(uint32_t cp)
{
    int f = form_index(cp);
    return cp == TATWEEL || cp == ZWJ || (f >= 0 && FORMS[f].forms >= 2);
}

void bidi_shape(const uint32_t *cp, int n, uint32_t *out)
{
    int before = 0;                                    /* the letter before joins to this one */
    memcpy(out, cp, (size_t)n * sizeof *out);
    for (int i = 0; i < n; i++) {
        if (transparent(cp[i])) {
            /* a vowel mark and a shadda on one letter stand in one place: one glyph has both */
            uint32_t a = cp[i], b = i + 1 < n ? cp[i + 1] : 0, v = a == 0x0651 ? b : b == 0x0651 ? a : 0;
            if (out[i] && ((v >= 0x064C && v <= 0x0650) || v == 0x0670)) {
                out[i] = v == 0x0670 ? 0xFC63 : 0xFC5E + (v - 0x064C);
                out[i + 1] = 0;
            }
            continue;
        }
        int f = form_index(cp[i]);
        if (f < 0) {
            before = joins_next(cp[i]);
            continue;
        }
        int j = i + 1;
        while (j < n && transparent(cp[j])) j++;
        int prev = before && FORMS[f].forms >= 2;
        uint32_t alef = cp[i] == 0x0644 && j < n ? cp[j] : 0;
        uint32_t lig = alef == 0x0622 ? 0xFEF5 : alef == 0x0623 ? 0xFEF7 : alef == 0x0625 ? 0xFEF9 :
                       alef == 0x0627 ? 0xFEFB : 0;
        if (lig) {
            out[i] = lig + (uint32_t)prev;
            out[j] = 0;                                /* the alef is in it and joins to nothing after it */
            i = j;
            before = 0;
            continue;
        }
        int next = FORMS[f].forms == 4 && j < n && joins_prev(cp[j]);
        int form = prev && next ? 3 : next ? 2 : prev ? 1 : 0;
        out[i] = cp[i] == 0x0649 && form >= 2 ? 0xFBE8 + (uint32_t)(form - 2) : FORMS[f].iso + (uint32_t)form;
        before = joins_next(cp[i]);
    }
}
