/* See updinst.h. */
#include "updinst.h"
#include "update.h"

#ifdef UPDATE_IN_APP
#include "app.h"
#include "crypto.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "Update"

#ifdef SHRUG_ANDROID
#include <SDL2/SDL.h>
#include <jni.h>

/* Calls one of ShrugActivity's update methods; e and act stay with the caller for the arguments */
static jmethodID method(JNIEnv *e, jobject act, const char *name, const char *sig)
{
    jclass c = (*e)->GetObjectClass(e, act);
    jmethodID m = (*e)->GetMethodID(e, c, name, sig);
    (*e)->DeleteLocalRef(e, c);
    if (!m) (*e)->ExceptionClear(e);
    return m;
}

static int ask_java(const char *name)
{
    JNIEnv *e = (JNIEnv *)SDL_AndroidGetJNIEnv();
    jobject act = (jobject)SDL_AndroidGetActivity();
    if (!e || !act) return 0;
    jmethodID m = method(e, act, name, "()Z");
    int r = m && (*e)->CallBooleanMethod(e, act, m);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); r = 0; }
    (*e)->DeleteLocalRef(e, act);
    return r;
}

int updinst_can(void) { return 1; }
int updinst_asks(void) { return 1; }

int updinst_name(const char *version, char *out, size_t n)
{
    return snprintf(out, n, "shrugtv-%s.apk", version) < (int)n;
}

const char *updinst_path(void)
{
    static char p[900];
    if (!p[0]) snprintf(p, sizeof p, "%supdate.apk", app_data_dir());
    return p;
}

void updinst_drop(void) { remove(updinst_path()); }
int updinst_allowed(void) { return ask_java("updateAllowed"); }
int updinst_permit(void) { return ask_java("updatePermit"); }

int updinst_start(const unsigned char sha[32], char *err, size_t n)
{
    JNIEnv *e = (JNIEnv *)SDL_AndroidGetJNIEnv();
    jobject act = (jobject)SDL_AndroidGetActivity();
    char hex[65];
    int rc = -1;
    snprintf(err, n, "?");
    if (!e || !act) return -1;
    jmethodID m = method(e, act, "updateInstall", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
    hex_lower(sha, 32, hex);
    jstring path = (*e)->NewStringUTF(e, updinst_path()), sum = (*e)->NewStringUTF(e, hex);
    if (m && path && sum) {
        jstring r = (jstring)(*e)->CallObjectMethod(e, act, m, path, sum);     /* null = the system has it */
        if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
        else if (!r) rc = 0;
        else {
            const char *c = (*e)->GetStringUTFChars(e, r, NULL);
            if (c) { snprintf(err, n, "%s", c); (*e)->ReleaseStringUTFChars(e, r, c); }
        }
        if (r) (*e)->DeleteLocalRef(e, r);
    }
    (*e)->DeleteLocalRef(e, path);
    (*e)->DeleteLocalRef(e, sum);
    (*e)->DeleteLocalRef(e, act);
    return rc;
}

typedef struct { int what; char msg[200]; } Answer;

static void on_answer(void *ud)
{
    Answer *a = ud;
    update_card_answer(a->what, a->msg);
    free(a);
}

/* UpdateInstaller.onReceive, on Java's main thread */
JNIEXPORT void JNICALL Java_com_shrug_shrugtv_c_UpdateInstaller_nativeAnswer(JNIEnv *e, jclass c, jboolean cancelled,
                                                                             jstring msg)
{
    (void)c;
    Answer *a = calloc(1, sizeof *a);
    if (!a) return;
    a->what = cancelled ? UPDI_CANCELLED : UPDI_FAILED;
    const char *s = msg ? (*e)->GetStringUTFChars(e, msg, NULL) : NULL;
    if (s) { snprintf(a->msg, sizeof a->msg, "%s", s); (*e)->ReleaseStringUTFChars(e, msg, s); }
    app_post(on_answer, a);
}

#else   /* Windows and the PC test build */
#include <windows.h>
#include <share.h>
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#endif

#ifdef UPDINST_TEST
int updinst_test, updinst_test_ok = 1;
#else
enum { updinst_test = 0, updinst_test_ok = 1 };
#endif

/* The setup leaves its uninstaller beside the app. A portable copy has none, nor has one from a package manager that
 * brings its own files: those are not ours to replace. */
static int from_setup(void)
{
#ifdef SHRUG_WINDOWS
    wchar_t p[800];
    DWORD k = GetModuleFileNameW(NULL, p, 780);
    wchar_t *slash = k && k < 780 ? wcsrchr(p, L'\\') : NULL;
    if (!slash || winapp_portable_dir()) return 0;
    wcscpy(slash + 1, L"unins000.exe");
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
#else
    return 0;
#endif
}

int updinst_can(void) { return updinst_test ? 1 : from_setup(); }
int updinst_asks(void) { return updinst_test == 2; }

int updinst_name(const char *version, char *out, size_t n)
{
    return snprintf(out, n, updinst_test == 2 ? "shrugtv-%s.apk" : "shrugtv-setup-%s.exe", version) < (int)n;
}

const char *updinst_path(void)
{
    static char p[900];
#ifdef SHRUG_WINDOWS
    const char *dir = winapp_cache_dir();
#else
    const char *dir = app_data_dir();
#endif
    if (!p[0]) snprintf(p, sizeof p, "%sshrugtv-setup.exe", dir);
    return p;
}

static int wide(const char *s, wchar_t *w, int n) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) > 0; }

void updinst_drop(void)
{
    wchar_t w[900];
    if (wide(updinst_path(), w, 900)) DeleteFileW(w);
}

int updinst_allowed(void) { return updinst_test != 2 || updinst_test_ok > 0; }
int updinst_permit(void) { return updinst_test == 2 && updinst_test_ok >= 0; }

/* /SHRUGSTART=1: windows/setup.iss waits until this process is gone and starts the new version at the end (a silent
 * setup from elsewhere, e.g. winget, does neither) */
static int run_setup(const wchar_t *exe, char *err, size_t n)
{
#ifdef SHRUG_WINDOWS
    wchar_t cmd[2000], dir[900];
    wcscpy(dir, exe);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) slash[1] = 0;
    _snwprintf(cmd, 1999, L"\"%ls\" /SILENT /NORESTART /SHRUGSTART=1 /LOG=\"%lssetup.log\"", exe, dir);
    cmd[1999] = 0;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        snprintf(err, n, "Windows %lu", (unsigned long)GetLastError());
        return -1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#else
    (void)exe; (void)err; (void)n;
    LOGI(TAG, "PC test build: the installer would start now");
#endif
    return 0;
}

int updinst_start(const unsigned char sha[32], char *err, size_t n)
{
    wchar_t w[900];
    unsigned char got[32], *buf = malloc(1 << 16);
    Sha256 h;
    size_t k;
    int rc = -1;
    snprintf(err, n, "?");
    /* open for reading by others only: nobody can swap the file between this check and the start */
    FILE *f = buf && wide(updinst_path(), w, 900) ? _wfsopen(w, L"rb", _SH_DENYWR) : NULL;
    if (f) {
        sha256_init(&h);
        while ((k = fread(buf, 1, 1 << 16, f)) > 0) sha256_add(&h, buf, k);
        sha256_end(&h, got);
        if (memcmp(got, sha, 32)) snprintf(err, n, "SHA-256");
        else rc = run_setup(w, err, n);
        fclose(f);
    }
    free(buf);
    return rc;
}
#endif
#endif
