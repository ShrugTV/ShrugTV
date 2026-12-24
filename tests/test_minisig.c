/* LINK: crypto.c */
/* Unit test of the release signature check (src/base/minisig.c): the RFC 8032 and RFC 7693 vectors,
 * the ones of tests/fixtures/P38/minisig_vec.h, and what must not pass.
 * python tools/build.py test --only test_minisig */
#include "crypto.h"
#include "minisig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures/P38/minisig_vec.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static void bin(const char *hex, unsigned char *out)
{
    for (unsigned v; sscanf(hex, "%2x", &v) == 1; hex += 2) *out++ = (unsigned char)v;
}

static int ed(const char *pk, const char *msg_hex, const char *sig)
{
    unsigned char p[32], s[64], m[64];
    bin(pk, p);
    bin(sig, s);
    bin(msg_hex, m);
    return ed25519_verify(s, m, strlen(msg_hex) / 2, p);
}

static void hashes(void)
{
    unsigned char pat[600], h[64], c[32];
    char hex[129];
    Sha256 a, b;
    sha512("abc", 3, h);
    hex_lower(h, 64, hex);
    CHECK(!strcmp(hex, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                       "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"));
    blake2b512("abc", 3, h);                                                            /* RFC 7693, appendix A */
    hex_lower(h, 64, hex);
    CHECK(!strcmp(hex, "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
                       "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"));
    for (int i = 0; i < 600; i++) pat[i] = (unsigned char)(i % 251);
    sha256_init(&a);
    sha256_init(&b);
    for (int i = 0; i < 600; i++) {                                                     /* every block boundary */
        sha512(pat, (size_t)i, h);
        sha256_add(&a, h, 64);
        blake2b512(pat, (size_t)i, h);
        sha256_add(&b, h, 64);
    }
    sha256_end(&a, c);
    hex_lower(c, 32, hex);
    CHECK(!strcmp(hex, SHA512_CHAIN));
    sha256_end(&b, c);
    hex_lower(c, 32, hex);
    CHECK(!strcmp(hex, BLAKE2B_CHAIN));
}

static void curve(void)
{
    /* RFC 8032, 7.1, TEST 1 to 3 */
    const char *pk = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
    const char *sig = "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf"
                      "5f0595bbe24655141438e7a100b";
    CHECK(ed(pk, "", sig) == 1);
    CHECK(ed("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
             "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb430"
             "2aeeb00d291612bb0c00") == 1);
    CHECK(ed("fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
             "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716e"
             "d28dc027beceea1ec40a") == 1);
    CHECK(ed(pk, "00", sig) == 0);
    /* the same S plus the group order: valid for a careless check, a second signature nobody made */
    CHECK(ed(pk, "", "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                     "4c8c7872aa064e049dbb3013fbf29380d25bf5f0595bbe24655141438e7a101b") == 0);
    /* a key that is no point of the curve; all bytes 0, all bytes ff */
    CHECK(ed("0200000000000000000000000000000000000000000000000000000000000000", "", sig) == 0);
    char z[129];
    memset(z, '0', 128);
    z[128] = 0;
    CHECK(ed(pk, "", z) == 0);
    memset(z, 'f', 128);
    CHECK(ed(pk, "", z) == 0);
    /* RFC test 1 once more with every single bit of the signature turned */
    unsigned char p[32], s[64], pat[600];
    bin(pk, p);
    int passed = 0;
    for (int i = 0; i < 512; i++) {
        bin(sig, s);
        s[i / 8] ^= (unsigned char)(1 << i % 8);
        passed += ed25519_verify(s, "", 0, p);
    }
    CHECK(passed == 0);
    for (int i = 0; i < 600; i++) pat[i] = (unsigned char)(i % 251);
    for (size_t i = 0; i < sizeof ED / sizeof *ED; i++) {
        bin(ED[i].pk, p);
        bin(ED[i].sig, s);
        CHECK(ed25519_verify(s, pat, (size_t)ED[i].len, p) == 1);
        pat[0] ^= 1;
        CHECK(ED[i].len == 0 || ed25519_verify(s, pat, (size_t)ED[i].len, p) == 0);
        pat[0] ^= 1;
        s[2] ^= 4;
        CHECK(ed25519_verify(s, pat, (size_t)ED[i].len, p) == 0);
    }
}

/* the valid signature with one character of line `line` (0-3) changed; c 0 = the line cut away */
static int changed(int line, int pos, char c)
{
    char t[600];
    snprintf(t, sizeof t, "%s", SIG);
    char *p = t;
    for (int i = 0; i < line; i++) p = strchr(p, '\n') + 1;
    if (c) p[pos] = p[pos] == c ? (char)(c + 1) : c;
    else *p = 0;
    return minisig_verify(PUBKEY, SUMS, strlen(SUMS), t, NULL, 0);
}

int main(void)
{
    char comment[200], t[600];
    hashes();
    curve();
    CHECK(minisig_verify(PUBKEY, SUMS, strlen(SUMS), SIG, comment, sizeof comment) == MSIG_OK && !strcmp(comment, COMMENT));
    /* Windows line ends in the .minisig */
    int n = 0;
    for (const char *p = SIG; *p; p++) { if (*p == '\n') t[n++] = '\r'; t[n++] = *p; }
    t[n] = 0;
    CHECK(minisig_verify(PUBKEY, SUMS, strlen(SUMS), t, comment, sizeof comment) == MSIG_OK && !strcmp(comment, COMMENT));
    /* another file, also only shorter */
    CHECK(minisig_verify(PUBKEY, SUMS "x", strlen(SUMS) + 1, SIG, comment, sizeof comment) == MSIG_BAD && !comment[0]);
    CHECK(minisig_verify(PUBKEY, SUMS, strlen(SUMS) - 1, SIG, NULL, 0) == MSIG_BAD);
    /* the key of somebody else, no key, half a key */
    CHECK(minisig_verify(OTHER_PUBKEY, SUMS, strlen(SUMS), SIG, NULL, 0) == MSIG_OTHER_KEY);
    CHECK(minisig_verify("", SUMS, strlen(SUMS), SIG, NULL, 0) == MSIG_KEY);
    CHECK(minisig_verify("RWRURVNULS0t", SUMS, strlen(SUMS), SIG, NULL, 0) == MSIG_KEY);
    /* a changed signature, comment, signature of the comment; missing lines; an error page; the old kind */
    CHECK(changed(0, 25, 'x') == MSIG_OK);                                  /* the untrusted comment may say anything */
    CHECK(changed(1, 40, 'A') == MSIG_BAD);
    CHECK(changed(2, 25, 'x') == MSIG_BAD_COMMENT);
    CHECK(changed(3, 40, 'A') == MSIG_BAD_COMMENT);
    CHECK(changed(1, 0, 0) == MSIG_FORMAT);
    CHECK(changed(2, 0, 0) == MSIG_FORMAT);
    CHECK(changed(3, 0, 0) == MSIG_FORMAT);
    CHECK(minisig_verify(PUBKEY, SUMS, strlen(SUMS), "<html>Not Found</html>", NULL, 0) == MSIG_FORMAT);
    CHECK(minisig_verify(PUBKEY, SUMS, strlen(SUMS), "", NULL, 0) == MSIG_FORMAT);
    CHECK(minisig_verify(PUBKEY, SUMS, strlen(SUMS), SIG_OLD, NULL, 0) == MSIG_FORMAT);

    printf("test_minisig: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
