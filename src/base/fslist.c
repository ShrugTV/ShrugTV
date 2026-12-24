/* Folder listing and file times (fslist.h) */
#include "fslist.h"

#include "fsutil.h"

#ifdef _WIN32
#include <windows.h>

#define UNIX_EPOCH_S 11644473600LL        /* FILETIME counts 100 ns since 1601 */

static int widen(const char *s, wchar_t *w, int cap) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap) > 0; }

static FsInfo info_of(DWORD high, DWORD low, FILETIME t)
{
    FsInfo fi = { (long long)high << 32 | low,
                  ((long long)t.dwHighDateTime << 32 | t.dwLowDateTime) / 10000000 - UNIX_EPOCH_S };
    return fi;
}

int fs_info(const char *path, FsInfo *out)
{
    wchar_t w[1024];
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!widen(path, w, 1024) || !GetFileAttributesExW(w, GetFileExInfoStandard, &a) ||
        (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return -1;
    *out = info_of(a.nFileSizeHigh, a.nFileSizeLow, a.ftLastWriteTime);
    return 0;
}

int fs_set_mtime(const char *path, long long mtime)
{
    wchar_t w[1024];
    if (!widen(path, w, 1024)) return -1;
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    long long v = (mtime + UNIX_EPOCH_S) * 10000000;
    FILETIME t = { (DWORD)v, (DWORD)(v >> 32) };
    int ok = SetFileTime(h, NULL, NULL, &t);
    CloseHandle(h);
    return ok ? 0 : -1;
}

int fs_list(const char *dir, void (*each)(const char *name, const FsInfo *fi, void *ud), void *ud)
{
    char pattern[1024], name[MAX_PATH * 3];
    wchar_t w[1024];
    WIN32_FIND_DATAW f;
    fs_join(pattern, sizeof pattern, dir, "*");
    HANDLE h = widen(pattern, w, 1024) ? FindFirstFileW(w, &f) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || f.cFileName[0] == '.' ||
            !WideCharToMultiByte(CP_UTF8, 0, f.cFileName, -1, name, sizeof name, NULL, NULL)) continue;
        FsInfo fi = info_of(f.nFileSizeHigh, f.nFileSizeLow, f.ftLastWriteTime);
        each(name, &fi, ud);
    } while (FindNextFileW(h, &f));
    FindClose(h);
    return 0;
}
#else
#include <dirent.h>
#include <sys/stat.h>
#include <utime.h>

int fs_info(const char *path, FsInfo *out)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    out->size = st.st_size;
    out->mtime = st.st_mtime;
    return 0;
}

int fs_set_mtime(const char *path, long long mtime)
{
    struct utimbuf t = { (time_t)mtime, (time_t)mtime };
    return utime(path, &t);
}

int fs_list(const char *dir, void (*each)(const char *name, const FsInfo *fi, void *ud), void *ud)
{
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    char path[1024];
    FsInfo fi;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (fs_info(fs_join(path, sizeof path, dir, e->d_name), &fi) == 0) each(e->d_name, &fi, ud);
    }
    closedir(d);
    return 0;
}
#endif
