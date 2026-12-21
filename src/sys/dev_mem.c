/* Memory words of the PC build: what the heap holds after a long scripted run, so growth on the
 * TV (malloc 40 -> 120 MB over 3 h) can be narrowed down without the TV. PC build only (a dev_ file).
 *
 *   mem [<label>]     one log line: heap in use (every busy block of every process heap, HeapWalk), blocks, private
 *                     bytes, working set, and the texture counters of PerfStats (tex img text layer glyph); metrics
 *                     heap_mb, heap_blocks, private_mb, tex_mb, img_mb, text_mb, heap_growth_mb (since "mem mark")
 *   mem mark          remembers the heap in use now, for heap_growth_mb
 *   mem snap          remembers the busy blocks (address and size) of all heaps
 *   mem diff [<n>] [count]   the blocks busy now that were not busy at "mem snap", grouped by size: the n (10) sizes
 *                     with the most bytes (with "count": the most blocks), each with its count and the first bytes of one block (printable as text, else hex);
 *                     metrics heap_new_mb, heap_new_blocks. A leak shows as a size whose count grows with the cycles.
 *
 *   mem sim7tv <users> [<set %> [<emotes>]]   what the 7TV cosmetics of a long evening cost without a socket: per
 *                     user a paint and a badge entitlement (300 paints, 50 badges, cosmetic.create once each) and for
 *                     <set %> (5) of them a personal set of <emotes> (5) emotes, loaded as if the user wrote; user ids
 *                     continue over calls ("mem sim7tv reset" starts a clean channel state)
 *
 * HeapWalk locks one heap at a time; the walk of a 100 MB heap takes a few ms, fine for a script. The UCRT's malloc,
 * SDL's and libcurl's allocations all land in the process heap(s), the software renderer's textures too. */
#include "app.h"
#include "reg.h"
#define SEVENWS_DECLS_ONLY
#include "sevenws.c"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>

typedef struct { const void *p; size_t n; } Blk;

static Blk *snap_v;
static size_t snap_n;
static size_t mark_bytes;
static int marked;

static int blk_cmp(const void *a, const void *b)
{
    const Blk *x = a, *y = b;
    return x->p < y->p ? -1 : x->p > y->p;
}

/* walks every heap of the process; with out != NULL also collects the busy blocks (grown with realloc) */
static void heap_walk(size_t *bytes, size_t *blocks, Blk **out, size_t *nout)
{
    HANDLE hs[64];
    DWORD nh = GetProcessHeaps(64, hs);
    size_t sum = 0, cnt = 0, cap = 0, n = 0;
    Blk *v = NULL;
    for (DWORD i = 0; i < nh && i < 64; i++) {
        if (!HeapLock(hs[i])) continue;
        PROCESS_HEAP_ENTRY e;
        e.lpData = NULL;
        while (HeapWalk(hs[i], &e)) {
            if (!(e.wFlags & PROCESS_HEAP_ENTRY_BUSY)) continue;
            sum += e.cbData;
            cnt++;
            if (!out) continue;
            if (n == cap) {
                size_t c = cap ? cap * 2 : 65536;
                /* HeapAlloc on our own heap would change the walked heap; VirtualAlloc does not */
                Blk *g = VirtualAlloc(NULL, c * sizeof *g, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (!g) break;
                if (v) { memcpy(g, v, n * sizeof *v); VirtualFree(v, 0, MEM_RELEASE); }
                v = g;
                cap = c;
            }
            v[n].p = e.lpData;
            v[n].n = e.cbData;
            n++;
        }
        HeapUnlock(hs[i]);
    }
    *bytes = sum;
    *blocks = cnt;
    if (out) {
        qsort(v, n, sizeof *v, blk_cmp);
        *out = v;
        *nout = n;
    }
}

static void mem_line(const char *label)
{
    size_t bytes = 0, blocks = 0;
    heap_walk(&bytes, &blocks, NULL, NULL);
    PROCESS_MEMORY_COUNTERS_EX pmc;
    memset(&pmc, 0, sizeof pmc);
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc);
    const PerfStats *p = app_perf();
    td_log("mem %s: heap %zu kB in %zu blocks, private %zu kB, ws %zu kB; tex %zu kB img %zu kB text %zu kB "
           "layer %zu kB glyph %zu kB", label, bytes >> 10, blocks, (size_t)pmc.PrivateUsage >> 10,
           (size_t)pmc.WorkingSetSize >> 10, p->tex_bytes >> 10, p->img_bytes >> 10, p->text_bytes >> 10,
           p->layer_bytes >> 10, p->glyph_bytes >> 10);
    td_metric("heap_mb", (double)bytes / 1048576.0);
    td_metric("heap_blocks", (double)blocks);
    td_metric("private_mb", (double)pmc.PrivateUsage / 1048576.0);
    td_metric("tex_mb", (double)p->tex_bytes / 1048576.0);
    td_metric("img_mb", (double)p->img_bytes / 1048576.0);
    td_metric("text_mb", (double)p->text_bytes / 1048576.0);
    td_metric("heap_growth_mb", marked ? ((double)bytes - (double)mark_bytes) / 1048576.0 : 0);
}

static void mark(void)
{
    size_t blocks;
    heap_walk(&mark_bytes, &blocks, NULL, NULL);
    marked = 1;
    td_log("mem mark: heap %zu kB", mark_bytes >> 10);
}

static void snap(void)
{
    if (snap_v) VirtualFree(snap_v, 0, MEM_RELEASE);
    snap_v = NULL;
    size_t bytes, blocks;
    heap_walk(&bytes, &blocks, &snap_v, &snap_n);
    td_log("mem snap: %zu blocks, %zu kB", snap_n, bytes >> 10);
}

typedef struct { size_t size, count, bytes; const void *sample; } Group;

static int by_count;

static int group_cmp(const void *a, const void *b)
{
    const Group *x = a, *y = b;
    size_t u = by_count ? x->count : x->bytes, v = by_count ? y->count : y->bytes;
    return u < v ? 1 : u > v ? -1 : 0;
}

static int new_cmp(const void *a, const void *b)
{
    const Blk *x = a, *y = b;
    return x->n < y->n ? -1 : x->n > y->n;
}

static void sample_text(const void *p, size_t n, char *out, size_t cap)
{
    const unsigned char *b = p;
    size_t k = n < 48 ? n : 48, printable = 0;
    for (size_t i = 0; i < k; i++) printable += b[i] >= 32 && b[i] < 127;
    size_t o = 0;
    if (k && printable * 4 >= k * 3) {
        for (size_t i = 0; i < k && o + 2 < cap; i++) out[o++] = b[i] >= 32 && b[i] < 127 ? (char)b[i] : '.';
    } else {
        for (size_t i = 0; i < k && i < 24 && o + 3 < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%02x", b[i]);
    }
    out[o] = 0;
}

static void diff(int top)
{
    if (!snap_v) { td_fail("mem diff: no mem snap before"); return; }
    Blk *now = NULL;
    size_t n_now = 0, bytes, blocks;
    heap_walk(&bytes, &blocks, &now, &n_now);
    /* blocks of now not in the snapshot (same address and size): compacted to the front of now */
    size_t j = 0, k = 0, new_bytes = 0;
    for (size_t i = 0; i < n_now; i++) {
        while (j < snap_n && snap_v[j].p < now[i].p) j++;
        if (j < snap_n && snap_v[j].p == now[i].p && snap_v[j].n == now[i].n) continue;
        new_bytes += now[i].n;
        now[k++] = now[i];
    }
    qsort(now, k, sizeof *now, new_cmp);
    Group g[512];
    int ng = 0;
    for (size_t i = 0; i < k;) {
        size_t s = now[i].n, c = 0;
        const void *sample = now[i].p;
        while (i < k && now[i].n == s) { c++; i++; }
        Group x = { s, c, s * c, sample };
        if (ng < 512) g[ng++] = x;
        else {                                  /* keep the 512 biggest */
            int m = 0;
            for (int q = 1; q < ng; q++) if (by_count ? g[q].count < g[m].count : g[q].bytes < g[m].bytes) m = q;
            if (by_count ? g[m].count < x.count : g[m].bytes < x.bytes) g[m] = x;
        }
    }
    qsort(g, (size_t)ng, sizeof *g, group_cmp);
    td_log("mem diff: %zu new blocks, %zu kB new (heap %zu kB in %zu blocks, at snap %zu blocks)", k, new_bytes >> 10,
           bytes >> 10, blocks, snap_n);
    for (int i = 0; i < ng && i < top; i++) {
        char t[100];
        sample_text(g[i].sample, g[i].size, t, sizeof t);  /* still busy: the heap may hand it out again, read only */
        td_log("mem diff: %8zu B x %6zu = %7zu kB  %s", g[i].size, g[i].count, g[i].bytes >> 10, t);
    }
    td_metric("heap_new_mb", (double)new_bytes / 1048576.0);
    td_metric("heap_new_blocks", (double)k);
    if (now) VirtualFree(now, 0, MEM_RELEASE);
}
#endif

/* ---- 7TV cosmetics without a socket ---- */
static long sim_next = 1000000;

static void sim7tv(int users, int pct, int emotes)
{
    char *j = malloc(8192 + (size_t)emotes * 400);
    if (!j) return;
    for (int i = 0; i < 300 && sim_next == 1000000; i++) {
        snprintf(j, 8192, "{\"op\":0,\"d\":{\"type\":\"cosmetic.create\",\"body\":{\"object\":{\"id\":\"P%d\","
                 "\"kind\":\"PAINT\",\"data\":{\"id\":\"P%d\",\"function\":\"LINEAR_GRADIENT\",\"stops\":"
                 "[{\"at\":0,\"color\":-1},{\"at\":1,\"color\":255}]}}}}}", i, i);
        sw_7tv_message(j);
        if (i < 50) {
            snprintf(j, 8192, "{\"op\":0,\"d\":{\"type\":\"cosmetic.create\",\"body\":{\"object\":{\"id\":"
                     "\"B%d\",\"kind\":\"BADGE\",\"data\":{\"id\":\"B%d\",\"host\":{\"url\":"
                     "\"//cdn.7tv.app/badge/B%d\",\"files\":[{\"name\":\"2x.webp\",\"format\":\"WEBP\"}]}}}}}}",
                     i, i, i);
            sw_7tv_message(j);
        }
    }
    static const char *const KIND[3] = { "PAINT", "BADGE", "EMOTE_SET" };
    for (int u = 0; u < users; u++) {
        long id = sim_next++;
        int with_set = (int)(id % 100) < pct;
        for (int k = 0; k < (with_set ? 3 : 2); k++) {
            char ref[48];
            if (k == 0) snprintf(ref, sizeof ref, "P%ld", id % 300);
            else if (k == 1) snprintf(ref, sizeof ref, "B%ld", id % 50);
            else snprintf(ref, sizeof ref, "01HSET%020ld", id);
            snprintf(j, 8192, "{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":"
                     "\"%s\",\"ref_id\":\"%s\",\"user\":{\"id\":\"U7\",\"username\":\"someone\",\"connections\":"
                     "[{\"id\":\"%ld\",\"platform\":\"TWITCH\",\"username\":\"someone\"}]}}}}}", KIND[k], ref, id);
            sw_7tv_message(j);
        }
        if (!with_set) continue;
        char set[48];
        snprintf(set, sizeof set, "01HSET%020ld", id);
        size_t o = (size_t)snprintf(j, 64, "{\"emotes\":[");
        for (int e = 0; e < emotes; e++)
            o += (size_t)snprintf(j + o, 400, "%s{\"id\":\"01HEM%ld%03d\",\"name\":\"own%ld_%d\",\"flags\":0,\"data\":"
                                  "{\"animated\":false,\"host\":{\"url\":\"//cdn.7tv.app/emote/01HEM%ld%03d\",\"files\":"
                                  "[{\"name\":\"1x.webp\",\"format\":\"WEBP\",\"width\":32,\"height\":32}]}}}",
                                  e ? "," : "", id, e, id, e, id, e);
        snprintf(j + o, 8, "]}");
        sw_personal_loaded(set, j);
    }
    free(j);
    SwStats st;
    sw_stats(&st);
    td_log("mem sim7tv: users %ld so far, paints %d badges %d entitlements %d sets %d", sim_next - 1000000, st.paints,
           st.badges, st.users, st.sets_loaded);
}

REGISTER_TD("mem", td_mem);
int td_mem(const char *td_args_)
{
#ifdef _WIN32
    char *av[4], buf[128];
    int n = td_args(td_args_, av, 4, buf, sizeof buf);
    if (n >= 2 && !strcmp(av[0], "sim7tv") && !strcmp(av[1], "reset")) {
        sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
        sim_next = 1000000;
    } else if (n >= 2 && !strcmp(av[0], "sim7tv"))
        sim7tv(atoi(av[1]), n >= 3 ? atoi(av[2]) : 5, n >= 4 ? atoi(av[3]) : 5);
    else if (n >= 1 && !strcmp(av[0], "snap")) snap();
    else if (n >= 1 && !strcmp(av[0], "mark")) mark();
    else if (n >= 1 && !strcmp(av[0], "diff")) {
        by_count = n >= 3 && !strcmp(av[2], "count");
        diff(n >= 2 ? atoi(av[1]) : 10);
    }
    else mem_line(n >= 1 ? av[0] : "");
    return 0;
#else
    (void)td_args_;
    td_log("mem: Windows only");
    return 0;
#endif
}
