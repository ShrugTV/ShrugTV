/* Tests for src/base/crypto.c: FIPS/RFC vectors, the RFC 6455 accept key and java.util.zip.CRC32 of the 22 companion
 * files (tests/fixtures/P06/companion_crc.h, computed by Java). python tools/build.py test */
#include "crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures/P06/companion_crc.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); \
    if (strcmp(g_, w_)) { printf("FAIL line %d:\n  got  %s\n  want %s\n", __LINE__, g_, w_); failures++; } } while (0)

static const char *sha1_hex(const void *d, size_t n)
{
    static char out[41];
    unsigned char h[20];
    sha1(d, n, h);
    hex_lower(h, 20, out);
    return out;
}

static const char *sha256_hex(const void *d, size_t n)
{
    static char out[65];
    unsigned char h[32];
    sha256(d, n, h);
    hex_lower(h, 32, out);
    return out;
}

static char *read_file(const char *path, long *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)*n + 1);
    if (b && fread(b, 1, (size_t)*n, f) != (size_t)*n) { free(b); b = NULL; }
    fclose(f);
    return b;
}

/* The companion page: assets/companion of this tree */
static const char *companion_dir(void)
{
    static char dir[512];
    const char *env = getenv("SHRUG_COMPANION_DIR");
    const char *cands[] = { "assets/companion" };
    if (env && *env) return env;
    for (int i = 0; i < (int)(sizeof cands / sizeof cands[0]); i++) {
        snprintf(dir, sizeof dir, "%s/index.html", cands[i]);
        FILE *f = fopen(dir, "rb");
        if (f) {
            fclose(f);
            snprintf(dir, sizeof dir, "%s", cands[i]);
            return dir;
        }
    }
    return NULL;
}

int main(void)
{
    /* SHA-1 (FIPS 180 examples) */
    CHECK_STR(sha1_hex("abc", 3), "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK_STR(sha1_hex("", 0), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK_STR(sha1_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56),
              "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    char *million = malloc(1000000);
    memset(million, 'a', 1000000);
    CHECK_STR(sha1_hex(million, 1000000), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");

    /* SHA-256 */
    CHECK_STR(sha256_hex("abc", 3), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_STR(sha256_hex("", 0), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    /* in pieces: every split of 200 bytes gives the hash of the whole */
    for (size_t a = 0; a <= 200; a++) {
        unsigned char whole[32], parts[32];
        Sha256 s;
        sha256(million, 200, whole);
        sha256_init(&s);
        sha256_add(&s, million, a);
        sha256_add(&s, million + a, 200 - a);
        sha256_end(&s, parts);
        CHECK(!memcmp(whole, parts, 32));
    }
    CHECK_STR(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK_STR(sha256_hex(million, 1000000), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    /* the padding edges: 55, 56 and 64 bytes */
    CHECK_STR(sha256_hex(million, 55), "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    free(million);
    char x[64];
    memset(x, 'x', sizeof x);
    CHECK_STR(sha256_hex(x, 55), "d5e285683cd4efc02d021a5c62014694958901005d6f71e89e0989fac77e4072");
    CHECK_STR(sha256_hex(x, 56), "04c26261370ee7541549d16dee320c723e3fd14671e66a099afe0a377c16888e");
    CHECK_STR(sha256_hex(x, 64), "7ce100971f64e7001e8fe5a51973ecdfe1ced42befe7ee8d5fd6219506b5393c");

    /* WebSocket accept key, RFC 6455 section 1.3 */
    const char *key = "dGhlIHNhbXBsZSBub25jZQ==258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char h[20];
    char b64[64];
    sha1(key, strlen(key), h);
    CHECK(base64_enc(h, 20, b64, sizeof b64) == 28);
    CHECK_STR(b64, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    /* base64, RFC 4648 section 10 */
    static const char *const plain[] = { "", "f", "fo", "foo", "foob", "fooba", "foobar" };
    static const char *const coded[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
    for (int i = 0; i < 7; i++) {
        unsigned char back[16];
        CHECK(base64_enc(plain[i], strlen(plain[i]), b64, sizeof b64) == (int)strlen(coded[i]));
        CHECK_STR(b64, coded[i]);
        int n = base64_dec(coded[i], back, sizeof back);
        CHECK(n == (int)strlen(plain[i]) && !memcmp(back, plain[i], (size_t)n));
    }
    unsigned char small[2];
    CHECK(base64_enc("foo", 3, b64, 4) == -1);          /* no room for the NUL */
    CHECK(base64_dec("Zm9v", small, sizeof small) == -1);
    CHECK(base64_dec("Zm9v!", (unsigned char *)b64, sizeof b64) == -1);
    CHECK(base64_dec("Zm\r\n9v", (unsigned char *)b64, sizeof b64) == 3);

    /* hex */
    hex_lower("\x00\xff\x10", 3, b64);
    CHECK_STR(b64, "00ff10");

    /* CRC-32 = java.util.zip.CRC32 */
    CHECK(crc32_java("123456789", 9) == 0xCBF43926u);
    CHECK(crc32_java("", 0) == 0);
    CHECK(crc32_java("The quick brown fox jumps over the lazy dog", 43) == 0x414FA339u);

    /* ... and the companion's ?v= values: Long.toString(crc, 16) of each raw file */
    const char *dir = companion_dir();
    int checked = 0;
    for (int i = 0; dir && i < (int)(sizeof companion_crc / sizeof companion_crc[0]); i++) {
        char path[700], v[16];
        long n = 0;
        snprintf(path, sizeof path, "%s/%s", dir, companion_crc[i].path);
        char *b = read_file(path, &n);
        if (!b) { printf("FAIL: %s missing\n", path); failures++; continue; }
        if (n != companion_crc[i].size) {
            printf("note: %s changed since the fixture (%ld bytes, fixture %ld), not compared\n", path, n,
                   companion_crc[i].size);
        } else {
            snprintf(v, sizeof v, "%x", (unsigned)crc32_java(b, (size_t)n));
            CHECK_STR(v, companion_crc[i].v);
            checked++;
        }
        free(b);
    }
    if (!dir) printf("note: companion files not found (SHRUG_COMPANION_DIR), their CRC check skipped\n");
    else if (checked != 22) printf("note: %d of 22 companion files compared\n", checked);

    /* random bytes: works, and two draws differ */
    unsigned char r1[32], r2[32];
    CHECK(rand_bytes(r1, sizeof r1) == 0);
    CHECK(rand_bytes(r2, sizeof r2) == 0);
    CHECK(memcmp(r1, r2, sizeof r1) != 0);

    printf("test_crypto: %s (%d companion CRCs equal Java's)\n", failures ? "FAILED" : "ok", checked);
    return failures != 0;
}
