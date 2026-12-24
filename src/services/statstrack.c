/*
 * Watch statistics recording (P25; browse.md 5.2, browse-16): a port of the Android app's WatchSessionTracker
 * (stats/WatchSessionTracker.kt) and of how PlayerViewModel drives it.
 *
 * Played time is the wall time during which the player reported "playing", not the playback position: buffering and
 * pause do not count. A session starts when the player opens something (the previous one ends first); once it reaches
 * 60 s (a clip: 5 s) it is written about once a minute while it plays (so a pulled plug costs at most a minute), then as
 * one small file (store.h stats_checkpoint), and at its end into the statistics (stats_upsert). The
 * row id is the start in epoch ms, so a checkpoint and the end replace the same row. Nothing is recorded while
 * pref_watch_stats is off.
 *
 * The live history (Android fills it only by hand): a live stream that played for a minute puts its
 * channel at the front of it, once a session, whether or not the statistics are on. pref_live_history_auto off: only the
 * card's menu adds, as on Android.
 *
 * Driven by EV_PLAYER (player.h, P26/P27 emit it): PEV_OPENED starts a session (not playing yet), PEV_ITEM_CHANGED
 * starts the next one, or only fills in the channel when it is the same item (a clip opened by link learns its
 * channel later: WatchSessionTracker.updateChannel; a stream opened by link or by its channel id learns its display
 * name and category from the player's lookups, which announce it this way), PEV_PLAYING /
 * PEV_PAUSED are onIsPlayingChanged,
 * PEV_CHECKPOINT (every 60 s of playing) writes the checkpoint, EV_FOREGROUND(0) the statistics (pauseForBackground),
 * PEV_CLOSED ends the session. Android's checkpoint loop runs every 60 s while a player exists; here a 60 s timer runs
 * while a session is open, so an idle app has no timer. On quit the running session is written (Android loses up to the
 * last minute when the process dies; writing it is free here).
 *
 * The core below takes its clocks and its writer from a TrackerEnv like Android's constructor, so
 * tests/test_statstrack.c runs it with a fake clock.
 */
#include "app.h"
#include "clock.h"
#include "events.h"
#include "model.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "store.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* ---- the tracker core (WatchSessionTracker) ---- */

typedef struct {
    long long (*elapsed_ms)(void);                 /* monotonic */
    long long (*epoch_ms)(void);                   /* wall clock */
    int (*enabled)(void);                          /* the statistics */
    void (*save)(const WatchSession *w);
    void (*checkpoint)(const WatchSession *w);     /* while it runs */
    void (*local)(long long epoch_ms, struct tm *out);
    int (*hist_on)(void);                          /* the live history fills itself */
    void (*hist_add)(const char *channel_id);
} TrackerEnv;

/* Shorter sessions do not count (decided 2026-11-04); a clip counts after 5 s. */
enum { WST_MIN_SECONDS = 60, WST_MIN_CLIP_SECONDS = 5, WST_CHECKPOINT_MS = 60000,
       WST_GAP_SECONDS = 30 };     /* the timer and the player's checkpoints together: one write a minute, none in a pause */

static TrackerEnv env;
static struct {
    int open;
    WatchSession start;
    long long played_ms;
    long long playing_since;      /* -1 = not playing */
    long long written_sec;        /* what the last checkpoint wrote, 0 = none yet */
    int stats;                    /* the statistics were on when it started */
    int in_hist;                  /* its channel went to the live history */
} sess;

void wst_set_env(const TrackerEnv *e) { env = *e; }

static long long played_sec(void)
{
    long long running = sess.playing_since >= 0 ? env.elapsed_ms() - sess.playing_since : 0;
    return (sess.played_ms + running) / 1000;
}

static int min_seconds(void) { return sess.start.is_clip ? WST_MIN_CLIP_SECONDS : WST_MIN_SECONDS; }

static int id_known(const char *id) { return id && *id && strcmp(id, "0") && id[0] != '-'; }

static void write_if_long(int running)
{
    long long sec = played_sec();
    if (sec < min_seconds()) return;
    if (!sess.in_hist && !sess.start.is_vod && id_known(sess.start.channel_id) && env.hist_on()) {
        sess.in_hist = 1;
        env.hist_add(sess.start.channel_id);
    }
    if (!sess.stats || !env.enabled()) return;
    if (running && sess.written_sec && sec - sess.written_sec < WST_GAP_SECONDS) return;
    WatchSession w = sess.start;
    w.played_sec = sec;
    if (running) { sess.written_sec = sec; env.checkpoint(&w); }
    else env.save(&w);
}

/* Ends the session and writes it if it is long enough. */
void wst_stop(void)
{
    if (!sess.open) return;
    sess.open = 0;
    write_if_long(0);
}

/* Starts a session; an open one ends first. Nothing is recorded while the switches are off. */
void wst_start(const char *channel_id, const char *login, const char *channel_name, const char *category, int is_vod,
               int playing_now, int is_clip)
{
    wst_stop();
    int stats = env.enabled();
    if (!stats && !env.hist_on()) return;
    long long at = env.epoch_ms();
    struct tm tm;
    env.local(at, &tm);
    memset(&sess, 0, sizeof sess);
    sess.open = 1;
    sess.stats = stats;
    sess.start.id = at;
    snprintf(sess.start.channel_id, sizeof sess.start.channel_id, "%s", channel_id ? channel_id : "");
    snprintf(sess.start.channel_login, sizeof sess.start.channel_login, "%s", login ? login : "");
    snprintf(sess.start.channel_name, sizeof sess.start.channel_name, "%s", channel_name ? channel_name : "");
    snprintf(sess.start.category, sizeof sess.start.category, "%s", category ? category : "");
    sess.start.is_vod = !!is_vod;
    sess.start.is_clip = !!is_clip;
    snprintf(sess.start.day, sizeof sess.start.day, "%04d-%02d-%02d", (tm.tm_year + 1900) % 10000, tm.tm_mon + 1,
             tm.tm_mday);
    sess.start.hour = tm.tm_hour;
    sess.playing_since = playing_now ? env.elapsed_ms() : -1;
}

/* ASCII case-insensitive equality (logins and the names that stand in for them) */
static int same_ci(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

/* The channel of the running session became known later (a clip or a stream opened by link, a channel by its id; the
 * player's lookups): fills in what was empty, and the display name where the login stood in for
 * it ("bonjwa" -> "Bonjwa"). Another channel's answer changes nothing. */
void wst_update_channel(const char *channel_id, const char *login, const char *channel_name, const char *category)
{
    if (!sess.open) return;
    WatchSession *d = &sess.start;
    if (d->channel_login[0] && login && login[0] && !same_ci(d->channel_login, login)) return;
    if (id_known(d->channel_id) && id_known(channel_id) && strcmp(d->channel_id, channel_id)) return;
    if (!id_known(d->channel_id) && channel_id) snprintf(d->channel_id, sizeof d->channel_id, "%s", channel_id);
    if (!d->channel_login[0] && login) snprintf(d->channel_login, sizeof d->channel_login, "%s", login);
    if (channel_name && channel_name[0] && (!d->channel_name[0] || same_ci(d->channel_name, d->channel_login)))
        snprintf(d->channel_name, sizeof d->channel_name, "%s", channel_name);
    if (!d->category[0] && category) snprintf(d->category, sizeof d->category, "%s", category);
}

/* The player started or stopped playing. */
void wst_playing(int is_playing)
{
    if (!sess.open) return;
    long long now = env.elapsed_ms();
    if (is_playing) {
        if (sess.playing_since < 0) sess.playing_since = now;
    } else if (sess.playing_since >= 0) {
        sess.played_ms += now - sess.playing_since;
        sess.playing_since = -1;
    }
}

/* Checkpoint: writes the running session if it is long enough. */
void wst_tick(void)
{
    if (sess.open) write_if_long(1);
}

/* The app goes to the background, where it may be killed: like the end, but the session runs on. */
void wst_save(void)
{
    if (sess.open) write_if_long(0);
}

/* ---- the app's environment ---- */

static unsigned last_ticks;
static long long ticks64;

static long long app_elapsed(void)
{
    /* now_ms() is 32 bit: count its steps so a session over 49 days of uptime still adds up */
    unsigned t = now_ms();
    ticks64 += (unsigned)(t - last_ticks);
    last_ticks = t;
    return ticks64;
}

static long long app_epoch(void) { return wall_ms(); }
static int app_enabled(void) { return pref_bool(PREF_pref_watch_stats); }
static void app_save(const WatchSession *w) { stats_upsert(w); }
static void app_checkpoint(const WatchSession *w) { stats_checkpoint(w); }
static void app_local(long long ms, struct tm *out) { local_time(ms, out); }
static int app_hist_on(void) { return pref_bool(PREF_pref_live_history_auto); }
static void app_hist_add(const char *id) { livehist_add(id); }

/* ---- the player's events (PlayerViewModel.startWatchSession and its listener calls) ---- */

static AppTimer checkpoint_timer;
static int player_playing;        /* the player's last onIsPlayingChanged */
static struct {
    ItemKind kind;
    char id[ITEM_ID_MAX], user_id[sizeof ((Item *)0)->user_id], login[sizeof ((Item *)0)->login];
} current;

static void checkpoint(void *ud)
{
    (void)ud;
    wst_tick();
}

static void timer_follow(void)
{
    if (sess.open && !checkpoint_timer) checkpoint_timer = app_every(WST_CHECKPOINT_MS, checkpoint, NULL);
    if (!sess.open && checkpoint_timer) { app_timer_cancel(checkpoint_timer); checkpoint_timer = 0; }
}

static void start_item(const Item *it, int playing_now)
{
    /* The recording of a live stream counts as live: the live-rewind archive never comes as
     * IT_VOD (store.h), so a VOD or a clip is a recording. A clip is both. */
    int is_clip = it->kind == IT_CLIP, is_vod = it->kind == IT_VOD || is_clip;
    const char *name = it->name[0] ? it->name : it->login;
    wst_start(it->user_id, it->login, name, it->game, is_vod, playing_now, is_clip);
    current.kind = it->kind;
    snprintf(current.id, sizeof current.id, "%s", it->id);
    snprintf(current.user_id, sizeof current.user_id, "%s", it->user_id);
    snprintf(current.login, sizeof current.login, "%s", it->login);
}

/* Is a changed item the one of the running session? By its id; an item without one (a stream by link, the hub's
 * watch, a channel by its id, a raid) only when its channel matches: user id where both know it, else the login. A
 * second link or a raid is a new session, not a renamed one. */
static int same_item(const Item *it)
{
    if (!sess.open || it->kind != current.kind || strcmp(it->id, current.id)) return 0;
    if (it->id[0]) return 1;
    if (id_known(current.user_id) && id_known(it->user_id)) return !strcmp(current.user_id, it->user_id);
    if (current.login[0] && it->login[0]) return same_ci(current.login, it->login);
    return 0;
}

/* PEV_ITEM_CHANGED: the next session, or the same item's channel filled in (also called by tests/test_statstrack.c) */
void wst_item_changed(const Item *it, int playing_now)
{
    if (!same_item(it)) { start_item(it, playing_now); return; }
    wst_update_channel(it->user_id, it->login, it->name[0] ? it->name : it->login, it->game);
    if (!current.user_id[0]) snprintf(current.user_id, sizeof current.user_id, "%s", it->user_id);
    if (!current.login[0]) snprintf(current.login, sizeof current.login, "%s", it->login);
}

static void on_player(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)ud;
    const Item *it = data;
    switch (a) {
    case PEV_OPENED:
        player_playing = 0;
        if (it) start_item(it, 0);
        break;
    case PEV_ITEM_CHANGED:
        if (it) wst_item_changed(it, player_playing);
        break;
    case PEV_PLAYING: player_playing = 1; wst_playing(1); break;
    case PEV_PAUSED: player_playing = 0; wst_playing(0); break;
    case PEV_CHECKPOINT: wst_tick(); break;
    case PEV_CLOSED: player_playing = 0; wst_stop(); break;
    default: break;
    }
    timer_follow();
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (!a) wst_save();           /* the process may be killed while hidden: write what has been counted */
}

REGISTER_INIT(statstrack_init, INIT_SERVICES + 20);
int statstrack_init(void)
{
    TrackerEnv e = { app_elapsed, app_epoch, app_enabled, app_save, app_checkpoint, app_local, app_hist_on, app_hist_add };
    last_ticks = now_ms();
    wst_set_env(&e);
    app_listen(EV_PLAYER, on_player, NULL);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    return 0;
}

REGISTER_QUIT(statstrack_quit, INIT_SERVICES + 20);
void statstrack_quit(void)
{
    wst_stop();                   /* before store_quit (30) flushes */
    timer_follow();
}
