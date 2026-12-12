/*
 * Start resume (P31; login_misc.md 1.3, home.md 2 "start resume", player_live.md 19; login_misc-10, player_live-38,
 * home-31; Android startup/StartResume.kt, HomeActivity.kt:133-141, ui/tv/player/PlayerExit.kt PlayerRestore,
 * activities/PlayerActivity.kt:64-79, 192-195).
 *
 * "Open the last channel on start" (pref_start_last_channel, off by default):
 *   - remember: while the switch is on, every live stream the player starts (PEV_OPENED / PEV_ITEM_CHANGED; not a
 *     recording, not a clip, not the recording of a live stream) stores its login, trimmed and lower-cased, only
 *     [a-z0-9_]{1,25}, in pref_start_last_login;
 *   - resume: once per process, only on a launcher start (the launch parameters name no deep link), with the switch on
 *     and a valid saved login: GET helix/streams?user_login=<login> as a JP_VISIBLE job while the splash and home load;
 *     live (and not hidden by a filter) -> the player opens over home exactly like OK on a card (row "live history",
 *     HelixParser's row of StartResume.liveStream), else home stays. Log "Last channel X: live, opening the player" /
 *     "offline, staying on the home screen". Back from that player lands on home.
 * Player restore (PlayerRestore, 15 min): Android brings the player back after it ended the process in the background,
 * but only when the player was left less than 15 min before; otherwise the app starts on home. On webOS the system may
 * end a hidden app the same way (TV check, P37). Here: going to the background with a player open writes
 * player_restore.json (the item the player was opened with, like the activity's intent, and the wall time); coming
 * back to the front or leaving the player deletes it. A launcher start that finds it younger than 15 min opens the
 * player with that item at once (and skips "last channel": the restored activity is not a fresh home screen); an
 * older one is only deleted.
 * Opening closes the start splash first (it hides home, which stays below the player; the splash would otherwise wait
 * under the player and fade out on the return).
 */
#include "livecard.h"

#include "app.h"
#include "clock.h"
#include "events.h"
#include "filter.h"
#include "fsutil.h"
#include "jobs.h"
#include "jw.h"
#include "log.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "sj.h"
#include "tapi.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "Start"
#define RESTORE_FILE "player_restore.json"

/* ---- pure parts (tests/test_startres.c ports StartResumeTest and PlayerExitTest) ---- */

int startres_valid_login(const char *login, char *out, size_t n)
{
    if (n) out[0] = 0;
    if (!login) return 0;
    while (*login && isspace((unsigned char)*login)) login++;
    size_t len = strlen(login);
    while (len && isspace((unsigned char)login[len - 1])) len--;
    if (len < 1 || len > 25 || len >= n) return 0;
    for (size_t i = 0; i < len; i++) {
        int c = tolower((unsigned char)login[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) { out[0] = 0; return 0; }
        out[i] = (char)c;
    }
    out[len] = 0;
    return 1;
}

int startres_should_resume(int enabled, int already_done, int fresh, int launcher, const char *saved_login)
{
    char l[32];
    return enabled && !already_done && fresh && launcher && startres_valid_login(saved_login, l, sizeof l);
}

int startres_restore_ok(long long left_at_ms, long long now_ms)
{
    return left_at_ms > 0 && now_ms - left_at_ms >= 0 && now_ms - left_at_ms < RESTORE_WINDOW_MS;
}

/* Intent.ACTION_MAIN: no deep link. A target (launch.c's keys "target"/"contentTarget", or a bare URI) means the app
 * was started by a link; other parameters (webOS adds its own on a launcher start) do not. */
int startres_is_launcher_start(const char *params)
{
    if (!params) return 1;
    const char *p = params;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (!*p) return 1;
    if (*p != '{') return strstr(p, "://") == NULL;
    Sj *o = sj_parse(p);
    int link = o && (sj_str(o, "target")[0] || sj_str(o, "contentTarget")[0]);
    sj_free(o);
    return !link;
}

static int is_live_stream(const Item *it)
{
    return (it->kind == IT_STREAM || it->kind == IT_CHANNEL) && it->vod_id <= 0;
}

void startres_remember(const Item *it)
{
    if (!it || !is_live_stream(it)) return;
    char login[32];
    if (!startres_valid_login(it->login, login, sizeof login)) return;
    if (!pref_bool(PREF_pref_start_last_channel)) return;
    if (strcmp(pref_str(PREF_pref_start_last_login), login) || !pref_is_set(PREF_pref_start_last_login))
        pref_set_str(PREF_pref_start_last_login, login);
}

/* ---- the restore record ---- */

static struct {
    int claimed;                  /* StartResume.done */
    int have_opened;              /* the item the open player was opened with */
    Item opened;
    int written;                  /* player_restore.json may exist */
    Item pending;                 /* to open in the first loop pass */
    int has_pending;
    int resumed;                  /* testdrive: 1 last channel opened, 2 restored, -1 offline */
} sr;

typedef struct { char path[600]; char *data; size_t n; } IoWrite;

static void path_of(char *out, size_t n) { fs_join(out, n, app_data_dir(), RESTORE_FILE); }

static void io_write(void *ud)
{
    IoWrite *w = ud;
    if (w->data) fs_write_atomic(w->path, w->data, w->n);
    else fs_remove(w->path);
    free(w->data);
    free(w);
}

static void restore_delete(void)
{
    if (!sr.written) return;
    sr.written = 0;
    IoWrite *w = calloc(1, sizeof *w);
    if (!w) return;
    path_of(w->path, sizeof w->path);
    io_submit(io_write, w);
}

static void restore_write(void)
{
    JsonW j;
    jw_init(&j, 0);
    jw_obj(&j);
    jw_kint(&j, "left_at", (long long)wall_ms());
    jw_kint(&j, "kind", sr.opened.kind);
    jw_kint(&j, "row", sr.opened.row);
    jw_kstr(&j, "id", sr.opened.id);
    jw_kstr(&j, "user_id", sr.opened.user_id);
    jw_kstr(&j, "login", sr.opened.login);
    jw_kstr(&j, "name", sr.opened.name);
    jw_kstr(&j, "title", sr.opened.title);
    jw_kstr(&j, "game_id", sr.opened.game_id);
    jw_kstr(&j, "game", sr.opened.game);
    jw_kstr(&j, "thumb", sr.opened.thumb);
    jw_kstr(&j, "avatar", sr.opened.avatar);
    jw_kint(&j, "vod_id", sr.opened.vod_id);
    jw_kint(&j, "vod_type", sr.opened.vod_type);
    jw_kint(&j, "duration_s", sr.opened.duration_s);
    jw_kint(&j, "offset_s", sr.opened.offset_s);
    jw_kbool(&j, "live", sr.opened.live);
    jw_end(&j);
    IoWrite *w = calloc(1, sizeof *w);
    if (w) {
        path_of(w->path, sizeof w->path);
        w->data = jw_take(&j, &w->n);
        if (w->data) {
            io_submit(io_write, w);
            sr.written = 1;
        } else {
            free(w);
        }
    }
    jw_free(&j);
}

static int restore_read(Item *it)
{
    char path[600];
    path_of(path, sizeof path);
    size_t n = 0;
    char *text = fs_read_all(path, &n);
    if (!text) return 0;
    fs_remove(path);                  /* read once: a crash right after the restore must not loop */
    Sj *o = sj_parse_n(text, n);
    free(text);
    int ok = 0;
    if (o && startres_restore_ok(sj_ll(o, "left_at", 0), (long long)wall_ms())) {
        memset(it, 0, sizeof *it);
        it->kind = (ItemKind)sj_ll(o, "kind", IT_STREAM);
        it->row = (RowType)sj_ll(o, "row", ROW_NONE);
        snprintf(it->id, sizeof it->id, "%s", sj_str(o, "id"));
        snprintf(it->user_id, sizeof it->user_id, "%s", sj_str(o, "user_id"));
        snprintf(it->login, sizeof it->login, "%s", sj_str(o, "login"));
        snprintf(it->name, sizeof it->name, "%s", sj_str(o, "name"));
        snprintf(it->title, sizeof it->title, "%s", sj_str(o, "title"));
        snprintf(it->game_id, sizeof it->game_id, "%s", sj_str(o, "game_id"));
        snprintf(it->game, sizeof it->game, "%s", sj_str(o, "game"));
        snprintf(it->thumb, sizeof it->thumb, "%s", sj_str(o, "thumb"));
        snprintf(it->avatar, sizeof it->avatar, "%s", sj_str(o, "avatar"));
        it->vod_id = sj_ll(o, "vod_id", 0);
        it->vod_type = (VodType)sj_ll(o, "vod_type", VOD_ARCHIVE);
        it->duration_s = (int)sj_ll(o, "duration_s", 0);
        it->offset_s = (int)sj_ll(o, "offset_s", -1);
        it->progress_pct = -1;
        it->live = sj_bool(o, "live", 0) ? 1 : 0;
        ok = it->kind >= IT_STREAM && it->kind <= IT_CLIP && (it->login[0] || it->user_id[0] || it->id[0]);
    }
    sj_free(o);
    return ok;
}

/* ---- opening the player over home ---- */

static void open_player(const Item *it)
{
    if (player_is_open()) return;
    const struct ScreenDef *sd = reg_screen_by_name("splash");
    Screen *s = sd ? nav_find(sd) : NULL;
    if (s) {
        if (nav_top() == s) nav_pop();
        else nav_close(s);
    }
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.row = it->row;
    a.start_ms = -1;
    nav_go(NAV_PLAYER, &a);
}

static void open_pending(void *ud)
{
    (void)ud;
    if (!sr.has_pending) return;
    sr.has_pending = 0;
    open_player(&sr.pending);
}

typedef struct { char login[32]; Item it; int live; } LookupJob;

static void lookup_run(void *ud)
{
    LookupJob *j = ud;
    char path[96];
    snprintf(path, sizeof path, "streams?user_login=%s", j->login);
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    Sj *root = NULL;
    int st = tapi_helix(&o, path, &root);
    if (st == 200 && root) {
        ItemList l = { 0 };
        tapi_items(&l, sj_get(root, "data"), tapi_item_stream, ROW_LIVE_HISTORY);
        filter_apply(&l);
        if (l.n > 0) {
            j->it = l.v[0];
            j->live = 1;
        }
        items_free(&l);
    }
    sj_free(root);
}

static void lookup_done(void *ud, int dropped)
{
    LookupJob *j = ud;
    if (!dropped) {
        LOGI(TAG, "Last channel %s: %s", j->login, j->live ? "live, opening the player" : "offline, staying on the home screen");
        sr.resumed = j->live ? 1 : -1;
        if (j->live) open_player(&j->it);
    }
    free(j);
}

/* StartResume.claim + PlayerActivity's restore check; once per process */
static void claim(const char *params)
{
    if (sr.claimed) return;
    sr.claimed = 1;
    int launcher = startres_is_launcher_start(params);
    Item it;
    if (restore_read(&it) && launcher) {
        LOGI(TAG, "Player left less than 15 min ago: opening it again");
        sr.pending = it;
        sr.has_pending = 1;
        sr.resumed = 2;
        app_post(open_pending, NULL);
        return;
    }
    char saved[64];
    pref_str_copy(PREF_pref_start_last_login, saved, sizeof saved);
    if (!startres_should_resume(pref_bool(PREF_pref_start_last_channel), 0, 1, launcher,
                                pref_is_set(PREF_pref_start_last_login) ? saved : NULL)) return;
    LookupJob *j = calloc(1, sizeof *j);
    if (!j) return;
    startres_valid_login(saved, j->login, sizeof j->login);
    if (!jobs_submit(JP_VISIBLE, 0, NULL, lookup_run, lookup_done, j)) free(j);
}

/* ---- events ---- */

static void on_player(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)ud;
    const Item *it = data;
    if (a == PEV_OPENED || a == PEV_ITEM_CHANGED) {
        if (it) startres_remember(it);
        if (a == PEV_OPENED && it) {
            sr.opened = *it;
            sr.have_opened = 1;
        }
    } else if (a == PEV_CLOSED) {
        sr.have_opened = 0;
        restore_delete();
    }
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (a) restore_delete();
    else if (sr.have_opened && player_is_open()) restore_write();
}

REGISTER_INIT(startres_init, INIT_SCREENS + 80);
int startres_init(void)
{
    app_listen(EV_PLAYER, on_player, NULL);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    const char *params = app_launch_params();
#ifdef SHRUG_DESKTOP
    if (getenv("SHRUG_LAUNCH_PARAMS")) params = getenv("SHRUG_LAUNCH_PARAMS");
#endif
    claim(params);
    return 0;
}

#ifdef SHRUG_DESKTOP
int startres__resumed(void) { return sr.resumed; }
int startres__written(void) { return sr.written; }
void startres__reset(void) { memset(&sr, 0, sizeof sr); }
void startres__claim(const char *params) { claim(params); }
void startres__player_event(int pev, const Item *it) { on_player(EV_PLAYER, pev, (void *)it, NULL); }
void startres__foreground(int on) { on_foreground(EV_FOREGROUND, on, NULL, NULL); }
#endif
