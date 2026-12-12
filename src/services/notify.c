/*
 * The live ticker (P31; login_misc.md 6.1, login_misc-12; Android notification/LiveNotificationTicker.kt).
 *
 * While the app is in front (lifecycle.c starts and stops it) it asks Twitch for the followed live streams: at once,
 * then 60 s after each answer ("poll, then wait 60 s"). Only the very first start of the process waits for the home
 * screen (EV_HOME_READY, at most NOTIFY_BOOT_WAIT_MS): before, the first poll was queued ahead of the profile and asked
 * the same followed-live requests as the home row. A poll does nothing while both "Live
 * notifications" (pref_notification_on) and "Live card in the player" (pref_notification_player_card, on by default)
 * are off or nobody is signed in. The first poll only takes stock. Every later poll compares the user ids with the
 * previous answer; for each newly live channel, in the answer's order (viewers descending):
 *   - hub event "followed_live" {channel, login, category, title, favorite} and EV_NOTIFY, whatever the settings say;
 *   - skipped when "favourites only" is on and it is no favourite, or during the quiet hours (quiet.c);
 *   - with the card switch on and a player open: offered to the player's card (livecard.c); a card the gate refuses
 *     is dropped, there is no toast instead (PlayerCardsController.kt:107);
 *   - else with pref_notification_on: a toast, "Minimal" (name in accent) or "Detailed" (avatar, title), at the
 *     position, size and duration of the settings (toast.h, P12 draws it; one per channel, tag = login).
 * Then the known set becomes the answer's ids. A failed request changes nothing. The known set and the first-poll flag
 * stay when the ticker stops (background), so a channel that went live meanwhile is announced after the return; only a
 * new process takes stock again. Filters apply (filter.h: notifications), the favourites come from the store.
 * The request is a JP_IDLE job (runs only when nothing else waits), so it never delays a page or a stream start.
 */
#include "livecard.h"

#include "account.h"
#include "app.h"
#include "clock.h"
#include "events.h"
#include "filter.h"
#include "hub.h"
#include "jobs.h"
#include "jw.h"
#include "log.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "store.h"
#include "tapi.h"
#include "toast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TAG "LiveNotificationTicker"
#define NOTIFY_BOOT_WAIT_MS 10000u      /* the first poll without EV_HOME_READY (started into the player, no home) */

typedef struct {
    ItemList out;
    int rc;
    unsigned run_id;
} PollJob;

static struct {
    int running;
    int first;                    /* isFirstPoll: until one answer was taken in */
    int in_flight;
    unsigned run_id;              /* bumps on every stop: an answer of a stopped run is dropped (job cancelled) */
    AppTimer timer;
    char (*known)[24];            /* knownLiveChannelIds */
    int n_known, cap_known;
    int polls;                    /* answers taken in (testdrive) */
    int home_seen;                /* EV_HOME_READY came (once per process) */
    int boot_wait;                /* the first poll waits for EV_HOME_READY (timer = the fallback) */
} tk = { .first = 1 };

static void schedule(void);

static int switches_on(void)
{
    return pref_bool(PREF_pref_notification_on) || pref_bool(PREF_pref_notification_player_card);
}

static int known_has(const char *id)
{
    for (int i = 0; i < tk.n_known; i++)
        if (!strcmp(tk.known[i], id)) return 1;
    return 0;
}

static void known_set(const ItemList *l)
{
    if (l->n > tk.cap_known) {
        void *p = realloc(tk.known, (size_t)l->n * sizeof *tk.known);
        if (!p) return;                   /* keep the old set: the next poll compares with it */
        tk.known = p;
        tk.cap_known = l->n;
    }
    tk.n_known = 0;
    for (int i = 0; i < l->n; i++)
        snprintf(tk.known[tk.n_known++], sizeof tk.known[0], "%s", l->v[i].user_id);
}

static void free_item(void *p) { free(p); }

/* The hub event of every newly live channel (for Home Assistant and the phone), independent of the toast settings */
static void hub_followed_live(const Item *it)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "channel", it->name);
    jw_kstr(&w, "login", it->login);
    jw_kstr(&w, "category", it->game);
    jw_kstr(&w, "title", it->title);
    jw_kbool(&w, "favorite", it->favorite);
    jw_end(&w);
    hub_event("followed_live", jw_cstr(&w));
    jw_free(&w);
}

static int quiet_now(void)
{
    struct tm tm;
    local_time(wall_ms(), &tm);
    return quiet_is_quiet(pref_bool(PREF_pref_notification_quiet), pref_int(PREF_pref_notification_quiet_from),
                          pref_int(PREF_pref_notification_quiet_to), tm.tm_hour);
}

static void show_toast(const Item *it)
{
    ToastSpec t;
    memset(&t, 0, sizeof t);
    int type = (int)pref_int(PREF_prefs_notification_type);
    t.layout = type == 1 ? TOAST_DETAILED : TOAST_MINIMAL;
    t.position = (int)pref_int(PREF_prefs_notification_position);
    t.duration_ms = (int)pref_int(PREF_pref_notification_duration);
    t.font_sp = (int)pref_int(PREF_prefs_notification_font_size);
    t.animation = (int)pref_int(PREF_pref_notification_animation);
    /* movie.displayName ?: movie.login: displayName is never null (Movie.kt:83), so the login is never used */
    t.name = it->name;
    if (type == 1) {
        t.title = it->title;
        t.avatar_url = it->avatar;
    }
    t.tag = it->login;
    toast_show(&t);
}

void notify_newly_live(const Item *it)
{
    hub_followed_live(it);
    Item *copy = malloc(sizeof *copy);
    if (copy) {
        *copy = *it;
        app_emit(EV_NOTIFY, 0, copy, free_item);
    }
    if (pref_bool(PREF_pref_notification_foreground_favorite_only) && !it->favorite) return;
    if (quiet_now()) return;
    if (pref_bool(PREF_pref_notification_player_card) && player_is_open()) {
        livecard_offer(it);
        return;
    }
    if (pref_bool(PREF_pref_notification_on)) show_toast(it);
}

/* ---- the poll ---- */

static void poll_run(void *ud)
{
    PollJob *j = ud;
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    j->rc = tw_followed_live(&o, &j->out);
    if (!j->rc) filter_apply(&j->out);
}

static void take_in(PollJob *j)
{
    if (j->rc) {
        LOGW(TAG, "Failed to load followed streams for notifications");
        return;
    }
    /* the stream list carries no favourite flag: mark them from the store */
    for (int i = 0; i < j->out.n; i++) j->out.v[i].favorite = fav_has(j->out.v[i].user_id) ? 1 : 0;
    if (!tk.first) {
        for (int i = 0; i < j->out.n; i++)
            if (j->out.v[i].user_id[0] && !known_has(j->out.v[i].user_id)) notify_newly_live(&j->out.v[i]);
    }
    known_set(&j->out);
    tk.first = 0;
    tk.polls++;
}

static void poll_done(void *ud, int dropped)
{
    PollJob *j = ud;
    if (j->run_id == tk.run_id) {         /* else: an answer of a stopped run (Android cancels the coroutine) */
        tk.in_flight = 0;
        if (tk.running) {
            if (!dropped) take_in(j);
            schedule();
        }
    }
    items_free(&j->out);
    free(j);
}

static void poll(void *ud)
{
    (void)ud;
    tk.timer = 0;
    tk.boot_wait = 0;
    if (!tk.running) return;
    if (!switches_on() || !acc_signed_in() || tk.in_flight) { schedule(); return; }
    PollJob *j = calloc(1, sizeof *j);
    if (!j) { schedule(); return; }
    j->run_id = tk.run_id;
    tk.in_flight = 1;
    if (!jobs_submit(JP_IDLE, 0, "p31_notify", poll_run, poll_done, j)) {
        tk.in_flight = 0;
        free(j);
        schedule();
    }
}

static void schedule(void)
{
    if (!tk.running) return;
    if (tk.timer) app_timer_cancel(tk.timer);
    tk.timer = app_timer(NOTIFY_POLL_MS, poll, NULL);
}

void notify_start(void)
{
    if (tk.running) return;
    tk.running = 1;
    LOGD(TAG, "Live notification ticker started in foreground");
    if (!tk.home_seen) {                  /* process start: after the home screen's profile and rows */
        if (tk.timer) app_timer_cancel(tk.timer);
        tk.timer = app_timer(NOTIFY_BOOT_WAIT_MS, poll, NULL);
        tk.boot_wait = 1;
        return;
    }
    poll(NULL);
}

static void on_home_ready(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data; (void)ud;
    if (tk.home_seen) return;
    tk.home_seen = 1;
    if (!tk.running || !tk.boot_wait) return;
    if (tk.timer) app_timer_cancel(tk.timer);
    tk.timer = 0;
    poll(NULL);                           /* JP_IDLE: still waits until the home jobs are through */
}

/* before lifecycle_init (INIT_SERVICES + 62) starts the ticker */
REGISTER_INIT(notify_init, INIT_SERVICES + 61);
int notify_init(void)
{
    app_listen(EV_HOME_READY, on_home_ready, NULL);
    return 0;
}

void notify_stop(void)
{
    if (!tk.running) return;
    tk.running = 0;
    tk.run_id++;
    tk.in_flight = 0;
    tk.boot_wait = 0;
    if (tk.timer) app_timer_cancel(tk.timer);
    tk.timer = 0;
    LOGD(TAG, "Live notification ticker stopped (background or disabled)");
}

int notify_running(void) { return tk.running; }

#ifdef SHRUG_DESKTOP
int notify__polls(void) { return tk.polls; }
int notify__first(void) { return tk.first; }
void notify__poll_now(void)
{
    if (tk.timer) app_timer_cancel(tk.timer);
    tk.timer = 0;
    tk.in_flight = 0;
    poll(NULL);
}
#endif

REGISTER_QUIT(notify_quit, INIT_SERVICES + 60);
void notify_quit(void)
{
    notify_stop();
    free(tk.known);
    tk.known = NULL;
    tk.n_known = tk.cap_known = 0;
}
