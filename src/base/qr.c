/*
 * QR encoder (qr.h), module for module the output of ZXing 3.5.4, the library behind the Android app's QrCode.kt:
 * same mode choice (numeric, alphanumeric, else byte in ISO-8859-1 with '?' for other characters, no ECI), same
 * version choice, terminator and padding, Reed-Solomon blocks and interleaving, matrix layout and the same mask choice
 * (ZXing's MaskUtil penalty rules 1-4, the lowest penalty wins, ties to the lower mask). The version table (block
 * structure, alignment centres) is the one of the QR standard, read out of ZXing's Version class.
 * Reference grids: tests/fixtures/P06/qr_cases.h, generated with ZXing 3.5.4.
 *
 * Written for this port instead of vendoring third_party/qrcodegen (ARCHITECTURE.md 3): qrcodegen chooses masks with
 * its own penalty code, ZXing parity needs ZXing's (docs/arch/P06.md).
 */
#include "qr.h"

#include <stdlib.h>
#include <string.h>

#include "utf.h"

#define QR_MAX(a, b) ((a) > (b) ? (a) : (b))

typedef struct { int ec_per_block, count1, data1, count2, data2; } EcBlocks;
typedef struct { int total; EcBlocks ec[4]; int align[7]; } QrVersion;

/* index: version - 1; ec[] in the order L, M, Q, H (= QR_ECC_*) */
static const QrVersion VERSIONS[40] = {
    { 26, { { 7, 1, 19, 0, 0 }, { 10, 1, 16, 0, 0 }, { 13, 1, 13, 0, 0 }, { 17, 1, 9, 0, 0 }, }, {0, 0, 0, 0, 0, 0, 0} }, /* 1 */
    { 44, { { 10, 1, 34, 0, 0 }, { 16, 1, 28, 0, 0 }, { 22, 1, 22, 0, 0 }, { 28, 1, 16, 0, 0 }, }, {6, 18, 0, 0, 0, 0, 0} }, /* 2 */
    { 70, { { 15, 1, 55, 0, 0 }, { 26, 1, 44, 0, 0 }, { 18, 2, 17, 0, 0 }, { 22, 2, 13, 0, 0 }, }, {6, 22, 0, 0, 0, 0, 0} }, /* 3 */
    { 100, { { 20, 1, 80, 0, 0 }, { 18, 2, 32, 0, 0 }, { 26, 2, 24, 0, 0 }, { 16, 4, 9, 0, 0 }, }, {6, 26, 0, 0, 0, 0, 0} }, /* 4 */
    { 134, { { 26, 1, 108, 0, 0 }, { 24, 2, 43, 0, 0 }, { 18, 2, 15, 2, 16 }, { 22, 2, 11, 2, 12 }, }, {6, 30, 0, 0, 0, 0, 0} }, /* 5 */
    { 172, { { 18, 2, 68, 0, 0 }, { 16, 4, 27, 0, 0 }, { 24, 4, 19, 0, 0 }, { 28, 4, 15, 0, 0 }, }, {6, 34, 0, 0, 0, 0, 0} }, /* 6 */
    { 196, { { 20, 2, 78, 0, 0 }, { 18, 4, 31, 0, 0 }, { 18, 2, 14, 4, 15 }, { 26, 4, 13, 1, 14 }, }, {6, 22, 38, 0, 0, 0, 0} }, /* 7 */
    { 242, { { 24, 2, 97, 0, 0 }, { 22, 2, 38, 2, 39 }, { 22, 4, 18, 2, 19 }, { 26, 4, 14, 2, 15 }, }, {6, 24, 42, 0, 0, 0, 0} }, /* 8 */
    { 292, { { 30, 2, 116, 0, 0 }, { 22, 3, 36, 2, 37 }, { 20, 4, 16, 4, 17 }, { 24, 4, 12, 4, 13 }, }, {6, 26, 46, 0, 0, 0, 0} }, /* 9 */
    { 346, { { 18, 2, 68, 2, 69 }, { 26, 4, 43, 1, 44 }, { 24, 6, 19, 2, 20 }, { 28, 6, 15, 2, 16 }, }, {6, 28, 50, 0, 0, 0, 0} }, /* 10 */
    { 404, { { 20, 4, 81, 0, 0 }, { 30, 1, 50, 4, 51 }, { 28, 4, 22, 4, 23 }, { 24, 3, 12, 8, 13 }, }, {6, 30, 54, 0, 0, 0, 0} }, /* 11 */
    { 466, { { 24, 2, 92, 2, 93 }, { 22, 6, 36, 2, 37 }, { 26, 4, 20, 6, 21 }, { 28, 7, 14, 4, 15 }, }, {6, 32, 58, 0, 0, 0, 0} }, /* 12 */
    { 532, { { 26, 4, 107, 0, 0 }, { 22, 8, 37, 1, 38 }, { 24, 8, 20, 4, 21 }, { 22, 12, 11, 4, 12 }, }, {6, 34, 62, 0, 0, 0, 0} }, /* 13 */
    { 581, { { 30, 3, 115, 1, 116 }, { 24, 4, 40, 5, 41 }, { 20, 11, 16, 5, 17 }, { 24, 11, 12, 5, 13 }, }, {6, 26, 46, 66, 0, 0, 0} }, /* 14 */
    { 655, { { 22, 5, 87, 1, 88 }, { 24, 5, 41, 5, 42 }, { 30, 5, 24, 7, 25 }, { 24, 11, 12, 7, 13 }, }, {6, 26, 48, 70, 0, 0, 0} }, /* 15 */
    { 733, { { 24, 5, 98, 1, 99 }, { 28, 7, 45, 3, 46 }, { 24, 15, 19, 2, 20 }, { 30, 3, 15, 13, 16 }, }, {6, 26, 50, 74, 0, 0, 0} }, /* 16 */
    { 815, { { 28, 1, 107, 5, 108 }, { 28, 10, 46, 1, 47 }, { 28, 1, 22, 15, 23 }, { 28, 2, 14, 17, 15 }, }, {6, 30, 54, 78, 0, 0, 0} }, /* 17 */
    { 901, { { 30, 5, 120, 1, 121 }, { 26, 9, 43, 4, 44 }, { 28, 17, 22, 1, 23 }, { 28, 2, 14, 19, 15 }, }, {6, 30, 56, 82, 0, 0, 0} }, /* 18 */
    { 991, { { 28, 3, 113, 4, 114 }, { 26, 3, 44, 11, 45 }, { 26, 17, 21, 4, 22 }, { 26, 9, 13, 16, 14 }, }, {6, 30, 58, 86, 0, 0, 0} }, /* 19 */
    { 1085, { { 28, 3, 107, 5, 108 }, { 26, 3, 41, 13, 42 }, { 30, 15, 24, 5, 25 }, { 28, 15, 15, 10, 16 }, }, {6, 34, 62, 90, 0, 0, 0} }, /* 20 */
    { 1156, { { 28, 4, 116, 4, 117 }, { 26, 17, 42, 0, 0 }, { 28, 17, 22, 6, 23 }, { 30, 19, 16, 6, 17 }, }, {6, 28, 50, 72, 94, 0, 0} }, /* 21 */
    { 1258, { { 28, 2, 111, 7, 112 }, { 28, 17, 46, 0, 0 }, { 30, 7, 24, 16, 25 }, { 24, 34, 13, 0, 0 }, }, {6, 26, 50, 74, 98, 0, 0} }, /* 22 */
    { 1364, { { 30, 4, 121, 5, 122 }, { 28, 4, 47, 14, 48 }, { 30, 11, 24, 14, 25 }, { 30, 16, 15, 14, 16 }, }, {6, 30, 54, 78, 102, 0, 0} }, /* 23 */
    { 1474, { { 30, 6, 117, 4, 118 }, { 28, 6, 45, 14, 46 }, { 30, 11, 24, 16, 25 }, { 30, 30, 16, 2, 17 }, }, {6, 28, 54, 80, 106, 0, 0} }, /* 24 */
    { 1588, { { 26, 8, 106, 4, 107 }, { 28, 8, 47, 13, 48 }, { 30, 7, 24, 22, 25 }, { 30, 22, 15, 13, 16 }, }, {6, 32, 58, 84, 110, 0, 0} }, /* 25 */
    { 1706, { { 28, 10, 114, 2, 115 }, { 28, 19, 46, 4, 47 }, { 28, 28, 22, 6, 23 }, { 30, 33, 16, 4, 17 }, }, {6, 30, 58, 86, 114, 0, 0} }, /* 26 */
    { 1828, { { 30, 8, 122, 4, 123 }, { 28, 22, 45, 3, 46 }, { 30, 8, 23, 26, 24 }, { 30, 12, 15, 28, 16 }, }, {6, 34, 62, 90, 118, 0, 0} }, /* 27 */
    { 1921, { { 30, 3, 117, 10, 118 }, { 28, 3, 45, 23, 46 }, { 30, 4, 24, 31, 25 }, { 30, 11, 15, 31, 16 }, }, {6, 26, 50, 74, 98, 122, 0} }, /* 28 */
    { 2051, { { 30, 7, 116, 7, 117 }, { 28, 21, 45, 7, 46 }, { 30, 1, 23, 37, 24 }, { 30, 19, 15, 26, 16 }, }, {6, 30, 54, 78, 102, 126, 0} }, /* 29 */
    { 2185, { { 30, 5, 115, 10, 116 }, { 28, 19, 47, 10, 48 }, { 30, 15, 24, 25, 25 }, { 30, 23, 15, 25, 16 }, }, {6, 26, 52, 78, 104, 130, 0} }, /* 30 */
    { 2323, { { 30, 13, 115, 3, 116 }, { 28, 2, 46, 29, 47 }, { 30, 42, 24, 1, 25 }, { 30, 23, 15, 28, 16 }, }, {6, 30, 56, 82, 108, 134, 0} }, /* 31 */
    { 2465, { { 30, 17, 115, 0, 0 }, { 28, 10, 46, 23, 47 }, { 30, 10, 24, 35, 25 }, { 30, 19, 15, 35, 16 }, }, {6, 34, 60, 86, 112, 138, 0} }, /* 32 */
    { 2611, { { 30, 17, 115, 1, 116 }, { 28, 14, 46, 21, 47 }, { 30, 29, 24, 19, 25 }, { 30, 11, 15, 46, 16 }, }, {6, 30, 58, 86, 114, 142, 0} }, /* 33 */
    { 2761, { { 30, 13, 115, 6, 116 }, { 28, 14, 46, 23, 47 }, { 30, 44, 24, 7, 25 }, { 30, 59, 16, 1, 17 }, }, {6, 34, 62, 90, 118, 146, 0} }, /* 34 */
    { 2876, { { 30, 12, 121, 7, 122 }, { 28, 12, 47, 26, 48 }, { 30, 39, 24, 14, 25 }, { 30, 22, 15, 41, 16 }, }, {6, 30, 54, 78, 102, 126, 150} }, /* 35 */
    { 3034, { { 30, 6, 121, 14, 122 }, { 28, 6, 47, 34, 48 }, { 30, 46, 24, 10, 25 }, { 30, 2, 15, 64, 16 }, }, {6, 24, 50, 76, 102, 128, 154} }, /* 36 */
    { 3196, { { 30, 17, 122, 4, 123 }, { 28, 29, 46, 14, 47 }, { 30, 49, 24, 10, 25 }, { 30, 24, 15, 46, 16 }, }, {6, 28, 54, 80, 106, 132, 158} }, /* 37 */
    { 3362, { { 30, 4, 122, 18, 123 }, { 28, 13, 46, 32, 47 }, { 30, 48, 24, 14, 25 }, { 30, 42, 15, 32, 16 }, }, {6, 32, 58, 84, 110, 136, 162} }, /* 38 */
    { 3532, { { 30, 20, 117, 4, 118 }, { 28, 40, 47, 7, 48 }, { 30, 43, 24, 22, 25 }, { 30, 10, 15, 67, 16 }, }, {6, 26, 54, 82, 110, 138, 166} }, /* 39 */
    { 3706, { { 30, 19, 118, 6, 119 }, { 28, 18, 47, 31, 48 }, { 30, 34, 24, 34, 25 }, { 30, 20, 15, 61, 16 }, }, {6, 30, 58, 86, 114, 142, 170} }, /* 40 */
};

/* ---- bit buffer ---- */

typedef struct { unsigned char *b; int bits, cap; } Bits;

static int bits_add(Bits *o, unsigned v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        if (o->bits >= o->cap * 8) return -1;
        if ((v >> i) & 1) o->b[o->bits >> 3] |= (unsigned char)(0x80 >> (o->bits & 7));
        o->bits++;
    }
    return 0;
}

static int bit_at(const Bits *o, int i) { return (o->b[i >> 3] >> (7 - (i & 7))) & 1; }

/* ---- modes ---- */

enum { MODE_NUMERIC, MODE_ALNUM, MODE_BYTE };
static const int MODE_BITS[3] = { 1, 2, 4 };
static const int COUNT_BITS[3][3] = { { 10, 12, 14 }, { 9, 11, 13 }, { 8, 16, 16 } };

static int alnum_code(unsigned c)
{
    static const char T[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    if (!c || c > 0x7F) return -1;
    const char *p = strchr(T, (int)c);
    return p ? (int)(p - T) : -1;
}

static int count_bits(int mode, int version) { return COUNT_BITS[mode][version <= 9 ? 0 : version <= 26 ? 1 : 2]; }

static int data_bytes(int version, int ecc)
{
    const QrVersion *v = &VERSIONS[version - 1];
    const EcBlocks *e = &v->ec[ecc];
    return v->total - e->ec_per_block * (e->count1 + e->count2);
}

/* Encoder.chooseVersion: the first version whose data capacity holds the bits */
static int choose_version(int bits, int ecc)
{
    for (int v = 1; v <= 40; v++)
        if (data_bytes(v, ecc) >= (bits + 7) / 8) return v;
    return -1;
}

/* ---- Reed-Solomon over GF(256), polynomial 0x11D, generator base 0 ---- */

static unsigned char gf_exp[512], gf_log[256];

static void gf_init(void)
{
    static volatile int ready;
    if (ready) return;   /* idempotent: a second thread at most computes the same tables again */
    int x = 1;
    for (int i = 0; i < 255; i++) {
        gf_exp[i] = (unsigned char)x;
        gf_log[x] = (unsigned char)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11D;
    }
    for (int i = 255; i < 512; i++) gf_exp[i] = gf_exp[i - 255];
    ready = 1;
}

static unsigned char gf_mul(unsigned char a, unsigned char b) { return a && b ? gf_exp[gf_log[a] + gf_log[b]] : 0; }

/* ec = remainder of data * x^n divided by prod(x - a^i), i = 0..n-1 */
static void rs_encode(const unsigned char *data, int nd, unsigned char *ec, int n)
{
    unsigned char gen[69];
    memset(gen, 0, sizeof gen);
    gen[0] = 1;   /* gen[i] = coefficient of x^(deg - i) */
    for (int d = 0; d < n; d++) {
        unsigned char root = gf_exp[d];
        for (int i = d + 1; i > 0; i--) gen[i] ^= gf_mul(gen[i - 1], root);
    }
    memset(ec, 0, (size_t)n);
    for (int i = 0; i < nd; i++) {
        unsigned char f = data[i] ^ ec[0];
        memmove(ec, ec + 1, (size_t)(n - 1));
        ec[n - 1] = 0;
        for (int j = 0; j < n; j++) ec[j] ^= gf_mul(gen[j + 1], f);
    }
}

/* ---- matrix (ZXing MatrixUtil): -1 empty, 0 light, 1 dark ---- */

static void put(signed char *m, int w, int x, int y, int v) { m[y * w + x] = (signed char)v; }
static int get(const signed char *m, int w, int x, int y) { return m[y * w + x]; }

static void finder(signed char *m, int w, int x0, int y0)
{
    for (int y = 0; y < 7; y++)
        for (int x = 0; x < 7; x++) put(m, w, x0 + x, y0 + y, QR_MAX(abs(x - 3), abs(y - 3)) != 2);
}

static void basic_patterns(signed char *m, int w, int version)
{
    finder(m, w, 0, 0);
    finder(m, w, w - 7, 0);
    finder(m, w, 0, w - 7);
    for (int x = 0; x < 8; x++) {   /* separators */
        put(m, w, x, 7, 0);
        put(m, w, w - 8 + x, 7, 0);
        put(m, w, x, w - 8, 0);
    }
    for (int y = 0; y < 7; y++) {
        put(m, w, 7, y, 0);
        put(m, w, w - 8, y, 0);
        put(m, w, 7, w - 7 + y, 0);
    }
    put(m, w, 8, w - 8, 1);   /* the dark module */
    if (version >= 2) {
        const int *c = VERSIONS[version - 1].align;
        for (int i = 0; i < 7 && c[i]; i++)
            for (int j = 0; j < 7 && c[j]; j++) {
                int x = c[j], y = c[i];
                if (get(m, w, x, y) != -1) continue;
                for (int dy = -2; dy <= 2; dy++)
                    for (int dx = -2; dx <= 2; dx++) put(m, w, x + dx, y + dy, QR_MAX(abs(dx), abs(dy)) != 1);
            }
    }
    for (int i = 8; i < w - 8; i++) {   /* timing */
        int bit = (i + 1) % 2;
        if (get(m, w, i, 6) == -1) put(m, w, i, 6, bit);
        if (get(m, w, 6, i) == -1) put(m, w, 6, i, bit);
    }
}

static int msb(unsigned v)
{
    int n = 0;
    while (v) { n++; v >>= 1; }
    return n;
}

static unsigned bch(unsigned value, unsigned poly)
{
    int m = msb(poly);
    value <<= m - 1;
    while (msb(value) >= m) value ^= poly << (msb(value) - m);
    return value;
}

static void type_info(signed char *m, int w, int ecc, int mask)
{
    static const int ECC_BITS[4] = { 1, 0, 3, 2 };   /* L M Q H */
    static const int COORD[15][2] = { { 8, 0 }, { 8, 1 }, { 8, 2 }, { 8, 3 }, { 8, 4 }, { 8, 5 }, { 8, 7 }, { 8, 8 },
                                      { 7, 8 }, { 5, 8 }, { 4, 8 }, { 3, 8 }, { 2, 8 }, { 1, 8 }, { 0, 8 } };
    unsigned info = (unsigned)(ECC_BITS[ecc] << 3 | mask);
    unsigned bits = ((info << 10) | bch(info, 0x537)) ^ 0x5412;
    for (int i = 0; i < 15; i++) {
        int bit = (bits >> i) & 1;
        put(m, w, COORD[i][0], COORD[i][1], bit);
        if (i < 8) put(m, w, w - i - 1, 8, bit);
        else put(m, w, 8, w - 7 + (i - 8), bit);
    }
}

static void version_info(signed char *m, int w, int version)
{
    if (version < 7) return;
    unsigned bits = (unsigned)version << 12 | bch((unsigned)version, 0x1F25);
    int k = 0;   /* ZXing reads its 18-bit array from the last bit: bit k from the right */
    for (int i = 0; i < 6; i++)
        for (int j = 0; j < 3; j++, k++) {
            int bit = (bits >> k) & 1;
            put(m, w, i, w - 11 + j, bit);
            put(m, w, w - 11 + j, i, bit);
        }
}

static int mask_bit(int mask, int x, int y)
{
    int t;
    switch (mask) {
    case 0: return ((y + x) & 1) == 0;
    case 1: return (y & 1) == 0;
    case 2: return x % 3 == 0;
    case 3: return (y + x) % 3 == 0;
    case 4: return (((y / 2) + (x / 3)) & 1) == 0;
    case 5: t = y * x; return (t & 1) + (t % 3) == 0;
    case 6: t = y * x; return (((t & 1) + (t % 3)) & 1) == 0;
    default: t = y * x; return (((t % 3) + ((y + x) & 1)) & 1) == 0;
    }
}

static void data_bits(signed char *m, int w, const Bits *d, int mask)
{
    int idx = 0, dir = -1, x = w - 1, y = w - 1;
    while (x > 0) {
        if (x == 6) x -= 1;   /* skip the vertical timing pattern */
        while (y >= 0 && y < w) {
            for (int i = 0; i < 2; i++) {
                int xx = x - i;
                if (get(m, w, xx, y) != -1) continue;
                int bit = idx < d->bits ? bit_at(d, idx++) : 0;
                if (mask_bit(mask, xx, y)) bit = !bit;
                put(m, w, xx, y, bit);
            }
            y += dir;
        }
        dir = -dir;
        y += dir;
        x -= 2;
    }
}

static void build(signed char *m, int w, int version, int ecc, int mask, const Bits *d)
{
    memset(m, -1, (size_t)(w * w));
    basic_patterns(m, w, version);
    type_info(m, w, ecc, mask);
    version_info(m, w, version);
    data_bits(m, w, d, mask);
}

/* ---- ZXing MaskUtil ---- */

static int rule1(const signed char *m, int w, int horizontal)
{
    int penalty = 0;
    for (int i = 0; i < w; i++) {
        int same = 0, prev = -1;
        for (int j = 0; j < w; j++) {
            int bit = horizontal ? m[i * w + j] : m[j * w + i];
            if (bit == prev) {
                same++;
            } else {
                if (same >= 5) penalty += 3 + (same - 5);
                same = 1;
                prev = bit;
            }
        }
        if (same >= 5) penalty += 3 + (same - 5);
    }
    return penalty;
}

static int rule2(const signed char *m, int w)
{
    int penalty = 0;
    for (int y = 0; y < w - 1; y++)
        for (int x = 0; x < w - 1; x++) {
            signed char v = m[y * w + x];
            if (v == m[y * w + x + 1] && v == m[(y + 1) * w + x] && v == m[(y + 1) * w + x + 1]) penalty++;
        }
    return 3 * penalty;
}

/* no dark module in [from, to) of a row / column; a range reaching outside the symbol is not white (ZXing isWhite*,
 * measured: clamping it instead counts the finder patterns and picks other masks) */
static int white_h(const signed char *m, int w, int y, int from, int to)
{
    if (from < 0 || to > w) return 0;
    for (int i = from; i < to; i++)
        if (m[y * w + i] == 1) return 0;
    return 1;
}

static int white_v(const signed char *m, int w, int x, int from, int to)
{
    if (from < 0 || to > w) return 0;
    for (int i = from; i < to; i++)
        if (m[i * w + x] == 1) return 0;
    return 1;
}

static int rule3(const signed char *m, int w)
{
    static const int P[7] = { 1, 0, 1, 1, 1, 0, 1 };
    int n = 0;
    for (int y = 0; y < w; y++)
        for (int x = 0; x < w; x++) {
            if (x + 6 < w) {
                int ok = 1;
                for (int k = 0; k < 7 && ok; k++) ok = m[y * w + x + k] == P[k];
                if (ok && (white_h(m, w, y, x - 4, x) || white_h(m, w, y, x + 7, x + 11))) n++;
            }
            if (y + 6 < w) {
                int ok = 1;
                for (int k = 0; k < 7 && ok; k++) ok = m[(y + k) * w + x] == P[k];
                if (ok && (white_v(m, w, x, y - 4, y) || white_v(m, w, x, y + 7, y + 11))) n++;
            }
        }
    return 40 * n;
}

static int rule4(const signed char *m, int w)
{
    int dark = 0, total = w * w;
    for (int i = 0; i < total; i++) dark += m[i] == 1;
    return abs(dark * 2 - total) * 10 / total * 10;
}

static int penalty(const signed char *m, int w)
{
    return rule1(m, w, 1) + rule1(m, w, 0) + rule2(m, w) + rule3(m, w) + rule4(m, w);
}

/* ---- the encoder ---- */

int qr_encode(const char *text, int ecc, unsigned char *modules, int cap, int *size)
{
    if (size) *size = 0;
    if (!text || ecc < QR_ECC_LOW || ecc > QR_ECC_HIGH || !modules) return -1;
    gf_init();

    /* the text as Java chars (UTF-16 units) for the mode choice, and as ISO-8859-1 bytes for the byte mode */
    size_t tl = strlen(text);
    unsigned *units = malloc((tl * 2 + 1) * sizeof *units);
    unsigned char *latin = malloc(tl + 1);
    int nu = 0, nl = 0;
    if (!units || !latin) { free(units); free(latin); return -1; }
    for (const char *p = text; *p;) {
        int cp = utf8_next(&p);
        if (cp > 0xFFFF) {
            units[nu++] = 0xD800 + (((unsigned)cp - 0x10000) >> 10);
            units[nu++] = 0xDC00 + (((unsigned)cp - 0x10000) & 0x3FF);
        } else {
            units[nu++] = (unsigned)cp;
        }
        latin[nl++] = cp <= 0xFF ? (unsigned char)cp : '?';   /* String.getBytes(ISO_8859_1): one '?' per character */
    }
    /* Encoder.chooseMode: digits only -> numeric, digits and the 45 alphanumeric chars -> alphanumeric, else byte */
    int mode = MODE_BYTE, has_num = 0, has_alnum = 0, other = 0;
    for (int i = 0; i < nu && !other; i++) {
        if (units[i] >= '0' && units[i] <= '9') has_num = 1;
        else if (alnum_code(units[i]) >= 0) has_alnum = 1;
        else other = 1;
    }
    if (!other && has_alnum) mode = MODE_ALNUM;
    else if (!other && has_num) mode = MODE_NUMERIC;

    unsigned char payload[3000];   /* the data of version 40 never exceeds 2956 bytes */
    Bits data = { payload, 0, (int)sizeof payload };
    memset(payload, 0, sizeof payload);
    int letters = mode == MODE_BYTE ? nl : nu, err = 0;
    if (mode == MODE_NUMERIC) {
        for (int i = 0; i < nu && !err;) {
            int d1 = (int)units[i] - '0';
            if (i + 2 < nu) {
                err = bits_add(&data, (unsigned)(d1 * 100 + ((int)units[i + 1] - '0') * 10 + (int)units[i + 2] - '0'), 10);
                i += 3;
            } else if (i + 1 < nu) {
                err = bits_add(&data, (unsigned)(d1 * 10 + (int)units[i + 1] - '0'), 7);
                i += 2;
            } else {
                err = bits_add(&data, (unsigned)d1, 4);
                i++;
            }
        }
    } else if (mode == MODE_ALNUM) {
        for (int i = 0; i < nu && !err;) {
            int c1 = alnum_code(units[i]);
            if (i + 1 < nu) {
                err = bits_add(&data, (unsigned)(c1 * 45 + alnum_code(units[i + 1])), 11);
                i += 2;
            } else {
                err = bits_add(&data, (unsigned)c1, 6);
                i++;
            }
        }
    } else {
        for (int i = 0; i < nl && !err; i++) err = bits_add(&data, latin[i], 8);
    }
    free(units);
    free(latin);
    if (err) return -1;

    /* Encoder.recommendVersion: provisional with version 1's count bits, then again with the result's */
    int version = choose_version(4 + count_bits(mode, 1) + data.bits, ecc);
    if (version < 0) return -1;
    version = choose_version(4 + count_bits(mode, version) + data.bits, ecc);
    if (version < 0) return -1;
    int w = 17 + 4 * version;
    if (cap < w * w) return -1;

    const QrVersion *V = &VERSIONS[version - 1];
    const EcBlocks *E = &V->ec[ecc];
    int nd = data_bytes(version, ecc);
    unsigned char *all = calloc((size_t)V->total + (size_t)nd, 1);
    signed char *m = malloc((size_t)(w * w));
    if (!all || !m) { free(all); free(m); return -1; }
    unsigned char *dbytes = all + V->total;
    Bits full = { dbytes, 0, nd };
    err = bits_add(&full, (unsigned)MODE_BITS[mode], 4);
    err |= bits_add(&full, (unsigned)letters, count_bits(mode, version));
    for (int i = 0; i < data.bits && !err; i++) err = bits_add(&full, (unsigned)bit_at(&data, i), 1);
    if (err) { free(all); free(m); return -1; }
    /* terminator (up to 4 zero bits), byte alignment, then the pad bytes 0xEC 0x11 (the buffer is zeroed) */
    for (int i = 0; i < 4 && full.bits < nd * 8; i++) full.bits++;
    full.bits = (full.bits + 7) / 8 * 8;
    for (int i = full.bits / 8, k = 0; i < nd; i++, k++) dbytes[i] = k & 1 ? 0x11 : 0xEC;

    /* split into blocks, Reed-Solomon per block, interleave the data bytes, then the EC bytes */
    int nblocks = E->count1 + E->count2, ecn = E->ec_per_block, max_d = E->count2 ? E->data2 : E->data1;
    unsigned char ecbuf[81 * 30];   /* at most 81 blocks of at most 30 EC bytes */
    int dstart[81], dlen[81], off = 0, out = 0;
    for (int b = 0; b < nblocks; b++) {
        dlen[b] = b < E->count1 ? E->data1 : E->data2;
        dstart[b] = off;
        rs_encode(dbytes + off, dlen[b], ecbuf + b * ecn, ecn);
        off += dlen[b];
    }
    unsigned char *inter_bytes = malloc((size_t)V->total);
    if (!inter_bytes) { free(all); free(m); return -1; }
    for (int i = 0; i < max_d; i++)
        for (int b = 0; b < nblocks; b++)
            if (i < dlen[b]) inter_bytes[out++] = dbytes[dstart[b] + i];
    for (int i = 0; i < ecn; i++)
        for (int b = 0; b < nblocks; b++) inter_bytes[out++] = ecbuf[b * ecn + i];
    Bits inter = { inter_bytes, out * 8, V->total };

    int best = 0, best_penalty = -1;
    for (int mask = 0; mask < 8; mask++) {
        build(m, w, version, ecc, mask, &inter);
        int p = penalty(m, w);
        if (best_penalty < 0 || p < best_penalty) {
            best_penalty = p;
            best = mask;
        }
    }
    build(m, w, version, ecc, best, &inter);
    for (int i = 0; i < w * w; i++) modules[i] = m[i] == 1;
    free(inter_bytes);
    free(all);
    free(m);
    if (size) *size = w;
    return 0;
}
