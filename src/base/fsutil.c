/*
 * Files in the data directory (fsutil.h). Writes are atomic: <path>.tmp, flushed and fsync'ed, then renamed over the
 * old file, so a power cut leaves either the old or the new content (data.md 7.2: prefs.json.tmp + rename).
 * Paths are UTF-8 everywhere; on Windows they go through the wide-character API so a non-ASCII user name works.
 */
#include "fsutil.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef _WIN32
/* UTF-8 -> UTF-16 into w (MAX_PATH-independent; 0 on failure) */
static int widen(const char *s, wchar_t *w, int cap)
{
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap) > 0;
}

static FILE *f_open(const char *path, const wchar_t *mode)
{
    wchar_t w[1024];
    return widen(path, w, 1024) ? _wfopen(w, mode) : NULL;
}

/* a file, or an empty folder like POSIX remove() */
static int f_remove(const char *path)
{
    wchar_t w[1024];
    if (!widen(path, w, 1024)) return -1;
    DWORD a = GetFileAttributesW(w);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return _wrmdir(w);
    return _wremove(w);
}

static int f_exists(const char *path)
{
    wchar_t w[1024];
    return widen(path, w, 1024) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}

static void f_mkdir(const char *path)
{
    wchar_t w[1024];
    if (widen(path, w, 1024)) _wmkdir(w);
}
#define F_OPEN_W(p) f_open((p), L"wb")
#define F_OPEN_R(p) f_open((p), L"rb")
#else
static int f_remove(const char *path) { return remove(path); }
static int f_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}
static void f_mkdir(const char *path) { mkdir(path, 0755); }
#define F_OPEN_W(p) fopen((p), "wb")
#define F_OPEN_R(p) fopen((p), "rb")
#endif

char *fs_join(char *out, size_t n, const char *dir, const char *name)
{
    size_t l = dir ? strlen(dir) : 0;
    int slash = l && (dir[l - 1] == '/' || dir[l - 1] == '\\');
    if (n) snprintf(out, n, "%s%s%s", dir ? dir : "", l && !slash ? "/" : "", name ? name : "");
    return out;
}

static FsHook fs_hook;
static FsFail fs_fail;
static FsCopy fs_copy;
void fs_set_hook(FsHook hook) { fs_hook = hook; }
void fs_set_fail(FsFail fn) { fs_fail = fn; }
void fs_set_copy(FsCopy fn) { fs_copy = fn; }
char *fs_read_copy(const char *path, size_t *n)
{
    if (n) *n = 0;
    return fs_copy && path ? fs_copy(path, n) : NULL;
}

/* Tests only: the longest file that still fits on the disk (a longer one is cut there and fails), -1 = the real disk */
long long fs__room = -1;

static int f_rename(const char *from, const char *to, int durable)
{
#ifdef _WIN32
    wchar_t wf[1024], wt[1024];
    if (!widen(from, wf, 1024) || !widen(to, wt, 1024)) { errno = EINVAL; return -1; }
    if (MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | (durable ? MOVEFILE_WRITE_THROUGH : 0))) return 0;
    errno = GetLastError() == ERROR_DISK_FULL ? ENOSPC : EACCES;
    return -1;
#else
    (void)durable;             /* write_file syncs the folder */
    return rename(from, to) == 0 ? 0 : -1;
#endif
}

int fs_rename(const char *from, const char *to) { return from && to ? f_rename(from, to, 1) : -1; }

/* durable: the content is on the disk before the rename, and the rename before the return */
static int write_file(const char *path, const void *data, size_t n, int durable)
{
    char tmp[1100];
    if (!path || snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) { errno = EINVAL; return -1; }
    FILE *f = F_OPEN_W(tmp);
    if (!f) return -1;
    size_t fits = fs__room >= 0 && (long long)n > fs__room ? (size_t)fs__room : n;
    int ok = fits == 0 || fwrite(data, 1, fits, f) == fits;
    if (ok && fits < n) { errno = ENOSPC; ok = 0; }
    ok = fflush(f) == 0 && ok;
#ifdef _WIN32
    if (durable) ok = _commit(_fileno(f)) == 0 && ok;
#else
    if (durable) ok = fsync(fileno(f)) == 0 && ok;
#endif
    ok = fclose(f) == 0 && ok;
    if (!ok || f_rename(tmp, path, durable) != 0) {
        int e = errno;
        f_remove(tmp);
        errno = e;
        return -1;
    }
#ifndef _WIN32
    /* make the rename itself durable: fsync the directory (best effort) */
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = durable ? strrchr(dir, '/') : NULL;
    if (slash) {
        if (slash == dir) slash[1] = 0;
        else *slash = 0;
        int fd = open(dir, O_RDONLY);
        if (fd >= 0) {
            fsync(fd);
            close(fd);
        }
    }
#endif
    return 0;
}

int fs_write_atomic(const char *path, const void *data, size_t n)
{
    int r = write_file(path, data, n, 1);
    if (r != 0) {
        if (fs_fail) fs_fail(path ? path : "", errno);
    } else if (fs_hook) fs_hook(path, data, n, 0);
    return r;
}

int fs_write_cache(const char *path, const void *data, size_t n) { return write_file(path, data, n, 0); }

char *fs_read_all(const char *path, size_t *n)
{
    if (n) *n = 0;
    if (!path) return NULL;
    FILE *f = F_OPEN_R(path);
    if (!f) return NULL;
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    while (buf) {
        size_t want = cap - len - 1, got = fread(buf + len, 1, want, f);
        len += got;
        if (got < want) break;
        if (len + 1 >= cap) {
            char *g = realloc(buf, cap * 2);
            if (!g) { free(buf); buf = NULL; break; }
            buf = g;
            cap *= 2;
        }
    }
    int err = ferror(f);
    fclose(f);
    if (!buf) return NULL;
    if (err) { free(buf); return NULL; }
    buf[len] = 0;
    if (n) *n = len;
    return buf;
}

int fs_exists(const char *path) { return path && f_exists(path); }

int fs_remove(const char *path)
{
    if (!path) return -1;
    int r = f_remove(path) == 0 || !f_exists(path) ? 0 : -1;
    if (r == 0 && fs_hook) fs_hook(path, NULL, 0, 1);
    return r;
}

int fs_mkdirs(const char *dir)
{
    char p[1024];
    if (!dir || !*dir || snprintf(p, sizeof p, "%s", dir) >= (int)sizeof p) return -1;
    size_t l = strlen(p);
    while (l > 1 && (p[l - 1] == '/' || p[l - 1] == '\\')) p[--l] = 0;
    for (char *s = p + 1; *s; s++) {
        if (*s != '/' && *s != '\\') continue;
        char c = *s;
        *s = 0;
        if (!f_exists(p)) f_mkdir(p);
        *s = c;
    }
    if (!f_exists(p)) f_mkdir(p);
    return f_exists(p) ? 0 : -1;
}
