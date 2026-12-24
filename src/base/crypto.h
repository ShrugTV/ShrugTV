/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/crypto.h.
 * Minimal crypto for the companion (WebSocket accept key, device keys, ETags, pairing tokens). No OpenSSL: the TV's
 * libcrypto 1.0 is only reached through libcurl. Test vectors: tests/test_crypto.c. */
#ifndef SHRUG_CRYPTO_H
#define SHRUG_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

void     sha1(const void *d, size_t n, unsigned char out[20]);
void     sha256(const void *d, size_t n, unsigned char out[32]);
/* v1 append: the same in pieces, for a file that never lies in memory as a whole */
typedef struct { uint32_t h[8]; uint64_t n; unsigned char buf[64]; } Sha256;
void     sha256_init(Sha256 *s);
void     sha256_add(Sha256 *s, const void *d, size_t n);
void     sha256_end(Sha256 *s, unsigned char out[32]);
uint32_t crc32_java(const void *d, size_t n);        /* java.util.zip.CRC32: the companion's ?v= and ETag values */
/* Standard base64 with padding; returns the length written (excluding NUL) or -1 when cap is too small. */
int      base64_enc(const void *d, size_t n, char *out, size_t cap);
int      base64_dec(const char *s, unsigned char *out, size_t cap);   /* bytes or -1 */
void     hex_lower(const void *d, size_t n, char *out);              /* out holds 2n+1 */
/* Cryptographically secure random bytes: /dev/urandom on the TV, RtlGenRandom (loaded at run time) on the PC. */
int      rand_bytes(void *out, size_t n);            /* 0 = ok */

#endif
