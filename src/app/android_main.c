/* Android entry (feasibility probe): SDLActivity loads libmain.so and calls SDL_main here.
 * The core reads its files with fopen from "./assets/" and keeps its data in $HOME, as on the TV; an APK's assets are
 * no folder, so the first start of a build copies them (listed in assets.idx by tools/build_android.py) into the app's
 * internal storage and runs from there. A probe build also carries a net recording (probe/replay/) and a signed-in
 * data dir (probe/data/): the replay answers every request offline (netreplay.c), the data dir seeds an empty $HOME.
 * Compiles to nothing outside the Android build. */
#ifdef __ANDROID__
#include "app.h"
#include "events.h"
#include "netstat.h"
#include "keys.h"

#include <SDL2/SDL.h>
#include <errno.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SHRUG_BUILD_ID
#define SHRUG_BUILD_ID "unknown"
#endif

static void mkdirs(const char *path)
{
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++) {
        if (*c != '/') continue;
        *c = 0;
        mkdir(p, 0755);
        *c = '/';
    }
    mkdir(p, 0755);
}

static int exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static char *read_asset(const char *name, size_t *len)
{
    SDL_RWops *rw = SDL_RWFromFile(name, "rb");
    if (!rw) return NULL;
    Sint64 n = SDL_RWsize(rw);
    char *b = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (b && SDL_RWread(rw, b, 1, (size_t)n) != (size_t)n) { free(b); b = NULL; }
    SDL_RWclose(rw);
    if (b) { b[n] = 0; if (len) *len = (size_t)n; }
    return b;
}

static int write_file(const char *path, const char *data, size_t n)
{
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; mkdirs(dir); }
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, n, f);
    return fclose(f) == 0 && w == n ? 0 : -1;
}

/* Copies every file of assets.idx below root once per build id; returns the number copied, -1 on a failure. */
static int extract(const char *root)
{
    char stamp[1024];
    snprintf(stamp, sizeof stamp, "%s/.extracted", root);
    size_t n = 0;
    char *old = NULL;
    FILE *f = fopen(stamp, "rb");
    if (f) {
        char b[128] = { 0 };
        if (fgets(b, sizeof b, f)) old = strdup(b);
        fclose(f);
    }
    int same = old && !strcmp(old, SHRUG_BUILD_ID);
    free(old);
    if (same) return 0;
    char *idx = read_asset("assets.idx", &n);
    if (!idx) { SDL_Log("shrugtv: assets.idx missing in the APK"); return -1; }
    int count = 0, bad = 0;
    char *save = NULL;
    for (char *line = strtok_r(idx, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t len = 0;
        char *data = read_asset(line, &len);
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", root, line);
        if (!data || write_file(path, data, len) != 0) { bad++; SDL_Log("shrugtv: cannot extract %s", line); }
        else count++;
        free(data);
    }
    free(idx);
    if (!bad) write_file(stamp, SHRUG_BUILD_ID, strlen(SHRUG_BUILD_ID));
    return bad ? -1 : count;
}

/* Copies the files below from/ into to/ (one level of folders deep is enough for a data dir). */
static void seed(const char *from, const char *to)
{
    char cmd[2200];
    snprintf(cmd, sizeof cmd, "cp -R '%s/.' '%s/'", from, to);
    if (system(cmd) != 0) SDL_Log("shrugtv: seeding %s failed", to);
}

static void set_lang(void)
{
    if (getenv("LANG")) return;
    SDL_Locale *loc = SDL_GetPreferredLocales();
    if (!loc || !loc[0].language) { SDL_free(loc); return; }
    char v[32];
    snprintf(v, sizeof v, "%s%s%s.UTF-8", loc[0].language, loc[0].country ? "_" : "", loc[0].country ? loc[0].country : "");
    setenv("LANG", v, 1);
    SDL_free(loc);
}

/* ShrugActivity.onNewIntent, on Java's main thread: the relaunch of the running app (launch.c takes the parameters) */
JNIEXPORT void JNICALL Java_com_shrug_shrugtv_c_ShrugActivity_nativeLaunch(JNIEnv *e, jclass c, jstring params)
{
    (void)c;
    const char *p = (*e)->GetStringUTFChars(e, params, NULL);
    if (!p) return;
    char *copy = strdup(p);
    (*e)->ReleaseStringUTFChars(e, params, p);
    if (copy) app_emit(EV_LAUNCH, 0, copy, free);
}

/* ShrugActivity's default-network callback, on a binder thread: the link for the status service */
JNIEXPORT void JNICALL Java_com_shrug_shrugtv_c_ShrugActivity_nativeNetwork(JNIEnv *e, jclass c, jint up)
{
    (void)e; (void)c;
    netstat_link(up ? 1 : 0);
}

/* ShrugActivity.dispatchKeyEvent, on Java's UI thread: a remote key SDL does not map (keys.h) */
JNIEXPORT jboolean JNICALL Java_com_shrug_shrugtv_c_ShrugActivity_nativeKey(JNIEnv *e, jclass c, jint code, jint down,
                                                                            jint repeat)
{
    (void)e; (void)c;
    return keys_feed_android((int)code, (int)down, (int)repeat) ? JNI_TRUE : JNI_FALSE;
}

int SDL_main(int argc, char **argv)
{
    Uint64 t0 = SDL_GetPerformanceCounter();
    const char *files = SDL_AndroidGetInternalStoragePath();
    if (!files) { SDL_Log("shrugtv: no internal storage path"); return 1; }
    char root[900], home[900], probe[900];
    snprintf(root, sizeof root, "%s/app", files);
    snprintf(home, sizeof home, "%s/home", files);
    mkdirs(root);
    mkdirs(home);
    int copied = extract(root);
    if (copied < 0) return 1;
    double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    SDL_Log("shrugtv: %d asset(s) extracted in %.0f ms", copied, ms);
    if (chdir(root) != 0) { SDL_Log("shrugtv: chdir %s: %s", root, strerror(errno)); return 1; }
    setenv("HOME", home, 1);
    snprintf(probe, sizeof probe, "%s/probe/replay", root);
    if (exists(probe)) {
        setenv("SHRUG_NET_REPLAY", probe, 1);
        setenv("SHRUG_FAKE_NOW", "2026-12-01T12:00:00Z", 0);    /* the recordings' clock, as in build.py drive */
        char data[900], mark[960];
        snprintf(data, sizeof data, "%s/probe/data", root);
        snprintf(mark, sizeof mark, "%s/.seeded", home);
        if (exists(data) && !exists(mark)) {
            seed(data, home);
            write_file(mark, "1", 1);
        }
        SDL_Log("shrugtv: probe build, net replay from %s", probe);
    }
    /* Video probe: a stream URL in files/probe_video replaces every URL the player gets (media_android.c) */
    char pv[960], url[1024];
    snprintf(pv, sizeof pv, "%s/probe_video", files);
    FILE *f = fopen(pv, "r");
    if (f) {
        if (fgets(url, sizeof url, f)) {
            url[strcspn(url, "\r\n")] = 0;
            if (url[0]) { setenv("SHRUG_PROBE_VIDEO", url, 1); SDL_Log("shrugtv: probe video %s", url); }
        }
        fclose(f);
    }
    set_lang();
    return app_run(argc, argv);
}
#endif
