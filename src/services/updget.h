/*
 * Fetches and checks the file of a release. Blocking, for a worker thread:
 *   1. SHA256SUMS and SHA256SUMS.minisig of that version; the signature must fit UPDATE_PUBKEY (update_key.h);
 *   2. the line of `name` in it. The name carries the version, so an older signed list cannot stand in for a newer one;
 *   3. the file itself in pieces (Range), so it never lies in memory as a whole, a broken line costs one piece and
 *      "Cancel" acts at once;
 *   4. its SHA-256. A file that does not fit is deleted.
 */
#ifndef SHRUG_UPDGET_H
#define SHRUG_UPDGET_H

#include "update.h"

#include <stddef.h>

typedef enum {
    UPG_OK = 0,
    UPG_CANCELLED,
    UPG_NET,            /* no answer, or the line broke for good */
    UPG_NO_FILE,        /* the release lacks the list, its signature or the file */
    UPG_SIGNATURE,      /* the list is not signed with the key of this app */
    UPG_CHECKSUM,       /* the file is not the one on the list */
    UPG_DISK            /* the file could not be written */
} UpgResult;

typedef struct {
    volatile int cancel;                /* set by the owner, any thread */
    volatile long got, total;           /* bytes; total 0 = not known */
    void (*progress)(void *ud);         /* worker thread, after each piece; may be NULL */
    void *ud;
} UpgState;

/* base: the address of the release's files, ending in '/'. path: where the file goes (its folder exists). sha: takes the
 * checksum of the file on UPG_OK. */
UpgResult upg_fetch(const char *base, const char *name, const char *pubkey, const char *path, UpgState *st,
                    unsigned char sha[32]);
const char *upg_name(UpgResult r);      /* for the log */

#endif
