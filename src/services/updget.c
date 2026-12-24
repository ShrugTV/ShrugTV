/* See updget.h. Uses only net.h, crypto.h and minisig.h, so tests/test_updget.c runs it against a made-up network. */
#include "updget.h"

#ifdef UPDATE_IN_APP
#include "clock.h"
#include "crypto.h"
#include "log.h"
#include "minisig.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#define TAG "Update"
#define PIECE_MIN   (256L << 10)
#define PIECE_FIRST (1L << 20)
#define PIECE_MAX   (8L << 20)
#define FILE_MAX    (400L << 20)        /* an endless answer must not fill the disk */
#define TRIES       4                   /* per piece: at once, then after 1, 2 and 4 s */

static const char *const NAMES[] = { "ok", "cancelled", "network", "no file", "signature", "checksum", "disk" };

const char *upg_name(UpgResult r) { return NAMES[r]; }

/* fopen for UTF-8 paths: the profile folder of a Windows user may hold any letter */
static FILE *open_file(const char *path)
{
#ifdef _WIN32
    wchar_t w[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024)) return NULL;
    return _wfopen(w, L"wb");
#else
    return fopen(path, "wb");
#endif
}

static void drop_file(const char *path)
{
#ifdef _WIN32
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024)) DeleteFileW(w);
#else
    remove(path);
#endif
}

/* waits, but no longer than the owner wants this download */
static void rest(int ms, const UpgState *st)
{
    for (; ms > 0 && !st->cancel; ms -= 50) {
#ifdef _WIN32
        Sleep(50);
#else
        usleep(50 * 1000);
#endif
    }
}

/* one request, tried again while the network fails; 0 = an answer (b filled) */
static int get(const char *url, const char *range, long max, UpgState *st, Buf *b)
{
    const char *head[] = { "Accept-Encoding: identity", range, NULL };
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = 90000;
    o.max_bytes = max;
    o.headers = head;
    for (int i = 0; i < TRIES && !st->cancel; i++) {
        if (i) rest(500 << i, st);
        memset(b, 0, sizeof *b);
        int rc = net_request_cancel(url, &o, &st->cancel, b);
        if (rc == 0 && b->status < 500) return 0;
        buf_free(b);
    }
    memset(b, 0, sizeof *b);
    return -1;
}

/* a small text file of the release, NUL-terminated by net.c; NULL with *why set */
static char *get_text(const char *base, const char *name, long max, UpgState *st, UpgResult *why)
{
    char url[400];
    Buf b;
    snprintf(url, sizeof url, "%s%s", base, name);
    if (get(url, NULL, max, st, &b) != 0) { *why = st->cancel ? UPG_CANCELLED : UPG_NET; return NULL; }
    if (b.status != 200 || !b.data) {
        LOGW(TAG, "%s: HTTP %ld", name, b.status);
        buf_free(&b);
        *why = UPG_NO_FILE;
        return NULL;
    }
    return b.data;
}

static UpgResult pieces(const char *url, FILE *f, UpgState *st, Sha256 *h)
{
    long piece = PIECE_FIRST, limit = st->total > 0 ? st->total : FILE_MAX;
    for (;;) {
        char range[80];
        Buf b;
        long from = st->got, want = piece;
        if (from >= limit) return st->total > 0 ? UPG_OK : UPG_CHECKSUM;
        if (want > limit - from) want = limit - from;
        snprintf(range, sizeof range, "Range: bytes=%ld-%ld", from, from + want - 1);
        Uint32 t0 = now_ms();
        /* one byte over: a server that ignores Range answers 200 with everything, which is fine for a small file */
        if (get(url, range, want + 1, st, &b) != 0) return st->cancel ? UPG_CANCELLED : UPG_NET;
        int whole = b.status == 200 && from == 0;
        if (b.status == 416 && from > 0 && st->total <= 0) { buf_free(&b); return UPG_OK; }   /* the last piece was full */
        if (!whole && b.status != 206) {
            LOGW(TAG, "Piece at %ld: HTTP %ld", from, b.status);
            buf_free(&b);
            return UPG_NO_FILE;
        }
        size_t n = b.len;
        int wrote = !n || fwrite(b.data, 1, n, f) == n;
        if (wrote) sha256_add(h, b.data, n);
        buf_free(&b);
        if (!wrote) return UPG_DISK;
        st->got = from + (long)n;
        if (st->progress) st->progress(st->ud);
        if (whole || (long)n < want) return st->total > 0 && st->got != st->total ? UPG_CHECKSUM : UPG_OK;
        Uint32 ms = now_ms() - t0;              /* a step of the bar every one to four seconds on any line */
        if (ms < 1000 && piece < PIECE_MAX) piece *= 2;
        else if (ms > 4000 && piece > PIECE_MIN) piece /= 2;
    }
}

UpgResult upg_fetch(const char *base, const char *name, const char *pubkey, const char *path, UpgState *st,
                    unsigned char sha[32])
{
    UpgResult why = UPG_NET;
    unsigned char want[32], got[32];
    char comment[1100], url[400];
    st->got = st->total = 0;
    char *sums = get_text(base, "SHA256SUMS", 64 * 1024, st, &why);
    char *sig = sums ? get_text(base, "SHA256SUMS.minisig", 4 * 1024, st, &why) : NULL;
    if (!sig) { free(sums); return why; }
    int rc = minisig_verify(pubkey, sums, strlen(sums), sig, comment, sizeof comment);
    int listed = rc == MSIG_OK && upd_sums_find(sums, name, want) == 0;
    free(sums);
    free(sig);
    if (rc != MSIG_OK) {
        LOGW(TAG, "SHA256SUMS is not signed with the key of this app (%d)", rc);
        return UPG_SIGNATURE;
    }
    if (!listed) {
        LOGW(TAG, "%s is not in SHA256SUMS", name);
        return UPG_NO_FILE;
    }
    st->got = 0;
    st->total = upd_comment_size(comment, name);
    LOGI(TAG, "Signature valid (%.60s), fetching %s (%ld bytes)", comment, name, st->total);
    FILE *f = open_file(path);
    if (!f) return UPG_DISK;
    Sha256 h;
    sha256_init(&h);
    Uint32 t0 = now_ms();
    snprintf(url, sizeof url, "%s%s", base, name);
    UpgResult r = pieces(url, f, st, &h);
    if (fclose(f) != 0 && r == UPG_OK) r = UPG_DISK;
    sha256_end(&h, got);
    if (r == UPG_OK && memcmp(got, want, 32)) r = UPG_CHECKSUM;
    if (r == UPG_OK) memcpy(sha, want, 32);
    else drop_file(path);
    LOGI(TAG, "%s: %s, %ld bytes in %u ms", name, upg_name(r), st->got, (unsigned)(now_ms() - t0));
    return r;
}
#endif
