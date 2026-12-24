/*
 * Pictures on disk: HOME/images/<hash of the URL>.img, the bytes as the server sent them.
 * Without it every cold start loaded the same 12-17 avatars and thumbnails again. img.c asks here before the network
 * for every picture except live previews.
 * Age (the file's mtime): avatars and box art 7 days (an avatar's URL changes with the picture, box art hardly ever
 * does), everything else 1 day, the same as img.c's day key. An older copy is asked for again and only shown when the
 * server does not answer.
 * Size: at most MAX_BYTES; on the first write of a run and every TRIM_EVERY writes the oldest files go until
 * KEEP_BYTES are left.
 * Written without waiting for the disk (fs_write_cache): the io thread, which also saves settings
 * and stores, waited for the flash twice per picture. A power cut can leave a file empty or cut short; a PNG then fails
 * to decode and is loaded again, a JPEG would show a grey rest, so one without its end mark counts as missing.
 */
#include "imgdisk.h"
#include "app.h"
#include "clock.h"
#include "fslist.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#define CACHE_DIR winapp_cache_dir   /* %LOCALAPPDATA%, not the roaming data folder */
#else
#define CACHE_DIR app_data_dir
#endif

#define MAX_FILE (1u << 20)
#define MAX_BYTES (48LL << 20)
#define KEEP_BYTES (40LL << 20)
#define TRIM_EVERY 100
#define LOG_EVERY 20
#define DAY_S 86400LL

static void dir_path(char *out, size_t n) { fs_join(out, n, CACHE_DIR(), "images"); }

static void file_path(const char *url, char *out, size_t n)
{
    char dir[512], name[40];
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = url; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    snprintf(name, sizeof name, "%016llx.img", (unsigned long long)h);
    dir_path(dir, sizeof dir);
    fs_join(out, n, dir, name);
}

/* a JPEG ends with FF D9 (a few servers append some bytes); every other format's decoder notices a missing end itself */
static int whole(const char *data, size_t n)
{
    const unsigned char *b = (const unsigned char *)data;
    if (n < 4 || b[0] != 0xFF || b[1] != 0xD8) return n > 0;
    for (size_t i = n - 2; i > 2 && i + 32 > n; i--) if (b[i] == 0xFF && b[i + 1] == 0xD9) return 1;
    return 0;
}

static int cacheable(const char *url) { return url && !strncmp(url, "https://", 8); }

char *img_disk_get(const char *url, size_t *n, int *fresh)
{
    *n = 0;
    *fresh = 0;
    if (!cacheable(url)) return NULL;
    char path[640];
    file_path(url, path, sizeof path);
    FsInfo fi;
    if (fs_info(path, &fi) != 0) return NULL;
    long long max = strstr(url, "/jtv_user_pictures/") || strstr(url, "/ttv-boxart/") ? 7 * DAY_S : DAY_S;
    long long age = (long long)(wall_ms() / 1000) - fi.mtime;
    *fresh = age >= 0 && age < max;
    char *data = fs_read_all(path, n);
    if (data && !whole(data, *n)) { free(data); data = NULL; *n = 0; *fresh = 0; }
    return data;
}

/* ---- writing (io thread) ---- */

typedef struct { char *name; FsInfo i; } File;
typedef struct { File *f; int n, cap; long long total; } List;

static int oldest_first(const void *a, const void *b)
{
    const File *x = a, *y = b;
    return (x->i.mtime > y->i.mtime) - (x->i.mtime < y->i.mtime);
}

static void add_file(const char *name, const FsInfo *fi, void *ud)
{
    List *l = ud;
    if (l->n == l->cap) {
        File *g = realloc(l->f, (size_t)(l->cap ? l->cap * 2 : 256) * sizeof *g);
        if (!g) return;
        l->f = g;
        l->cap = l->cap ? l->cap * 2 : 256;
    }
    char *own = strdup(name);
    if (!own) return;
    l->f[l->n].name = own;
    l->f[l->n++].i = *fi;
    l->total += fi->size;
}

static void trim(const char *dir)
{
    List l = { NULL, 0, 0, 0 };
    int gone = 0;
    char path[900];
    if (fs_list(dir, add_file, &l) != 0) return;
    if (l.total > MAX_BYTES) {
        qsort(l.f, (size_t)l.n, sizeof *l.f, oldest_first);
        for (int i = 0; i < l.n && l.total > KEEP_BYTES; i++) {
            if (fs_remove(fs_join(path, sizeof path, dir, l.f[i].name)) == 0) { l.total -= l.f[i].i.size; gone++; }
        }
    }
    LOGI("img", "disk: %d pictures, %lld KB, %d removed", l.n - gone, l.total / 1024, gone);
    for (int i = 0; i < l.n; i++) free(l.f[i].name);
    free(l.f);
}

typedef struct { char path[640]; size_t n; char data[]; } Write;

static void write_file(void *ud)
{
    static int made, writes, ms, most;   /* io thread only */
    Write *w = ud;
    char dir[512];
    dir_path(dir, sizeof dir);
    if (!made) { fs_mkdirs(dir); made = 1; }
    if (writes++ % TRIM_EVERY == 0) trim(dir);
    Uint32 t0 = now_ms();
    fs_write_cache(w->path, w->data, w->n);
    int d = (int)(now_ms() - t0);
    ms += d;
    if (d > most) most = d;
    if (writes % LOG_EVERY == 0) {
        LOGI("img", "disk: the last %d pictures took %d ms to write, the slowest %d ms", LOG_EVERY, ms, most);
        ms = most = 0;
    }
    free(w);
}

void img_disk_put(const char *url, const void *data, size_t n)
{
    if (!cacheable(url) || n > MAX_FILE || !whole(data, n)) return;
    Write *w = malloc(sizeof *w + n);
    if (!w) return;
    file_path(url, w->path, sizeof w->path);
    w->n = n;
    memcpy(w->data, data, n);
    io_submit(write_file, w);
}
