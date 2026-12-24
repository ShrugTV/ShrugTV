/*
 * Minimal crypto for the companion (crypto.h, companion.md 9): SHA-1 (WebSocket accept key, RFC 6455), SHA-256
 * (device keys), CRC-32 exactly as java.util.zip.CRC32 (the ?v= cache busters and ETags, companion.md 3.3), base64,
 * lowercase hex and random bytes. Plain textbook code, no OpenSSL (the TV's libcrypto is only reached through curl).
 * Test vectors: tests/test_crypto.c.
 */
#include "crypto.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void put_be(uint32_t v, unsigned char *o) { o[0] = (unsigned char)(v >> 24); o[1] = (unsigned char)(v >> 16); o[2] = (unsigned char)(v >> 8); o[3] = (unsigned char)v; }

/* Feeds message + padding block by block to fn */
static void md_blocks(const void *d, size_t n, void (*fn)(uint32_t *h, const unsigned char *blk), uint32_t *h)
{
    const unsigned char *p = d;
    size_t i = 0;
    for (; i + 64 <= n; i += 64) fn(h, p + i);
    unsigned char tail[128];
    size_t r = n - i;
    memset(tail, 0, sizeof tail);
    memcpy(tail, p + i, r);
    tail[r] = 0x80;
    size_t total = r + 9 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++) tail[total - 1 - k] = (unsigned char)(bits >> (8 * k));
    fn(h, tail);
    if (total == 128) fn(h, tail + 64);
}

static void sha1_blk(uint32_t *h, const unsigned char *b)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (bb & c) | (~bb & d); k = 0x5A827999; }
        else if (i < 40) { f = bb ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (bb & c) | (bb & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = bb ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = ROL(a, 5) + f + e + k + w[i];
        e = d; d = c; c = ROL(bb, 30); bb = a; a = t;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e;
}

void sha1(const void *d, size_t n, unsigned char out[20])
{
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    md_blocks(d, n, sha1_blk, h);
    for (int i = 0; i < 5; i++) put_be(h[i], out + 4 * i);
}

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2
};

static void sha256_blk(uint32_t *h, const unsigned char *b)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = bb; bb = a; a = t1 + t2;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha256(const void *d, size_t n, unsigned char out[32])
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    md_blocks(d, n, sha256_blk, h);
    for (int i = 0; i < 8; i++) put_be(h[i], out + 4 * i);
}

void sha256_init(Sha256 *s)
{
    static const uint32_t H[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, H, sizeof H);
    s->n = 0;
}

void sha256_add(Sha256 *s, const void *d, size_t n)
{
    const unsigned char *p = d;
    size_t have = (size_t)(s->n % 64);
    s->n += n;
    if (have) {
        size_t k = 64 - have < n ? 64 - have : n;
        if (k) memcpy(s->buf + have, p, k);
        if (have + k < 64) return;
        sha256_blk(s->h, s->buf);
        p += k;
        n -= k;
    }
    for (; n >= 64; p += 64, n -= 64) sha256_blk(s->h, p);
    if (n) memcpy(s->buf, p, n);
}

void sha256_end(Sha256 *s, unsigned char out[32])
{
    unsigned char tail[72] = { 0x80 };
    size_t have = (size_t)(s->n % 64), pad = (have < 56 ? 56 : 120) - have;
    uint64_t bits = s->n * 8;
    for (int k = 0; k < 8; k++) tail[pad + 7 - (size_t)k] = (unsigned char)(bits >> (8 * k));
    sha256_add(s, tail, pad + 8);
    for (int i = 0; i < 8; i++) put_be(s->h[i], out + 4 * i);
}

uint32_t crc32_java(const void *d, size_t n)
{
    static uint32_t table[256];
    static volatile int ready;
    if (!ready) {   /* idempotent, so two threads racing here only compute the same table twice */
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
            table[i] = c;
        }
        ready = 1;
    }
    const unsigned char *p = d;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int base64_enc(const void *d, size_t n, char *out, size_t cap)
{
    const unsigned char *p = d;
    size_t need = (n + 2) / 3 * 4;
    if (need + 1 > cap) return -1;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[o++] = B64[v >> 18];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? B64[v & 63] : '=';
    }
    out[o] = 0;
    return (int)o;
}

/* Standard alphabet; whitespace (line breaks of MIME bodies) is skipped, decoding stops at the first '='.
 * Any other character, or more bytes than cap, gives -1. */
int base64_dec(const char *s, unsigned char *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    if (!s) return -1;
    for (; *s && *s != '='; s++) {
        if (*s == '\n' || *s == '\r' || *s == ' ' || *s == '\t') continue;
        const char *k = strchr(B64, *s);
        if (!k) return -1;
        acc = acc << 6 | (uint32_t)(k - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (unsigned char)(acc >> bits);
        }
    }
    return (int)o;
}

void hex_lower(const void *d, size_t n, char *out)
{
    static const char H[] = "0123456789abcdef";
    const unsigned char *p = d;
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = H[p[i] >> 4];
        out[2 * i + 1] = H[p[i] & 15];
    }
    out[2 * n] = 0;
}

int rand_bytes(void *out, size_t n)
{
#ifdef _WIN32
    static BOOLEAN (WINAPI *gen)(PVOID, ULONG);
    if (!gen) {
        HMODULE h = LoadLibraryA("advapi32.dll");
        if (h) *(FARPROC *)&gen = GetProcAddress(h, "SystemFunction036");
    }
    return gen && gen(out, (ULONG)n) ? 0 : -1;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    size_t got = fread(out, 1, n, f);
    fclose(f);
    return got == n ? 0 : -1;
#endif
}
