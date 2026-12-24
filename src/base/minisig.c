/*
 * See minisig.h. SHA-512 (FIPS 180-4), BLAKE2b (RFC 7693) and the Ed25519 check (RFC 8032) as plain textbook code; the
 * field arithmetic follows TweetNaCl (public domain): sixteen 16-bit limbs in 64-bit integers. One check takes a few
 * milliseconds and runs once per update, so size and clarity win over speed. Nothing here is secret (public key, public
 * file), so nothing needs constant time.
 */
#include "minisig.h"

#if defined(SHRUG_DESKTOP) || defined(SHRUG_ANDROID)
#include "crypto.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- SHA-512 ---- */

static const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};
/* the start values of SHA-512, also BLAKE2b's IV */
static const uint64_t H512[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
};

#define ROR64(x, n) (((x) >> (n)) | ((x) << (64 - (n))))

static void sha512_blk(uint64_t *h, const unsigned char *b)
{
    uint64_t w[80], s[8];
    for (int i = 0; i < 16; i++) {
        w[i] = 0;
        for (int k = 0; k < 8; k++) w[i] = w[i] << 8 | b[8 * i + k];
    }
    for (int i = 16; i < 80; i++)
        w[i] = w[i - 16] + w[i - 7] + (ROR64(w[i - 15], 1) ^ ROR64(w[i - 15], 8) ^ (w[i - 15] >> 7)) +
               (ROR64(w[i - 2], 19) ^ ROR64(w[i - 2], 61) ^ (w[i - 2] >> 6));
    memcpy(s, h, sizeof s);
    for (int i = 0; i < 80; i++) {
        uint64_t t1 = s[7] + (ROR64(s[4], 14) ^ ROR64(s[4], 18) ^ ROR64(s[4], 41)) +
                      ((s[4] & s[5]) ^ (~s[4] & s[6])) + K512[i] + w[i];
        uint64_t t2 = (ROR64(s[0], 28) ^ ROR64(s[0], 34) ^ ROR64(s[0], 39)) +
                      ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof *s);
        s[4] += t1;
        s[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}

void sha512(const void *d, size_t n, unsigned char out[64])
{
    const unsigned char *p = d;
    uint64_t h[8];
    unsigned char tail[256];
    size_t i = 0;
    memcpy(h, H512, sizeof h);
    for (; i + 128 <= n; i += 128) sha512_blk(h, p + i);
    size_t r = n - i, total = r + 17 <= 128 ? 128 : 256;
    memset(tail, 0, sizeof tail);
    if (r) memcpy(tail, p + i, r);
    tail[r] = 0x80;
    for (int k = 0; k < 8; k++) tail[total - 1 - k] = (unsigned char)((uint64_t)n * 8 >> (8 * k));
    sha512_blk(h, tail);
    if (total == 256) sha512_blk(h, tail + 128);
    for (int k = 0; k < 64; k++) out[k] = (unsigned char)(h[k / 8] >> (56 - 8 * (k % 8)));
}

/* ---- BLAKE2b, 64 bytes, no key ---- */

static void blake_blk(uint64_t *h, const unsigned char *b, uint64_t bytes, int last)
{
    static const unsigned char S[10][16] = {
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
        { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 }, { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
        { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 }, { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
        { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 }, { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
        { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 }, { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 }
    };
    uint64_t m[16], v[16];
    for (int i = 0; i < 16; i++) {
        m[i] = 0;
        for (int k = 7; k >= 0; k--) m[i] = m[i] << 8 | b[8 * i + k];
    }
    memcpy(v, h, 8 * sizeof *v);
    memcpy(v + 8, H512, 8 * sizeof *v);
    v[12] ^= bytes;
    if (last) v[14] = ~v[14];
    for (int r = 0; r < 12; r++) {
        for (int i = 0; i < 8; i++) {
            /* the four columns, then the four diagonals */
            int d = i / 4, x = i % 4;
            uint64_t *A = &v[x], *B = &v[4 + (x + d) % 4], *C = &v[8 + (x + 2 * d) % 4], *D = &v[12 + (x + 3 * d) % 4];
            *A += *B + m[S[r % 10][2 * i]];
            *D = ROR64(*D ^ *A, 32);
            *C += *D;
            *B = ROR64(*B ^ *C, 24);
            *A += *B + m[S[r % 10][2 * i + 1]];
            *D = ROR64(*D ^ *A, 16);
            *C += *D;
            *B = ROR64(*B ^ *C, 63);
        }
    }
    for (int i = 0; i < 8; i++) h[i] ^= v[i] ^ v[8 + i];
}

void blake2b512(const void *d, size_t n, unsigned char out[64])
{
    const unsigned char *p = d;
    uint64_t h[8];
    unsigned char tail[128];
    size_t i = 0;
    memcpy(h, H512, sizeof h);
    h[0] ^= 0x01010040;                         /* depth 1, fanout 1, no key, 64 bytes */
    for (; n - i > 128; i += 128) blake_blk(h, p + i, i + 128, 0);
    memset(tail, 0, sizeof tail);
    if (n - i) memcpy(tail, p + i, n - i);
    blake_blk(h, tail, n, 1);
    for (int k = 0; k < 64; k++) out[k] = (unsigned char)(h[k / 8] >> (8 * (k % 8)));
}

/* ---- Ed25519: numbers modulo 2^255 - 19 ---- */

typedef int64_t Fe[16];
typedef struct { Fe x, y, z, t; } Pt;           /* extended coordinates */

static const Fe FE0 = { 0 }, FE1 = { 1 };
static const Fe FD = { 0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                       0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203 };          /* the curve's d */
static const Fe FD2 = { 0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                        0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406 };         /* 2 d */
static const Fe FX = { 0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                       0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169 };          /* the base point */
static const Fe FY = { 0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                       0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666 };
static const Fe FI = { 0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
                       0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83 };          /* sqrt(-1) */

static void fe_carry(Fe o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += 1LL << 16;
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

static void fe_add(Fe o, const Fe a, const Fe b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void fe_sub(Fe o, const Fe a, const Fe b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void fe_mul(Fe o, const Fe a, const Fe b)
{
    int64_t t[31] = { 0 };
    for (int i = 0; i < 16; i++) for (int k = 0; k < 16; k++) t[i + k] += a[i] * b[k];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    memcpy(o, t, sizeof(Fe));
    fe_carry(o);
    fe_carry(o);
}

static void fe_pack(unsigned char *o, const Fe n)
{
    Fe t, m;
    memcpy(t, n, sizeof t);
    fe_carry(t);
    fe_carry(t);
    fe_carry(t);
    for (int j = 0; j < 2; j++) {               /* minus p where it still fits */
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int below = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        if (!below) memcpy(t, m, sizeof t);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = (unsigned char)(t[i] & 0xff);
        o[2 * i + 1] = (unsigned char)(t[i] >> 8);
    }
}

static void fe_unpack(Fe o, const unsigned char *n)
{
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static int fe_same(const Fe a, const Fe b)
{
    unsigned char c[32], d[32];
    fe_pack(c, a);
    fe_pack(d, b);
    return !memcmp(c, d, 32);
}

static int fe_odd(const Fe a)
{
    unsigned char d[32];
    fe_pack(d, a);
    return d[0] & 1;
}

/* a^(2^top - 1 ...): square and multiply over the exponents p - 2 (inverse) and (p - 5) / 8 (root), whose bits are ones
 * but for the few named by skip1 and skip2 */
static void fe_pow(Fe o, const Fe a, int top, int skip1, int skip2)
{
    Fe c;
    memcpy(c, a, sizeof c);
    for (int i = top; i >= 0; i--) {
        fe_mul(c, c, c);
        if (i != skip1 && i != skip2) fe_mul(c, c, a);
    }
    memcpy(o, c, sizeof c);
}

/* the negative of the point packed in p; 0 when p is no point of the curve */
static int pt_unpack_neg(Pt *r, const unsigned char p[32])
{
    Fe t, chk, num, den, den2, den4, den6;
    memcpy(r->z, FE1, sizeof(Fe));
    fe_unpack(r->y, p);
    fe_mul(num, r->y, r->y);
    fe_mul(den, num, FD);
    fe_sub(num, num, r->z);
    fe_add(den, r->z, den);
    fe_mul(den2, den, den);
    fe_mul(den4, den2, den2);
    fe_mul(den6, den4, den2);
    fe_mul(t, den6, num);
    fe_mul(t, t, den);
    fe_pow(t, t, 250, 1, -1);
    fe_mul(t, t, num);
    fe_mul(t, t, den);
    fe_mul(t, t, den);
    fe_mul(r->x, t, den);
    fe_mul(chk, r->x, r->x);
    fe_mul(chk, chk, den);
    if (!fe_same(chk, num)) fe_mul(r->x, r->x, FI);
    fe_mul(chk, r->x, r->x);
    fe_mul(chk, chk, den);
    if (!fe_same(chk, num)) return 0;
    if (fe_odd(r->x) == p[31] >> 7) fe_sub(r->x, FE0, r->x);
    fe_mul(r->t, r->x, r->y);
    return 1;
}

static void pt_add(Pt *p, const Pt *q)
{
    Fe a, b, c, d, t, e, f, g, h;
    fe_sub(a, p->y, p->x);
    fe_sub(t, q->y, q->x);
    fe_mul(a, a, t);
    fe_add(b, p->x, p->y);
    fe_add(t, q->x, q->y);
    fe_mul(b, b, t);
    fe_mul(c, p->t, q->t);
    fe_mul(c, c, FD2);
    fe_mul(d, p->z, q->z);
    fe_add(d, d, d);
    fe_sub(e, b, a);
    fe_sub(f, d, c);
    fe_add(g, d, c);
    fe_add(h, b, a);
    fe_mul(p->x, e, f);
    fe_mul(p->y, h, g);
    fe_mul(p->z, g, f);
    fe_mul(p->t, e, h);
}

/* r = s q, s little-endian */
static void pt_mul(Pt *r, const Pt *q, const unsigned char *s)
{
    memset(r, 0, sizeof *r);
    memcpy(r->y, FE1, sizeof(Fe));
    memcpy(r->z, FE1, sizeof(Fe));
    for (int i = 255; i >= 0; i--) {
        Pt two = *r;
        pt_add(r, &two);
        if ((s[i / 8] >> (i % 8)) & 1) pt_add(r, q);
    }
}

static void pt_pack(unsigned char *o, const Pt *p)
{
    Fe inv, x, y;
    fe_pow(inv, p->z, 253, 2, 4);
    fe_mul(x, p->x, inv);
    fe_mul(y, p->y, inv);
    fe_pack(o, y);
    o[31] ^= (unsigned char)(fe_odd(x) << 7);
}

/* the order of the base point, 2^252 + 27742317777372353535851937790883648493, little-endian */
static const unsigned char ORDER[32] = { 0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde,
                                         0xf9, 0xde, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10 };

/* a 512-bit hash modulo ORDER: one bit at a time, r = 2 r + bit, minus ORDER where it fits */
static void order_reduce(unsigned char out[32], const unsigned char h[64])
{
    unsigned char r[33] = { 0 };
    for (int i = 511; i >= 0; i--) {
        unsigned carry = (h[i / 8] >> (i % 8)) & 1;
        for (int k = 0; k < 33; k++) { unsigned v = r[k] * 2u + carry; r[k] = (unsigned char)v; carry = v >> 8; }
        unsigned char m[33];
        int borrow = 0;
        for (int k = 0; k < 33; k++) {
            int v = r[k] - (k < 32 ? ORDER[k] : 0) - borrow;
            borrow = v < 0;
            m[k] = (unsigned char)v;
        }
        if (!borrow) memcpy(r, m, sizeof r);
    }
    memcpy(out, r, 32);
}

#define ED_MSG_MAX 1200                         /* the hash of a file (64) or a signature with its comment */

int ed25519_verify(const unsigned char sig[64], const void *m, size_t n, const unsigned char pk[32])
{
    unsigned char buf[64 + ED_MSG_MAX], h[64], k[32], got[32];
    Pt a, base, ka, r;
    if (n > ED_MSG_MAX) return 0;
    for (int i = 31; ; i--) {                   /* S below the order: every signature has one form only (RFC 8032) */
        if (sig[32 + i] < ORDER[i]) break;
        if (sig[32 + i] > ORDER[i] || i == 0) return 0;
    }
    if (!pt_unpack_neg(&a, pk)) return 0;
    memcpy(buf, sig, 32);
    memcpy(buf + 32, pk, 32);
    if (n) memcpy(buf + 64, m, n);
    sha512(buf, 64 + n, h);
    order_reduce(k, h);
    memcpy(base.x, FX, sizeof(Fe));
    memcpy(base.y, FY, sizeof(Fe));
    memcpy(base.z, FE1, sizeof(Fe));
    fe_mul(base.t, FX, FY);
    pt_mul(&r, &base, sig + 32);
    pt_mul(&ka, &a, k);
    pt_add(&r, &ka);                            /* S B - k A must be R */
    pt_pack(got, &r);
    return !memcmp(got, sig, 32);
}

/* ---- the minisign file ---- */

/* the next line of *p without its line end into out; 0 when there is none or it is too long */
static int line(const char **p, char *out, size_t n)
{
    size_t k = strcspn(*p, "\r\n");
    if (!**p || k >= n) return 0;
    memcpy(out, *p, k);
    out[k] = 0;
    *p += k;
    if (**p == '\r') (*p)++;
    if (**p == '\n') (*p)++;
    return 1;
}

int minisig_verify(const char *pubkey, const void *msg, size_t n, const char *sig, char *comment, size_t cn)
{
    static const char TC[] = "trusted comment: ";
    unsigned char key[42], s[74], global[64 + 1024], g[64], h[64];
    char l[1100];
    const char *p = sig ? sig : "";
    if (comment && cn) comment[0] = 0;
    if (!pubkey || base64_dec(pubkey, key, sizeof key) != 42 || key[0] != 'E' || key[1] != 'd') return MSIG_KEY;
    if (!line(&p, l, sizeof l) || strncmp(l, "untrusted comment:", 18)) return MSIG_FORMAT;
    if (!line(&p, l, sizeof l) || base64_dec(l, s, sizeof s) != 74 || s[0] != 'E' || s[1] != 'D') return MSIG_FORMAT;
    if (memcmp(s + 2, key + 2, 8)) return MSIG_OTHER_KEY;
    if (!line(&p, l, sizeof l) || strncmp(l, TC, sizeof TC - 1)) return MSIG_FORMAT;
    const char *text = l + sizeof TC - 1;
    size_t k = strlen(text);
    char g64[128];
    if (k > 1024 || !line(&p, g64, sizeof g64) || base64_dec(g64, g, sizeof g) != 64) return MSIG_FORMAT;
    blake2b512(msg, n, h);
    if (!ed25519_verify(s + 10, h, sizeof h, key + 10)) return MSIG_BAD;
    memcpy(global, s + 10, 64);
    memcpy(global + 64, text, k);
    if (!ed25519_verify(g, global, 64 + k, key + 10)) return MSIG_BAD_COMMENT;
    if (comment && cn) snprintf(comment, cn, "%s", text);
    return MSIG_OK;
}
#endif
