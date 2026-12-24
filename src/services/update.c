/*
 * Update notice of the public edition (P38,; Android's UpdateChecker, docs/parity/login_misc.md
 * 11, with the release file of the webOS edition as its source).
 *
 * Source: the apps.json of the newest GitHub release (UPDATE_SOURCE), the file the Homebrew Channel reads and every
 * release must carry (tools/publish.py packages). One GET of about 1.3 KB that GitHub redirects to its asset host
 * (net.c follows redirects); it is no API call, so the 60-per-hour limit of api.github.com does not apply.
 *
 * When: on start, 8 s after the home screen is ready, a JP_IDLE job; on returning to the foreground only when the last
 * check is a day old. Without a network check (last one younger than a day) the start still decides from the stored
 * answer, so the notice does not wait a day. pref_update_check off: no automatic check, and the settings action is
 * greyed out (it depends on the switch, as on Android); the companion's button still asks.
 *
 * The notice, only on the home screen and never over the player or another dialog: the first time per version a
 * dialog (webOS: "Open Homebrew Channel" / "Later"; Android and an installed Windows app: "Install now" / "Later"
 *, which opens the card of updcard.c; else the release page, on Windows with "Open in
 * browser" / "Later"); for a version already offered
 * at most one toast a day. Not on home when the answer comes: asked again every 20 s while the app is in front. The
 * action "Check now" (settings) shows the dialog over the settings page for any newer version and otherwise the toast
 * "up to date" / "could not check".
 *
 * "Install now" is there only while update_key.h holds the public key of the release signature; without one, and in a
 * portable copy, the notice names the release page.
 *
 * Only builds of the released edition ask (update_supported): a build rolled out another way has its own numbering, and
 * an offered "update" would replace it.
 *
 * State in priv/update.json (never in the settings export): {"last_check":ms,"latest":"3.2.0","notified":"3.2.0",
 * "toast":ms,"resume":ms}. The companion's Version tab reads a snapshot under `lock` (httpd thread); everything else runs on the
 * main thread.
 */
#include "update.h"

#include "app.h"
#include "clock.h"
#include "dialog.h"
#include "events.h"
#include "jobs.h"
#include "jw.h"
#include "log.h"
#include "net.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "toast.h"
#include "tr.h"
#ifdef UPDATE_IN_APP
#include "updget.h"
#include "updinst.h"
#include "update_key.h"
#endif

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SHRUG_WINDOWS
#include <SDL2/SDL.h>
#endif
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
#include <glib.h>
#include <luna-service2/lunaservice.h>
#endif

#define TAG "Update"
#define DAY_MS          (24LL * 3600 * 1000)
#define START_DELAY_MS  8000
#define RETRY_MS        20000
#define TOAST_MS        8000
#define RESUME_MS       (10LL * 60 * 1000)

static struct {
    int64_t last_check, toast_at;
    char latest[32], notified[32];
    int checking;           /* a job is out */
    int ui;                 /* the running check came from the settings action */
    int pending;            /* a newer version waits for the home screen */
    int pending_ui;
    int started;            /* the start check ran */
    int requested;          /* update_check_now posted a check that has not started yet (companion: "checking") */
    int resumed;            /* the app ended on Android's permission page: offer the version again at once */
    int dialogs, toasts;    /* shown since start (testdrive update_count) */
    AppTimer retry;
} up;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;   /* latest / last_check / checking for the companion */

int update_supported(void)
{
    return !PREFS_EDITION_HOMELAB;
}

/* ---- state file ---- */

static void load(void)
{
    char *json = NULL;
    if (priv_read("update", &json) != 0 || !json) return;
    Sj *o = sj_parse(json);
    if (o) {
        up.last_check = (int64_t)sj_num(o, "last_check");
        up.toast_at = (int64_t)sj_num(o, "toast");
        snprintf(up.latest, sizeof up.latest, "%s", sj_str(o, "latest"));
        snprintf(up.notified, sizeof up.notified, "%s", sj_str(o, "notified"));
        int64_t left = wall_ms() - (int64_t)sj_num(o, "resume");
        up.resumed = left >= 0 && left < RESUME_MS;
    }
    sj_free(o);
    free(json);
}

static void save_resume(int64_t resume)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kint(&w, "last_check", up.last_check);
    jw_kstr(&w, "latest", up.latest);
    jw_kstr(&w, "notified", up.notified);
    jw_kint(&w, "toast", up.toast_at);
    if (resume) jw_kint(&w, "resume", resume);
    jw_end(&w);
    if (priv_write("update", jw_cstr(&w)) != 0) LOGW(TAG, "Could not save the update state");
    jw_free(&w);
}

static void save(void) { save_resume(0); }

#ifdef UPDATE_IN_APP
void update_expect_return(void) { save_resume(wall_ms()); }

const char *update_pubkey(void)
{
#ifdef UPDINST_TEST
    /* the key of tests/net/P38/install: everybody can compute its secret half (make.py there), so only this build
     * knows it */
    if (updinst_test) return "RWRURVNULS0tLXIwCizIsvVm3X6ao6sffZEBRD1QxYycCoTi6T2lXDV/";
#endif
    return UPDATE_PUBKEY;
}
#endif

/* 1 = "Install now": the app can do it, and it can check what it installs */
static int in_app(void)
{
#ifdef UPDATE_IN_APP
    return updinst_can() && update_pubkey()[0];
#else
    return 0;
#endif
}

/* ---- the notice ---- */

static int newer(void)
{
    return up.latest[0] && upd_vercmp(up.latest, app_version()) > 0;
}

static int top_is(const char *name)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, name);
}

#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
static void hbchannel_failed(void *ud)
{
    (void)ud;
    toast_hint(tr(S_webos_update_no_hbchannel), TOAST_MS);
}

/* The launcher's answer: returnValue false when the Homebrew Channel is not installed or may not start (the call
 * itself was sent). The answer may come on luna's thread, so the toast goes through app_post. */
static bool on_launch(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h; (void)ctx;
    const char *p = LSMessageGetPayload(msg);
    Sj *o = sj_parse(p ? p : "");
    int ok = sj_bool(o, "returnValue", 0);
    sj_free(o);
    if (ok) LOGI(TAG, "Opened the Homebrew Channel");
    else {
        LOGW(TAG, "Homebrew Channel did not open: %.200s", p ? p : "(no answer)");
        app_post(hbchannel_failed, NULL);
    }
    return true;
}
#endif

static void open_hbchannel(void)
{
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
    static LSHandle *ls;
    LSError err;
    LSErrorInit(&err);
    if (!ls && (!LSRegister(NULL, &ls, &err) || !LSGmainAttach(ls, g_main_loop_new(NULL, FALSE), &err))) ls = NULL;
    if (!ls || !LSCallOneReply(ls, "luna://com.webos.applicationManager/launch", "{\"id\":\"org.webosbrew.hbchannel\"}",
                               on_launch, NULL, NULL, &err)) {
        LOGW(TAG, "Could not ask for the Homebrew Channel: %s", err.message ? err.message : "?");
        LSErrorFree(&err);
        hbchannel_failed(NULL);
    }
#else
    LOGI(TAG, "Homebrew Channel exists only on webOS");
#endif
}

/* webOS and the PC build (which stands in for the TV): the Homebrew Channel; Android and Windows: the release page */
static int hbchannel_ui(void)
{
#if defined(SHRUG_ANDROID) || defined(SHRUG_WINDOWS)
    return 0;
#else
    return 1;
#endif
}

/* The notice where no Homebrew Channel is: the release page. On Windows it carries the installer and the portable ZIP
 *. */
static void update_text(char *text, size_t n)
{
    TRF(text, n, S_update_available, TA_S(up.latest), TA_S(UPDATE_RELEASES));
}

static void dialog_done(int choice, const char *text, void *ud)
{
    (void)text; (void)ud;
    if (choice != 1) return;
#ifdef UPDATE_IN_APP
    if (in_app()) { update_card_open(up.latest); return; }
#endif
#ifdef SHRUG_WINDOWS
    if (SDL_OpenURL(UPDATE_RELEASES "/latest")) LOGW(TAG, "No browser for the release page: %s", SDL_GetError());
#endif
    if (hbchannel_ui()) open_hbchannel();
}

static void show_dialog(void)
{
    char title[160], text[600];
    TRF(title, sizeof title, S_update_title, TA_S(up.latest));
    LOGI(TAG, "Offering version %s (running %s)", up.latest, app_version());
#ifdef UPDATE_IN_APP
    if (in_app()) {
        TRF(text, sizeof text, updinst_asks() ? S_webos_updcard_android : S_webos_updcard_windows, TA_S(app_version()));
        dialog_confirm(title, text, tr(S_update_install), tr(S_update_later), 0, dialog_done, NULL);
        return;
    }
#endif
    if (hbchannel_ui()) {
        TRF(text, sizeof text, S_webos_update_hint, TA_S(app_version()));
        dialog_confirm(title, text, tr(S_webos_update_open), tr(S_update_later), 0, dialog_done, NULL);
    } else {
        update_text(text, sizeof text);
#ifdef SHRUG_WINDOWS
        dialog_confirm(title, text, tr(S_login_open_browser), tr(S_update_later), 0, dialog_done, NULL);
#else
        dialog_info(title, text, NULL, NULL);
#endif
    }
}

static void show_toast(void)
{
    char text[300], title[160];
    if (in_app()) {                     /* where the dialog comes again */
        TRF(title, sizeof title, S_update_title, TA_S(up.latest));
        snprintf(text, sizeof text, "%s – %s", title, tr(S_home_update_card_hint));
    } else if (hbchannel_ui()) TRF(text, sizeof text, S_webos_update_toast, TA_S(up.latest));
    else update_text(text, sizeof text);
    toast_hint(text, TOAST_MS);
    LOGI(TAG, "Reminded of version %s", up.latest);
}

static int may_show(int ui)
{
    if (!app_foreground() || dialog_open() || player_is_open()) return 0;
    return ui ? 1 : top_is("home");
}

static void retry(void *ud);

static void offer(int ui)
{
    if (!newer()) return;
    if (!may_show(ui)) {
        up.pending = 1;
        up.pending_ui |= ui;
        if (!up.retry) up.retry = app_timer(RETRY_MS, retry, NULL);
        return;
    }
    up.pending = up.pending_ui = 0;
    if (ui || up.resumed || strcmp(up.notified, up.latest)) {
        up.resumed = 0;
        show_dialog();
        up.dialogs++;
        snprintf(up.notified, sizeof up.notified, "%s", up.latest);
        up.toast_at = wall_ms();        /* the dialog counts as today's notice: the first toast comes a day later */
        save();
    } else if (wall_ms() - up.toast_at >= DAY_MS) {
        show_toast();
        up.toasts++;
        up.toast_at = wall_ms();
        save();
    }
}

static void retry(void *ud)
{
    (void)ud;
    up.retry = 0;
    if (!up.pending) return;
    if (!app_foreground()) { up.pending = up.pending_ui = 0; return; }   /* the next start or foreground decides */
    offer(up.pending_ui);
}

/* ---- the check ---- */

typedef struct {
    int rc;
    long status;
    char ver[32];
} CheckJob;

static void check_run(void *ud)
{
    CheckJob *j = ud;
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = 15000;
    o.max_bytes = 64 * 1024;
    Buf b = {0};
    j->rc = -1;
    if (net_request_ex(UPDATE_SOURCE, &o, &b) == 0) {
        j->status = b.status;
        if (b.status == 200) j->rc = upd_parse_apps(b.data, j->ver, sizeof j->ver);
    }
    buf_free(&b);
}

static void check_done(void *ud, int dropped)
{
    CheckJob *j = ud;
    int ui = up.ui;
    pthread_mutex_lock(&lock);
    up.checking = 0;
    up.ui = 0;
    if (!dropped && !j->rc) {
        up.last_check = wall_ms();
        snprintf(up.latest, sizeof up.latest, "%s", j->ver);
    }
    pthread_mutex_unlock(&lock);
    if (dropped || j->rc) {
        LOGW(TAG, "Update check failed (HTTP %ld)", j->status);
        if (ui) toast_hint(tr(S_update_failed), TOAST_MS);
    } else {
        save();
        LOGI(TAG, "Newest release %s, running %s", up.latest, app_version());
        if (newer()) offer(ui);
        else if (ui) toast_hint(tr(S_update_up_to_date), TOAST_MS);
    }
    free(j);
}

static void start_check(int ui)
{
    pthread_mutex_lock(&lock);
    up.requested = 0;
    pthread_mutex_unlock(&lock);
    if (!update_supported()) return;
    if (up.checking) { up.ui |= ui; return; }
    CheckJob *j = calloc(1, sizeof *j);
    if (!j) return;
    pthread_mutex_lock(&lock);
    up.checking = 1;
    up.ui = ui;
    pthread_mutex_unlock(&lock);
    if (!jobs_submit(JP_IDLE, 0, "p38_update", check_run, check_done, j)) {
        pthread_mutex_lock(&lock);
        up.checking = 0;
        up.ui = 0;
        pthread_mutex_unlock(&lock);
        free(j);
    }
}

static void post_check(void *ud)
{
    start_check((int)(intptr_t)ud);
}

void update_check_now(int from_ui)
{
    if (!update_supported()) return;
    pthread_mutex_lock(&lock);
    up.requested = 1;
    pthread_mutex_unlock(&lock);
    app_post(post_check, (void *)(intptr_t)(from_ui ? 1 : 0));
}

/* The daily rule: a network check when the last one is a day old, else the stored answer decides. */
static void daily(void)
{
    if (!update_supported() || !pref_bool(PREF_pref_update_check)) return;
    if (wall_ms() - up.last_check >= DAY_MS || up.last_check > wall_ms()) start_check(0);
    else offer(0);
}

#ifdef UPDATE_IN_APP
static void drop_download(void *ud) { (void)ud; updinst_drop(); }
#endif

static void start_timer(void *ud)
{
    (void)ud;
#ifdef UPDATE_IN_APP
    if (!nav_top() || !top_is("updcard")) io_submit(drop_download, NULL);     /* what the last update left behind */
#endif
    if (up.resumed) offer(0);
    else daily();
}

static void on_home_ready(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data; (void)ud;
    if (up.started) return;
    up.started = 1;
    app_timer(up.resumed ? 500 : START_DELAY_MS, start_timer, NULL);
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (a && up.started) daily();
}

REGISTER_INIT(update_init, INIT_SERVICES + 63);
int update_init(void)
{
    if (!update_supported()) return 0;
    load();
    app_listen(EV_HOME_READY, on_home_ready, NULL);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    return 0;
}

/* Settings "Check now" (settings.xml pref_update_check_now): the answer comes as a toast or the dialog. */
REGISTER_ACTION("pref_update_check_now", update_action_check);
int update_action_check(const char *akey_, char *msg_, size_t msg_n_)
{
    (void)akey_;
    if (!update_supported()) return 0;
    start_check(1);
    if (msg_n_) msg_[0] = 0;
    return 1;
}

/* ---- companion ---- */

void update_write_json(struct JsonW *w, int install_failed, const char *version, const char *device, const char *os)
{
    char latest[32];
    int64_t last;
    int checking;
    pthread_mutex_lock(&lock);
    snprintf(latest, sizeof latest, "%s", up.latest);
    last = up.last_check;
    checking = up.checking || up.requested;
    pthread_mutex_unlock(&lock);
    int avail = latest[0] && upd_vercmp(latest, version) > 0;
    jw_obj(w);
    jw_kstr(w, "version", version);
    jw_kstr(w, "edition", "public");
    jw_kstr(w, "device", device);
    jw_kstr(w, "android", os);
    jw_kbool(w, "check_supported", 1);
    jw_kbool(w, "check_enabled", pref_bool(PREF_pref_update_check));
    jw_kbool(w, "install_supported", 0);
    jw_kbool(w, "install_enabled", 0);
    jw_kbool(w, "may_install", 0);
    jw_kint(w, "last_check", last);
    jw_kbool(w, "checking", checking);
    jw_kstr(w, "status", avail ? "available" : last ? "current" : "unknown");
    if (avail) {
        char url[160];
        snprintf(url, sizeof url, "%s/tag/v%s", UPDATE_RELEASES, latest);
        jw_key(w, "latest");
        jw_obj(w);
        jw_kstr(w, "version", latest);
        jw_kstr(w, "url", url);
        jw_kstr(w, "notes", "");
        jw_kbool(w, "installable", 0);
        jw_end(w);
    }
    jw_key(w, "install");
    jw_obj(w);
    jw_kstr(w, "phase", install_failed ? "error" : "");
    jw_kint(w, "percent", 0);
    jw_kstr(w, "message", install_failed ? "disabled" : "");
    jw_end(w);
    jw_end(w);
}

#ifdef SHRUG_DESKTOP
/* testdrive "update_offer <version> [ui]": the check answered <version> (drive scripts of P38: the dialog, the toast
 * for a version already offered). "update_reset" forgets the stored state. */
REGISTER_TD("update_offer", td_update_offer);
int td_update_offer(const char *td_args_)
{
    char ver[32] = "", ui[8] = "";
    if (sscanf(td_args_ ? td_args_ : "", "%31s %7s", ver, ui) < 1) return 1;
    snprintf(up.latest, sizeof up.latest, "%s", ver);
    up.last_check = wall_ms();
    offer(!strcmp(ui, "ui"));
    return 0;
}

/* testdrive "update_count <dialogs> <toasts>": fails unless that many notices were shown since the start */
REGISTER_TD("update_count", td_update_count);
int td_update_count(const char *td_args_)
{
    int d = -1, t = -1;
    if (sscanf(td_args_ ? td_args_ : "", "%d %d", &d, &t) != 2) return 1;
    if (d != up.dialogs || t != up.toasts) {
        fprintf(stderr, "update_count: %d dialogs and %d toasts, expected %d and %d\n", up.dialogs, up.toasts, d, t);
        return 2;
    }
    return 0;
}

/* testdrive "update_age <hours>": the last notice and the last check lie that many hours further back (a day passes
 * without waiting a day) */
REGISTER_TD("update_age", td_update_age);
int td_update_age(const char *td_args_)
{
    int h = 0;
    if (sscanf(td_args_ ? td_args_ : "", "%d", &h) != 1 || h < 0) return 1;
    up.toast_at -= (int64_t)h * 3600 * 1000;
    up.last_check -= (int64_t)h * 3600 * 1000;
    return 0;
}

/* testdrive "update_ui lg|windows|android [off|nopage]": the notice offers and installs like that system, with a test
 * key and without starting an installer. off, nopage: Android's "Install unknown apps" is off, its page is missing.
 * Only in the PC test build: the Windows app knows no test key */
REGISTER_TD("update_ui", td_update_ui);
int td_update_ui(const char *td_args_)
{
    char sys[12] = "", sw[12] = "";
    if (sscanf(td_args_ ? td_args_ : "", "%11s %11s", sys, sw) < 1) return 1;
#ifdef UPDINST_TEST
    updinst_test = !strcmp(sys, "windows") ? 1 : !strcmp(sys, "android") ? 2 : 0;
    updinst_test_ok = !strcmp(sw, "off") ? 0 : !strcmp(sw, "nopage") ? -1 : 1;
    return 0;
#else
    return 1;
#endif
}

REGISTER_TD("update_reset", td_update_reset);
int td_update_reset(const char *td_args_)
{
    (void)td_args_;
    memset(up.latest, 0, sizeof up.latest);
    memset(up.notified, 0, sizeof up.notified);
    up.last_check = up.toast_at = 0;
    up.pending = up.pending_ui = 0;
    save();
    return 0;
}
#endif
