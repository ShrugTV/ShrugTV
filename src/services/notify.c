/*
 * The live ticker (P31; login_misc.md 6.1, login_misc-12; Android notification/LiveNotificationTicker.kt).
 *
 * While the app is in front (lifecycle.c starts and stops it) it asks Twitch for the followed live streams: at once,
 * then 60 s after each answer ("poll, then wait 60 s"). Only the very first start of the process waits for the home
 * screen (EV_HOME_READY, at most NOTIFY_BOOT_WAIT_MS): before, the first poll was queued ahead of the profile and asked
 * the same followed-live requests as the home row. A poll does nothing while "Live
 * notifications" (pref_notification_on), "Live card in the player" (pref_notification_player_card, on by default) and
 * "Category change of my favorites" are all off or nobody is signed in. The first poll only takes stock. Every later
 * poll compares the user ids with the previous answer; for each newly live channel, in the answer's order (viewers
 * descending):
 *   - hub event "followed_live" {channel, login, category, title, favorite} and EV_NOTIFY, whatever the settings say;
 *   - skipped when "favourites only" is on and it is no favourite, or during the quiet hours (quiet.c);
 *   - with the card switch on and a player open: offered to the player's card (livecard.c); a card the gate refuses
 *     is dropped, there is no toast instead (PlayerCardsController.kt:107);
 *   - else with pref_notification_on: a toast, "Minimal" (name in accent) or "Detailed" (avatar, title), at the
 *     position, size and duration of the settings (toast.h, P12 draws it; one per channel, tag = login).
 * Category changes (not in Android), after the newly live channels: a known channel whose category
 * differs from the previous answer sends hub event "followed_category" {channel, login, category, previous, title,
 * favorite}, whatever the settings say. With pref_notification_category (off by default) a favorite's change is also
 * shown: only when the new category fits pref_notification_category_only (empty = any), not in the quiet hours, not for
 * the channel that plays, at most one per 2 minutes. In the player it is the live card, else the toast. What the
 * 2 minutes or another card refuse is offered again in the next CATEGORY_POLLS polls.
 * Then the known set becomes the answer's ids and categories. A failed request changes nothing. The known set and the
 * first-poll flag stay when the ticker stops (background), so a channel that went live meanwhile is announced after the
 * return; only a new process takes stock again. Filters apply (filter.h: notifications), the favourites come from the
 * store.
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
#include "strings_ids.h"
#include "tapi.h"
#include "toast.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TAG "LiveNotificationTicker"
#define NOTIFY_BOOT_WAIT_MS 10000u      /* the first poll without EV_HOME_READY (started into the player, no home) */
#define CATEGORY_POLLS 3                /* a refused category notice is offered this often again, then it is old news */

typedef struct {
    ItemList out;
    int rc;
    unsigned run_id;
} PollJob;

typedef struct {
    char id[24];                  /* the channel */
    char game_id[24], game[96];   /* its category in the last answer that named one */
    int again;                    /* polls left to offer the notice of a category change again */
} Known;

static struct {
    int running;
    int first;                    /* isFirstPoll: until one answer was taken in */
    int in_flight;
    unsigned run_id;              /* bumps on every stop: an answer of a stopped run is dropped (job cancelled) */
    AppTimer timer;
    Known *known;                 /* knownLiveChannelIds */
    int n_known;
    int category_shown;           /* a category notice was shown at category_at (app_now) */
    Uint32 category_at;
    int polls;                    /* answers taken in (testdrive) */
    int home_seen;                /* EV_HOME_READY came (once per process) */
    int boot_wait;                /* the first poll waits for EV_HOME_READY (timer = the fallback) */
    int signed_out;               /* the last poll was skipped: nobody signed in, or the sign-in expired */
} tk = { .first = 1 };

static void schedule(void);

static int switches_on(void)
{
    return pref_bool(PREF_pref_notification_on) || pref_bool(PREF_pref_notification_player_card) ||
           pref_bool(PREF_pref_notification_category);
}

static Known *known_find(const char *id)
{
    for (int i = 0; id[0] && i < tk.n_known; i++)
        if (!strcmp(tk.known[i].id, id)) return &tk.known[i];
    return NULL;
}

static void known_set(const ItemList *l)
{
    Known *k = calloc((size_t)l->n + 1, sizeof *k);
    if (!k) return;                       /* keep the old set: the next poll compares with it */
    for (int i = 0; i < l->n; i++) {
        const Item *it = &l->v[i];
        const Known *old = known_find(it->user_id);
        if (old) k[i] = *old;             /* an answer without a category keeps the one before */
        snprintf(k[i].id, sizeof k[i].id, "%s", it->user_id);
        if (!it->game[0]) continue;
        snprintf(k[i].game_id, sizeof k[i].game_id, "%s", it->game_id);
        snprintf(k[i].game, sizeof k[i].game, "%s", it->game);
    }
    free(tk.known);
    tk.known = k;
    tk.n_known = l->n;
}

static void free_item(void *p) { free(p); }

/* The hub event of every newly live channel (previous NULL) and of every category change (for Home Assistant and the
 * phone), independent of the toast settings */
static void hub_followed(const char *type, const Item *it, const char *previous)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "channel", it->name);
    jw_kstr(&w, "login", it->login);
    jw_kstr(&w, "category", it->game);
    if (previous) jw_kstr(&w, "previous", previous);
    jw_kstr(&w, "title", it->title);
    jw_kbool(&w, "favorite", it->favorite);
    jw_end(&w);
    hub_event(type, jw_cstr(&w));
    jw_free(&w);
}

static int quiet_now(void)
{
    struct tm tm;
    local_time(wall_ms(), &tm);
    return quiet_is_quiet(pref_bool(PREF_pref_notification_quiet), pref_int(PREF_pref_notification_quiet_from),
                          pref_int(PREF_pref_notification_quiet_to), tm.tm_hour);
}

/* line: the first line with \x01 where the name goes, NULL = "<name> is live" */
static void show_toast(const Item *it, const char *line)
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
    t.text = line;
    if (type == 1) {
        t.title = it->title;
        t.avatar_url = it->avatar;
    }
    t.tag = it->login;
    toast_show(&t);
}

void notify_newly_live(const Item *it)
{
    hub_followed("followed_live", it, NULL);
    Item *copy = malloc(sizeof *copy);
    if (copy) {
        *copy = *it;
        app_emit(EV_NOTIFY, 0, copy, free_item);
    }
    if (pref_bool(PREF_pref_notification_foreground_favorite_only) && !it->favorite) return;
    if (quiet_now()) return;
    if (pref_bool(PREF_pref_notification_player_card) && player_is_open()) {
        livecard_offer(it, 0);
        return;
    }
    if (pref_bool(PREF_pref_notification_on)) show_toast(it, NULL);
}

/* The notice of a new category: 1 = done with (shown, or not wanted), 0 = refused for now (the last one is less than
 * two minutes old, or another card is up) */
static int notify_category(const Item *it)
{
    if (!pref_bool(PREF_pref_notification_category) || !it->favorite || quiet_now()) return 1;
    if (!category_wanted(pref_str(PREF_pref_notification_category_only), it->game)) return 1;
    int player = player_is_open();
    Item cur;
    if (player && player_current(&cur) && !strcmp(cur.user_id, it->user_id)) return 1;    /* it is on the screen */
    if (tk.category_shown && app_now() - tk.category_at < (Uint32)LIVECARD_GAP_MS) return 0;
    if (player && pref_bool(PREF_pref_notification_player_card)) {
        if (!livecard_offer(it, 1)) return 0;
    } else {
        char line[300];
        TRF(line, sizeof line, S_webos_category_toast, TA_S("\x01"), TA_S(it->game));
        show_toast(it, line);
    }
    tk.category_shown = 1;
    tk.category_at = app_now();
    return 1;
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
    notify_answer(&j->out);
}

void notify_answer(ItemList *l)
{
    /* the stream list carries no favourite flag: mark them from the store */
    for (int i = 0; i < l->n; i++) l->v[i].favorite = fav_has(l->v[i].user_id) ? 1 : 0;
    for (int i = 0; !tk.first && i < l->n; i++)
        if (l->v[i].user_id[0] && !known_find(l->v[i].user_id)) notify_newly_live(&l->v[i]);
    for (int i = 0; !tk.first && i < l->n; i++) {
        const Item *it = &l->v[i];
        Known *k = known_find(it->user_id);
        if (!k || !k->game[0] || !it->game[0]) continue;
        if (k->game_id[0] && it->game_id[0] ? strcmp(k->game_id, it->game_id) : strcmp(k->game, it->game)) {
            hub_followed("followed_category", it, k->game);
            k->again = CATEGORY_POLLS + 1;
        }
        if (k->again) k->again = notify_category(it) ? 0 : k->again - 1;
    }
    known_set(l);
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
    tk.signed_out = !acc_signed_in();
    if (!switches_on() || tk.signed_out || tk.in_flight) { schedule(); return; }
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

/* A new sign-in after skipped polls asks now, not in up to 60 s; that poll takes stock like the
 * first one of a process, so the sign-in does not announce everybody who is live. */
static void on_account(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (!a || !tk.running || !tk.signed_out) return;
    if (tk.timer) app_timer_cancel(tk.timer);
    tk.first = 1;
    poll(NULL);
}

/* before lifecycle_init (INIT_SERVICES + 62) starts the ticker */
REGISTER_INIT(notify_init, INIT_SERVICES + 61);
int notify_init(void)
{
    app_listen(EV_HOME_READY, on_home_ready, NULL);
    app_listen(EV_ACCOUNT, on_account, NULL);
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
void notify__category_gap_over(void) { tk.category_shown = 0; }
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
    tk.n_known = 0;
}
