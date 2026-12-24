/*
 * Live rewind and instant replay in the player (P34; player_live.md 10.1-10.3, 10.5, 3.5 buttons 1-3 and 6, 3.8 live
 * timeline, 5.5 archive switch note; gaps player_live-16, player_live-17). Android: ui/tv/player/LiveRewindController.kt,
 * SeekController.kt (replay, jumpToLive, seekStep, jumpChapter), player/LiveRewind.kt, player/InstantReplay.kt.
 *
 * A PlayerExt (player.h) named "rewind", so P26's core and P27's VOD mode are not edited for it:
 *  - the lookup: when a live stream starts (after its first picture or 2 s, so the start goes first), Helix streams +
 *    videos find its recording; up to 6 tries a minute apart; a recording of the same channel is kept on zapping back;
 *  - the timeline row above the bar's buttons (live with a found recording: "now - stream start - live offset" of
 *    "now - stream start"; in the recording: its own position and length, while it loads the pending target);
 *  - seeking on the timeline (Left/Right with the row focused, Rewind on live) with P27's growing steps: inside the
 *    live window, or into the recording (player_switch to an IT_VOD item that P27's mode plays at the target); in the
 *    recording forward into its last 30 s goes back to live, playing into its last 15 s too (1 s watcher);
 *  - instant replay (bar button 6): back by pref_player_replay_seconds (on the timeline, else inside the live window),
 *    back to live once that much played again (250 ms watch, paused and loading time not counted);
 *  - Live button (1) and Fast forward in the recording, chapter buttons (2, 3) and the Chapters overlay (4, P27's
 *    overlay through pv_ext.h) on live with a found recording and chapters;
 *  - the centre column: seek HUD and the archive switch note until the target's first picture;
 *  - pause on live: offered to the core only with a found recording; it goes on at the paused
 *    point, inside the live window or in the recording (rw_plan_resume).
 * Keys come before P27's mode (order 30). In the recording P27 keeps its own keys (Left/Right seek, chapters, speed);
 * only Fast forward (back to live) and the focused timeline row are taken here. P27's seeks there ask our seek hook
 * first (pv_ext.h): forward into the recording's last 30 s goes back to live at once, as on Android
 *.
 *
 * CPU rule: no frame while the picture plays and nothing is shown. The replay watch (250 ms) and the archive watcher
 * (1 s) are timers that draw nothing; the timeline is re-read every 500 ms only while the bar is open.
 */
#include "rw_int.h"

#include "hl_int.h"
#include "pv_ext.h"

#include "icons_ids.h"
#include "jobs.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "strings_ids.h"
#include "tr.h"
#include "clock.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARCHIVE_FRESH_MS 9000      /* playstart keeps the archive's list; over 8 s old it is worth a request */
#define TAG "rewind"

Rw rw;
#ifdef SHRUG_DESKTOP
int rw_lookup_interval_ms = RW_LOOKUP_INTERVAL_MS;
#define LOOKUP_INTERVAL ((Uint32)rw_lookup_interval_ms)
#else
#define LOOKUP_INTERVAL ((Uint32)RW_LOOKUP_INTERVAL_MS)
#endif

static void metric(const char *name, double v)
{
#ifdef SHRUG_DESKTOP
    td_metric(name, v);
#else
    (void)name;
    (void)v;
#endif
}

static int is_live_item(const Item *it) { return it && (it->kind == IT_STREAM || it->kind == IT_CHANNEL); }

int rw_active(void)
{
    if (!rw.open || !rw.has_cur) return 0;
    return rw.in_archive || (rw.live && rw.found);
}

void rw_hud(const char *text, int ms)
{
    snprintf(rw.hud, sizeof rw.hud, "%s", text ? text : "");
    rw.hud_until = app_now() + (Uint32)ms;
    if (!rw.hud_until) rw.hud_until = 1;
    tween_to(&rw.hud_fade, 1.0f, ANIM_FAST, EASE_COME);
    app_dirty_at(rw.hud_until);
    app_dirty();
}

int64_t rw_stream_start(const Item *live)
{
    if (rw.found && live && (!live->user_id[0] || !strcmp(live->user_id, rw.arch.user_id))) return rw.arch.stream_start_ms;
    return live ? live->started_ms : 0;
}

/* LiveRewindController.timelineMs */
void rw_timeline(long *pos, long *dur)
{
    *pos = 0;
    *dur = 0;
    if (!rw.open || !rw.has_cur) return;
    if (rw.live && rw.found) {
        rw_live_timeline(wall_ms(), rw.arch.stream_start_ms, media_live_offset_ms(), pos, dur);
        return;
    }
    if (rw.in_archive && rw.loading && rw.found) {
        long p;
        rw_live_timeline(wall_ms(), rw.arch.stream_start_ms, 0, &p, dur);
        *pos = rw.seek_target > 0 ? rw.seek_target : 0;
        return;
    }
    long p = media_position_ms(), d = media_duration_ms();
    long pending = rw.in_archive ? pv_seek_pending_ms() : -1;   /* a series not sent yet: its target (#514) */
    if (pending >= 0) p = pending;
    *pos = p > 0 ? p : 0;
    *dur = d > 0 ? d : 0;
}

/* the live window's length: what the pipeline reports, else Android's measured 30-odd seconds; 0 = none */
static long window_length(void)
{
    /* the TV's bridge stream has no window to seek in, though its position and offset are known (#475) */
    if (!media_live_seekable()) return 0;
    long d = media_duration_ms(), off = media_live_offset_ms(), p = media_position_ms();
    long len = d > 0 && d < 600000 ? d : RW_LIVE_WINDOW_MS;
    /* no more than the pipeline holds behind its edge (a fresh start may have less than the full window) */
    if (p >= 0 && off >= 0 && p + off < len) len = p + off;
    return len;
}

static long window_position(void)
{
    long len = window_length();
    return len > 0 ? rw_window_position(len, media_live_offset_ms()) : 0;
}

/* a seek inside the live window: relative to the pipeline's own position (seekTo(windowPosition + delta)) */
static void seek_live_by(long delta_ms)
{
    long p = media_position_ms();
    if (p < 0) return;
    long t = p + delta_ms;
    media_seek(t < 0 ? 0 : t);
    app_dirty();
}

/* rewindBy: 1 = *target is where it ends up on the timeline; 0 = back to live or nothing */
static int rewind_by(long delta_ms, long *target)
{
    long pos, dur;
    rw_timeline(&pos, &dur);
    if (rw.in_archive) {
        RwPlan p = rw_plan_in_archive(delta_ms, pos, dur);
        if (p.kind == RWP_BACK_TO_LIVE) { rw_exit_archive(); return 0; }
        if (p.kind != RWP_IN_ARCHIVE) return 0;
        /* while it loads the target moves with the presses (sent at the first picture); playing, the steps go the
         * mode's debounced way: a remuxed recording restarts its bridge per seek, and a series sent every step built
         * 668 + 1215 + 872 ms one after another on the C3 for targets already passed */
        if (rw.loading) rw.seek_target = p.target_ms;
        else pv_seek_series(p.target_ms);
        rw.tl_pos = p.target_ms;
        app_dirty();
        *target = p.target_ms;
        return 1;
    }
    long win = window_position();
    RwPlan p = rw_plan_from_live(delta_ms, pos, dur, win);
    LOGI(TAG, "rewind: delta=%ld s position=%ld s duration=%ld s window=%ld s", delta_ms / 1000, pos / 1000,
         dur / 1000, win / 1000);
    if (p.kind == RWP_IN_WINDOW) {
        seek_live_by(p.delta_ms);
        long t = pos + p.delta_ms;
        *target = t < 0 ? 0 : t;
        rw.tl_pos = *target;
        if (rw.pause_set) rw.pause_pos = *target;   /* a seek while paused: it goes on from there (#623) */
        return 1;
    }
    if (p.kind == RWP_INTO_ARCHIVE) {
        rw_enter_archive(p.target_ms);
        *target = p.target_ms;
        return 1;
    }
    return 0;
}

static void end_replay(void)
{
    if (rw.replay_timer) app_timer_cancel(rw.replay_timer);
    rw.replay_timer = 0;
    rw.replay = 0;
}

/* SeekController.seekStep on the timeline */
void rw_seek_step(int dir)
{
    if (!rw_active()) return;
    end_replay();
    long total, target;
    long step = seek_press(&rw.stepper, dir, app_now(), &total);
    if (!rewind_by(step, &target)) return;
    char h[96];
    seek_hud_text(total, target, h, sizeof h);
    rw_hud(h, RW_HUD_SEEK_MS);
}

/* LiveRewindController.seekToTimeline: from live it may switch into the recording */
static void seek_to_timeline(long target_ms, long pos)
{
    long t;
    if (rw_active()) rewind_by(target_ms - pos, &t);
    else media_seek(target_ms);
}

/* SeekController.jumpChapter: on the timeline (from live it may switch into the recording); no replay end */
void rw_jump_chapter(int dir)
{
    if (!rw.nch) return;
    long pos, dur;
    rw_timeline(&pos, &dur);
    int i = dir > 0 ? chapter_next(rw.ch, rw.nch, pos) : chapter_previous(rw.ch, rw.nch, pos);
    if (i < 0) return;
    seek_to_timeline(rw.ch[i].pos_ms, pos);
    char h[160];
    snprintf(h, sizeof h, "\xE2\x96\xB6 %s", rw.ch[i].name);
    rw_hud(h, RW_HUD_SEEK_MS);
}

/* PlayerViewModel.selectChapter from the live Chapters overlay: seekToTimeline, no HUD, no replay end */
static void chapter_pick(int i)
{
    if (i < 0 || i >= rw.nch) return;
    long pos, dur;
    rw_timeline(&pos, &dur);
    LOGI(TAG, "chapter %d (%s) at %ld s", i, rw.ch[i].name, rw.ch[i].pos_ms / 1000);
    seek_to_timeline(rw.ch[i].pos_ms, pos);
}

/* bar button 4 on live: P27's chapters overlay with the recording's chapters (PlayerOverlayType.CHAPTERS) */
void rw_chapters_open(void)
{
    if (!rw.open || !rw.live || !rw.found || !rw.nch) return;
    long pos, dur;
    rw_timeline(&pos, &dur);
    pv_chapters_show(rw.ch, rw.nch, pos, chapter_pick);
}

/* P27's seeks in the recording of the live stream (pv_ext.h): SeekController.seekStep / seekRelative end a replay;
 * a forward seek into the last 30 s (step, chapter) goes back to live at once (rewindBy -> planInArchive) */
static int archive_seek_hook(PvSeekKind kind, long from_ms, long target_ms, long dur_ms)
{
    if (!rw.open || !rw.in_archive || !rw.has_origin) return 0;
    if (kind != PV_SEEK_CHAPTER) end_replay();
    if (kind == PV_SEEK_RELATIVE) return 0;           /* seekRelative: a plain seekTo on Android */
    RwPlan p = rw_plan_in_archive(target_ms - from_ms, from_ms, dur_ms);
    if (p.kind != RWP_BACK_TO_LIVE) return 0;
    LOGI(TAG, "seek to %ld s of %ld s: into the last 30 s, back to live", target_ms / 1000, dur_ms / 1000);
    rw_exit_archive();
    return 1;
}

/* ---- switching (LiveRewindController.enterArchive / exitArchive / onReady) ---- */

static void watcher_tick(void *ud);

void rw_enter_archive(long target_ms)
{
    if (!rw.found || !rw.has_cur || !rw.live) return;
    Item live = rw.cur;
    Item a;
    memset(&a, 0, sizeof a);
    a.kind = IT_VOD;
    a.vod_type = VOD_ARCHIVE;
    a.row = ROW_CHANNEL_VIDEOS;               /* source VOD_CHANNEL_ARCHIVED */
    snprintf(a.id, sizeof a.id, "%lld", rw.arch.video_id);
    a.vod_id = rw.arch.video_id;
    snprintf(a.user_id, sizeof a.user_id, "%s", live.user_id[0] ? live.user_id : rw.arch.user_id);
    snprintf(a.login, sizeof a.login, "%s", live.login);
    snprintf(a.name, sizeof a.name, "%s", live.name);
    snprintf(a.game, sizeof a.game, "%s", live.game);
    snprintf(a.game_id, sizeof a.game_id, "%s", live.game_id);
    snprintf(a.title, sizeof a.title, "%s", live.title);
    snprintf(a.avatar, sizeof a.avatar, "%s", live.avatar);
    snprintf(a.thumb, sizeof a.thumb, "%s", live.thumb);
    snprintf(a.language, sizeof a.language, "%s", live.language);
    a.started_ms = live.started_ms ? live.started_ms : rw.arch.stream_start_ms;
    a.offset_s = -1;
    a.progress_pct = -1;
    LOGI(TAG, "enterArchive: video %lld at %ld s", rw.arch.video_id, target_ms / 1000);
    rw.sw = RWS_TO_ARCHIVE;
    rw.sw_target_vod = rw.arch.video_id;
    rw.sw_t0 = app_now();
    player_switch(&a, NULL, 0, target_ms);
    /* play() clears the state of a live stream: set after it, for the recording */
    rw.origin = live;
    rw.has_origin = 1;
    rw.loading = 1;
    rw.seek_target = target_ms;
    if (rw.watcher) app_timer_cancel(rw.watcher);
    rw.watcher = app_every(1000, watcher_tick, NULL);
    app_dirty();
}

void rw_exit_archive(void)
{
    if (!rw.has_origin) return;
    LOGI(TAG, "exitArchive: back to live");
    if (rw.watcher) app_timer_cancel(rw.watcher);
    rw.watcher = 0;
    rw_hud(tr(S_player_back_to_live_hud), RW_HUD_NOTE_MS);   /* onBackToLive */
    Item live = rw.origin;
    rw.sw = RWS_TO_LIVE;
    rw.sw_target_vod = 0;
    rw.sw_t0 = app_now();
    player_switch(&live, NULL, 0, -1);
    app_dirty();
}

/* SeekController.jumpToLive */
void rw_jump_to_live(void)
{
    end_replay();
    if (rw.in_archive) { rw_exit_archive(); return; }
    long pos = media_position_ms(), off = media_live_offset_ms();
    if (pos >= 0 && off >= 0 && media_live_seekable()) media_seek(pos + off);
    media_resume();
    app_dirty();
}

static void watcher_tick(void *ud)
{
    (void)ud;
    if (!rw.open || !rw.in_archive) {
        if (rw.watcher) app_timer_cancel(rw.watcher);
        rw.watcher = 0;
        return;
    }
    if (rw.loading) return;
    int st = media_state();
    /* PlayerCardsController.offerNext: the recording of a live stream that ends goes back to live */
    if (st == MEDIA_ENDED) { rw_exit_archive(); return; }
    if (st != MEDIA_PLAYING && st != MEDIA_PAUSED) return;
    if (rw_should_leave_archive(media_position_ms(), media_duration_ms())) rw_exit_archive();
}

/* onReady: the switch ends at the target's first picture; presses made while the recording loaded move it there */
static void on_ready(void)
{
    if (rw.sw != RWS_NONE) {
        long ms = (long)(app_now() - rw.sw_t0);
        if (rw.sw == RWS_TO_ARCHIVE) { rw.ms_to_archive = ms; metric("rewind_to_archive_ms", ms); }
        else { rw.ms_to_live = ms; metric("rewind_to_live_ms", ms); }
        metric("rewind_switches", ++rw.n_switches);   /* a script waits for the next one by its count */
        LOGI(TAG, "time %u: switch to %s, picture after %ld ms", (unsigned)app_now(),
             rw.sw == RWS_TO_ARCHIVE ? "the recording" : "live", ms);
        rw.sw = RWS_NONE;
        app_dirty();
    }
    if (rw.loading && rw.in_archive) {
        rw.loading = 0;
        long want = rw.seek_target;
        rw.seek_target = -1;
        long p = media_position_ms();
        if (want >= 0 && p >= 0 && labs(p - want) > 2000) media_seek(want);
    }
    rw.tl_at = 0;   /* the timeline of the new item at once, not the one cached while switching */
}

/* ---- pause on live ----
 * A live playlist holds some 30 s; after a longer pause the pipeline alone would jump to live or fail. So the core
 * pauses a live stream only when this offers it (its recording found), notes the timeline point here, and asks here
 * first when it goes on: inside the live window the pipeline plays on where it stands, further back the recording
 * plays from the paused point (the same switch as a rewind). */

int rw_pause_offered(void)
{
    return rw.open && rw.has_cur && rw.live && rw.found && !rw.in_archive && rw.sw == RWS_NONE;
}

static void live_paused(void)
{
    if (!rw_pause_offered()) { rw.pause_set = 0; return; }
    long pos, dur;
    rw_timeline(&pos, &dur);
    rw.pause_set = 1;
    rw.pause_pos = pos;
    LOGI(TAG, "pause on live at %ld s of %ld s", pos / 1000, dur / 1000);
}

static int live_resume(void)
{
    if (!rw.pause_set) return 0;
    rw.pause_set = 0;
    if (!rw_pause_offered()) return 0;
    long p, dur;
    rw_live_timeline(wall_ms(), rw.arch.stream_start_ms, 0, &p, &dur);
    long win = window_length();
    RwPlan plan = rw_plan_resume(rw.pause_pos, dur, win);
    LOGI(TAG, "resume: paused at %ld s, live edge %ld s, window %ld s: %s", rw.pause_pos / 1000, dur / 1000,
         win / 1000, plan.kind == RWP_INTO_ARCHIVE ? "into the recording" : "in the live stream");
    if (plan.kind == RWP_INTO_ARCHIVE) {
        end_replay();
        rw.n_resumes[1]++;
        metric("rewind_resumes_archive", rw.n_resumes[1]);
        rw_enter_archive(plan.target_ms);
        return 1;
    }
    rw.n_resumes[0]++;
    metric("rewind_resumes_live", rw.n_resumes[0]);
    /* in the live stream: on the TV's bridge (no window, behind < 30 s) a pause longer than its ring lost the paused
     * point, playstart goes on at the edge then; else it plays on where it stands */
    if (!ps_resume_live()) media_resume();
    return 1;
}

/* ---- instant replay (SeekController.replay) ---- */

static void replay_tick(void *ud)
{
    (void)ud;
    if (!rw.replay) return;
    /* zapped to another channel: over without a jump */
    if (!rw.open || !rw.has_cur || strcmp(rw.cur.login, rw.replay_login)) { end_replay(); return; }
    int playing = media_state() == MEDIA_PLAYING && !rw.loading;
    if (!rw_replay_tick(&rw.replay_played, rw.replay_len, RW_REPLAY_TICK_MS, playing)) return;
    LOGI(TAG, "replay: done, back to live");
    int in_archive = rw.in_archive;
    rw_jump_to_live();                             /* ends the replay */
    if (!in_archive) rw_hud(tr(S_player_back_to_live_hud), RW_HUD_NOTE_MS);   /* exitArchive shows it itself */
#ifdef SHRUG_DESKTOP
    td_metric("rewind_replay_done", 1);
#endif
}

void rw_replay(void)
{
    if (!rw.open || !rw.has_cur || !rw.live || rw.in_archive) return;
    long len = rw_replay_length_ms(pref_int(PREF_pref_player_replay_seconds));
    end_replay();
    if (rw_active()) {
        long t;
        rewind_by(-len, &t);
    } else {
        /* no recording: as far back as the live window reaches */
        long win = window_position();
        long t = win - len;
        if (t < 0) t = 0;
        seek_live_by(t - win);
    }
    LOGI(TAG, "replay: %ld s back (%s)", len / 1000, rw.cur.login);
    char h[96];
    TRF(h, sizeof h, S_player_replay_hud, TA_D(len / 1000));
    rw_hud(h, RW_HUD_NOTE_MS);
    rw.replay = 1;
    rw.replay_len = len;
    rw.replay_played = 0;
    snprintf(rw.replay_login, sizeof rw.replay_login, "%s", rw.cur.login);
    rw.replay_timer = app_every(RW_REPLAY_TICK_MS, replay_tick, NULL);
    player_bar_show(0);
}

/* ---- lookup (LiveRewindController.lookup, PlayerLookups.liveArchive) ---- */

typedef struct {
    unsigned seq;
    char user_id[24], login[64];
    RwArchive out;
    int ok;
} LookupJob;

static void lookup_run(void *ud)
{
    LookupJob *j = ud;
    j->ok = twr_live_archive(j->user_id, j->login, &j->out) == 0;
}

typedef struct {
    unsigned seq;
    char id[24];
    VodChapter ch[VOD_CHAPTERS_MAX];
    int n;
} ChJob;

static void chapters_run(void *ud)
{
    ChJob *j = ud;
    j->n = twv_chapters(j->id, j->ch, VOD_CHAPTERS_MAX);
}

static void chapters_done(void *ud, int dropped)
{
    ChJob *j = ud;
    if (!dropped && j->seq == rw.ch_seq && rw.found && atoll(j->id) == rw.arch.video_id) {
        memcpy(rw.ch, j->ch, sizeof rw.ch);
        rw.nch = j->n;
        app_dirty();
    }
    free(j);
}

/* onFound: the recording's chapters (PlayerViewModel.kt:932-941, only with pref_vod_chapters) */
static void load_chapters(void)
{
    pv_chapters_hide();                            /* the overlay shows rw.ch */
    rw.ch_seq++;
    rw.nch = 0;
    if (!rw.found || !pref_bool(PREF_pref_vod_chapters)) return;
    ChJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->seq = rw.ch_seq;
    snprintf(j->id, sizeof j->id, "%lld", rw.arch.video_id);
    if (!jobs_submit(JP_BACKGROUND, 0, NULL, chapters_run, chapters_done, j)) free(j);
}

static void lookup_retry(void *ud);

static void lookup_done(void *ud, int dropped)
{
    LookupJob *j = ud;
    if (dropped || j->seq != rw.seq || !rw.open) { free(j); return; }
    if (j->ok) {
        LOGI(TAG, "Recording of the live stream found: video %lld", j->out.video_id);
        char vid[32];
        snprintf(vid, sizeof vid, "%lld", j->out.video_id);
        ps_prepare_vod(vid);        /* a rewind into it then skips token and playlists */
        int same = rw.found && rw.arch.video_id == j->out.video_id;
        rw.found = 1;
        rw.arch = j->out;
        if (!same || !rw.nch) load_chapters();
        metric("rewind_found", (double)rw.arch.video_id);
        app_dirty();
    } else if (rw.tries < RW_LOOKUPS) {
        rw.lookup_timer = app_timer(LOOKUP_INTERVAL, lookup_retry, NULL);
    }
    free(j);
}

static void submit_lookup(void)
{
    if (!rw.open || !rw.live || !rw.has_cur) return;
    LookupJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->seq = rw.seq;
    snprintf(j->user_id, sizeof j->user_id, "%s", rw.cur.user_id);
    snprintf(j->login, sizeof j->login, "%s", rw.cur.login);
    rw.tries++;
    rw.n_lookups++;
    metric("rewind_lookups", rw.n_lookups);
    if (!jobs_submit(JP_BACKGROUND, 0, NULL, lookup_run, lookup_done, j)) free(j);
}

static void lookup_retry(void *ud)
{
    (void)ud;
    rw.lookup_timer = 0;
    submit_lookup();
}

void rw_lookup_now(void)
{
    if (!rw.lookup_waiting) return;
    rw.lookup_waiting = 0;
    if (rw.lookup_timer) app_timer_cancel(rw.lookup_timer);
    rw.lookup_timer = 0;
    submit_lookup();
}

static void lookup_deferred(void *ud)
{
    (void)ud;
    rw.lookup_timer = 0;
    rw_lookup_now();
}

static void cancel_lookup(void)
{
    rw.seq++;
    rw.lookup_waiting = 0;
    if (rw.lookup_timer) app_timer_cancel(rw.lookup_timer);
    rw.lookup_timer = 0;
}

static void clear_archive(void)
{
    pv_chapters_hide();
    rw.found = 0;
    memset(&rw.arch, 0, sizeof rw.arch);
    rw.nch = 0;
    rw.ch_seq++;
}

/* lookup(movie): keep what was found for the same channel; then once now (after the picture), then every minute */
static void lookup(const Item *it)
{
    cancel_lookup();
    if (!pref_bool(PREF_pref_live_rewind)) { clear_archive(); return; }
    int keep = rw.found && it->user_id[0] && !strcmp(rw.arch.user_id, it->user_id);
    if (!keep) clear_archive();
    else load_chapters();
    rw.tries = 0;
    rw.lookup_waiting = 1;
    rw.lookup_timer = app_timer(2000, lookup_deferred, NULL);
}

/* ---- the player's events (onPlay, onVodStart, lookup) ---- */

static void reset_all(void)
{
    pv_chapters_hide();
    cancel_lookup();
    end_replay();
    if (rw.watcher) app_timer_cancel(rw.watcher);
    unsigned seq = rw.seq, ch_seq = rw.ch_seq;
    int n = rw.n_lookups, ns = rw.n_switches, r0 = rw.n_resumes[0], r1 = rw.n_resumes[1];
    long a = rw.ms_to_archive, l = rw.ms_to_live;
    memset(&rw, 0, sizeof rw);
    rw.seq = seq + 1;
    rw.ch_seq = ch_seq + 1;
    rw.n_lookups = n;
    rw.n_switches = ns;
    rw.n_resumes[0] = r0;
    rw.n_resumes[1] = r1;
    rw.ms_to_archive = a;
    rw.ms_to_live = l;
    rw.seek_target = -1;
    tween_set(&rw.hud_fade, 0);
}

static void on_item(const Item *it)
{
    if (!it) return;
    int archive = it->kind == IT_VOD && rw.found && atoll(it->id) == rw.arch.video_id &&
                  (rw.sw == RWS_TO_ARCHIVE || rw.in_archive);
    pv_chapters_hide();                            /* the live Chapters overlay belongs to the item it opened on */
    rw.cur = *it;
    rw.has_cur = 1;
    rw.pause_set = 0;                              /* a paused point belongs to the item it was set on */
    rw.live = is_live_item(it);
    rw.in_archive = archive;
    rw.tl_at = 0;
    if (!archive) {
        /* onPlay: a new item that is not the recording clears the live stream's switch state */
        rw.has_origin = 0;
        rw.loading = 0;
        rw.seek_target = -1;
        if (rw.watcher) app_timer_cancel(rw.watcher);
        rw.watcher = 0;
    }
    if (rw.sw == RWS_TO_ARCHIVE && !archive) rw.sw = RWS_NONE;
    if (rw.sw == RWS_TO_LIVE && !rw.live) rw.sw = RWS_NONE;
    if (rw.replay && strcmp(it->login, rw.replay_login)) end_replay();
    if (rw.live) lookup(it);
    else if (!archive) { cancel_lookup(); clear_archive(); }   /* onVodStart: another recording or a clip */
    app_dirty();
}

static void rw_event(int pev, const Item *it)
{
    switch (pev) {
    case PEV_OPENED:
        reset_all();
        rw.open = 1;
        on_item(it);
        break;
    case PEV_ITEM_CHANGED:
        if (!rw.open) { reset_all(); rw.open = 1; }
        on_item(it);
        break;
    case PEV_PLAYING:
        if (rw.lookup_waiting) rw_lookup_now();
        break;
    case PEV_CLOSED:
        reset_all();
        break;
    default:
        break;
    }
}

/* ---- keys (before P27's mode) ---- */

static int rw_key(const KeyEv *k)
{
    if (!rw.open || !rw.has_cur) return 0;
    int down = k->act == KA_DOWN, rep = k->act == KA_REPEAT;
    /* root keys in every overlay (2.5): Rewind seeks on a live timeline, Fast forward leaves the recording */
    if (k->code == K_RW && rw.live && rw_active()) {
        if (down || rep) rw_seek_step(-1);
        return 1;
    }
    if (k->code == K_FF) {
        if (rw.in_archive) { if (down) rw_jump_to_live(); return 1; }
        if (rw.live && rw.replay && down) end_replay();   /* the core jumps to the live edge */
        return 0;
    }
    if (pv_chapters_key(k)) return 1;               /* the live Chapters overlay (P27's) */
    if (player_bar_open() && rw.row_focused && rw_active()) {
        if (k->code == K_LEFT || k->code == K_RIGHT) {
            pv_seek_series_key(k);                 /* a held key's release sends the series at once (#514) */
            if (down || rep) rw_seek_step(k->code == K_RIGHT ? 1 : -1);
            return 1;
        }
        /* the core leaves the row on these; known here before the next frame */
        if ((k->code == K_DOWN && down) || (k->code == K_BACK && down) ||
            ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_UP))
            rw.row_focused = 0;
    }
    return 0;
}

/* ---- tick ---- */

static int rw_tick(Uint32 now)
{
    if (!rw.open || !rw.has_cur) return 0;
    int redraw = 0;
    int st = media_state();
    if (rw.lookup_waiting && st == MEDIA_PLAYING) rw_lookup_now();
    if ((rw.sw != RWS_NONE || rw.loading) && st == MEDIA_PLAYING) {
        int target_now = rw.sw == RWS_TO_ARCHIVE ? rw.in_archive : rw.sw == RWS_TO_LIVE ? rw.live : 1;
        if (target_now) { on_ready(); redraw = 1; }
    }
    if (!player_bar_open()) rw.row_focused = 0;
    if (player_bar_open() && rw.live && rw.found && !rw.in_archive &&
        (!rw.fresh_at || now - rw.fresh_at >= ARCHIVE_FRESH_MS)) {
        /* a rewind is near: the archive's list is kept fresh while the bar is open */
        char vid[32];
        snprintf(vid, sizeof vid, "%lld", rw.arch.video_id);
        ps_refresh_vod(vid);
        rw.fresh_at = now ? now : 1;
    }
    if (player_bar_open() && rw_active()) {
        if (!rw.tl_at || now - rw.tl_at >= 500) {
            long p, d;
            rw_timeline(&p, &d);
            if (p / 1000 != rw.tl_pos / 1000 || d / 1000 != rw.tl_dur / 1000) redraw = 1;
            rw.tl_pos = p;
            rw.tl_dur = d;
            rw.tl_at = now ? now : 1;
        }
        app_dirty_at(rw.tl_at + 500);
    } else {
        rw.tl_at = 0;
    }
    if (rw.hud_until && (Sint32)(now - rw.hud_until) >= 0) {
        rw.hud_until = 0;
        tween_to(&rw.hud_fade, 0.0f, ANIM_FAST, EASE_GO);
        redraw = 1;
    }
    if (!tween_done(&rw.hud_fade)) redraw = 1;
    if (pv_chapters_tick(now)) redraw = 1;
    return redraw;
}

static void rw_draw(void)
{
    if (!rw.open) return;
    pv_chapters_draw();
    rw_centre_draw();
}

/* ---- bar (3.5): Live (1) in the recording, chapters (2, 3, 4) on live with a recording, Replay (6) ---- */

static void put(PlayerBarButton *o, IconId icon, int label, void (*run)(void))
{
    memset(o, 0, sizeof *o);
    o->icon = icon;
    o->label = label;
    o->run = run;
}

static void b_prev_cat(void) { rw_jump_chapter(-1); }
static void b_next_cat(void) { rw_jump_chapter(1); }

/* Live (1) in the recording and the chapter buttons (2, 3, 4: previous, next, Chapters) on live with a recording:
 * both go in before Quality (5), after the core's own Live (1, far behind live) and before P27's VOD set (place 4,
 * merged after this extension) */
static int bar_buttons(PlayerBarButton *out, int max, int *slot)
{
    *slot = 3;
    if (!rw.open || max < 3) return 0;
    if (rw.in_archive) { put(&out[0], IC_ic_clip_live, S_player_btn_live, rw_jump_to_live); return 1; }
    if (!rw.live || !rw.found || !rw.nch) return 0;
    put(&out[0], IC_exo_icon_previous, S_player_btn_prev_category, b_prev_cat);
    put(&out[1], IC_exo_icon_next, S_player_btn_next_category, b_next_cat);
    put(&out[2], IC_vod_chapters, S_player_panel_chapters, rw_chapters_open);
    return 3;
}

static int bar_replay(PlayerBarButton *out, int max, int *slot)
{
    *slot = 6;
    if (!rw.open || !rw.live || rw.in_archive || !pref_bool(PREF_pref_player_replay) || max < 1) return 0;
    put(&out[0], IC_exo_icon_rewind, S_player_btn_replay, rw_replay);
    return 1;
}

static float row_height(void)
{
    if (!rw_active() || rw.tl_dur <= 0) {
        if (!rw_active()) return 0;
        long p, d;
        rw_timeline(&p, &d);
        if (d <= 0) return 0;
    }
    return rw_timeline_height();
}

static void row_draw(Rectf area, int focused)
{
    rw.row_focused = focused;
    rw_timeline_draw(area, focused);
}

/* Two extensions, because one bar_buttons call has one place: "rewind" (keys first, before P27's mode; the timeline
 * row; Live and chapters at place 3) and "replay" (the Replay button at place 6). "replay" also carries the Back of a
 * highlight clip (highlights.c): after the live card (P31, order 50), as Android's BackHandler dismisses that card
 * before it returns from a highlight. The player has room for 8 extensions (cr_P34.md 2). */
static const PlayerExt rewind_ext = {
    .name = "rewind",
    .order = 30,
    .key = rw_key,
    .tick = rw_tick,
    .draw = rw_draw,
    .event = rw_event,
    .bar_buttons = bar_buttons,
    .bar_row_height = row_height,
    .bar_row_draw = row_draw,
    .pause_offered = rw_pause_offered,
    .paused = live_paused,
    .resume = live_resume,
};
static const PlayerExt replay_ext = { .name = "replay", .order = 55, .key = hl_back_key, .bar_buttons = bar_replay };

REGISTER_INIT(rewind_init, INIT_SERVICES + 62);
int rewind_init(void)
{
    memset(&rw, 0, sizeof rw);
    rw.seek_target = -1;
    player_register_ext(&rewind_ext);
    player_register_ext(&replay_ext);
    pv_set_seek_hook(archive_seek_hook);
    return 0;
}
