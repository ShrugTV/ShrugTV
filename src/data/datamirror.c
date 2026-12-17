/* Data mirror.
 * Why: on 2026-12-16 the app was uninstalled by mistake; webOS deletes the app folder, and with
 * it every data file - resume points, seen clips and six days of statistics were lost, the rest came back from chance
 * copies. The app's jail sees /media/developer read-write (mountinfo of the running app, 2026-12-16), and that folder
 * is not part of the app, so an uninstall leaves it alone.
 * What: every successful write (and removal) of a file in MIRRORED inside the data dir is repeated in the mirror dir,
 * through the fsutil hook, on the thread that wrote (the io thread for prefs and stores). A write to the mirror goes
 * through fs_write_atomic too; its path is not in the data dir, so the hook ignores it.
 * Restore: at start, only when the data dir has no usable prefs.json (fresh install, wiped, or a file that is no JSON
 * object, which prefs_load would set aside as prefs.json.bad) and the mirror has one; the files are copied back
 * before prefs_load reads them, prefs.json last. A sign-out rewrites priv/auth.json without tokens, and the mirror
 * follows. A removed file is removed in the mirror too.
 * Cost: a mirrored write is written twice (file and folder fsync each), on the io thread; watch_stats.json (86 KB)
 * at most every 500 ms while watching.
 * Removing it: uninstalling keeps the folder; the privacy page and PRIVACY.md say so and name it.
 * Not mirrored: caches (home.bin, images, emotes, clips), logs, tv_locale.txt (asked again at start). */
#include "datamirror.h"

#include "fsutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* prefs.json last: it is the restore's trigger, so it is written back only after every other file (a restore cut short
 * before it runs again at the next start instead of leaving the stores empty and then mirroring the empty state) */
static const char *const MIRRORED[] = {
    "favorites.json", "vod.json", "clips_seen.json", "watch_stats.json", "priv/mqtt.json", "priv/auth.json", "prefs.json",
};
#define N_MIRRORED (int)(sizeof MIRRORED / sizeof MIRRORED[0])

static char data_dir[700], mirror_dir[700];
static size_t data_len;

static void with_slash(char *out, size_t n, const char *dir)
{
    size_t l = strlen(dir);
    snprintf(out, n, "%s%s", dir, l && (dir[l - 1] == '/' || dir[l - 1] == '\\') ? "" : "/");
}

/* The mirrored name of path ("prefs.json", "priv/auth.json"), NULL when path is no mirrored file of the data dir. */
static const char *mirrored_name(const char *path)
{
    if (!data_len || strncmp(path, data_dir, data_len) != 0) return NULL;
    const char *rel = path + data_len;
    for (int i = 0; i < N_MIRRORED; i++) {
        const char *m = MIRRORED[i];
        size_t k = 0;
        for (; m[k] && rel[k]; k++)
            if (m[k] != rel[k] && !(m[k] == '/' && rel[k] == '\\')) break;
        if (!m[k] && !rel[k]) return m;
    }
    return NULL;
}

static void hook(const char *path, const void *data, size_t n, int removed)
{
    const char *name = path ? mirrored_name(path) : NULL;
    if (!name) return;
    char dst[1100];
    snprintf(dst, sizeof dst, "%s%s", mirror_dir, name);
    if (removed) {
        fs_remove(dst);
        return;
    }
    if (!strncmp(name, "priv/", 5)) {
        char d[800];
        snprintf(d, sizeof d, "%spriv/", mirror_dir);
        fs_mkdirs(d);
    }
    if (fs_write_atomic(dst, data, n) != 0) fprintf(stderr, "datamirror: could not write %s\n", dst);
}

/* A prefs.json prefs_load can use: a JSON object (first and last non-space characters are braces). */
static int usable_prefs(const char *path)
{
    size_t n = 0;
    char *b = fs_read_all(path, &n);
    if (!b) return 0;
    size_t i = 0, j = n;
    while (i < n && (b[i] == ' ' || b[i] == '\n' || b[i] == '\r' || b[i] == '\t')) i++;
    while (j > i && (b[j - 1] == ' ' || b[j - 1] == '\n' || b[j - 1] == '\r' || b[j - 1] == '\t')) j--;
    int ok = j > i + 1 && b[i] == '{' && b[j - 1] == '}';
    free(b);
    return ok;
}

static int restore(void)
{
    char p[1100], q[1100];
    snprintf(p, sizeof p, "%sprefs.json", data_dir);
    snprintf(q, sizeof q, "%sprefs.json", mirror_dir);
    if (usable_prefs(p) || !usable_prefs(q)) return 0;
    int got = 0, failed = 0;
    for (int i = 0; i < N_MIRRORED; i++) {
        snprintf(q, sizeof q, "%s%s", mirror_dir, MIRRORED[i]);
        size_t n = 0;
        char *b = fs_read_all(q, &n);
        if (!b) continue;
        if (!strcmp(MIRRORED[i], "prefs.json") && failed) { free(b); break; }   /* retried at the next start */
        snprintf(p, sizeof p, "%s%s", data_dir, MIRRORED[i]);
        if (!strncmp(MIRRORED[i], "priv/", 5)) {
            char d[800];
            snprintf(d, sizeof d, "%spriv/", data_dir);
            fs_mkdirs(d);
        }
        if (fs_write_atomic(p, b, n) == 0) got++;   /* the hook is not set yet: no write back into the mirror */
        else failed++;
        free(b);
    }
    fprintf(stderr, "datamirror: data folder was empty, %d file(s) restored from %s%s\n", got, mirror_dir,
            failed ? " (some failed: prefs.json left out, retried at the next start)" : "");
    return got;
}

int datamirror_init(const char *data, const char *mirror)
{
    datamirror_reset();
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
    if (!mirror) mirror = "/media/developer/shrugtv-data/";
#endif
    if (!data || !*data || !mirror || !*mirror) return 0;
    with_slash(data_dir, sizeof data_dir, data);
    with_slash(mirror_dir, sizeof mirror_dir, mirror);
    if (!strcmp(data_dir, mirror_dir)) { datamirror_reset(); return 0; }
    /* the jail user may create it: /media/developer is drwxrwxrwx and mounted read-write in the app's jail (2026-12-16) */
    if (fs_mkdirs(mirror_dir) != 0 && !fs_exists(mirror_dir)) {
        fprintf(stderr, "datamirror: cannot create %s, no mirror\n", mirror_dir);
        datamirror_reset();
        return 0;
    }
    int got = restore();
    data_len = strlen(data_dir);
    fs_set_hook(hook);
    /* the first start with a mirror: copy what is there now, so an uninstall before the next write loses nothing */
    for (int i = 0; i < N_MIRRORED; i++) {
        char p[1100], q[1100];
        snprintf(p, sizeof p, "%s%s", data_dir, MIRRORED[i]);
        snprintf(q, sizeof q, "%s%s", mirror_dir, MIRRORED[i]);
        if (fs_exists(q) || !fs_exists(p)) continue;
        size_t n = 0;
        char *b = fs_read_all(p, &n);
        if (b) hook(p, b, n, 0);
        free(b);
    }
    return got;
}

void datamirror_reset(void)
{
    fs_set_hook(NULL);
    data_dir[0] = mirror_dir[0] = 0;
    data_len = 0;
}
