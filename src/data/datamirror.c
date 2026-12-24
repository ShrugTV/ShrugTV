/* Data mirror.
 * Why: on 2026-12-16 the app was uninstalled by mistake; webOS deletes the app folder, and with
 * it every data file - resume points, seen clips and six days of statistics were lost, the rest came back from chance
 * copies. The app's jail sees /media/developer read-write (mountinfo of the running app, 2026-12-16), and that folder
 * is not part of the app, so an uninstall leaves it alone.
 * Writing: every successful write (and removal) of a file in MIRRORED inside the data dir is repeated in the mirror
 * dir, through the fsutil hook, on the thread that wrote (the io thread for prefs and stores). A write to the mirror
 * goes through fs_write_atomic too; its path is no listed file of the data dir, so the hook ignores it.
 * Reading: a reader whose own file is missing or does not parse takes the copy (fs_read_copy: prefs_load, load_file and
 * priv_read in store.c) and writes it back. File by file: one damaged file neither starts empty nor rolls the intact
 * ones back to older copies. A copy that does not parse either is ignored by the same readers.
 * datamirror_sync, on the io thread after the start: a copy that is missing (first start with a mirror) or differs (an
 * earlier write to the mirror failed) is written again from a data file that parses. A damaged or missing data file
 * never touches its copy.
 * A sign-out rewrites priv/auth.json without tokens, and the mirror follows. A removed file is removed there too.
 * Android: the copies lie in the app's data folder (copy/). From Android 11 on, those of files without secrets lie in
 * the app's folder on the shared storage instead (Android/data/<package>/files/copy/): other apps cannot read it there,
 * adb can, so tools/appdata.py saves them to the PC before an install. Both go with the app.
 * Cost: a mirrored write is written twice (file and folder fsync each), on the io thread.
 * Removing it: uninstalling keeps the folder on the LG; on Windows the uninstaller deletes it with the data when asked
 * to. The privacy page and PRIVACY.md say so and name it.
 * Not mirrored: caches (home.bin, images, emotes, clips), logs, tv_locale.txt (asked again at start), the running
 * session's checkpoint (watch_session.json). */
#include "datamirror.h"

#include "fsutil.h"
#include "jobs.h"
#include "reg.h"
#include "sj.h"
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#endif
#ifdef SHRUG_ANDROID
#include <SDL2/SDL.h>
#endif

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#endif

static const char *const MIRRORED[] = {
    "prefs.json", "favorites.json", "vod.json", "clips_seen.json", "watch_stats.json", "priv/auth.json",
    "priv/companion_devices.json", "priv/hints.json", "priv/input.json", "priv/mqtt.json", "priv/tour.json",
};
#define N_MIRRORED (int)(sizeof MIRRORED / sizeof MIRRORED[0])

static char data_dir[700], mirror_dir[700];
static char open_dir[700];         /* copies of the files without secrets, "" = mirror_dir */
static int open_known;
static size_t data_len;

/* one copy at a time: datamirror_sync on the io thread against a write on the main thread (prefs_flush) */
static atomic_flag lk = ATOMIC_FLAG_INIT;
static void lock(void)
{
    while (atomic_flag_test_and_set_explicit(&lk, memory_order_acquire)) {
#ifdef _WIN32
        SwitchToThread();
#else
        sched_yield();
#endif
    }
}
static void unlock(void) { atomic_flag_clear_explicit(&lk, memory_order_release); }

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

/* asked for with the first copy that is read or written, not at the start: a call into Java */
static void find_open_dir(void)
{
    if (open_known) return;
    open_known = 1;
#ifdef SHRUG_ANDROID
    const char *ext = SDL_GetAndroidSDKVersion() >= 30 ? SDL_AndroidGetExternalStoragePath() : NULL;
    if (!ext || snprintf(open_dir, sizeof open_dir, "%s/copy/", ext) >= (int)sizeof open_dir ||
        (fs_mkdirs(open_dir) != 0 && !fs_exists(open_dir))) open_dir[0] = 0;
#endif
}

static char *copy_path(const char *name, char out[1100])
{
    int priv = !strncmp(name, "priv/", 5);
    if (!priv) find_open_dir();
    snprintf(out, 1100, "%s%s", !priv && open_dir[0] ? open_dir : mirror_dir, name);
    return out;
}

static int put_copy(const char *name, const void *data, size_t n)
{
    char dst[1100];
    if (!strncmp(name, "priv/", 5)) {
        snprintf(dst, sizeof dst, "%spriv/", mirror_dir);
        fs_mkdirs(dst);
    }
    if (fs_write_atomic(copy_path(name, dst), data, n) == 0) return 0;
    fprintf(stderr, "datamirror: could not write %s\n", dst);
    return -1;
}

static void on_write(const char *path, const void *data, size_t n, int removed)
{
    const char *name = path ? mirrored_name(path) : NULL;
    if (!name) return;
    lock();
    if (removed) {
        char dst[1100];
        fs_remove(copy_path(name, dst));
    } else put_copy(name, data, n);
    unlock();
}

static char *copy_of(const char *path, size_t *n)
{
    const char *name = mirrored_name(path);
    char src[1100];
    if (!name) return NULL;
    lock();
    char *b = fs_read_all(copy_path(name, src), n);
    unlock();
    return b;
}

static int parses(const char *text)
{
    Sj *v = sj_parse(text);
    int ok = v && (v->type == SJ_OBJ || v->type == SJ_ARR);
    sj_free(v);
    return ok;
}

int datamirror_sync(void)
{
    int written = 0;
    for (int i = 0; data_len && i < N_MIRRORED; i++) {
        char p[1100], q[1100];
        size_t n = 0, qn = 0;
        snprintf(p, sizeof p, "%s%s", data_dir, MIRRORED[i]);
        lock();
        copy_path(MIRRORED[i], q);
        char *own = fs_read_all(p, &n), *copy = own ? fs_read_all(q, &qn) : NULL;
        if (own && (!copy || qn != n || memcmp(own, copy, n) != 0) && parses(own))
            written += put_copy(MIRRORED[i], own, n) == 0;
        unlock();
        free(own);
        free(copy);
    }
    if (written) fprintf(stderr, "datamirror: %d missing or older copies written to %s\n", written, mirror_dir);
    return written;
}

void datamirror__open_dir(const char *dir);        /* tests: Android's folder */
void datamirror__open_dir(const char *dir)
{
    snprintf(open_dir, sizeof open_dir, "%s", dir);
    open_known = 1;
}

int datamirror_init(const char *data, const char *mirror)
{
    datamirror_reset();
    if (!data || !*data) return 0;
    with_slash(data_dir, sizeof data_dir, data);
#if defined(SHRUG_WINDOWS)
    if (!mirror) mirror = winapp_backup_dir();
#elif defined(SHRUG_ANDROID)
    char own[700];
    if (!mirror && snprintf(own, sizeof own, "%scopy/", data_dir) < (int)sizeof own) mirror = own;
#elif !defined(SHRUG_DESKTOP)
    if (!mirror) mirror = "/media/developer/shrugtv-data/";
#endif
    if (!mirror || !*mirror) { datamirror_reset(); return 0; }
    with_slash(mirror_dir, sizeof mirror_dir, mirror);
    if (!strcmp(data_dir, mirror_dir)) { datamirror_reset(); return 0; }
    /* the jail user may create it: /media/developer is drwxrwxrwx and mounted read-write in the app's jail (2026-12-16) */
    if (fs_mkdirs(mirror_dir) != 0 && !fs_exists(mirror_dir)) {
        fprintf(stderr, "datamirror: cannot create %s, no mirror\n", mirror_dir);
        datamirror_reset();
        return 0;
    }
    data_len = strlen(data_dir);
    fs_set_hook(on_write);
    fs_set_copy(copy_of);
    return 1;
}

void datamirror_reset(void)
{
    fs_set_hook(NULL);
    fs_set_copy(NULL);
    data_dir[0] = mirror_dir[0] = open_dir[0] = 0;
    data_len = 0;
    open_known = 0;
}

static void sync_io(void *ud) { (void)ud; datamirror_sync(); }

/* after the stores took over what they needed from the mirror */
REGISTER_INIT(datamirror_start, INIT_STORE + 1);
int datamirror_start(void)
{
    if (data_len) io_submit(sync_io, NULL);
    return 0;
}
