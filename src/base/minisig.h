/*
 * Checks a minisign signature (https://jedisct1.github.io/minisign/), the one on a release's SHA256SUMS: Ed25519 over
 * the BLAKE2b-512 of the file, plus the second signature that covers the "trusted comment".
 * Verifying only: there is no secret in the app. tests/test_minisig.c holds the vectors.
 * Compiled where the app installs updates itself (Android, Windows, the PC test build), empty on the LG.
 */
#ifndef SHRUG_MINISIG_H
#define SHRUG_MINISIG_H

#include <stddef.h>

enum {
    MSIG_OK = 0,
    MSIG_KEY = -1,          /* no public key, or not one of minisign */
    MSIG_FORMAT = -2,       /* the text is no .minisig file (or the old unhashed kind, minisign -l) */
    MSIG_OTHER_KEY = -3,    /* signed with another key */
    MSIG_BAD = -4,          /* the signature does not fit the message */
    MSIG_BAD_COMMENT = -5   /* ... or not the trusted comment */
};

/* pubkey: the "RW..." line of a minisign public key. sig: the whole .minisig file. comment (may be NULL): takes the
 * trusted comment, only when MSIG_OK. */
int minisig_verify(const char *pubkey, const void *msg, size_t n, const char *sig, char *comment, size_t cn);

/* The parts, for the tests */
void sha512(const void *d, size_t n, unsigned char out[64]);
void blake2b512(const void *d, size_t n, unsigned char out[64]);
int  ed25519_verify(const unsigned char sig[64], const void *m, size_t n, const unsigned char pk[32]);   /* 1 = valid */

#endif
