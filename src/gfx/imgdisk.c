/*
 * Pictures on disk: HOME/images/<hash of the URL>.img, the bytes as the server sent them.
 * Without it every cold start loaded the same 12-17 avatars and thumbnails again. img.c asks here before the network
 * for every picture except live previews.
 * Age (the file's mtime): avatars and box art 7 days (an avatar's URL changes with the picture, box art hardly ever
 * does), everything else 1 day, the same as img.c's day key. An older copy is asked for again and only shown when the
 * server does not answer.
 * Size: at most MAX_BYTES; on the first write of a run and every TRIM_EVERY writes the oldest files go until
 * KEEP_BYTES are left.
 */
#include "imgdisk.h"
#include "app.h"
#include "clock.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static int cacheable(const char *url) { return url && !strncmp(url, "https://", 8); }

char *img_disk_get(const char *url, size_t *n, int *fresh)
{
    *n = 0;
    *fresh = 0;
    if (!cacheable(url)) return NULL;
    char path[640];
    file_path(url, path, sizeof path);
    struct stat st;
    if (stat(path, &st) != 0) return NULL;
    long long max = strstr(url, "/jtv_user_pictures/") || strstr(url, "/ttv-boxart/") ? 7 * DAY_S : DAY_S;
    long long age = (long long)(wall_ms() / 1000) - (long long)st.st_mtime;
    *fresh = age >= 0 && age < max;
    return fs_read_all(path, n);
}

/* ---- writing (io thread) ---- */

typedef struct { char *name; long long size, mtime; } File;

static int oldest_first(const void *a, const void *b)
{
    const File *x = a, *y = b;
    return (x->mtime > y->mtime) - (x->mtime < y->mtime);
}

static void trim(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    File *f = NULL;
    int n = 0, cap = 0, gone = 0;
    long long total = 0;
    struct dirent *e;
    char path[900];
    while ((e = readdir(d)) != NULL) {
        struct stat st;
        if (e->d_name[0] == '.') continue;
        fs_join(path, sizeof path, dir, e->d_name);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (n == cap) {
            File *g = realloc(f, (size_t)(cap ? cap * 2 : 256) * sizeof *f);
            if (!g) break;
            f = g;
            cap = cap ? cap * 2 : 256;
        }
        f[n].name = strdup(e->d_name);
        if (!f[n].name) break;
        f[n].size = st.st_size;
        f[n].mtime = st.st_mtime;
        total += st.st_size;
        n++;
    }
    closedir(d);
    if (total > MAX_BYTES) {
        qsort(f, (size_t)n, sizeof *f, oldest_first);
        for (int i = 0; i < n && total > KEEP_BYTES; i++) {
            fs_join(path, sizeof path, dir, f[i].name);
            if (fs_remove(path) == 0) { total -= f[i].size; gone++; }
        }
    }
    LOGI("img", "disk: %d pictures, %lld KB, %d removed", n - gone, total / 1024, gone);
    for (int i = 0; i < n; i++) free(f[i].name);
    free(f);
}

typedef struct { char path[640]; size_t n; char data[]; } Write;

static void write_file(void *ud)
{
    static int made, writes;             /* io thread only */
    Write *w = ud;
    char dir[512];
    dir_path(dir, sizeof dir);
    if (!made) { fs_mkdirs(dir); made = 1; }
    if (writes++ % TRIM_EVERY == 0) trim(dir);
    fs_write_atomic(w->path, w->data, w->n);
    free(w);
}

void img_disk_put(const char *url, const void *data, size_t n)
{
    if (!cacheable(url) || !n || n > MAX_FILE) return;
    Write *w = malloc(sizeof *w + n);
    if (!w) return;
    file_path(url, w->path, sizeof w->path);
    w->n = n;
    memcpy(w->data, data, n);
    io_submit(write_file, w);
}
