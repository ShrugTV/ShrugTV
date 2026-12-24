/* CEA-608 captions (cc608.h): the pairs out of H.264, and the caption memory they write. Colours,
 * places and italics are left out: the player draws the lines itself, at one place and in one look on every device. */
#include "cc608.h"

#include <string.h>

/* ---- the decoder ---- */

void cc608_reset(Cc608 *c)
{
    memset(c, 0, sizeof *c);
    c->row = CC_ROWS - 1;
    c->rows = 2;
}

static uint16_t basic(uint8_t b)
{
    switch (b) {
    case 0x2A: return 0xE1; case 0x5C: return 0xE9; case 0x5E: return 0xED; case 0x5F: return 0xF3;
    case 0x60: return 0xFA; case 0x7B: return 0xE7; case 0x7C: return 0xF7; case 0x7D: return 0xD1;
    case 0x7E: return 0xF1; case 0x7F: return 0x2588;
    default: return b;
    }
}

static const uint16_t SPECIAL[16] = {
    0xAE, 0xB0, 0xBD, 0xBF, 0x2122, 0xA2, 0xA3, 0x266A, 0xE0, ' ', 0xE8, 0xE2, 0xEA, 0xEE, 0xF4, 0xFB
};
static const uint16_t EXTENDED[2][32] = {
    { 0xC1, 0xC9, 0xD3, 0xDA, 0xDC, 0xFC, 0x2018, 0xA1, '*', '\'', 0x2014, 0xA9, 0x2120, 0x2022, 0x201C, 0x201D,
      0xC0, 0xC2, 0xC7, 0xC8, 0xCA, 0xCB, 0xEB, 0xCE, 0xCF, 0xEF, 0xD4, 0xD9, 0xF9, 0xDB, 0xAB, 0xBB },
    { 0xC3, 0xE3, 0xCD, 0xCC, 0xEC, 0xD2, 0xF2, 0xD5, 0xF5, '{', '}', '\\', '^', '_', '|', '~',
      0xC4, 0xE4, 0xD6, 0xF6, 0xDF, 0xA5, 0xA4, 0xA6, 0xC5, 0xE5, 0xD8, 0xF8, 0x250C, 0x2510, 0x2514, 0x2518 }
};

static int target(const Cc608 *c) { return c->mode == 1 ? !c->shown : c->shown; }
static int seen(const Cc608 *c) { return c->mode == 2 || c->mode == 3; }      /* what is written shows at once */

static void put(Cc608 *c, uint16_t u)
{
    if (!c->mode || c->mode == 4) return;
    c->cell[target(c)][c->row][c->col] = u;
    c->next = 1;
    if (c->col < CC_COLS - 1) c->col++;
}

static void clear(Cc608 *c, int mem) { memset(c->cell[mem], 0, sizeof c->cell[mem]); }

static int blank(const Cc608 *c, int mem)
{
    for (int r = 0; r < CC_ROWS; r++)
        for (int i = 0; i < CC_COLS; i++) if (c->cell[mem][r][i]) return 0;
    return 1;
}

static int misc(Cc608 *c, uint8_t b)
{
    int m = target(c);
    switch (b) {
    case 0x20: c->mode = 1; return 0;                               /* pop-on: written unseen */
    case 0x21:                                                      /* backspace */
        if (c->col > 0 && c->mode && c->mode != 4) { c->col--; c->cell[m][c->row][c->col] = 0; }
        return seen(c);
    case 0x24:                                                      /* delete to the end of the row */
        if (c->mode && c->mode != 4) memset(&c->cell[m][c->row][c->col], 0, (size_t)(CC_COLS - c->col) * sizeof c->cell[0][0][0]);
        return seen(c);
    case 0x25: case 0x26: case 0x27: {                              /* roll-up with 2, 3, 4 rows */
        int was = c->mode, had = !blank(c, c->shown);
        c->mode = 3;
        c->rows = b - 0x23;
        if (was == 3) return 0;
        clear(c, 0);
        clear(c, 1);
        c->row = CC_ROWS - 1;
        c->col = 0;
        return had ? 2 : 0;
    }
    case 0x29: c->mode = 2; return 0;                               /* paint-on */
    case 0x2A: case 0x2B: c->mode = 4; return 0;                    /* the text service, no captions */
    case 0x2C: { int had = !blank(c, c->shown); clear(c, c->shown); return had ? 2 : 0; }
    case 0x2D: {                                                    /* a new line in the roll-up window */
        if (c->mode != 3) return 0;
        int top = c->row - c->rows + 1;
        if (top < 0) top = 0;
        for (int r = 0; r < CC_ROWS; r++) {
            if (r < top) memset(c->cell[c->shown][r], 0, sizeof c->cell[0][0]);
            else if (r < c->row) memcpy(c->cell[c->shown][r], c->cell[c->shown][r + 1], sizeof c->cell[0][0]);
        }
        memset(c->cell[c->shown][c->row], 0, sizeof c->cell[0][0]);
        c->col = 0;
        return 2;
    }
    case 0x2E: clear(c, !c->shown); c->next = 1; return 0;
    case 0x2F:                                                      /* the caption written unseen comes up */
        c->mode = 1;
        if (!c->next) return 0;                                     /* some encoders send it twice, not back to back */
        c->next = 0;
        c->shown = !c->shown;
        return 2;
    default: return 0;
    }
}

static void preamble(Cc608 *c, uint8_t b1, uint8_t b2)
{
    static const uint8_t ROW[16] = { 10, 10, 0, 1, 2, 3, 11, 12, 13, 14, 4, 5, 6, 7, 8, 9 };
    int row = ROW[((b1 & 7) << 1) | ((b2 >> 5) & 1)];
    if (c->mode == 3 && row != c->row) {                            /* the window moves with its lines */
        uint16_t keep[4][CC_COLS];
        for (int i = 0; i < c->rows; i++) {
            int r = c->row - i;
            if (r >= 0) memcpy(keep[i], c->cell[c->shown][r], sizeof keep[i]);
            else memset(keep[i], 0, sizeof keep[i]);
        }
        clear(c, c->shown);
        for (int i = 0; i < c->rows; i++) if (row - i >= 0) memcpy(c->cell[c->shown][row - i], keep[i], sizeof keep[i]);
    }
    c->row = row;
    c->col = (b2 & 0x10) ? ((b2 & 0x0E) >> 1) * 4 : 0;
}

int cc608_pair(Cc608 *c, uint8_t b1, uint8_t b2)
{
    b1 &= 0x7F;                                                     /* the parity bit */
    b2 &= 0x7F;
    if (b1 >= 0x10 && b1 < 0x20) {
        unsigned pair = (unsigned)b1 << 8 | b2;
        if (c->last == pair) { c->last = 0; return 0; }
        c->last = pair;
        c->other = (b1 & 8) != 0;
        if (c->other) return 0;
        if (b2 >= 0x40) { preamble(c, b1, b2); return 0; }
        if (b2 < 0x20) return 0;
        if (b1 == 0x14 || b1 == 0x15) return b2 < 0x30 ? misc(c, b2) : 0;
        if (b1 == 0x11 && b2 >= 0x30) { put(c, SPECIAL[b2 - 0x30]); return seen(c); }
        if (b1 == 0x11) { put(c, ' '); return seen(c); }            /* a change of colour takes one place */
        if (b1 == 0x12 || b1 == 0x13) {                             /* replaces the plain letter sent before it */
            if (c->col > 0) c->col--;
            put(c, EXTENDED[b1 - 0x12][b2 - 0x20]);
            return seen(c);
        }
        if (b1 == 0x17 && b2 >= 0x21 && b2 <= 0x23) {
            c->col += b2 - 0x20;
            if (c->col > CC_COLS - 1) c->col = CC_COLS - 1;
        }
        return 0;
    }
    if (b1 < 0x20) return 0;                                        /* padding, or the other field's services */
    c->last = 0;
    if (c->other) return 0;
    put(c, basic(b1));
    if (b2 >= 0x20) put(c, basic(b2));
    return seen(c);
}

void cc608_text(const Cc608 *c, char *out, size_t n)
{
    size_t k = 0;
    for (int r = 0; r < CC_ROWS; r++) {
        const uint16_t *v = c->cell[c->shown][r];
        int a = 0, b = CC_COLS;
        while (a < b && (!v[a] || v[a] == ' ')) a++;
        while (b > a && (!v[b - 1] || v[b - 1] == ' ')) b--;
        if (a == b) continue;
        if (k && k + 1 < n) out[k++] = '\n';
        for (int i = a; i < b && k + 4 < n; i++) {
            unsigned u = v[i] ? v[i] : ' ';
            if (u < 0x80) {
                out[k++] = (char)u;
            } else if (u < 0x800) {
                out[k++] = (char)(0xC0 | u >> 6);
                out[k++] = (char)(0x80 | (u & 63));
            } else {
                out[k++] = (char)(0xE0 | u >> 12);
                out[k++] = (char)(0x80 | (u >> 6 & 63));
                out[k++] = (char)(0x80 | (u & 63));
            }
        }
    }
    if (n) out[k < n ? k : n - 1] = 0;
}

/* ---- out of the video ---- */

/* The caption pairs of one SEI unit (after its header byte), its escape bytes taken out on the way */
static int from_sei(const uint8_t *d, size_t n, uint8_t *out, int max)
{
    uint8_t b[512];
    size_t m = 0;
    int zeros = 0, k = 0;
    for (size_t i = 0; i < n && m < sizeof b; i++) {
        if (zeros >= 2 && d[i] == 3) { zeros = 0; continue; }
        zeros = d[i] ? 0 : zeros + 1;
        b[m++] = d[i];
    }
    size_t p = 0;
    while (p + 2 < m) {
        unsigned type = 0, size = 0;
        while (p < m && b[p] == 0xFF) { type += 255; p++; }
        if (p < m) type += b[p++];
        while (p < m && b[p] == 0xFF) { size += 255; p++; }
        if (p < m) size += b[p++];
        size_t end = p + size < m ? p + size : m;
        /* registered by ITU-T T.35: USA, ATSC, "GA94", cc_data */
        if (type == 4 && end - p >= 10 && b[p] == 0xB5 && b[p + 1] == 0 && b[p + 2] == 0x31 &&
            !memcmp(b + p + 3, "GA94", 4) && b[p + 7] == 3 && (b[p + 8] & 0x40)) {
            int count = b[p + 8] & 0x1F;
            for (size_t q = p + 10; count > 0 && q + 3 <= end; q += 3, count--)
                if ((b[q] & 7) == 4 && k < max && ((b[q + 1] | b[q + 2]) & 0x7F)) {   /* valid, field 1, no padding */
                    out[2 * k] = b[q + 1];
                    out[2 * k + 1] = b[q + 2];
                    k++;
                }
        }
        p = end;
    }
    return k;
}

int cc_from_h264(const uint8_t *d, size_t n, int nal_len, uint8_t *out, int max)
{
    int k = 0;
    if (nal_len) {
        for (size_t p = 0; p + (size_t)nal_len < n; ) {
            size_t len = 0;
            for (int i = 0; i < nal_len; i++) len = len << 8 | d[p + (size_t)i];
            p += (size_t)nal_len;
            if (!len || len > n - p) break;
            int type = d[p] & 31;
            if (type >= 1 && type <= 5) break;
            if (type == 6) k += from_sei(d + p + 1, len - 1, out + 2 * k, max - k);
            p += len;
        }
        return k;
    }
    size_t at = 0;                                                  /* the unit in progress, 0 = none */
    for (size_t i = 0; i + 3 < n; ) {
        if (d[i + 2] > 1) { i += 3; continue; }
        if (d[i] || d[i + 1] || d[i + 2] != 1) { i++; continue; }
        if (at && (d[at] & 31) == 6) k += from_sei(d + at + 1, i - at - 1, out + 2 * k, max - k);
        at = i + 3;
        int type = d[at] & 31;
        if (type >= 1 && type <= 5) return k;
        i = at + 1;
    }
    if (at && (d[at] & 31) == 6) k += from_sei(d + at + 1, n - at - 1, out + 2 * k, max - k);
    return k;
}

/* ---- MP4 (Twitch's fMP4 streams) ---- */

static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

typedef struct { const uint8_t *d; size_t n; } Box;              /* a box without its 8 bytes of header */

/* The next box in *in whose type is t (NULL: any); its start stays in *start when asked for */
static int box(Box *in, const char *t, Box *out, const uint8_t **start, char type[5])
{
    while (in->n >= 8) {
        size_t len = u32(in->d);
        const uint8_t *b = in->d;
        if (len < 8 || len > in->n) len = in->n;                    /* 0 = to the end; a 64 bit size has no use here */
        in->d += len;
        in->n -= len;
        if (t && memcmp(b + 4, t, 4)) continue;
        out->d = b + 8;
        out->n = len - 8;
        if (start) *start = b;
        if (type) { memcpy(type, b + 4, 4); type[4] = 0; }
        return 1;
    }
    return 0;
}

static int child(Box in, const char *t, Box *out) { return box(&in, t, out, NULL, NULL); }

int cc_mp4_init(CcMp4 *m, const uint8_t *init, size_t n)
{
    Box file = { init, n }, moov, trak, b, mdia;
    memset(m, 0, sizeof *m);
    if (!child(file, "moov", &moov)) return 0;
    for (Box it = moov; box(&it, "trak", &trak, NULL, NULL); ) {
        if (!child(trak, "mdia", &mdia) || !child(mdia, "hdlr", &b) || b.n < 12 || memcmp(b.d + 8, "vide", 4)) continue;
        Box minf, stbl, stsd;
        if (!child(mdia, "minf", &minf) || !child(minf, "stbl", &stbl) || !child(stbl, "stsd", &stsd) || stsd.n < 16) continue;
        if (memcmp(stsd.d + 12, "avc1", 4) && memcmp(stsd.d + 12, "avc3", 4)) continue;
        m->nal_len = 4;
        Box entry = { stsd.d + 16, stsd.n - 16 }, avcc;
        if (entry.n > 78) {
            entry.d += 78;
            entry.n -= 78;
            if (child(entry, "avcC", &avcc) && avcc.n > 4) m->nal_len = (avcc.d[4] & 3) + 1;
        }
        if (child(mdia, "mdhd", &b) && b.n >= 24) m->timescale = u32(b.d + (b.d[0] ? 20 : 12));
        if (child(trak, "tkhd", &b) && b.n >= 24) m->track = u32(b.d + (b.d[0] ? 20 : 12));
        break;
    }
    if (!m->track || !m->timescale) return 0;
    if (child(moov, "mvex", &b))
        for (Box it = b, x; box(&it, "trex", &x, NULL, NULL); )
            if (x.n >= 20 && u32(x.d + 4) == m->track) { m->def_dur = u32(x.d + 12); m->def_size = u32(x.d + 16); }
    return 1;
}

void cc_mp4_samples(const CcMp4 *m, const uint8_t *seg, size_t n, CcSample fn, void *ud)
{
    if (!m->track || !m->timescale) return;
    Box file = { seg, n }, moof, traf, b;
    const uint8_t *start;
    uint64_t first = 0;
    int have_first = 0;
    while (box(&file, "moof", &moof, &start, NULL)) {
        for (Box it = moof; box(&it, "traf", &traf, NULL, NULL); ) {
            if (!child(traf, "tfhd", &b) || b.n < 8 || u32(b.d + 4) != m->track) continue;
            uint32_t fl = u32(b.d) & 0xFFFFFF, dur0 = m->def_dur, size0 = m->def_size;
            size_t p = 8 + (fl & 1 ? 8 : 0) + (fl & 2 ? 4 : 0);
            if (fl & 8) { if (p + 4 > b.n) continue; dur0 = u32(b.d + p); p += 4; }
            if (fl & 16) { if (p + 4 > b.n) continue; size0 = u32(b.d + p); }
            uint64_t t = 0;
            if (child(traf, "tfdt", &b) && b.n >= 8)
                t = b.d[0] && b.n >= 12 ? (uint64_t)u32(b.d + 4) << 32 | u32(b.d + 8) : u32(b.d + 4);
            if (!have_first) { first = t; have_first = 1; }
            const uint8_t *data = NULL;
            for (Box runs = traf; box(&runs, "trun", &b, NULL, NULL); ) {
                if (b.n < 8) break;
                fl = u32(b.d) & 0xFFFFFF;
                uint32_t count = u32(b.d + 4);
                p = 8;
                if (fl & 1) { if (p + 4 > b.n) break; data = start + (int32_t)u32(b.d + p); p += 4; }
                if (fl & 4) p += 4;
                size_t each = 4 * (size_t)(!!(fl & 0x100) + !!(fl & 0x200) + !!(fl & 0x400) + !!(fl & 0x800));
                if (!data) break;
                for (uint32_t i = 0; i < count && p + each <= b.n; i++) {
                    uint32_t dur = dur0, size = size0;
                    int32_t cts = 0;
                    if (fl & 0x100) { dur = u32(b.d + p); p += 4; }
                    if (fl & 0x200) { size = u32(b.d + p); p += 4; }
                    if (fl & 0x400) p += 4;
                    if (fl & 0x800) { cts = (int32_t)u32(b.d + p); p += 4; }
                    if (data < seg || data > seg + n || size > (size_t)(seg + n - data)) return;
                    int64_t dts = (int64_t)(t - first);
                    fn(ud, data, size, (long)((dts + cts) * 1000 / m->timescale), (long)(dts * 1000 / m->timescale));
                    data += size;
                    t += dur;
                }
            }
        }
    }
}
