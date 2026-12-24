/*
 * The VOD and clip mode of the player (P27; player_vod.md 1-11). Registered as a PlayerMode in P26's core (player.h):
 * the core keeps the screen, the bar, the info corner, the clock, the chat and the Back cascade; this mode starts the
 * recording or clip (resume position), keeps its status (events for the watch statistics, saves of the resume
 * position), seeks in growing steps, jumps chapters, sets the speed, offers the next recording at the end, plays the
 * clip queue and draws its own overlays (timeline row, HUD, status card, speed menu, chapters, clip title).
 * Android: PlayerViewModel.kt, SeekController.kt, PlayerCardsController.kt, ClipQueueController.kt,
 * VodProgressStore.kt, PlayerScreen.kt (key handler), PlayerControlsOverlay.kt (buttons 3.1.3).
 *
 * Two PlayerExt carry the bar buttons: "vod" at Android's place 4 (before Quality: Play/Pause, -10 s, +10 s, Speed,
 * the clip and chapter buttons) and "vodsave" at place 19 (Save VOD position, before Statistics). The "vod" one also
 * owns the timeline row above the buttons (bar_row_height / bar_row_draw).
 *
 * CPU rule: nothing wakes the loop while the picture plays and nothing is shown; the timeline is re-read every 500 ms
 * only while the bar is open; under an opaque page the tick keeps status and events but asks for no frame.
 */
#include "pv_int.h"

#include "pv_ext.h"

#include "app.h"
#include "clock.h"
#include "events.h"
#include "hub.h"
#include "icons_ids.h"
#include "jobs.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "playerr.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "store.h"
#include "strings_ids.h"
#include "theme.h"
#include "tr.h"
#include "volume.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "playervod"

Pv pv;

const float PV_SPEEDS[6] = { 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };
const char *const PV_SPEED_LABELS[6] = { "0.5x", "0.75x", "1.0x (Normal)", "1.25x", "1.5x", "2.0x" };

/* ---- small helpers ---- */

static int covered_now(void)
{
    Screen *t = nav_top();
    return t && t->def && strcmp(t->def->name, "player") && (t->def->flags & SCR_OPAQUE);
}

static void emit(int pev)
{
    Item *c = malloc(sizeof *c);
    if (c) *c = pv.cur;
    app_emit(EV_PLAYER, pev, c, c ? free : NULL);
}

long pv_position(void)
{
    if (pv.seek_pending) return pv.seek_target;   /* the series' target, not yet sent */
    long p = media_position_ms();
    return p >= 0 ? p : pv.last_pos;
}

void pv_hud(const char *text, int ms)
{
    snprintf(pv.hud, sizeof pv.hud, "%s", text ? text : "");
    pv.resume_offer = 0;                         /* another note (a seek) ends the resume note's offer */
    pv.preview_on = 0;                           /* only a seek step shows the preview (pv_seek_step) */
    pv.hud_until = app_now() + (Uint32)ms;
    tween_to(&pv.hud_fade, 1.0f, ANIM_FAST, EASE_COME);
    app_dirty_at(pv.hud_until);
    app_dirty();
}

/* VodProgressStore.save: the recording that plays (clips and the live archive are not saved; < 1 s neither) */
void pv_save_progress(void)
{
    if (!pv.open || pv.clip || pv.cur.kind != IT_VOD || pv.vod_id <= 0) return;
    long pos = pv_position(), dur = media_duration_ms();
    if (pos < 1000) return;
    pv.cur.vod_id = pv.vod_id;
    progress_save(&pv.cur, pos, dur > 0 ? dur : 0);
}

static int skip_seen(const char *slug) { return clipsseen_has(slug); }

/* ClipQueueController.nextOf: null with autoplay off; the opened clips skipped with "skip" */
static const Item *next_clip(void)
{
    if (!pv.clip || !pv.set_autoplay) return NULL;
    return clipq_next(pv.cur.id, pv.set_skip_seen ? skip_seen : NULL);
}

/* startClip: marks it opened and plays it in this player; the queue stays */
static void start_clip(const Item *c)
{
    if (!c) return;
    Item it = *c;
    clipsseen_mark(it.id);
    pv.internal = 1;
    player_switch(&it, NULL, 0, -1);
    pv.internal = 0;
}

/* ---- jobs (results checked against the item's seq) ---- */

typedef struct {
    unsigned seq;
    char id[ITEM_ID_MAX], login[64], user_id[24];
    long long pub_ms;
    VodChapter ch[VOD_CHAPTERS_MAX];
    int nch;
    ClipSourceInfo src;
    int src_ok, live;
    Item video;
    int video_ok;
    char avatar[320];
    ItemList cand;
    int cand_ok;
} PvJob;

static PvJob *job_new(void)
{
    PvJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->seq = pv.seq;
    snprintf(j->id, sizeof j->id, "%s", pv.cur.id);
    snprintf(j->login, sizeof j->login, "%s", pv.cur.login);
    snprintf(j->user_id, sizeof j->user_id, "%s", pv.cur.user_id);
    j->pub_ms = pv.cur.published_ms;
    return j;
}

static void job_free(void *ud)
{
    PvJob *j = ud;
    items_free(&j->cand);
    free(j);
}

static int job_current(const PvJob *j, int dropped)
{
    return !dropped && pv.open && j->seq == pv.seq;
}

static void submit(const char *tag, JobRun run, JobDone done)
{
    PvJob *j = job_new();
    if (j && !jobs_submit(JP_BACKGROUND, 0, tag, run, done, j)) job_free(j);
}

static void chapters_run(void *ud)
{
    PvJob *j = ud;
    j->nch = twv_chapters(j->id, j->ch, VOD_CHAPTERS_MAX);
}

static void chapters_done(void *ud, int dropped)
{
    PvJob *j = ud;
    if (job_current(j, dropped)) {
        /* kept only with the setting on (PlayerViewModel.kt:932-941) */
        pv.nch = pref_bool(PREF_pref_vod_chapters) ? j->nch : 0;
        memcpy(pv.ch, j->ch, sizeof pv.ch[0] * (size_t)pv.nch);
#ifdef SHRUG_DESKTOP
        td_metric("vod_chapters", pv.nch);
#endif
        app_dirty();
    }
    job_free(j);
}

static void lookup_live(void);

/* the channel picture for the info corner (an item opened by link or from a list without avatars) */
static void avatar_run(void *ud)
{
    PvJob *j = ud;
    twv_avatar(j->user_id, j->avatar, sizeof j->avatar);
}

static void avatar_done(void *ud, int dropped)
{
    PvJob *j = ud;
    if (job_current(j, dropped) && j->avatar[0] && !pv.cur.avatar[0]) {
        snprintf(pv.cur.avatar, sizeof pv.cur.avatar, "%s", j->avatar);
        player_item_changed(&pv.cur);
    }
    job_free(j);
}

static void lookup_avatar(void)
{
    if (pv.cur.avatar[0] || !pv.cur.user_id[0]) return;
    submit(NULL, avatar_run, avatar_done);
}

static void source_run(void *ud)
{
    PvJob *j = ud;
    j->src_ok = twv_clip_source(j->id, &j->src) == 0;
}

/* ClipSource answer (PlayerViewModel.kt:1226-1247): fills what the clip came without, enables "Recording" */
static void source_done(void *ud, int dropped)
{
    PvJob *j = ud;
    if (job_current(j, dropped) && j->src_ok) {
        int changed = 0, new_login = 0;
        pv.src = j->src;
        pv.src_ready = 1;
        pv.cur.vod_id = j->src.video_id;
        pv.cur.offset_s = (int)j->src.offset_s;
        if (!pv.cur.user_id[0] && j->src.user_id[0]) {
            snprintf(pv.cur.user_id, sizeof pv.cur.user_id, "%s", j->src.user_id);
            changed = 1;
        }
        if (!pv.cur.login[0] && j->src.login[0]) {
            snprintf(pv.cur.login, sizeof pv.cur.login, "%s", j->src.login);
            changed = new_login = 1;
        }
        if (!pv.cur.name[0] && j->src.name[0]) {
            snprintf(pv.cur.name, sizeof pv.cur.name, "%s", j->src.name);
            changed = 1;
        }
        if (!pv.cur.title[0] && j->src.title[0]) {
            snprintf(pv.cur.title, sizeof pv.cur.title, "%s", j->src.title);
            changed = 1;
        }
        if (changed) player_item_changed(&pv.cur);
        if (new_login) lookup_live();
        if (changed) lookup_avatar();
        app_dirty();
    }
    job_free(j);
}

static void video_run(void *ud)
{
    PvJob *j = ud;
    j->video_ok = twv_video(j->id, &j->video) == 0;
}

/* A recording opened by a link knows only its id: channel, title and picture for the info corner, the chat's emotes and
 * badges, the statistics and "Continue watching". Only what is empty is filled. */
static void video_done(void *ud, int dropped)
{
    PvJob *j = ud;
    if (job_current(j, dropped) && j->video_ok) {
        const Item *v = &j->video;
#define FILL(f) do { if (!pv.cur.f[0]) snprintf(pv.cur.f, sizeof pv.cur.f, "%s", v->f); } while (0)
        FILL(user_id);
        FILL(login);
        FILL(name);
        FILL(title);
        FILL(thumb);
        FILL(language);
#undef FILL
        if (pv.cur.published_ms <= 0) pv.cur.published_ms = v->published_ms;
        if (pv.cur.duration_s <= 0) pv.cur.duration_s = v->duration_s;
        if (!pv.cur.views) pv.cur.views = v->views;
        player_item_changed(&pv.cur);
        lookup_avatar();
        app_dirty();
    }
    job_free(j);
}

static void live_run(void *ud)
{
    PvJob *j = ud;
    j->live = twv_user_live(j->login);
}

static void live_done(void *ud, int dropped)
{
    PvJob *j = ud;
    if (job_current(j, dropped)) {
        pv.chan_live = j->live;
        app_dirty();
    }
    job_free(j);
}

static void lookup_live(void)
{
    if (!pv.clip || !pv.cur.login[0]) return;
    submit(NULL, live_run, live_done);
}

static void next_run(void *ud)
{
    PvJob *j = ud;
    j->cand_ok = twv_next_candidates(j->id, j->user_id, &j->pub_ms, &j->cand) == 0;
}

/* PlayerCardsController.offerNext for a recording: VodNext.pick over the channel's archive */
static void next_done(void *ud, int dropped)
{
    PvJob *j = ud;
    if (job_current(j, dropped) && pv.sugg_state == 1) {
        int pick = -1;
        if (j->cand_ok && j->cand.n > 0) {
            VodCandidate *c = calloc((size_t)j->cand.n, sizeof *c);
            if (c) {
                for (int i = 0; i < j->cand.n; i++) {
                    const Item *x = &j->cand.v[i];
                    c[i].id = x->vod_id ? x->vod_id : atoll(x->id);
                    c[i].published_ms = x->published_ms;
                    int p = progress_percent(c[i].id, x->duration_s);
                    c[i].progress_pct = p < 0 ? 0 : p;
                }
                pick = vod_next_pick(pv.vod_id, j->pub_ms, c, j->cand.n);
                free(c);
            }
        }
        if (pick >= 0 && pv.status == PVS_ENDED) {
            pv.sugg = j->cand.v[pick];
            pv.sugg.row = pv.cur.row;
            pv.sugg_state = 2;
            pv.sugg_at = app_now();
            LOGI(TAG, "next recording %s", pv.sugg.id);
            /* its token and playlists during the 15 s countdown */
            ps_prepare_vod(pv.sugg.id);
        } else {
            pv.sugg_state = 0;
        }
        app_dirty();
    }
    job_free(j);
}

/* ---- status (PlaybackStatus.kt) and its consequences ---- */

static PvStatus status_now(int st)
{
    switch (st) {
    case MEDIA_PLAYING: return PVS_PLAYING;
    case MEDIA_PAUSED: return PVS_PAUSED;
    case MEDIA_ENDED: return PVS_ENDED;
    /* an error is final only when the start path gave up (its retries keep the pipeline idle meanwhile) */
    case MEDIA_ERROR: return ps_error()[0] ? PVS_ERROR : PVS_BUFFERING;
    default: return PVS_BUFFERING;
    }
}

static void seek_to(long ms);

/* the recording again from 0: a seek while it plays, a new start once the pipeline ended (no seek after its end) */
/* the resume note goes with its offer */
static void end_resume_note(void)
{
    if (!pv.resume_offer) return;
    pv.resume_offer = 0;
    pv.hud_until = 0;
    tween_to(&pv.hud_fade, 0.0f, ANIM_FAST, EASE_GO);
    app_dirty();
}

static void from_beginning(void)
{
    pv.resume_note = 0;
    end_resume_note();
    if (media_state() == MEDIA_ENDED || media_state() == MEDIA_ERROR) {
        pv.last_pos = 0;
        ps_play_vod(&pv.cur, 0);
    } else {
        seek_to(0);
    }
    app_dirty();
}

static void on_ended(void)
{
    if (pv.resume_check) {
        /* it ended right at the saved position before its length was known: that position was the end */
        pv.resume_check = 0;
        LOGI(TAG, "ended at the saved position %ld ms: from the beginning", pv.resume_pos);
        from_beginning();
        return;
    }
    pv_save_progress();
    if (pv.clip) {
        /* playNext: Android takes over the preloaded player at once (else after 1200 ms); without a second pipeline
         * the next clip starts at once */
        const Item *n = next_clip();
        if (n) start_clip(n);
        return;
    }
    if (pv.set_next && pv.sugg_state == 0 && pv.vod_id > 0) {
        pv.sugg_state = 1;
        submit(NULL, next_run, next_done);
    }
}

static void on_error(void)
{
    /* a clip goes on with the next one of the queue after 1200 ms; OK meanwhile retries this one (8.2) */
    if (pv.clip && !pv.end_at && next_clip()) {
        pv.end_at = app_now() + PV_NEXT_CLIP_MS;
        if (!pv.end_at) pv.end_at = 1;
    }
}

/* "Resumed at 1:23:45 · OK: from the beginning" for 3 s at the first picture of a resumed recording
 *. OK, not Left: Left seeks back 10 s on the picture and in the bar's timeline */
static void show_resume_note(void)
{
    pv.resume_note = 0;
    char t[24], h[160];
    vod_format_time(pv.resume_pos, t, sizeof t);
    TRF(h, sizeof h, S_webos_vod_resumed, TA_S(t));
    pv_hud(h, PV_RESUME_NOTE_MS);
    pv.resume_offer = pv.hud_until ? pv.hud_until : 1;
    LOGI(TAG, "resumed at %ld ms: note shown", pv.resume_pos);
#ifdef SHRUG_DESKTOP
    static int notes;
    td_metric("vod_resume_notes", ++notes);
#endif
}

static void status_changed(PvStatus old)
{
    /* It plays again after the end (rewound from the card): the next end looks for its suggestion again and counts
     * from 15. Kept, the old card's time had long run out and the next recording started at once. Only once it
     * plays: a seek at the end passes through buffering and must keep a cancelled card */
    if (pv.status == PVS_PLAYING && pv.sugg_state >= 2) pv.sugg_state = 0;
    if (pv.status == PVS_PLAYING) {
        if (!pv.started) {
            pv.started = 1;
            /* the speed is held for the player's lifetime (9); a new load may start at 1.0 */
            if (pv.rate != 1.0f) media_set_rate(pv.rate);
            if (pv.resume_note) show_resume_note();
        }
        emit(PEV_PLAYING);
        pv_save_progress();                       /* READY */
        /* the next clip of the queue: its URL now, so its start at the end skips the clip GQL */
        if (pv.clip) ps_prepare_clip(next_clip());
    } else if (old == PVS_PLAYING) {
        if (pv.status == PVS_PAUSED) emit(PEV_PAUSED);
        pv_save_progress();                       /* playing -> not playing */
    }
    if (pv.status == PVS_ENDED) on_ended();
    if (pv.status == PVS_ERROR) on_error();
}

/* ---- actions ---- */

static PvSeekHook seek_hook;

void pv_set_seek_hook(PvSeekHook hook) { seek_hook = hook; }

/* the other extension's say before a seek of the mode (pv_ext.h): 1 = it took the seek */
static int hooked(PvSeekKind kind, long from_ms, long target_ms)
{
    return seek_hook && seek_hook(kind, from_ms, target_ms, media_duration_ms());
}

const VodChapter *pv_chapter_list(int *n)
{
    if (!pv.open && pv.xch) { *n = pv.xn; return pv.xch; }
    *n = pv.nch;
    return pv.ch;
}

void pv_toggle_pause(void)
{
    int st = media_state();
    if (st == MEDIA_PAUSED) media_resume();
    else if (st == MEDIA_PLAYING || st == MEDIA_LOADING) { media_pause(); pv_save_progress(); }
    app_dirty();
}

/* the pending seek of a series goes out now */
static void seek_send(long ms)
{
    pv.seek_pending = 0;
    pv.seek_held = 0;
    pv.seek_due = 0;
    /* One line per seek of a remuxed recording: the bridge's "given up, a newer seek follows"
     * only comes when a seek arrives while the one before still waits for its first fragment, and no log showed
     * whether such a seek was ever sent. "after N ms" is the gap to the previous seek: under the bridge's seek time
     * (0.37-1.2 s) without a "given up" line means the abort did not reach the waiting reseek. */
    int bridged = ps_vod_bridged();
    if (bridged) {
        Uint32 now = app_now();
        LOGI(TAG, "seek to %ld ms through the bridge, %u ms after the previous seek; newer-seek note sent", ms,
             pv.last_send_at ? (unsigned)(now - pv.last_send_at) : 0u);
        pv.last_send_at = now ? now : 1;
    }
    ps_vod_seek_abort();                          /* a reseek still waiting for its first fragment gives up */
    media_seek(ms);
    pv.seeks_sent++;
}

void pv_seek_flush(void)
{
    if (pv.seek_pending) seek_send(pv.seek_target);
}

static void seek_wake(void *ud) { (void)ud; }

/* debounce: a remuxed recording restarts its bridge for every seek (0.37-1.2 s on the C3, one at a time on the play
 * lane), so a series of steps sends only its last target; the HUD and the timeline follow every
 * step at once. A recording the TV seeks itself and a clip seek at once, as before. */
static void seek_to_ex(long ms, int series)
{
    if (ms < 0) ms = 0;
    if (series && (ps_vod_bridged()
#ifdef SHRUG_DESKTOP
                   || pv_dbg_bridged
#endif
                   )) {
        pv.seek_pending = 1;
        pv.seek_due = app_now() + PV_SEEK_DEBOUNCE_MS;
        if (!pv.seek_due) pv.seek_due = 1;
        app_timer(PV_SEEK_DEBOUNCE_MS + 2, seek_wake, NULL);
    } else {
        seek_send(ms);
    }
    pv.seek_target = ms;
    pv.seek_at = app_now();
    if (!pv.seek_at) pv.seek_at = 1;
    pv.tl_pos = ms;
    pv.last_pos = ms;
    app_dirty();
}

static void seek_to(long ms) { seek_to_ex(ms, 0); }

/* pv_ext.h: another extension's seek series (P34's timeline row in the recording) */
void pv_seek_series(long target_ms)
{
    if (!pv.open) { media_seek(target_ms < 0 ? 0 : target_ms); return; }
    seek_to_ex(target_ms, 1);
}

long pv_seek_pending_ms(void) { return pv.open && pv.seek_pending ? pv.seek_target : -1; }

/* A seek key held down and released: the series' target goes out now instead of after the debounce. A tap's own
 * release does not: the next tap of the series comes within the debounce. */
void pv_seek_series_key(const KeyEv *k)
{
    if (!pv.open) return;
    if (k->act == KA_REPEAT && pv.seek_pending) pv.seek_held = 1;
    if (k->act == KA_UP && pv.seek_pending && pv.seek_held) pv_seek_flush();
}

/* the position a press builds on: the pending target of a running streak (ExoPlayer reports the pending seek) */
static long base_position(void)
{
    if (pv.seek_at && app_now() - pv.seek_at <= SEEK_RESET_GAP_MS) return pv.seek_target;
    return pv_position();
}

void pv_seek_step(int dir)
{
    long pos = base_position();
    if (pos < 0) return;
    long total;
    long step = seek_press(&pv.stepper, dir, app_now(), &total);
    long dur = media_duration_ms();
    long t = pos + step;
    if (t < 0) t = 0;
    if (dur > 0 && t > dur) t = dur;
    if (hooked(PV_SEEK_STEP, pos, t)) return;
    seek_to_ex(t, 1);
    char h[96];
    seek_hud_text(total, t, h, sizeof h);
    pv_hud(h, PV_HUD_SEEK_MS);
    pv.preview_on = 1;                           /* the seek preview of the target */
    pv_preview_want(t);
}

void pv_seek_relative(long delta_ms)
{
    long pos = pv_position();
    if (pos < 0) return;
    long t = pos + delta_ms;
    if (t < 0) t = 0;
    if (hooked(PV_SEEK_RELATIVE, pos, t)) return;
    seek_to(t);
    pv_hud(delta_ms > 0 ? "+10 s" : "-10 s", PV_HUD_SEEK_MS);
}

void pv_skip_to(long ms)
{
    if (!hooked(PV_SEEK_RELATIVE, pv_position(), ms)) seek_to(ms);
}

void pv_jump_chapter(int dir)
{
    if (!pv.nch) return;
    long pos = pv_position();
    int i = dir > 0 ? chapter_next(pv.ch, pv.nch, pos) : chapter_previous(pv.ch, pv.nch, pos);
    if (i < 0) return;
    if (hooked(PV_SEEK_CHAPTER, pos, pv.ch[i].pos_ms)) return;
    seek_to(pv.ch[i].pos_ms);
    char h[160];
    snprintf(h, sizeof h, "\xE2\x96\xB6 %s", pv.ch[i].name);
    pv_hud(h, PV_HUD_SEEK_MS);
}

void pv_speed_open(void)
{
    int sel = -1;
    for (int i = 0; i < 6; i++) if (PV_SPEEDS[i] == pv.rate) sel = i;
    menu_init(&pv.speed, tr(S_player_panel_speed), sel);
    pv.speed.glass = 1;
    for (int i = 0; i < 6; i++) menu_add(&pv.speed, PV_SPEED_LABELS[i], IC_NONE);
    pv.speed.selected = sel;
    pv.speed.focus = sel >= 0 ? sel : 2;
    pv.ok_seen = 0;
    player_bar_show(0);
    pv.ov = pv.ov_drawn = PVO_SPEED;
    tween_set(&pv.ov_fade, 1);           /* comes in and goes like the live player's menus (menu.c) */
    app_dirty();
}

/* the strip scrolls minimally so the focused card is whole inside the bar's 48 dp edges (lazy row
 * bring-into-view) */
static void chapters_scroll(void)
{
    Rectf va = player_video_rect();
    float cw = dp(116), gap = dp(16);
    float x = PV_CH_EDGE + (float)pv.ch_focus * (cw + gap) - pv.ch_scroll;
    if (x < PV_CH_EDGE) pv.ch_scroll -= PV_CH_EDGE - x;
    else if (x + cw > va.w - PV_CH_EDGE) pv.ch_scroll += x + cw - (va.w - PV_CH_EDGE);
    if (pv.ch_scroll < 0) pv.ch_scroll = 0;
}

static void chapters_open_at(long pos)
{
    int n;
    const VodChapter *ch = pv_chapter_list(&n);
    if (!n) return;
    pv.ch_open_pos = pos;
    int cur = chapter_index_at(ch, n, pos);
    pv.ch_focus = cur >= 0 ? cur : 0;
    pv.ch_scroll = 0;
    chapters_scroll();
    pv.ok_seen = 0;
    player_bar_show(0);
    pv.ov = pv.ov_drawn = PVO_CHAPTERS;
    tween_set(&pv.ov_fade, 0);
    tween_to(&pv.ov_fade, 1.0f, ANIM_LARGE, EASE_COME);
    app_dirty();
}

void pv_chapters_open(void)
{
    if (!pv.nch) return;
    chapters_open_at(pv_position());
}

/* ---- the chapters overlay for another extension (pv_ext.h; Android's live bar button 4) ---- */

void pv_chapters_show(const VodChapter *ch, int n, long pos_ms, void (*pick)(int idx))
{
    if (pv.open || !ch || n <= 0 || !pick) return;
    pv.xch = ch;
    pv.xn = n;
    pv.xpick = pick;
    chapters_open_at(pos_ms);
}

static void ext_clear(void)
{
    pv.xch = NULL;
    pv.xn = 0;
    pv.xpick = NULL;
}

void pv_chapters_hide(void)
{
    if (!pv.xch) return;
    if (!pv.open) {
        pv.ov = pv.ov_drawn = PVO_NONE;
        tween_set(&pv.ov_fade, 0);
        app_dirty();
    }
    ext_clear();
}

int pv_chapters_shown(void) { return !pv.open && pv.xch && pv.ov == PVO_CHAPTERS; }

/* back_to_bar: Back from a menu returns to the bar (backFromOverlay); a choice closes all overlays */
void pv_overlay_close(int back_to_bar)
{
    if (pv.ov == PVO_NONE) return;
    tween_to(&pv.ov_fade, 0.0f, pv.ov == PVO_SPEED ? 0 : ANIM_NORMAL, EASE_GO);
    pv.ov = PVO_NONE;
    if (back_to_bar) player_bar_show(1);
    app_dirty();
}

void pv_speed_select(int i)
{
    if (i < 0 || i >= 6) return;
    pv.rate = PV_SPEEDS[i];
    media_set_rate(pv.rate);
    pv_overlay_close(0);
}

void pv_play_suggestion(void)
{
    if (pv.sugg_state != 2) return;
    Item s = pv.sugg;
    pv.sugg_state = 0;
    pv.internal = 1;
    player_switch(&s, NULL, 0, -1);          /* its own saved position (resume rule) */
    pv.internal = 0;
}

/* ---- the error card's cause and action (playerr.h) ---- */

static PerrCause pv_cause(void)
{
    if (pv.status != PVS_ERROR) return PERR_NONE;
    const char *why = ps_error();
    PerrCause c = perr_classify(why[0] ? why : media_error(), 0);
    return c == PERR_NONE ? PERR_GENERIC : c;
}

static int pv_lower_cap(void)
{
    if (pv.clip) return 0;          /* a clip is one MP4: nothing lower to pick */
    long v = pref_int(PREF_prefs_VOD_video_quality_v3);
    int cap = pv.perr_cap ? pv.perr_cap : v == 2 ? 720 : v == 3 ? 480 : 1080;
    return perr_lower_cap(cap, NULL, 0);
}

int pv_cause_text(void)
{
    return perr_text(pv_cause());
}

/* the label of the error card's first pill, OK's action; 0 = OK leaves like Back (one pill) */
int pv_card_action_label(char *out, size_t n)
{
    int cap = pv_lower_cap();
    switch (perr_action(pv_cause(), cap, 0)) {
    case PERR_ACT_LOWER: {
        char hd[16];
        snprintf(hd, sizeof hd, "%dp", cap);
        TRF(out, n, S_webos_card_lower, TA_S(hd));
        return 1;
    }
    case PERR_ACT_BACK: return 0;
    default: snprintf(out, n, "%s", tr(S_status_retry)); return 1;
    }
}

void pv_card_ok(void)
{
    int cap = pv_lower_cap();
    PerrCause c = pv_cause();
    switch (perr_action(c, cap, 0)) {
    case PERR_ACT_LOWER:
        LOGI(TAG, "error card (%s): lower quality to %dp", perr_name(c), cap);
        pv.perr_cap = cap;
        media_set_quality(cap);    /* the start path keeps the cap for the same recording */
        pv_retry();
        break;
    case PERR_ACT_BACK:
        player_close();
        break;
    default:
        pv_retry();
        break;
    }
}

void pv_retry(void)
{
    pv.end_at = 0;
    long pos = pv.last_pos;
    pv.status = PVS_BUFFERING;
    pv.media_st = -1;
    pv.started = 0;
    ps_play_vod(&pv.cur, pos > 0 ? pos : -1);
    app_dirty();
}

void pv_clip_step(int step)
{
    const Item *n = clipq_neighbor(pv.cur.id, step);
    if (n) start_clip(n);
}

/* "Live": the clip's channel live; the queue ends there (PlayerViewModel.kt:1250-1261) */
void pv_clip_live(void)
{
    if (!pv.chan_live || !pv.cur.login[0]) return;
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    it.live = 1;
    it.offset_s = it.progress_pct = -1;
    snprintf(it.login, sizeof it.login, "%s", pv.cur.login);
    snprintf(it.user_id, sizeof it.user_id, "%s", pv.cur.user_id);
    snprintf(it.name, sizeof it.name, "%s", pv.cur.name);
    snprintf(it.avatar, sizeof it.avatar, "%s", pv.cur.avatar);
    clipq_clear();
    player_switch(&it, NULL, 0, -1);
}

/* "Recording": the source recording at the clip's offset; the queue ends there (jumpToClipSource) */
void pv_clip_source(void)
{
    if (!pv.src_ready || pv.src.video_id <= 0) return;
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_VOD;
    it.offset_s = it.progress_pct = -1;
    it.vod_id = pv.src.video_id;
    snprintf(it.id, sizeof it.id, "%lld", pv.src.video_id);
    snprintf(it.user_id, sizeof it.user_id, "%s", pv.cur.user_id);
    snprintf(it.login, sizeof it.login, "%s", pv.cur.login);
    snprintf(it.name, sizeof it.name, "%s", pv.cur.name);
    snprintf(it.avatar, sizeof it.avatar, "%s", pv.cur.avatar);
    long at = pv.src.offset_s * 1000L;
    clipq_clear();
    player_switch(&it, NULL, 0, at);           /* also 0: an explicit start, not the saved position */
}

int pv_card_shown(void)
{
    return pv.open && (pv.status == PVS_ERROR || (pv.status == PVS_ENDED && pv.sugg_state == 2));
}

static int card_sig = -1;

int pv_card_pills(void)
{
    if (!pv_card_shown()) {
        card_sig = -1;
        pv.card_sel = 0;
        return 0;
    }
    char act[96];
    int sugg = pv.status == PVS_ENDED, n = sugg || pv_card_action_label(act, sizeof act) ? 2 : 1;
    int sig = sugg * 4 + n;
    if (sig != card_sig) { card_sig = sig; pv.card_sel = 0; }
    if (pv.card_sel >= n) pv.card_sel = n - 1;
    if (pv.card_sel < 0) pv.card_sel = 0;
    return n;
}

/* OK on the card: the first pill is OK's action, the second Back's (Stay, or leave the player) */
void pv_card_fire(void)
{
    int n = pv_card_pills(), second = n == 2 && pv.card_sel == 1;
    if (pv.status == PVS_ENDED) {
        if (!second) { pv_play_suggestion(); return; }
        pv.sugg_state = 3;                     /* Stay: the recording stays at its end, as Back */
        app_dirty();
        return;
    }
    if (second) player_close();                /* Leave, as Back */
    else pv_card_ok();
}

/* ---- the mode ---- */

static int clip_queue_row(RowType r)
{
    return r == ROW_CLIPS || r == ROW_CLIPS_SURPRISE || r == ROW_CLIPS_PAGE || r == ROW_HIGHLIGHTS || r == ROW_DEEPLINK;
}

static int vod_accepts(const Item *it)
{
    return it && (it->kind == IT_VOD || it->kind == IT_CLIP);
}

static void vod_open(const Item *it, const ItemList *queue, int index, long start_ms)
{
    (void)index;
    int same = pv.open && pv.cur.kind == it->kind && !strcmp(pv.cur.id, it->id);
    if (pv.open) pv_save_progress();             /* every play() saves the outgoing recording first */
    if (!pv.open) {
        /* a new player: the settings are read once, the speed starts at 1.0, the streak too */
        memset(&pv, 0, sizeof pv);
        pv.rate = 1.0f;
        pv.set_next = pref_bool(PREF_pref_player_vod_next);
        pv.set_title = pref_bool(PREF_pref_clips_show_title);
        pv.set_autoplay = pref_bool(PREF_pref_clips_autoplay);
        pv.set_skip_seen = strcmp(pref_str(PREF_pref_clips_queue_seen), "include") != 0;
        tween_set(&pv.hud_fade, 0);
        tween_set(&pv.ov_fade, 0);
        tween_set(&pv.title_fade, 0);
    }
    pv.open = 1;
    pv.seq++;
    pv.cur = *it;
    pv.clip = it->kind == IT_CLIP;
    pv.vod_id = pv.clip ? 0 : it->vod_id > 0 ? it->vod_id : atoll(it->id);
    if (!pv.clip) pv.cur.vod_id = pv.vod_id;
    pv.status = PVS_BUFFERING;
    pv.media_st = -1;
    pv.started = 0;
    pv.played_ms = 0;
    pv.last_tick = 0;
    pv.end_at = 0;
    pv.sugg_state = 0;
    pv.tl_pos = 0;
    pv.tl_dur = -1;
    pv.tl_at = 0;
    pv.seek_pending = pv.seek_held = 0;
    pv.seek_due = 0;
    pv.resume_check = 0;
    if (pv.ov != PVO_NONE || pv.xch) { pv.ov = pv.ov_drawn = PVO_NONE; tween_set(&pv.ov_fade, 0); }
    ext_clear();                                /* another extension's chapters overlay ends with the mode's start */
    pv.preview_on = 0;
    if (!same) {
        pv_preview_reset();                     /* the seek previews belong to one recording */
        /* chapters belong to one recording (Android keeps the old list until the answer: 2.8, fixed here) */
        pv.nch = 0;
        pv.src_ready = 0;
        pv.chan_live = 0;
        memset(&pv.src, 0, sizeof pv.src);
    }
    /* the clip queue (8.1): set by the clips page, the home clip rows, links, the hub and highlights */
    if (pv.clip && !pv.internal && !same && clip_queue_row(it->row)) {
        int found = 0;
        if (queue)
            for (int i = 0; i < queue->n; i++)
                if (queue->v[i].kind == IT_CLIP && !strcmp(queue->v[i].id, it->id)) { found = 1; break; }
        if (found) clipq_set(queue->v, queue->n);
        else clipq_set_one(it);
    }
    /* start position (5.3): explicit, else the saved one for a recording; a clip from 0 */
    long at = start_ms >= 0 ? start_ms : pv.clip ? 0 : progress_position_ms(pv.vod_id);
    pv.last_pos = at > 0 ? at : 0;
    pv.resume_check = start_ms < 0 && !pv.clip && at > 0;
    pv.resume_pos = at;
    pv.resume_note = pv.resume_check;
    pv.resume_offer = 0;
    vol_main(100);
    ps_play_vod(&pv.cur, at > 0 ? at : -1);
    if (pv.rate != 1.0f) media_set_rate(pv.rate);
    tween_set(&pv.title_fade, 0);
    /* lookups: the start goes first (they wait in the background lane) */
    if (!same && !pv.clip && pref_bool(PREF_pref_vod_chapters)) submit("pv_chapters", chapters_run, chapters_done);
    if (!same && !pv.clip && !it->user_id[0]) submit(NULL, video_run, video_done);
    if (!same && pv.clip) {
        if (it->vod_id > 0 && it->offset_s >= 0) {
            /* the list's clip already names its recording (Helix video_id / vod_offset): ready at once */
            pv.src.video_id = it->vod_id;
            pv.src.offset_s = it->offset_s;
            pv.src_ready = 1;
        }
        if (!pv.src_ready || !pv.cur.login[0] || !pv.cur.title[0]) submit(NULL, source_run, source_done);
        lookup_live();
    }
    if (!same) lookup_avatar();
#ifdef SHRUG_DESKTOP
    td_metric("vod_opened", pv.seq);
#endif
    LOGI(TAG, "open %s %s at %ld", pv.clip ? "clip" : "vod", it->id, at);
    app_dirty();
}

/* the chapters overlay's keys (PlayerChaptersOverlay), for the mode's list and another extension's */
static int chapters_key(const KeyEv *k)
{
    int down = k->act == KA_DOWN, rep = k->act == KA_REPEAT;
    int n;
    const VodChapter *ch = pv_chapter_list(&n);
    if (k->code == K_INFO || k->code == K_CAPTIONS || k->code == K_PLAY || k->code == K_STOP ||
        k->code == K_PLAYPAUSE || k->code == K_PAUSE)
        return 0;
    if (k->code == K_BACK) { if (down) pv_overlay_close(1); return 1; }
    if (k->code == K_OK || k->code == K_ENTER) {
        if (down) pv.ok_seen = 1;
        if (k->act == KA_UP && pv.ok_seen && pv.ch_focus < n) {
            pv.ok_seen = 0;
            int i = pv.ch_focus;
            if (!pv.open && pv.xpick) {
                /* selectChapter of the other extension: the overlay closes first, the pick may switch the item */
                void (*pick)(int) = pv.xpick;
                pv_overlay_close(0);
                pick(i);
                return 1;
            }
            long from = pv_position();
            if (!hooked(PV_SEEK_CHAPTER, from, ch[i].pos_ms)) seek_to(ch[i].pos_ms);   /* selectChapter: no HUD */
            pv_overlay_close(0);
        }
        return 1;
    }
    if (down || rep) {
        if (k->code == K_LEFT && pv.ch_focus > 0) pv.ch_focus--;
        if (k->code == K_RIGHT && pv.ch_focus < n - 1) pv.ch_focus++;
        chapters_scroll();
        app_dirty();
    }
    return 1;
}

int pv_chapters_key(const KeyEv *k)
{
    if (!pv_chapters_shown()) return 0;
    return chapters_key(k);
}

int pv_chapters_tick(Uint32 now)
{
    (void)now;
    if (pv.open || !pv.xch) return 0;
    int redraw = 0;
    /* a core overlay took over (Info -> statistics) */
    if (pv.ov != PVO_NONE && player_overlay_open() && !player_bar_open()) pv_overlay_close(0);
    if (!tween_done(&pv.ov_fade)) redraw = 1;
    if (pv.ov == PVO_NONE && tween_done(&pv.ov_fade)) {
        pv.ov_drawn = PVO_NONE;
        ext_clear();
        redraw = 1;
    }
    return redraw;
}

/* the keys of 4.1-4.4 before the core's (PlayerScreen.kt:203-390) */
static int vod_key(const KeyEv *k)
{
    if (!pv.open) return 0;
    int down = k->act == KA_DOWN, rep = k->act == KA_REPEAT;
    int ok = k->code == K_OK || k->code == K_ENTER;
    /* the rest of the OK press that took the resume note's offer: the bar acts on its release */
    if (pv.ok_swallow && ok) { if (k->act == KA_UP) pv.ok_swallow = 0; return 1; }
    /* the resume note: OK starts from 0, on the picture and in the bar the player opened with;
     * any other key ends the offer and the note (a seek replaces it with its own) */
    if (pv.resume_offer && down) {
        int core_overlay = player_overlay_open() && !player_bar_open();
        if (ok && pv.ov == PVO_NONE && !core_overlay && pv.status != PVS_ENDED && pv.status != PVS_ERROR) {
            pv.ok_swallow = 1;
            LOGI(TAG, "resume note: from the beginning");
            from_beginning();
            return 1;
        }
        end_resume_note();
    }
    /* the status card's pills with the picture plain: Left/Right between them, past the ends the picture's seek */
    if ((k->code == K_LEFT || k->code == K_RIGHT) && (down || rep) && pv.ov == PVO_NONE && !player_bar_open() &&
        !player_overlay_open()) {
        int n = pv_card_pills(), to = pv.card_sel + (k->code == K_RIGHT ? 1 : -1);
        if (n > 1 && to >= 0 && to < n) {
            pv.card_sel = to;
            app_dirty();
            return 1;
        }
    }
    if (k->code == K_LEFT || k->code == K_RIGHT || k->code == K_FF || k->code == K_RW) pv_seek_series_key(k);
    /* everywhere: FF/RW seek, Play/Pause toggles and saves */
    switch (k->code) {
    case K_FF: if (down || rep) pv_seek_step(1); return 1;
    case K_RW: if (down || rep) pv_seek_step(-1); return 1;
    case K_PLAYPAUSE: if (down) pv_toggle_pause(); return 1;
    case K_PAUSE: if (down && media_state() == MEDIA_PLAYING) { media_pause(); pv_save_progress(); } return 1;
    default: break;
    }
    if (pv.ov == PVO_SPEED) {
        if (k->code == K_INFO || k->code == K_CAPTIONS || k->code == K_PLAY || k->code == K_STOP) return 0;
        Menu *m = &pv.speed;
        if (k->code == K_BACK) { if (down) pv_overlay_close(1); return 1; }
        if (k->code == K_OK || k->code == K_ENTER) {
            if (down) pv.ok_seen = 1;
            if (k->act == KA_UP && pv.ok_seen) { pv.ok_seen = 0; pv_speed_select(m->focus); }
            return 1;
        }
        if (down || rep) {
            if (k->code == K_UP && m->focus > 0) m->focus--;
            if (k->code == K_DOWN && m->focus < m->n - 1) m->focus++;
        }
        return 1;
    }
    if (pv.ov == PVO_CHAPTERS) return chapters_key(k);
    int bar = player_bar_open();
    if (!bar && player_overlay_open()) return 0;   /* switcher, quality, statistics, chat: the core's */
    /* CH+/- and Next/Prev jump chapters with no overlay or the bar (no zapping on recordings) */
    if (k->code == K_CH_UP || k->code == K_NEXT) { if (down) pv_jump_chapter(1); return 1; }
    if (k->code == K_CH_DOWN || k->code == K_PREV) { if (down) pv_jump_chapter(-1); return 1; }
    if (bar) {
        if (pv.row_focused) {
            if (k->code == K_LEFT || k->code == K_RIGHT) {
                if (down || rep) pv_seek_step(k->code == K_RIGHT ? 1 : -1);
                return 1;       /* the release was handled above */
            }
            /* the core leaves the row on these; known here before the next frame */
            if ((k->code == K_DOWN && down) || (k->code == K_BACK && down) ||
                ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_UP))
                pv.row_focused = 0;
        }
        return 0;
    }
    /* plain video */
    switch (k->code) {
    case K_LEFT: case K_RIGHT:
        if (down || rep) pv_seek_step(k->code == K_RIGHT ? 1 : -1);
        return 1;
    case K_OK: case K_ENTER:
        if (!down) return 0;
        if (pv_card_shown()) { pv_card_fire(); return 1; }
        if (pv_muted_ok()) { pv.ok_swallow = 1; return 1; }
        return 0;                                  /* the core opens the bar */
    case K_BACK:
        if (!down || pv.sugg_state != 2 || pv.status != PVS_ENDED) return 0;
        /* "press Back twice" checks before the cascade: the first Back only shows the core's toast */
        if (pref_bool(PREF_pref_stream_double_tap_back)) {
            Uint32 now = app_now();
            if (!pv.last_back || now - pv.last_back > 2000) { pv.last_back = now; return 0; }
        }
        pv.sugg_state = 3;                         /* cancel: the recording stays at its end */
        app_dirty();
        return 1;
    default:
        return 0;
    }
}

static int vod_tick(Uint32 now)
{
    if (!pv.open) return 0;
    int redraw = 0;
    if (pv.seek_pending && (Sint32)(now - pv.seek_due) >= 0) pv_seek_flush();
    /* A recording saved at its end starts from the beginning: decided with the pipeline's
     * length, not the list's, which is old for a recording that still grows */
    if (pv.resume_check) {
        long d = media_duration_ms();
        if (d > 0) {
            pv.resume_check = 0;
            if (pv.resume_pos >= d - PV_END_RESTART_MS) {
                LOGI(TAG, "saved at the end (%ld of %ld ms): from the beginning", pv.resume_pos, d);
                from_beginning();
            }
        }
    }
    int was_covered = pv.covered;
    pv.covered = covered_now();
    Uint32 dt = pv.last_tick ? now - pv.last_tick : 0;
    pv.last_tick = now;
    int st = media_state();
    PvStatus ns = status_now(st);
    if (st != pv.media_st || ns != pv.status) {
        PvStatus old = pv.status;
        pv.media_st = st;
        pv.status = ns;
        if (ns != old) status_changed(old);
        redraw = 1;
        if (!pv.open) return 1;                    /* a clip that ended switched to the next one's mode open */
    }
    if (st == MEDIA_PLAYING || st == MEDIA_PAUSED) {
        long p = media_position_ms();
        if (p >= 0) pv.last_pos = p;
    }
    if (pv.status == PVS_PLAYING) {
        pv.played_ms += dt;
        if (pv.played_ms >= 60000) {
            pv.played_ms -= 60000;
            emit(PEV_CHECKPOINT);
            /* Not in the Android app (player_vod.md 5.2): the TV can cut the power without any event, and then at
             * most a minute is lost instead of everything since the last pause */
            pv_save_progress();
        }
    }
    if (pv.covered) return 0;                      /* nothing visible: no timers, no frames */
    if (pv_muted_tick(now)) redraw = 1;
    if (pv_preview_tick() && pv.preview_on) redraw = 1;   /* one band of a decoded storyboard sheet */
    if (was_covered && pv.sugg_state == 2) pv.sugg_at = now;   /* the countdown starts again at 15 */
    if (!player_bar_open()) pv.row_focused = 0;
    /* a core overlay took over (Info -> statistics) */
    if (pv.ov != PVO_NONE && player_overlay_open() && !player_bar_open()) pv_overlay_close(0);
    /* the timeline every 500 ms while the bar is open (PlayerScreen.kt:775-789) */
    if (player_bar_open()) {
        if (!pv.tl_at || now - pv.tl_at >= 500) {
            long p = pv_position(), d = media_duration_ms();
            if (pv.seek_at && now - pv.seek_at < 1000) p = pv.seek_target;
            if (p / 1000 != pv.tl_pos / 1000 || d != pv.tl_dur) redraw = 1;
            pv.tl_pos = p;
            pv.tl_dur = d;
            pv.tl_at = now ? now : 1;
        }
        if (pv.status == PVS_PLAYING || pv.tl_dur <= 0) app_dirty_at(pv.tl_at + 500);
        /* "ends at" follows the clock while paused: a frame when its minute changes */
        long left = pv.clip ? -1 : vod_left_ms(pv.tl_pos, pv.tl_dur, pv.rate);
        if (left >= 0) {
            int64_t w = wall_ms();
            long m = (long)((w + left) / 60000);
            if (m != pv.tl_end_min) { pv.tl_end_min = m; redraw = 1; }
            app_dirty_at(now + (Uint32)(60000 - (w + left) % 60000 + 50));
        }
    } else {
        pv.tl_at = 0;
        pv.tl_dur = media_duration_ms();
    }
    if (pv.hud_until && (Sint32)(now - pv.hud_until) >= 0) {
        pv.hud_until = 0;
        pv.resume_offer = 0;
        tween_to(&pv.hud_fade, 0.0f, ANIM_FAST, EASE_GO);
        redraw = 1;
    }
    /* the next-recording countdown: 15, 14, ... 1, then it plays */
    if (pv.sugg_state == 2 && pv.status == PVS_ENDED) {
        Uint32 el = now - pv.sugg_at;
        if (el >= PV_COUNTDOWN_S * 1000) { pv_play_suggestion(); return 1; }
        static Uint32 shown = 0xFFFFFFFFu;
        if (el / 1000 != shown) { shown = el / 1000; redraw = 1; }
        app_dirty_at(pv.sugg_at + (el / 1000 + 1) * 1000);
    }
    if (pv.end_at) {
        if ((Sint32)(now - pv.end_at) >= 0) {
            pv.end_at = 0;
            const Item *n = pv.status == PVS_ERROR ? next_clip() : NULL;
            if (n) { start_clip(n); return 1; }
        } else {
            app_dirty_at(pv.end_at);
        }
    }
    /* the clip title shows while the bar is closed */
    int title_on = pv.clip && pv.set_title && pv.cur.title[0] && !player_bar_open();
    float want = title_on ? 1.0f : 0.0f;
    if (want != pv.title_fade.to)
        tween_to(&pv.title_fade, want, title_on ? ANIM_NORMAL : ANIM_FAST, title_on ? EASE_COME : EASE_GO);
    if (!tween_done(&pv.hud_fade) || !tween_done(&pv.ov_fade) || !tween_done(&pv.title_fade)) redraw = 1;
    if (pv.ov == PVO_NONE && pv.ov_drawn != PVO_NONE && tween_done(&pv.ov_fade)) { pv.ov_drawn = PVO_NONE; redraw = 1; }
    return redraw;
}

static void vod_draw(void)
{
    if (!pv.open) return;
    pv_draw_overlays();
    pv_muted_draw();
}

static void vod_close(void)
{
    if (!pv.open) return;
    pv_save_progress();                         /* Back/exit saves first (PlayerViewModel.kt:1159) */
    pv.seek_pending = 0;                        /* the player closes: a debounced seek is not sent any more */
    pv.resume_check = 0;
    pv.open = 0;
    pv.seq++;
    pv.ov = pv.ov_drawn = PVO_NONE;
    pv.hud_until = 0;
    pv.sugg_state = 0;
    pv.end_at = 0;
    pv.row_focused = 0;
    pv.preview_on = 0;
    pv_preview_reset();                         /* the storyboard sheets are freed with the player */
    pv_muted_reset();
    pv.perr_cap = 0;
}

static void vod_fill_hub(struct HubState *h)
{
    static const HubStatus map[] = { HUB_BUFFERING, HUB_PLAYING, HUB_PAUSED, HUB_ENDED, HUB_ERROR };
    h->status = map[pv.status];
    if (pv.status == PVS_ERROR) snprintf(h->error, sizeof h->error, "%s", perr_name(pv_cause()));   /* #605 */
    h->playing = pv.status == PVS_PLAYING;
    h->paused = pv.status == PVS_PAUSED;
}

int pv_overlay_open(void) { return (pv.open || pv.xch) && pv.ov != PVO_NONE; }

static const PlayerMode vod_mode = {
    "vod", vod_accepts, vod_open, vod_key, vod_tick, vod_draw, vod_close, vod_fill_hub
};

/* ---- the bar (3.1.3): buttons at place 4 and 19, the timeline row ---- */

static void b_play(void) { pv_toggle_pause(); }
static void b_back10(void) { pv_seek_relative(-10000); }
static void b_fwd10(void) { pv_seek_relative(10000); }
static void b_prev_clip(void) { pv_clip_step(-1); }
static void b_next_clip(void) { pv_clip_step(1); }
static void b_prev_cat(void) { pv_jump_chapter(-1); }
static void b_next_cat(void) { pv_jump_chapter(1); }
static void b_save(void) { pv_save_progress(); }

static void put(PlayerBarButton *o, IconId icon, int label, int disabled, void (*run)(void))
{
    memset(o, 0, sizeof *o);
    o->icon = icon;
    o->label = label;
    o->disabled = disabled;
    o->run = run;
}

static int bar_buttons(PlayerBarButton *out, int max, int *slot)
{
    *slot = 4;
    if (!pv.open || max < 8) return 0;
    int n = 0;
    int playing = pv.status == PVS_PLAYING;
    put(&out[n++], playing ? IC_exo_icon_pause : IC_exo_icon_play, playing ? S_player_btn_pause : S_player_btn_play,
        0, b_play);
    put(&out[n++], IC_exo_icon_rewind, S_player_btn_back10, 0, b_back10);
    put(&out[n++], IC_exo_icon_fastforward, S_player_btn_forward10, 0, b_fwd10);
    if (pv_muted_button()) put(&out[n++], IC_volume_off, S_webos_vod_muted_skip, 0, pv_muted_skip);   /* while in one */
    if (media_can_rate()) put(&out[n++], IC_exo_ic_speed, S_player_panel_speed, 0, pv_speed_open);
    if (pv.clip) {
        int at, size;
        if (clipq_position(pv.cur.id, &at, &size)) {
            put(&out[n++], IC_exo_icon_previous, S_player_btn_prev_clip, at <= 1, b_prev_clip);
            put(&out[n++], IC_exo_icon_next, S_player_btn_next_clip, at >= size, b_next_clip);
        }
        put(&out[n++], IC_ic_clip_live, S_player_btn_clip_live, !pv.chan_live, pv_clip_live);
        put(&out[n++], IC_ic_clip_source, S_player_btn_clip_source, !pv.src_ready, pv_clip_source);
    } else if (pv.nch > 0) {
        put(&out[n++], IC_exo_icon_previous, S_player_btn_prev_category, 0, b_prev_cat);
        put(&out[n++], IC_exo_icon_next, S_player_btn_next_category, 0, b_next_cat);
        put(&out[n++], IC_vod_chapters, S_player_panel_chapters, 0, pv_chapters_open);
    }
    return n;
}

static int save_buttons(PlayerBarButton *out, int max, int *slot)
{
    *slot = 19;                                 /* SAVE_VOD: after Reload emotes, before Statistics */
    if (!pv.open || max < 1) return 0;
    put(&out[0], IC_save_vod, S_player_more_save_vod, 0, b_save);   /* clips: does nothing, like Android */
    return 1;
}

static float row_height(void)
{
    return pv.open && pv.tl_dur > 0 ? pv_timeline_height() : 0;
}

static void row_draw(Rectf area, int focused)
{
    pv.row_focused = focused;
    pv_timeline_draw(area, focused);
}

static const PlayerExt vod_ext = {
    "vod", 40, NULL, NULL, pv_card_dim, NULL, bar_buttons, row_height, row_draw
};
static const PlayerExt vodsave_ext = {
    "vodsave", 41, NULL, NULL, NULL, NULL, save_buttons, NULL, NULL
};

/* background: save; the core pauses (PlayerViewModel.kt:1166) */
static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (!a) {
        pv_save_progress();
        if (pv.open) store_flush();   /* now: nobody says whether the loop runs on in the background */
    }
}

REGISTER_INIT(playervod_init, INIT_SERVICES + 60);
int playervod_init(void)
{
    memset(&pv, 0, sizeof pv);
    pv.rate = 1.0f;
    player_register_mode(&vod_mode);
    player_register_ext(&vod_ext);
    player_register_ext(&vodsave_ext);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    return 0;
}
