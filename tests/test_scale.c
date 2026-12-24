/* LINK: fsutil.c */
/* One scale of text sizes and corner radii (src/ui/scale.h): this counts the plain numbers that are
 * still written into text_style() and rad() under src/. The count may only fall: new code takes a step of the scale,
 * a page that is touched moves over. The pages that have moved stay at zero. dev_*.c (the galleries) are not counted.
 * python tools/build.py test (runs in the tree: cwd = the tree's root) */
#include "fsutil.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

/* what is left. Lower it with every page that moves over; never raise it for new code */
#define FREE_MAX 196

/* moved over completely: not one plain number */
static const char *const MOVED[] = { "src/screens/clips/", "src/screens/channel/", "src/screens/stats/", NULL };

static int failures, total, steps;

static int is_c(const char *name)
{
    size_t n = strlen(name);
    return n > 2 && (!strcmp(name + n - 2, ".c") || !strcmp(name + n - 2, ".h"));
}

/* calls of fn in s whose first argument starts with a digit; *used counts those that take a step. A plain 0 is no size:
 * a square corner, or a text that gets its px from elsewhere (the chat's size) */
static int plain(const char *s, const char *fn, const char *step, int *used)
{
    size_t n = strlen(fn);
    int found = 0;
    for (const char *p = strstr(s, fn); p; p = strstr(p + n, fn)) {
        if (p > s && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) continue;
        const char *a = p + n;
        while (isspace((unsigned char)*a)) a++;
        int none = a[0] == '0' && a[1] != '.' && !isdigit((unsigned char)a[1]);
        found += isdigit((unsigned char)*a) && !none;
        *used += !strncmp(a, step, strlen(step));
    }
    return found;
}

static void check_file(const char *path, const char *name)
{
    if (!strncmp(name, "dev_", 4)) return;
    char *s = fs_read_all(path, NULL);
    if (!s) return;
    int n = plain(s, "text_style(", "FS_", &steps) + plain(s, "rad(", "RAD_", &steps);
    free(s);
    total += n;
    for (int i = 0; n && MOVED[i]; i++) {
        if (strncmp(path, MOVED[i], strlen(MOVED[i]))) continue;
        printf("FAIL %s: %d plain numbers in text_style() or rad(), take a step of src/ui/scale.h\n", path, n);
        failures++;
    }
}

static void walk(const char *dir)
{
    char p[600];
#ifdef _WIN32
    snprintf(p, sizeof p, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(p);
        else if (is_c(fd.cFileName)) check_file(p, fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(p);
        else if (is_c(e->d_name)) check_file(p, e->d_name);
    }
    closedir(d);
#endif
}

int main(void)
{
    walk("src");
    if (steps < 50) {   /* the scan found the calls at all (cwd = the tree) */
        printf("FAIL only %d uses of the scale found under src/\n", steps);
        failures++;
    }
    if (total > FREE_MAX) {
        printf("FAIL %d plain numbers in text_style() and rad(), at most %d allowed: take a step of src/ui/scale.h\n",
               total, FREE_MAX);
        failures++;
    }
    if (total < FREE_MAX) printf("     %d left, FREE_MAX in tests/test_scale.c can fall to that\n", total);
    printf("test_scale: %s (%d plain numbers, %d steps)\n", failures ? "FAILED" : "ok", total, steps);
    return failures != 0;
}
