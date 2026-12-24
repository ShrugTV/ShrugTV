/* LINK: updver.c minisig.c crypto.c */
/* Unit test of the update download (src/services/updget.c) against a made-up server: pieces,
 * broken lines, a server without Range, and everything that must not end in an installation.
 * python tools/build.py test --only test_updget */
#define SDL_MAIN_HANDLED
#include "clock.h"
#include "crypto.h"
#include "log.h"
#include "net.h"
#include "updget.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static char path[600];         /* in TEMP, a name of this run */
#define BASE "http://release/v9/"
#define SIZE 5000000L

static Uint32 clock_ms;
Uint32 now_ms(void) { return clock_ms; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

/* ---- the server ---- */

#include "fixtures/P38/updget_release.h"

static struct {
    const char *sums, *sig;
    unsigned char *file;
    long size;
    int no_range;           /* 200 with everything */
    int breaks;             /* that many requests of the file get no answer */
    int slow_ms;            /* time each piece takes */
    int requests, longest;  /* of the file; the longest piece asked for */
    UpgState *cancel_at;    /* sets cancel ... */
    int cancel_after;       /* ... in this request of the file */
} srv;

static int answer(Buf *b, long status, const void *d, long n)
{
    b->status = status;
    b->data = malloc((size_t)n + 1);
    memcpy(b->data, d, (size_t)n);
    b->data[n] = 0;
    b->len = (size_t)n;
    return 0;
}

void buf_free(Buf *b) { free(b->data); memset(b, 0, sizeof *b); }

int net_request_cancel(const char *url, const NetOpts *o, const volatile int *cancel, Buf *out)
{
    const char *name = url + strlen(BASE);
    memset(out, 0, sizeof *out);
    if (strncmp(url, BASE, strlen(BASE)) || *cancel) return -1;
    if (!strcmp(name, "SHA256SUMS")) return srv.sums ? answer(out, 200, srv.sums, (long)strlen(srv.sums)) : answer(out, 404, "x", 1);
    if (!strcmp(name, "SHA256SUMS.minisig")) return srv.sig ? answer(out, 200, srv.sig, (long)strlen(srv.sig)) : answer(out, 404, "x", 1);
    if (strcmp(name, "app.bin")) return answer(out, 404, "x", 1);
    long from = 0, to = 0;
    srv.requests++;
    for (int i = 0; o->headers && o->headers[i]; i++) sscanf(o->headers[i], "Range: bytes=%ld-%ld", &from, &to);
    if (srv.cancel_at && srv.requests >= srv.cancel_after) { srv.cancel_at->cancel = 1; return -1; }
    if (srv.breaks > 0) { srv.breaks--; return -1; }
    clock_ms += (Uint32)srv.slow_ms;
    if (srv.no_range) return srv.size > o->max_bytes ? -1 : answer(out, 200, srv.file, srv.size);
    if (from >= srv.size) return answer(out, 416, "", 0);
    if (to - from + 1 > srv.longest) srv.longest = (int)(to - from + 1);
    if (to >= srv.size) to = srv.size - 1;
    return answer(out, 206, srv.file + from, to - from + 1);
}

/* ---- */

static int steps;
static void step(void *ud) { (void)ud; steps++; }

static UpgResult run(UpgState *st, const char *name)
{
    unsigned char sha[32];
    memset(st, 0, sizeof *st);
    st->progress = step;
    steps = srv.requests = srv.longest = 0;
    remove(path);
    UpgResult r = upg_fetch(BASE, name, REL_KEY, path, st, sha);
    if (r == UPG_OK) {                              /* the file is there, whole, and the checksum its own */
        unsigned char h[32];
        long n = 0;
        FILE *f = fopen(path, "rb");
        unsigned char *d = malloc((size_t)SIZE + 1);
        if (f) { n = (long)fread(d, 1, (size_t)SIZE + 1, f); fclose(f); }
        sha256(d, (size_t)n, h);
        CHECK(n == srv.size && !memcmp(d, srv.file, (size_t)n) && !memcmp(h, sha, 32));
        free(d);
    }
    return r;
}

static int left_over(void)
{
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static void reset(void)
{
    memset(&srv, 0, sizeof srv);
    srv.sums = REL_SUMS;
    srv.sig = REL_SIG;
    srv.size = SIZE;
    static unsigned char file[SIZE + 1];
    for (long i = 0; i < SIZE; i++) file[i] = (unsigned char)(i * 7 + (i >> 11));
    srv.file = file;
}

int main(void)
{
    UpgState st;
    const char *tmp = getenv("TEMP");
    if (!tmp || !*tmp) tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(path, sizeof path, "%s/shrug_test_updget_%ld.bin", tmp, (long)time(NULL));
    /* fast line: the pieces grow from 1 MB, five million bytes in three */
    reset();
    CHECK(run(&st, "app.bin") == UPG_OK && st.total == SIZE && st.got == SIZE);
    CHECK(srv.requests == 3 && steps == 3 && srv.longest == 2 << 20);
    /* slow line: they shrink to 256 KB */
    reset();
    srv.slow_ms = 9000;
    CHECK(run(&st, "app.bin") == UPG_OK && srv.longest == 1 << 20 && srv.requests > 10);
    /* a broken line costs one request, nothing more */
    reset();
    srv.breaks = 1;
    CHECK(run(&st, "app.bin") == UPG_OK && srv.requests == 4);
    /* a server that ignores Range: everything in one answer */
    reset();
    srv.no_range = 1;
    srv.size = 1000;
    srv.sums = REL_SUMS_SMALL;
    srv.sig = REL_SIG_SMALL;
    CHECK(run(&st, "app.bin") == UPG_OK && srv.requests == 1 && st.got == 1000);
    /* sizes that are not in the signed comment: the end of the file ends it */
    reset();
    srv.sums = REL_SUMS_NOSIZE;
    srv.sig = REL_SIG_NOSIZE;
    CHECK(run(&st, "app.bin") == UPG_OK && st.total == 0 && st.got == SIZE);

    /* what must not pass: one changed byte, a shorter file, a longer one */
    reset();
    srv.file[4000000] ^= 1;
    CHECK(run(&st, "app.bin") == UPG_CHECKSUM && !left_over());
    reset();
    srv.size = SIZE - 1;
    CHECK(run(&st, "app.bin") == UPG_CHECKSUM && !left_over());
    reset();
    srv.size = SIZE + 1;
    srv.sums = REL_SUMS_NOSIZE;
    srv.sig = REL_SIG_NOSIZE;
    CHECK(run(&st, "app.bin") == UPG_CHECKSUM && !left_over());
    /* no list, no signature, a list somebody else wrote, one without this file: the file is not even asked for */
    reset();
    srv.sums = NULL;
    CHECK(run(&st, "app.bin") == UPG_NO_FILE && !srv.requests);
    reset();
    srv.sig = NULL;
    CHECK(run(&st, "app.bin") == UPG_NO_FILE && !srv.requests);
    reset();
    srv.sums = REL_SUMS_NOSIZE;
    CHECK(run(&st, "app.bin") == UPG_SIGNATURE && !srv.requests && !left_over());
    reset();
    CHECK(run(&st, "other.bin") == UPG_NO_FILE && !srv.requests);
    /* listed, but the file is missing on the server */
    reset();
    CHECK(run(&st, "gone.bin") == UPG_NO_FILE && !left_over());
    /* a folder that does not exist */
    reset();
    unsigned char sha[32];
    memset(&st, 0, sizeof st);
    CHECK(upg_fetch(BASE, "app.bin", REL_KEY, "no/such/folder/x", &st, sha) == UPG_DISK);
    /* "Cancel" in the second piece: over at once, the half file is gone */
    reset();
    srv.cancel_at = &st;
    srv.cancel_after = 2;
    CHECK(run(&st, "app.bin") == UPG_CANCELLED && srv.requests == 2 && !left_over());
    remove(path);

    printf("test_updget: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
