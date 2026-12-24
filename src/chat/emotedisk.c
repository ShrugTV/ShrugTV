/*
 * Animated emotes on disk (emotedisk.h): <cache>/anims/<hash of URL and height>.sheet.
 *
 * Why: memory has room for 16 MB of animations, so in a lively chat the same ones went and came again. Measured on the
 * C3 (2026-12-21, one evening): 45 requests with 38 MB for 34 emotes, one of 838 KB five times. The sheet is kept
 * instead of the server's file because it saves the decoding and scaling too, and it is never over 2 MB where the file
 * may have 6.
 *
 * File: Head, the end time of every frame (int32), the pixels (ARGB8888, rows without padding), the magic once more
 * (a file cut or left with holes by a power cut lacks it), all in the byte order of the machine (every target is little
 * endian; another order fails the length check and the file goes).
 *
 * Age: none, an emote's id never gets another picture. Size: over MAX_BYTES or MAX_FILES the longest unused go until
 * KEEP_BYTES and KEEP_FILES are left; a file's time is its last use, to the day.
 */
#include "emotedisk.h"

#include "app.h"
#include "fslist.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#define CACHE_DIR winapp_cache_dir   /* %LOCALAPPDATA%, not the roaming data folder */
#else
#define CACHE_DIR app_data_dir
#endif

#define MAX_BYTES (32LL << 20)
#define KEEP_BYTES (26LL << 20)
#define MAX_FILES 1500               /* the emotes that stand still have a few KB each */
#define KEEP_FILES 1200
#define MAX_SHEET (4u << 20)         /* build_atlas: 2 MB of frames, plus what a last row leaves empty */
#define MAX_FRAMES 256
#define DAY_S 86400

typedef struct {
    char magic[4];
    uint16_t px, w, h, fw, fh, cols, n, pad;
    char url[200];
} Head;

static const char MAGIC[4] = { 'S', 'E', 'A', '1' };

static void dir_path(char *out, size_t n) { fs_join(out, n, CACHE_DIR(), "anims"); }

static void file_path(const char *url, int px, char *out, size_t n)
{
    char dir[512], name[40];
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = url; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    h = (h ^ (unsigned)px) * 1099511628211ULL;
    snprintf(name, sizeof name, "%016llx.sheet", (unsigned long long)h);
    dir_path(dir, sizeof dir);
    fs_join(out, n, dir, name);
}

static int keepable(const char *url)
{
    return url && !strncmp(url, "https://", 8) && strlen(url) < sizeof ((Head *)0)->url;
}

/* A file is only as good as its numbers: every one of them ends up in a copy or a source rectangle */
static int plausible(const Head *h, const char *d, size_t len, const char *url, int px, int max_tex)
{
    if (memcmp(h->magic, MAGIC, 4) || h->px != px || strncmp(h->url, url, sizeof h->url)) return 0;
    if (!h->fw || !h->fh || !h->cols || !h->n || h->n > MAX_FRAMES || h->w > max_tex || h->h > max_tex) return 0;
    if (h->w != (size_t)h->cols * h->fw || h->h < (h->n + h->cols - 1) / h->cols * h->fh) return 0;
    size_t px_bytes = (size_t)h->w * h->h * 4;
    return px_bytes <= MAX_SHEET && len == sizeof *h + (size_t)h->n * 4 + px_bytes + sizeof MAGIC &&
           !memcmp(d + len - sizeof MAGIC, MAGIC, sizeof MAGIC);
}

SDL_Surface *emote_disk_get(const char *url, int px, int max_tex, int *fw, int *fh, int *cols, int *n, int **ends)
{
    if (!keepable(url)) return NULL;
    char path[640];
    file_path(url, px, path, sizeof path);
    FsInfo fi;
    if (fs_info(path, &fi) != 0) return NULL;
    size_t len = 0;
    char *d = fs_read_all(path, &len);
    if (!d) return NULL;
    Head h;
    memset(&h, 0, sizeof h);
    if (len >= sizeof h) memcpy(&h, d, sizeof h);
    int ok = plausible(&h, d, len, url, px, max_tex);
    int *e = ok ? malloc((size_t)h.n * sizeof *e) : NULL;
    for (int i = 0; e && i < h.n; i++) {
        int32_t v;
        memcpy(&v, d + sizeof h + (size_t)i * 4, 4);
        e[i] = v;
        ok = ok && v > (i ? e[i - 1] : 0);
    }
    SDL_Surface *s = e && ok ? SDL_CreateRGBSurfaceWithFormat(0, h.w, h.h, 32, SDL_PIXELFORMAT_ARGB8888) : NULL;
    if (s) {
        const char *rows = d + sizeof h + (size_t)h.n * 4;
        for (int y = 0; y < h.h; y++)
            memcpy((char *)s->pixels + (size_t)y * (size_t)s->pitch, rows + (size_t)y * h.w * 4, (size_t)h.w * 4);
        *fw = h.fw;
        *fh = h.fh;
        *cols = h.cols;
        *n = h.n;
        *ends = e;
        long long now = (long long)time(NULL);
        if (now - fi.mtime > DAY_S) fs_set_mtime(path, now);          /* used today: not the next to go */
    } else {
        free(e);
        if (!ok) fs_remove(path);
    }
    free(d);
    return s;
}

/* ---- io thread ---- */

static long long total = -1;         /* bytes and files in the folder, -1 = not counted in this run */
static int files;

typedef struct { char name[32]; FsInfo i; } File;
typedef struct { File *f; int n, cap; } List;

static int longest_unused_first(const void *a, const void *b)
{
    const File *x = a, *y = b;
    return (x->i.mtime > y->i.mtime) - (x->i.mtime < y->i.mtime);
}

static void add_file(const char *name, const FsInfo *fi, void *ud)
{
    List *l = ud;
    if (strlen(name) >= sizeof l->f->name) return;
    if (l->n == l->cap) {
        File *g = realloc(l->f, (size_t)(l->cap ? l->cap * 2 : 256) * sizeof *g);
        if (!g) return;
        l->f = g;
        l->cap = l->cap ? l->cap * 2 : 256;
    }
    snprintf(l->f[l->n].name, sizeof l->f->name, "%s", name);
    l->f[l->n++].i = *fi;
    total += fi->size;
}

/* Counts the folder; what is over the limits goes, or everything. No folder yet: total stays unknown, so that the next
 * write makes it. */
static void sweep(const char *dir, int all)
{
    List l = { NULL, 0, 0 };
    int gone = 0;
    char path[900];
    total = 0;
    int found = fs_list(dir, add_file, &l) == 0;
    files = l.n;
    if (l.n && (all || total > MAX_BYTES || files > MAX_FILES)) {
        qsort(l.f, (size_t)l.n, sizeof *l.f, longest_unused_first);
        for (int i = 0; i < l.n && (all || total > KEEP_BYTES || files > KEEP_FILES); i++) {
            if (fs_remove(fs_join(path, sizeof path, dir, l.f[i].name)) != 0) continue;
            total -= l.f[i].i.size;
            files--;
            gone++;
        }
    }
    free(l.f);
    if (!found) {
        total = -1;
        return;
    }
    LOGI("anim", "disk: %d emotes, %lld KB, %d removed", files, total / 1024, gone);
}

typedef struct { char path[640]; size_t n; char data[]; } Write;

static void write_file(void *ud)
{
    Write *w = ud;
    char dir[512];
    dir_path(dir, sizeof dir);
    if (total < 0) {
        fs_mkdirs(dir);
        sweep(dir, 0);
    }
    if (fs_write_cache(w->path, w->data, w->n) == 0) {
        total += (long long)w->n;
        files++;
    }
    free(w);
    if (total > MAX_BYTES || files > MAX_FILES) sweep(dir, 0);
}

static void clear_run(void *ud)
{
    (void)ud;
    char dir[512];
    dir_path(dir, sizeof dir);
    sweep(dir, 1);
}

void emote_disk_clear(void) { io_submit(clear_run, NULL); }

void emote_disk_put(const char *url, int px, const SDL_Surface *sheet, int fw, int fh, int cols, int n, const int *ends)
{
    if (!keepable(url) || !sheet || !ends || n < 1 || n > MAX_FRAMES || px < 0 || px > 0xFFFF) return;
    size_t row = (size_t)sheet->w * 4, bytes = row * (size_t)sheet->h;
    size_t len = sizeof(Head) + (size_t)n * 4 + bytes + sizeof MAGIC;
    if (bytes > MAX_SHEET || sheet->w > 0xFFFF || sheet->h > 0xFFFF) return;
    Write *w = malloc(sizeof *w + len);
    if (!w) return;
    file_path(url, px, w->path, sizeof w->path);
    w->n = len;
    Head h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, MAGIC, 4);
    h.px = (uint16_t)px;
    h.w = (uint16_t)sheet->w;
    h.h = (uint16_t)sheet->h;
    h.fw = (uint16_t)fw;
    h.fh = (uint16_t)fh;
    h.cols = (uint16_t)cols;
    h.n = (uint16_t)n;
    snprintf(h.url, sizeof h.url, "%s", url);
    memcpy(w->data, &h, sizeof h);
    char *p = w->data + sizeof h;
    for (int i = 0; i < n; i++, p += 4) {
        int32_t v = ends[i];
        memcpy(p, &v, 4);
    }
    for (int y = 0; y < sheet->h; y++, p += row)
        memcpy(p, (const char *)sheet->pixels + (size_t)y * (size_t)sheet->pitch, row);
    memcpy(p, MAGIC, sizeof MAGIC);
    io_submit(write_file, w);
}
