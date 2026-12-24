/*
 * The live player (P26; player_live.md 1-12, 18-22; Android PlayerScreen.kt, PlayerOverlayController.kt,
 * PlayerViewModel.kt). This file is the core: the screen "player" behind NAV_PLAYER (priority 10),
 * player.h for the other packages (modes, extensions, video rect, events), the overlay
 * state machine (1.2), the remote key map (2.1-2.6), the Back cascade with the leaving note (player_vod-v4), the hub
 * command sinks (P16) and the playback status (12.1).
 *
 * Playback goes through the frozen start path (playstart.h): ps_play_live with the zapping row, so the neighbour
 * prefetch and the two bridge slots stay as fast as before. Modes: a registered PlayerMode
 * (P27 VOD/clip) wins for the items it accepts; live streams and channels are the built-in live mode; a recording or
 * clip without a registered mode plays in the built-in basic mode (start, pause, +-10 s, status card) so nothing
 * regresses before P27 lands.
 *
 * CPU rule: while the picture plays and nothing is shown, tick() returns 0 and nothing is drawn (idle = 0 frames);
 * timers only wake the loop (app_dirty_at) when something visible is due.
 */
#include "player_int.h"

#include "chatpanel.h"
#include "clock.h"
#include "events.h"
#include "gfx.h"
#include "hub.h"
#include "icons_ids.h"
#include "img.h"
#include "log.h"
#include "media.h"
#include "playerr.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "rise.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "toast.h"
#include "pl_notes.h"
#include "tr.h"
#include "volume.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PlCore pl;

/* The chat of a new item starts with its picture or 2 s after it: IRC, emotes and history (7TV
 * alone 2.3 MB in about 950 ms on the C3) no longer share the start's network and CPU. 0 = nothing waits */
static Uint32 chat_due;
void pl_zap_tokens(void);           /* pl_zap.c: the neighbours' tokens after the picture */

#define MODES 8
#define EXTS 16
static const PlayerMode *modes[MODES];
static const PlayerExt *exts[EXTS];
static int n_modes, n_exts;

extern const ScreenDef player_def;

/* ---- registry (player.h) ---- */

void player_register_mode(const PlayerMode *m)
{
    if (m && n_modes < MODES) modes[n_modes++] = m;
}

void player_register_ext(const PlayerExt *e)
{
    if (!e) return;
    if (n_exts >= EXTS) { LOGE("player", "no room for the extension %s", e->name); return; }
    int i = n_exts++;
    while (i > 0 && exts[i - 1]->order > e->order) { exts[i] = exts[i - 1]; i--; }
    exts[i] = e;
}

int pl_ext_count(void) { return n_exts; }
const PlayerExt *pl_ext(int i) { return i >= 0 && i < n_exts ? exts[i] : NULL; }

/* ---- small helpers ---- */

Argb pl_bg_a(int a) { return ARGB(a, TV.c.background); }

static void emit(int pev)
{
    Item *c = NULL;
    if (pl.has_item && (c = malloc(sizeof *c))) *c = pl.cur;
    app_emit(EV_PLAYER, pev, c, c ? free : NULL);
    for (int i = 0; i < n_exts; i++)
        if (exts[i]->event) exts[i]->event(pev, pl.has_item ? &pl.cur : NULL);
}

/* The current item learned its channel or stream info later (pl_zap.c lookups): the same item
 * once more as PEV_ITEM_CHANGED, on the bus only. statstrack takes the same id as "fill in the channel" (name and
 * category), startres remembers the login; the extensions are left out, they would take it for a new item (P32's
 * state, the highlights overlay and the live card would close). */
static void chat_for_item(void);

void pl_announce_info(void)
{
    Item *c;
    if (pl.builtin == 1 && !chat_due) chat_for_item();   /* opens it once the login is known, loads emotes and badges with the id */
    if (!pl.has_item || !(c = malloc(sizeof *c))) return;
    *c = pl.cur;
    app_emit(EV_PLAYER, PEV_ITEM_CHANGED, c, free);
}

int pl_is_live(void)
{
    return pl.has_item && pl.builtin == 1;
}

static int is_live_item(const Item *it)
{
    return it->kind == IT_STREAM || it->kind == IT_CHANNEL;
}

/* The start path found the live channel offline (usher 404, playstart.c OFFLINE_TEXT): the
 * "stream ended" card with the next channel, at once and without retries, instead of the playback error */
static int start_found_offline(void)
{
    return pl_is_live() && !strcmp(ps_error(), "Channel offline");
}

static PlStatus status_of(int st)
{
    switch (st) {
    case MEDIA_LOADING: return PS_BUFFERING;
    case MEDIA_PLAYING: return PS_PLAYING;
    case MEDIA_PAUSED: return PS_PAUSED;
    case MEDIA_ENDED: return PS_ENDED;
    case MEDIA_ERROR: return start_found_offline() ? PS_ENDED : PS_ERROR;
    default: return ps_idle() ? PS_IDLE : PS_BUFFERING;
    }
}

/* A seek target and the channel's name (pl_zap_info_draw with the info corner off) stay in the centre; every other text
 * is a note for the stack top right */
static int hud_note;
int pl_hud_is_note(void) { return hud_note; }

void pl_hud(const char *text, int ms)
{
    snprintf(pl.hud, sizeof pl.hud, "%s", text ? text : "");
    const char *name = pl.cur.name[0] ? pl.cur.name : pl.cur.login;
    hud_note = ms != PL_HUD_SEEK_MS && strcmp(pl.hud, name);
    pl.hud_until = app_now() + (Uint32)ms;
    tween_to(&pl.hud_fade, 1.0f, ANIM_FAST, EASE_COME);
    app_dirty_at(pl.hud_until);
    app_dirty();
}

/* ---- overlay state (PlayerOverlayController.kt) ---- */

static void overlay_changed(PlOverlay old)
{
    if (old == pl.ov) return;
    if (old == OV_CONTROLS) { pl.more_open = 0; pl.row_focus = 0; }
    if (old == OV_SWITCHER) pl_switcher_close();
    if (pl.ov == OV_CONTROLS) {
        pl.ok_seen = 0;
        pl.bar_shown_at = app_now();
        tween_to(&pl.bar_fade, 1.0f, ANIM_NORMAL, EASE_COME);
    } else if (old == OV_CONTROLS) {
        tween_to(&pl.bar_fade, 0.0f, ANIM_FAST, EASE_GO);
    }
    if (pl.ov == OV_SWITCHER) pl_switcher_open();
    if (pl.ov == OV_QUALITY) pl_quality_open();
    if (pl.ov == OV_STATS) { pl.n_spark = 0; pl.stats_at = 0; }
    pl.ov_at = app_now();
    app_dirty();
    pl_publish();
}

void pl_set_overlay(PlOverlay o)
{
    PlOverlay old = pl.ov;
    pl.ov = pl.ov == o ? OV_NONE : o;
    overlay_changed(old);
}

void pl_show_overlay(PlOverlay o)
{
    PlOverlay old = pl.ov;
    pl.ov = o;
    overlay_changed(old);
}

void pl_dismiss_overlay(void)
{
    PlOverlay old = pl.ov;
    pl.ov = OV_NONE;
    overlay_changed(old);
}

/* backFromOverlay: the menus return to the bar, the bar and the switcher to the picture */
static void back_from_overlay(void)
{
    PlOverlay to = pl.ov == OV_CONTROLS || pl.ov == OV_SWITCHER ? OV_NONE : OV_CONTROLS;
    PlOverlay old = pl.ov;
    pl.ov = to;
    overlay_changed(old);
}

/* ---- video area (1.1) ---- */

static void chat_area_now(Rectf *r, int *sbs)
{
    Rectf a = rectf(0, 0, 0, 0);
    int s = 0;
    if (pl_chat_interim()) {
        a = pl_chat_rect();
        s = a.w > 0;
    } else if (chat_panel_rect(&a)) {
        s = chat_panel_layout() == CHAT_SIDE_BY_SIDE;
    } else {
        a = rectf(0, 0, 0, 0);
    }
    *r = a;
    *sbs = s;
}

static void padding_targets(float *l, float *r)
{
    *l = *r = 0;
    if (!pl.chat_sbs || pl.chat_area.w <= 0) return;
    if (pl.chat_area.x + pl.chat_area.w / 2 < SCREEN_W / 2) *l = pl.chat_area.x + pl.chat_area.w;
    else *r = SCREEN_W - pl.chat_area.x;
}

Rectf pl_video_target(void)
{
    float l, r;
    padding_targets(&l, &r);
    return rectf(l, 0, SCREEN_W - l - r, SCREEN_H);
}

Rectf pl_video_area(void)
{
    float l = spring_value(&pl.pad_l), r = spring_value(&pl.pad_r);
    return rectf(l, 0, SCREEN_W - l - r, SCREEN_H);
}

Rectf player_video_rect(void)
{
    if (!pl.open) return rectf(0, 0, SCREEN_W, SCREEN_H);
    return pl_video_area();
}

void player_set_chat_area(Rectf panel, int side_by_side)
{
    pl.chat_area = panel;
    pl.chat_sbs = side_by_side && panel.w > 0;
    float l, r;
    padding_targets(&l, &r);
    /* the chat panel's own spring (400, chatpanel.c): its edge pushes the picture */
    spring_to(&pl.pad_l, l, 400);
    spring_to(&pl.pad_r, r, 400);
    app_dirty();
}

Rectf player_card_area(void)
{
    Rectf v = player_video_rect();
    if (pl.open && !pl.chat_sbs && pl.chat_area.w > 0 && pl.chat_area.x > SCREEN_W / 2)
        v.w = pl.chat_area.x - v.x;     /* the chat over the video on the right: cards keep left of it */
    return v;
}

/* ---- burn-in drift (11.3): clock, chat, info corner wander by up to 8 dp ---- */

int pl_drift(const char *tag, float *dx, float *dy)
{
    (void)tag;
    *dx = *dy = 0;
    if (!pref_bool(PREF_pref_player_burn_in)) return 0;
    const double A = dp(8), P = 360000.0;
    int64_t t = wall_ms();
    int64_t slot = t / 15000;
    double f = (double)(t % 15000) / 15000.0;
    double t0 = (double)(slot * 15000), t1 = t0 + 15000;
    double x0 = sin(2 * M_PI * t0 / P) * A, x1 = sin(2 * M_PI * t1 / P) * A;
    double y0 = sin(2 * M_PI * t0 / (P * 1.37)) * A, y1 = sin(2 * M_PI * t1 / (P * 1.37)) * A;
    *dx = (float)(x0 + (x1 - x0) * f);
    *dy = (float)(y0 + (y1 - y0) * f);
    return 1;
}

/* ---- playing ---- */

/* The chat of the item: the chat view (chatpanel.h), or the interim view of pl_chat.c while the chat view is the
 * wave-0 shim. The shim is recognised once per player: it reports no rect right after open + visible. */
static void chat_for_item(void)
{
    chat_due = 0;
    if (!pl.has_item) return;
    if (pl.interim < 0 && pl.chat_on && pl.builtin == 1 && pl.cur.login[0]) {   /* no login yet: pl_announce_info */
        Rectf r;
        chat_panel_open(&pl.cur);
        chat_panel_set_visible(1);
        pl.interim = !chat_panel_rect(&r);
        if (pl.interim) chat_panel_close();
    } else if (pl.interim < 0 && pl.chat_on && pl.builtin != 1) {
        pl.interim = 0;     /* a recording or clip opened first: its chat replay is always the chat view's */
    }
    if (pl_chat_interim()) {
        if (pl.chat_on && pl.builtin == 1) pl_chat_open(&pl.cur);
        else pl_chat_close();
    } else if (pl.interim == 0) {
        chat_panel_open(&pl.cur);
        chat_panel_set_visible(pl.chat_on);
    }
}

static void reset_item_state(void)
{
    pl.playing_since = 0;
    pl.played_ms = 0;
    pl.neighbour_done = 0;
    pl.q_loaded = 0;
    pl.nq = 0;
    pl.q_cur = -1;
    pl.q_last_picture = -1;
    pl.followed = -1;
    pl.status = PS_BUFFERING;
    pl.wait_login = 0;
    pl.forced_error = 0;
    pl_cards_clear();
}

static const PlayerMode *mode_for(const Item *it)
{
    for (int i = 0; i < n_modes; i++)
        if (modes[i]->accepts && modes[i]->accepts(it)) return modes[i];
    return NULL;
}

static void start_builtin(long start_ms)
{
    if (pl.builtin == 1) {
        ItemList l = pl.queue;
        if (!l.n) { l.v = &pl.cur; l.n = l.cap = 1; pl.qi = 0; }
        /* the neighbour is prepared after the picture started (playstart.c) */
        pl_zap_prefetch();
        ps_play_live(&l, pl.qi);
    } else {
        ps_play_vod(&pl.cur, start_ms);
    }
}

/* NAVF_ROW_FIXED of the opening that hands play() its queue (pl_enter, player_route); every other queue fetches */
static int fixed_next;

/* play() (PlayerViewModel.kt:789): the item inside the open player; queue NULL keeps the current row */
static void play(const Item *it, const ItemList *queue, int index, long start_ms, int emit_change)
{
    pl_grow_stop();
    const PlayerMode *old = pl.mode;
    const PlayerMode *m = mode_for(it);
    if (old && old != m && old->close) old->close();
    pl.mode = m;
    pl.builtin = m ? 0 : is_live_item(it) ? 1 : 2;
    if (queue) {
        pl_zap_new_row();
        pl.row_fixed = fixed_next;
        items_free(&pl.queue);
        memset(&pl.queue, 0, sizeof pl.queue);
        if (queue->n > 0) items_copy(&pl.queue, queue);
        pl.qi = index >= 0 && index < pl.queue.n ? index : 0;
    }
    if (pl.queue.n && pl.qi < pl.queue.n && strcmp(pl.queue.v[pl.qi].login, it->login)) {
        /* the item is not the queue's: find it, else play it alone */
        int at = -1;
        for (int i = 0; i < pl.queue.n; i++)
            if (!strcmp(pl.queue.v[i].login, it->login) && it->login[0]) { at = i; break; }
        if (at >= 0) pl.qi = at;
        else { pl_zap_new_row(); items_free(&pl.queue); memset(&pl.queue, 0, sizeof pl.queue); pl.qi = 0; }
    }
    pl.cur = *it;
    pl.has_item = 1;
    pl.row = it->row != ROW_NONE ? it->row : (pl.queue.n ? pl.queue.v[0].row : ROW_NONE);
    reset_item_state();
    if (m) {
        if (m->open) m->open(it, pl.queue.n ? &pl.queue : NULL, pl.qi, start_ms);
    } else if (pl.builtin == 1 && !it->login[0]) {
        pl.wait_login = 1;             /* by user id only: the lookup finds the login, then it starts */
        ps_stop();
    } else {
        pl_set_volume(100);
        start_builtin(start_ms);
    }
    /* a live start: the chat waits for the picture or 2 s (chat_due, pl_tick), the chat of the channel before stays
     * until then. Not while its send or adjust field is open: a message must not go to the channel before */
    if (pl.builtin == 1 && it->login[0] && pl.ov != OV_CHAT) {
        chat_due = app_now() + 2000;
        if (!chat_due) chat_due = 1;
    } else {
        chat_for_item();
    }
    if (emit_change) emit(PEV_ITEM_CHANGED);
    /* the start goes first: the row refetch and the info lookups wait for the picture or 2 s (a channel known by its
     * user id only needs its login now) */
    pl.deferred_at = pl.info_at = 0;
    if (pl.builtin == 1) {
        if (!it->login[0]) { pl_zap_refetch(); pl_lookup(); }
        else pl.deferred_at = app_now() + 2000;
    }
    pl_publish();
    app_dirty();
}

void pl_play_item(const Item *it, const ItemList *queue, int index)
{
    if (!it) return;
    play(it, queue, index, -1, 1);
}

void pl_restart_stream(void)
{
    if (!pl.has_item) return;
    long pos = pl.builtin == 2 ? media_position_ms() : -1;
    if (pl.mode) { if (pl.mode->open) pl.mode->open(&pl.cur, pl.queue.n ? &pl.queue : NULL, pl.qi, media_position_ms()); }
    else start_builtin(pos);
    app_dirty();
}

void pl_retry(void)
{
    if (!pl.has_item) return;
    /* The same item goes on with the quality chosen for it (playstart keeps the cap for the same key), and it is
     * followed or not as before: the reset showed "Auto" over an audio-only stream and dropped the heart until the
     * next channel */
    int q_cur = pl.q_cur, q_last = pl.q_last_picture, nq = pl.nq, q_loaded = pl.q_loaded, followed = pl.followed;
    int perr_cap = pl.perr_cap;
    reset_item_state();
    pl.perr_cap = perr_cap;
    pl.q_cur = q_cur;
    pl.q_last_picture = q_last;
    pl.nq = nq;
    pl.q_loaded = q_loaded;
    pl.followed = followed;
    if (pl.mode && pl.mode->open) pl.mode->open(&pl.cur, pl.queue.n ? &pl.queue : NULL, pl.qi, -1);
    else start_builtin(-1);
    app_dirty();
}

long pl_behind_ms(void)
{
    if (!pl_is_live()) return -1;
    return media_live_offset_ms();
}

int pl_far_behind(void)
{
    long b = pl_behind_ms();
    return pref_bool(PREF_pref_player_back_to_live) && b > 30000;
}

/* jumpToLive (SeekController.kt:69-78): seek to the live edge and play; without a known edge reload at the edge */
void pl_jump_live(void)
{
    if (!pl_is_live()) return;
    long pos = media_position_ms(), off = media_live_offset_ms();
    if (pos >= 0 && off >= 0 && media_live_seekable()) {   /* the TV bridge: reload at the edge (#475) */
        media_seek(pos + off);
        media_resume();
    } else if (pl.builtin == 1 && !pl.mode && ps_reload_live()) {
        /* its bridge still runs: loaded again at the edge, without a new token and bridge (about 1.9 s before on the
         * C3); a prepared neighbour is prepared again 3 s after the picture */
        pl.status = PS_BUFFERING;
    } else {
        pl_retry();
    }
    app_dirty();
}

/* Pause on live only where it can go on from the paused point: the live rewind (P34) offers it
 * once the stream's recording is found; a live playlist holds some 30 s, so after a longer pause the pipeline alone
 * would jump to live or fail. Recordings and clips (P27's mode, the basic mode) pause as before. */
static const PlayerExt *live_pause_ext(void)
{
    for (int i = 0; i < n_exts; i++)
        if (exts[i]->pause_offered) return exts[i];
    return NULL;
}

int pl_pause_offered(void)
{
    if (!pl.has_item) return 0;
    if (!pl_is_live()) return 1;
    const PlayerExt *e = live_pause_ext();
    return e && e->pause_offered();
}

/* K_PAUSE, K_STOP, the hub's "pause", the pause half of Play/Pause */
void pl_pause(void)
{
    int st = media_state();
    if (st != MEDIA_PLAYING && st != MEDIA_LOADING) return;
    if (pl_is_live()) {
        if (!pl_pause_offered()) {
            toast_hint(tr(S_player_pause_no_recording), 2000);
            app_dirty();
            return;
        }
        media_pause();
        ps_note_pause();
        const PlayerExt *e = live_pause_ext();
        if (e && e->paused) e->paused();
    } else {
        media_pause();
    }
    app_dirty();
}

/* K_PLAY, the hub's "play", the play half of Play/Pause: a live stream goes on at the paused point; without it (the
 * recording did not take the resume) after a long pause at the live edge */
void pl_resume(void)
{
    if (media_state() != MEDIA_PAUSED) return;
    const PlayerExt *e = pl_is_live() ? live_pause_ext() : NULL;
    if (!(e && e->resume && e->resume()) && !(pl_is_live() && ps_resume_live())) media_resume();
    app_dirty();
}

void pl_toggle_pause(void)
{
    if (media_state() == MEDIA_PAUSED) pl_resume();
    else pl_pause();
}

void pl_toggle_chat(void)
{
    pl.chat_on = !pl.chat_on;
    if (pl.interim < 0) chat_for_item();
    else if (pl_chat_interim()) {
        if (pl.chat_on && pl.builtin == 1) pl_chat_open(&pl.cur);
        else pl_chat_close();
    } else {
        chat_panel_set_visible(pl.chat_on);
    }
    pl_publish();
    app_dirty();
}

void pl_toggle_chat_layout(void)
{
    /* "Chat layout": side by side <-> over the video; the layout is the chat view's setting (P28) */
    const char *cur = pref_str(PREF_pref_chat_layout);
    int sbs = !strcmp(cur, "side_by_side") || !cur[0];
    pref_set_str(PREF_pref_chat_layout, sbs ? "overlay" : "side_by_side");
    app_dirty();
}

void pl_leave(void)
{
    if (pl.leaving) return;
    /* quietForExit: the VOD position is saved by its mode's close(); volume 0 and paused at once */
    pl.leaving = 1;
    pl.leave_frames = 0;
    pl_multi_stop();
    vol_main(0);
    media_pause();
    app_dirty();
}

static void bg_pause(int loading_too);

/* red in the mini player over a page: what the page would have done without it, the stream pauses below */
void pl_cover_mini_off(void)
{
    if (!pl.cover_mini) return;
    pl.cover_mini = 0;
    mini_cover_end();
    pl_multi_cover(1);
    bg_pause(0);
    media_set_window(rectf(0, 0, SCREEN_W, SCREEN_H));
    pl.placed_w = -1;
}

/* Back, then OK on "go on in the mini player?": like pl_leave, but without silencing and pausing
 * what plays; pl_leave_scr hands it to the mini player instead of stopping it */
void pl_leave_to_mini(void)
{
    if (pl.leaving) return;
    pl.leaving = 1;
    pl.leave_frames = 0;
    pl.to_mini = 1;
    pl.mini_ask_at = 0;
    pl_multi_stop();
    app_dirty();
}

/* ---- the screen ---- */

static struct {
    Item item;
    ItemList queue;
    int index, flags;
    long start_ms;
    int have;
} open_arg;

static void stash_arg(const NavArg *a)
{
    items_free(&open_arg.queue);
    memset(&open_arg, 0, sizeof open_arg);
    open_arg.index = 0;
    open_arg.start_ms = -1;
    if (!a) return;
    if (a->queue && a->queue->n) {
        items_copy(&open_arg.queue, a->queue);
        open_arg.index = a->index >= 0 && a->index < open_arg.queue.n ? a->index : 0;
        open_arg.item = a->item ? *a->item : open_arg.queue.v[open_arg.index];
        open_arg.have = 1;
    } else if (a->item) {
        open_arg.item = *a->item;
        open_arg.have = 1;
    }
    if (open_arg.have && a->row != ROW_NONE && open_arg.item.row == ROW_NONE) open_arg.item.row = a->row;
    open_arg.flags = a->flags;
    open_arg.start_ms = a->start_ms;
}

/* opened from the hero's Multiview button: the partner beside the stream that just started */
static void start_partner(void)
{
    if ((open_arg.flags & NAVF_MULTIVIEW) && open_arg.queue.n > 1) pl_multi_start(&open_arg.queue.v[1]);
}

static void pl_enter(Screen *s, const void *arg)
{
    (void)arg;
    items_free(&pl.queue);
    memset(&pl, 0, sizeof pl);
    pl.scr = s;
    pl.gen = s->gen;
    pl.open = 1;
    pl.flags = open_arg.flags;
    pl.last_key = app_now();
    pl.interim = -1;
    pl.chat_on = pref_bool(PREF_pref_join_chat);
    pl.rest_slot = -1;
    pl.q_cur = pl.q_last_picture = -1;
    pl.followed = -1;
    tween_set(&pl.bar_fade, 0);
    tween_set(&pl.hud_fade, 0);
    spring_snap(&pl.pad_l, 0);
    spring_snap(&pl.pad_r, 0);
    pl.placed_x = 0;
    pl.placed_w = -1;                    /* the first tick places the picture */
    pl.glide_us = 0;
    keys_allow_repeat(K_LEFT, 1);
    keys_allow_repeat(K_RIGHT, 1);
    fixed_next = (open_arg.flags & NAVF_ROW_FIXED) != 0;
    if (open_arg.have) play(&open_arg.item, open_arg.queue.n ? &open_arg.queue : NULL, open_arg.index,
                            open_arg.start_ms, 0);
    fixed_next = 0;
    start_partner();
    pl_grow_start();
    /* the bar shows once per opening, not per play() (PlayerScreen.kt:137-139) */
    pl_show_overlay(OV_CONTROLS);
    pl.bar_idx = 0;
    emit(PEV_OPENED);
    LOGI("player", "open %s", pl.cur.login[0] ? pl.cur.login : pl.cur.id);
}

static void pl_leave_scr(Screen *s)
{
    (void)s;
    if (pl.mode && pl.mode->close) pl.mode->close();
    Item mini_item = pl.cur;
    Rectf mini_from = pl_video_area();   /* the picture stays there and glides into the window (#560) */
    int to_mini = pl.to_mini && pl.has_item && ps_to_mini(mini_from);
    pl.to_mini = 0;
    pl.mini_ask_at = 0;
    if (!to_mini) ps_stop();
    vol_main(100);
    chat_due = 0;
    if (pl_chat_interim()) pl_chat_close();
    else if (pl.interim == 0) chat_panel_close();
    emit(PEV_CLOSED);
    pl.open = 0;
    pl.mode = NULL;
    pl.has_item = 0;
    items_free(&pl.queue);
    hub_clear();
    if (to_mini) { mini_begin(&mini_item); mini_glide_from(mini_from); }
}

/* pauseForBackground (PlayerViewModel.kt:1166): pause what plays and note since when. One flag for both causes (the app
 * hidden, a page on top), so a page opened and then the app hidden (or the other way round) still resumes once. */
static void bg_pause(int loading_too)
{
    if (pl.bg_paused) return;
    int st = media_state();
    if (st == MEDIA_PLAYING || (loading_too && st == MEDIA_LOADING)) {
        media_pause();
        pl.bg_paused = 1;
        pl.bg_since = app_now();
    }
}

/* resumeFromBackground (PlayerViewModel.kt:1180): only once the player is seen again (app visible, no page on top);
 * a live stream reloads after >= 30 s away (stale playlist/token) and otherwise jumps to the live edge */
static void bg_resume(void)
{
    if (!pl.bg_paused || pl.hidden || pl.covered) return;
    Uint32 away = app_now() - pl.bg_since;
    pl.bg_paused = 0;
    pl.bg_since = 0;
    if (pl.builtin == 1 && away >= 30000) pl_retry();
    else if (pl.builtin == 1) pl_jump_live();
    else media_resume();
}

static void pl_pause_scr(Screen *s)
{
    (void)s;
    /* channel page / search / statistics on top (an opaque screen; Android: an activity over the player, onStop): the
     * player pauses in the background and draws nothing. The follow QR page is an overlay (Android: a translucent
     * activity) and the player keeps playing under it. A built-in start that has no picture yet (loading, or waiting
     * for its next retry) is stopped and made again when the page closes: retrying below a page only woke the loop and
     * drew frames nobody sees (P21 hero.td "until idle" on 2026-12-07). */
    pl.covered = 1;
    pl_grow_stop();
    chat_panel_field_blur();
    int want_mini = pl.channel_mini_want;
    pl.channel_mini_want = 0;
    int st = media_state();
    /* the Channel button on a live stream (the author 2026-12-15): it goes on in the mini player
     * over the channel page and the pages opened from it, until something else plays or Back comes back here */
    if (want_mini && pl.has_item && pl.builtin == 1 && !pl.mode && pl_is_live() && !player_multiview() &&
        !pl.bg_paused && (st == MEDIA_PLAYING || st == MEDIA_LOADING)) {
        pl.cover_mini = 1;
        mini_cover_begin(&pl.cur);
        return;
    }
    pl_multi_cover(1);
    bg_pause(pl.mode != NULL);
    if (pl.bg_paused) {
        /* paused (now or already, by the app going to the background) */
    } else if (!pl.mode && pl.has_item && !pl.leaving && !pl.wait_login && !pl.forced_error &&
               (st == MEDIA_LOADING || st == MEDIA_IDLE)) {
        /* MEDIA_IDLE with an item: the start runs or waits for its next retry (a final error is MEDIA_ERROR) */
        ps_stop();
        pl.restart_on_resume = 1;
    }
}

/* A start stopped below a page or in the background (restart_on_resume) is made again once the player is seen */
static void restart_if_stopped(void)
{
    if (!pl.restart_on_resume || pl.hidden || pl.covered) return;
    pl.restart_on_resume = 0;
    pl.q_cur = pl.q_last_picture = -1;   /* ps_stop set the quality back to the setting */
    if (pl.builtin == 1) pl_retry();
    else pl_restart_stream();
}

static void pl_resume_scr(Screen *s)
{
    (void)s;
    pl.covered = 0;
    if (pl.cover_mini) {
        pl.cover_mini = 0;
        mini_cover_end();
        pl.placed_w = -1;                /* the next tick puts the picture back into the video area */
        app_dirty();
        return;
    }
    pl_multi_cover(0);
    keys_allow_repeat(K_LEFT, 1);
    keys_allow_repeat(K_RIGHT, 1);
    bg_resume();
    restart_if_stopped();
    /* the end-of-stream countdown starts again at 15 when the player is seen again */
    if (pl.sugg_state == 2) pl.sugg_at = app_now();
    app_dirty();
}

static int overlay_back_or_none(const KeyEv *k)
{
    (void)k;
    if (pl.ov != OV_NONE) { back_from_overlay(); return 1; }
    return 0;
}

/* Back in the picture (2.6): double tap, raid, suggestion, leave */
static void back_key(const KeyEv *k)
{
    if (overlay_back_or_none(k)) return;
    if (pl_multi_on() && !pl.raid_until && pl.sugg_state != 2) { pl_multi_stop(); return; }
    if (pref_bool(PREF_pref_stream_double_tap_back)) {
        Uint32 now = app_now();
        if (!pl.last_back || now - pl.last_back > 2000) {
            pl.last_back = now;
            toast_hint(tr(S_player_press_back_again), 2000);
            return;
        }
    }
    if (pl.raid_until) { pl.raid_until = 0; app_dirty(); return; }
    if (pl.sugg_state == 2) { pl_suggest_cancel(); return; }
    /* the second Back: its hint would otherwise stay on the page the player returns to for the rest of its 2 s */
    if (pl.last_back) { pl.last_back = 0; toast_clear(); }
    pl_leave();
}

static void seek_step(int dir)
{
    long pos = media_position_ms();
    if (pos < 0) return;
    media_seek(pos + dir * 10000L);
    pl_hud(dir > 0 ? "+10 s" : "-10 s", PL_HUD_SEEK_MS);
}

static void ok_in_picture(void)
{
    /* the raid card's and the status card's focused button: Join, the suggestion or the cause's action by default. A
     * raid card that only just came up leaves the press to what was there before */
    if (pl.raid_until && pl.raid_target_id[0] && pl_raid_ready()) { pl_raid_ok(); return; }
    if (pl.sugg_state == 2 || pl_status_card_shown()) { pl_card_ok(); return; }
    if (pl.q_cur >= 0 && pl.q_cur < pl.nq && pl.q[pl.q_cur].height == -1) { pl_toggle_audio_only(); return; }
    pl_bar_open(1, 0);
}

static int keys_everywhere(const KeyEv *k)
{
    if (k->act != KA_DOWN) return 0;
    switch (k->code) {
    case K_INFO: pl_set_overlay(OV_STATS); return 1;
    case K_CAPTIONS: case K_BLUE: pl_toggle_chat(); return 1;   /* blue: */
    case K_PLAYPAUSE: pl_toggle_pause(); return 1;
    case K_PLAY: pl_resume(); return 1;
    case K_PAUSE: pl_pause(); return 1;
    case K_STOP: pl_pause(); return 1;   /* onStop = pause */
    case K_FF: if (pl.builtin == 1) pl_jump_live(); else if (pl.builtin == 2) seek_step(1); return 1;
    case K_RW: if (pl.builtin == 2) seek_step(-1); return 1;
    default: return 0;
    }
}

/* The PC keyboard's letters over the player, as in other video players: F full screen, K pause,
 * M mute, C the chat; F11, Space, 0 and F5 do the same as before. Not while a text field has the focus (the chat field
 * takes its keys first) nor with Ctrl, Alt or the Windows key. On the pages M stays Menu. K and C turn k into the key
 * they stand for; 1 = used up. */
static int pc_letter(KeyEv *k)
{
    if (keys_profile() != KP_KEYBOARD || keys_text_focus()) return 0;
    if (k->code == K_MENU && k->sym == SDLK_m) {     /* keys.c maps M to Menu */
        if (k->act == KA_DOWN) { vol_toggle_mute(); pl_volume_sign(); }
        return 1;
    }
    if (k->code != K_CHAR || (SDL_GetModState() & (KMOD_CTRL | KMOD_ALT | KMOD_GUI))) return 0;
    switch (k->ch) {
    case 'k': k->code = K_PLAYPAUSE; return k->act == KA_REPEAT;
    case 'c': k->code = K_BLUE; return k->act == KA_REPEAT;
    case 'f':
        if (k->act == KA_DOWN) {
#ifdef SHRUG_WINDOWS
            SDL_Window *w = SDL_GetKeyboardFocus();
            if (w) winapp_toggle_fullscreen(w);
#elif defined(SHRUG_DESKTOP)
            static int n;
            td_metric("fullscreen_key", ++n);        /* the test build has no full screen */
#endif
        }
        return 1;
    default: return 0;
    }
}

static int pl_key(Screen *s, const KeyEv *k)
{
    (void)s;
    pl.last_key = app_now();
    if (pl.leaving) return 1;
    if (pl.rest) {
        /* the key that ends the rest screen does nothing else */
        if (k->act == KA_DOWN) { pl.rest = 0; pl.rest_wall = wall_ms(); app_dirty(); }
        return 1;
    }
    if (pl.status == PS_PAUSED) pl.rest_wall = wall_ms();   /* every key restarts the rest timer */
    /* the Windows app's chat field while it has the focus: every key is its */
    if (chat_panel_field_key(k)) { app_dirty(); return 1; }
    KeyEv letter = *k;
    if (pc_letter(&letter)) return 1;
    k = &letter;
    /* repeat filter (2.1): no repeated zapping */
    if (k->act == KA_REPEAT && (k->code == K_LEFT || k->code == K_RIGHT) && pl.builtin == 1 && pl.ov == OV_NONE)
        return 1;
    for (int i = 0; i < n_exts; i++)
        if (exts[i]->key && exts[i]->key(k)) { app_dirty(); return 1; }
    if (pl.ov == OV_CHAT) {
        if (chat_panel_key(k)) { app_dirty(); return 1; }
        if (k->code == K_BACK && k->act == KA_DOWN) { back_from_overlay(); return 1; }
        return 1;
    }
    if (pl.mode && pl.mode->key && pl.mode->key(k)) { app_dirty(); return 1; }
    /* OK in the bar may open the chat's send or adjust field: it must belong to this channel, not the one before */
    if (chat_due && pl.ov == OV_CONTROLS && k->code == K_OK && k->act == KA_DOWN) chat_for_item();
    int used = 0;
    switch (pl.ov) {
    case OV_CONTROLS: used = pl_bar_key(k); break;
    case OV_SWITCHER: used = pl_switcher_key(k); break;
    case OV_QUALITY: used = pl_quality_key(k); break;
    default: break;
    }
    if (used) { app_dirty(); return 1; }
    if (keys_everywhere(k)) return 1;
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) back_key(k); return 1; }
    if (pl.ov == OV_NONE || pl.ov == OV_CONTROLS) {
        if (k->act == KA_DOWN && k->code == K_MENU) { pl_bar_open(0, 1); return 1; }
        if (k->act == KA_DOWN && k->code == K_YELLOW) { pl_toggle_audio_only(); return 1; }
    }
    if (pl.ov != OV_NONE) return 1;
    if (pl_cards_key(k)) return 1;   /* Left/Right between the card's buttons */
    switch (k->code) {
    case K_OK: case K_ENTER: if (k->act == KA_DOWN) ok_in_picture(); break;
    case K_UP: if (k->act == KA_DOWN) pl_set_overlay(OV_SWITCHER); break;
    case K_DOWN: if (k->act == KA_DOWN) pl_bar_open(1, 0); break;
    case K_LEFT: if (pl.builtin == 1) pl_zap(-1); else if (pl.builtin == 2) seek_step(-1); break;
    case K_RIGHT: if (pl.builtin == 1) pl_zap(1); else if (pl.builtin == 2) seek_step(1); break;
    case K_CH_UP: case K_NEXT: if (k->act == KA_DOWN && pl.builtin == 1) pl_zap(1); break;
    case K_CH_DOWN: case K_PREV: if (k->act == KA_DOWN && pl.builtin == 1) pl_zap(-1); break;
    /* T over the bare picture focuses the Windows app's chat field (Enter is OK: the bar) */
    case K_CHAR: if (k->act == KA_DOWN && (k->ch == 't' || k->ch == 'T')) chat_panel_field_focus(k->ch); break;
    default: break;
    }
    app_dirty();
    return 1;
}

/* text of the PC keyboard and the phone: the chat field or the send pill */
static void pl_text(Screen *s, const char *utf8)
{
    (void)s;
    chat_panel_text(utf8);
}

static void close_now(void *ud)
{
    unsigned gen = (unsigned)(uintptr_t)ud;
    if (!nav_alive(gen)) return;
    int deeplink = pl.flags & NAVF_FROM_DEEPLINK;
    Screen *t = nav_top();
    if (t && t->gen == gen) nav_pop();
    else if (pl.scr) nav_close(pl.scr);
    /* opened by a link: Back goes to home (leaveToApp, login_misc-22) */
    if (deeplink) nav_go(NAV_HOME, NULL);
}

static void status_changed(PlStatus old)
{
    if (old == pl.status) return;
    if (pl.status == PS_PLAYING) {
        if (!pl.playing_since) pl.playing_since = app_now();
        emit(PEV_PLAYING);
    } else if (pl.status == PS_PAUSED) {
        pl.rest_wall = wall_ms();
        emit(PEV_PAUSED);
    }
    if (pl.status == PS_PLAYING && pl.builtin == 1) pl_zap_tokens();
    /* it plays (again, after a retry): the next channel offered for the failure is no longer due */
    if (pl.status == PS_PLAYING && pl.sugg_state == 2) pl.sugg_state = 0;
    if (pl.status == PS_ERROR || pl.status == PS_ENDED) pl_cause_update();
    /* a cause that a lower quality or the network decides offers no other channel */
    if ((pl.status == PS_ENDED || (pl.status == PS_ERROR && perr_suggest_next((PerrCause)pl.perr))) &&
        pl.builtin == 1)
        pl_suggest_next();
    /* a channel that was offline from the start did not end a stream the hub saw */
    if (pl.status == PS_ENDED && pl.builtin == 1 && !start_found_offline()) hub_event("stream_ended", NULL);
    pl_publish();
    if (!pl.covered) app_dirty();
}

static int pl_tick(Screen *s, Uint32 now)
{
    (void)s;
    int redraw = 0;
    if (pl.leaving) {
        /* the leaving note for two frames, then close (PlayerScreen.kt:192-206) */
        if (++pl.leave_frames >= 2) {
            pl.leaving = 2;
            app_post(close_now, (void *)(uintptr_t)pl.gen);
        }
        return 1;
    }
    Uint32 dt = pl.last_tick ? now - pl.last_tick : 0;
    pl.last_tick = now;
    if (!pl.mode) {
        int st = media_state();
        PlStatus ns = status_of(st);
        /* an ERROR is kept while the player only goes idle (PlaybackStatus.kt:17-23) */
        if (pl.status == PS_ERROR && ns == PS_IDLE) ns = PS_ERROR;
        if (pl.forced_error) ns = PS_ERROR;
        else if (pl.wait_login) ns = PS_BUFFERING;
        if (st != pl.media_st || ns != pl.status) {
            PlStatus old = pl.status;
            pl.media_st = st;
            pl.status = ns;
            status_changed(old);
            redraw = 1;
        }
    } else if (pl.mode->tick && pl.mode->tick(now)) {
        redraw = 1;
    }
    if (pl.deferred_at && (pl.status == PS_PLAYING || pl.status == PS_ERROR || (Sint32)(now - pl.deferred_at) >= 0)) {
        pl.deferred_at = 0;
        pl_zap_refetch();
        pl_lookup();
    } else if (pl.deferred_at && !pl.covered) {
        app_dirty_at(pl.deferred_at);
    }
    if (pl.info_at && (pl.status == PS_PLAYING || pl.status == PS_ERROR || (Sint32)(now - pl.info_at) >= 0)) {
        pl.info_at = 0;
        pl_info_lookup();
    } else if (pl.info_at && !pl.covered) {
        app_dirty_at(pl.info_at);
    }
    if (chat_due) {
        int shown = pl.status == PS_PLAYING || pl.status == PS_ERROR || pl.status == PS_ENDED;
        if (shown || (Sint32)(now - chat_due) >= 0) {
            chat_for_item();
            redraw = 1;
        } else if (!pl.covered) {
            app_dirty_at(chat_due);
        }
    }
    if (pl.status == PS_PLAYING) {
        pl.played_ms += dt;
        if (pl.played_ms >= 60000) { pl.played_ms -= 60000; emit(PEV_CHECKPOINT); }
        if (pl.playing_since && now - pl.playing_since >= 3000 && !pl.neighbour_done) {
            pl.neighbour_done = 1;
            if (pl.builtin == 1) pl_quality_fetch();
        }
    }
    /* covered by an opaque page: the state above stays up to date (events, checkpoints); the overlays' timers, the chat
     * snapshot and the rest screen wait until the player is seen again, so nothing wakes the loop or draws (CPU rule) */
    if (pl.covered) return 0;
    /* the bar hides after pref_player_controls_timeout s without a key (only CONTROLS auto-hides) */
    if (pl.ov == OV_CONTROLS) {
        long secs = pref_int(PREF_pref_player_controls_timeout);
        if (secs < 3) secs = 3;
        if (secs > 120) secs = 120;
        Uint32 at = pl.last_key + (Uint32)(secs * 1000);
        if ((Sint32)(now - at) >= 0) { pl_dismiss_overlay(); redraw = 1; }
        else app_dirty_at(at);
    }
    if (pl.hud_until) {
        if ((Sint32)(now - pl.hud_until) >= 0) {
            pl.hud_until = 0;
            tween_to(&pl.hud_fade, 0.0f, ANIM_FAST, EASE_GO);
            redraw = 1;
        }
    }
    if (pl.zap_info_until && ((Sint32)(now - pl.zap_info_until) >= 0 || pl.ov != OV_NONE)) {
        pl.zap_info_until = 0;
        tween_to(&pl.zap_fade, 0.0f, ANIM_FAST, EASE_GO);
        redraw = 1;
    }
    if (!tween_done(&pl.hud_fade) || !tween_done(&pl.bar_fade) || !tween_done(&pl.zap_fade)) redraw = 1;
    if (!spring_done(&pl.pad_l) || !spring_done(&pl.pad_r)) redraw = 1;
    /* chat area -> video padding */
    Rectf ca;
    int sbs;
    chat_area_now(&ca, &sbs);
    if (ca.x != pl.chat_area.x || ca.w != pl.chat_area.w || sbs != pl.chat_sbs) {
        player_set_chat_area(ca, sbs);
        redraw = 1;
    }
    /* the picture glides with the padding spring (it jumped to the target while the chat slid) */
    if (!pl_chat_interim()) {
        Rectf va = pl_video_area();
        float dx = va.x - pl.placed_x, dw = va.w - pl.placed_w, dh = va.h - pl.placed_h;
        /* the height too: the Windows app's window may change it alone */
        if (dx > 0.5f || dx < -0.5f || dw > 0.5f || dw < -0.5f || dh > 0.5f || dh < -0.5f) {
            Uint64 t0 = SDL_GetPerformanceCounter();
            pl_multi_place(va.x, va.w);
            Uint32 us = (Uint32)((SDL_GetPerformanceCounter() - t0) * 1000000 / SDL_GetPerformanceFrequency());
            if (us > pl.glide_us) pl.glide_us = us;
            pl.placed_x = va.x;
            pl.placed_w = va.w;
            pl.placed_h = va.h;
            if (spring_done(&pl.pad_l) && spring_done(&pl.pad_r)) {
                fprintf(stderr, "player: picture glide done, longest window call %u us\n", pl.glide_us);
                pl.glide_us = 0;
            }
        }
    }
    if (pl_chat_interim()) { if (pl_chat_tick(now)) redraw = 1; }
    else if (chat_panel_tick(now)) redraw = 1;
    for (int i = 0; i < n_exts; i++)
        if (exts[i]->tick && exts[i]->tick(now)) redraw = 1;
    if (pl_bar_tick(now)) redraw = 1;
    if (pl_switcher_tick(now)) redraw = 1;
    if (pl.ov == OV_STATS && pl_stats_tick(now)) redraw = 1;
    if (pl_cards_tick(now)) redraw = 1;
    /* rest screen after pref_player_rest_after minutes of a real pause without a key (11.1); counted on the wall
     * clock, so a test can move it (testdrive "clock") */
    long mins = pref_int(PREF_pref_player_rest_after);
    if (!pl.rest && mins > 0 && pl.status == PS_PAUSED && !pl.bg_paused && pl.rest_wall > 0) {
        int64_t left = pl.rest_wall + (int64_t)mins * 60000 - wall_ms();
        if (left <= 0) {
            pl.rest = 1;
            pl.rest_slot = -1;
            pl_dismiss_overlay();
            redraw = 1;
        } else {
            app_dirty_at(now + (Uint32)(left > 60000 ? 60000 : left));
        }
    }
    if (pl.rest && pl.status != PS_PAUSED) { pl.rest = 0; redraw = 1; }
    if (redraw) pl_publish();
    return redraw;
}

static int placeholder_drawn;   /* this frame: the still picture stood in for the video (log) */

static void video_placeholder(Rectf va)
{
#if defined(SHRUG_DESKTOP) && !defined(SHRUG_WINDOWS)
    /* PC test build: no picture plane; the stream's preview stands in for the picture (shots compare with the
     * reference). Never in the Windows app: there the video lies under the page and this still picture covered it,
     * so the sound ran under a "frozen" picture whenever the item had a thumbnail. Fitted
     * 16:9 like the video (letterboxed), decoded at the size it is drawn so the software renderer copies it unscaled */
    if (pl.has_item && (pl.status == PS_PLAYING || pl.status == PS_PAUSED) && pl.cur.thumb[0]) {
        float l, r;
        padding_targets(&l, &r);
        int w = (int)(SCREEN_W - l - r), h = w * 9 / 16;
        if (h > SCREEN_H) { h = SCREEN_H; w = h * 16 / 9; }
        char url[400];
        item_pic_url(pl.cur.thumb, 960, 540, url, sizeof url);
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = w;
        rq.h = h;
        rq.group = pl.gen;
        rq.visible = 1;
        img_draw(url, &rq, rectf(va.x + (va.w - w) / 2, va.y + (va.h - h) / 2, (float)w, (float)h), 0xFF000000, 1.0f);
        placeholder_drawn = 1;
    }
#else
    (void)va;
#endif
}

/* What lies over the video area, logged when it changes (area draw, debug): the still picture of
 * the PC build covered the Windows video unnoticed, this line would have named it */
static void log_layers(Rectf va, int audio_only)
{
    static const char *const OV[] = { "none", "controls", "switcher", "quality", "stats", "chat" };
    static const char *const ST[] = { "idle", "buffering", "playing", "paused", "ended", "error" };
    static char last[300];
    char line[300];
    /* the video area is named but not compared: it moves every frame while the chat panel slides in */
    snprintf(line, sizeof line, "player draws over the video: mode %s, status %s, overlay %s%s%s%s%s%s%s",
             pl.mode && pl.mode->name ? pl.mode->name : "-", pl.status >= 0 && pl.status <= PS_ERROR ? ST[pl.status] : "?",
             pl.ov >= 0 && pl.ov <= OV_CHAT ? OV[pl.ov] : "?", pl_multi_on() ? ", multiview" : "",
             placeholder_drawn ? ", STILL PICTURE (covers the video)" : "",
             pl_grow_state() ? ", card picture (covers the video)" : "", audio_only ? ", audio-only card" : "",
             pl_chat_interim() ? ", interim chat" : "", pl.rest ? ", rest screen" : "");
    if (!strcmp(line, last)) return;
    snprintf(last, sizeof last, "%s", line);
    log_area(LA_DRAW, LOG_DEBUG, "%s; video area %.0f,%.0f %.0fx%.0f", line, va.x, va.y, va.w, va.h);
}

static void pl_draw(Screen *s)
{
    (void)s;
    if (pl.leaving) { pl_leaving_draw(); return; }
    Rectf va = pl_video_area();
    /* the player box is black; the video plane shows through the punched area only where the picture is */
    if (va.x > 0) gfx_fill(rectf(0, 0, va.x, SCREEN_H), 0xFF000000);
    if (va.x + va.w < SCREEN_W) gfx_fill(rectf(va.x + va.w, 0, SCREEN_W - va.x - va.w, SCREEN_H), 0xFF000000);
    placeholder_drawn = 0;
    if (pl_multi_on()) pl_multi_draw(va);
    else video_placeholder(va);
    pl_grow_draw(va);
    int audio_only = !pl_multi_on() && pl.q_cur >= 0 && pl.q_cur < pl.nq && pl.q[pl.q_cur].height == -1;
    if (audio_only) pl_audio_only_draw(va);
    if (LOG_ON(LA_DRAW, LOG_DEBUG)) log_layers(va, audio_only);
    pl_cards_draw(va);               /* the status card's dimming: under the chat */
    pl_cards_stack_open();           /* before the extensions: the live card is a note of the stack */
    if (pl_chat_interim()) pl_chat_draw();
    else chat_panel_draw();
    for (int i = 0; i < n_exts; i++)
        if (exts[i]->draw) exts[i]->draw();
    /* Cards, notes and the mode's own (the recording's status card, the resume note) come after the control bar: its
     * gradient greyed their white texts. Under the channel switcher while it is open, and under
     * the "More" menu (the error card covered its entries). */
    int under = pl.ov == OV_SWITCHER || (pl.ov == OV_CONTROLS && pl.more_open);
    /* The chat's own dialogs (Adjust chat, the send line with its keyboard) are drawn inside chat_panel_draw: the
     * status card and the notes would lie over them, so they wait until the dialog closes (the card's dimming stays) */
    int chat_dialog = pl.ov == OV_CHAT;
    if (under) {
        if (pl.mode && pl.mode->draw) pl.mode->draw();
        pl_cards_draw_top(va);
    }
    pl_switcher_draw();
    pl_zap_info_draw();
    pl_bar_draw();
    if (!under && !chat_dialog) {
        if (pl.mode && pl.mode->draw) pl.mode->draw();
        pl_cards_draw_top(va);
    }
    if (pl.ov == OV_QUALITY) pl_quality_draw();
    if (pl.ov == OV_STATS) {
        rise_begin(pl.ov_at);
        pl_stats_draw();
        rise_end();
    }
    if (pl.rest) pl_rest_draw();
}

static void pl_event(Screen *s, int ev, int a, void *data)
{
    (void)s;
    (void)data;
    /* a chat line redraws only for the interim view; the chat panel commits its lines itself, at most every 250 ms
     * (chat-14, cr_P28.md 2: 48 -> 8 frames in 2 s at 20 lines a second) */
    if ((ev == EV_MEDIA || ev == EV_IMAGE || (ev == EV_CHAT && pl_chat_interim())) && !pl.covered) app_dirty();
    if (ev == EV_FOREGROUND && pl.has_item) {
        if (!a) {
            pl.hidden = 1;
            pl_grow_stop();
            /* A live stream of the TV bridge stops in the background instead of pausing: paused, the bridge kept
             * fetching segments, and once the TV took the decoder away ("VDEC resource is released by policy action")
             * the retries and the end card's countdown went on loading channels for 40 min. Back
             * in front it starts again at the live edge, as bg_resume did after 30 s away anyway. */
            if (pl.builtin == 1 && !pl.mode && pl_is_live() && !pl.leaving && !pl.wait_login && !pl.forced_error) {
                ps_stop();
                pl.restart_on_resume = 1;
            } else {
                bg_pause(1);
            }
        } else {
            pl.hidden = 0;
            bg_resume();
            restart_if_stopped();
        }
    }
    if (ev == EV_PREFS && data && !strcmp((const char *)data, "pref_player_bar_labels")) app_dirty();
}

const ScreenDef player_def = {
    "player", 1, SCR_OPAQUE | SCR_VIDEO | SCR_TICK_BELOW, TRANS_NONE, TRANS_NONE,
    pl_enter, pl_leave_scr, pl_pause_scr, pl_resume_scr, pl_key, pl_text, pl_tick, pl_draw, pl_event, NULL
};
REGISTER_SCREEN(player_def);

REGISTER_ROUTE(NAV_PLAYER, player_route, 10);
void player_route(const struct NavArg *nav_arg_)
{
    stash_arg(nav_arg_);
    if (pl.open && pl.scr && nav_alive(pl.gen)) {
        /* the player is open (maybe under the channel page): back to it, then play the new item */
        while (nav_top() && nav_top() != pl.scr) nav_pop();
        fixed_next = (open_arg.flags & NAVF_ROW_FIXED) != 0;
        if (open_arg.have) play(&open_arg.item, open_arg.queue.n ? &open_arg.queue : NULL, open_arg.index,
                                open_arg.start_ms, 1);
        fixed_next = 0;
        start_partner();
        pl_grow_start();
        return;
    }
    nav_push(&player_def, NULL);
}

/* ---- player.h ---- */

void player_switch(const Item *it, const ItemList *queue, int index, long start_ms)
{
    if (!it) return;
    if (!pl.open) {
        NavArg a;
        memset(&a, 0, sizeof a);
        a.item = it;
        a.queue = queue;
        a.index = index;
        a.start_ms = start_ms;
        nav_go(NAV_PLAYER, &a);
        return;
    }
    play(it, queue, index, start_ms, 1);
}

void player_item_changed(const Item *it)
{
    if (!it || !pl.open) return;
    pl.cur = *it;
    pl.has_item = 1;
    if (!chat_due) chat_for_item();     /* a chat still waiting for the picture takes the new item then */
    emit(PEV_ITEM_CHANGED);
    pl_publish();
    app_dirty();
}

void player_close(void)
{
    if (pl.open) pl_leave();
}

int player_bar_open(void) { return pl.open && pl.ov == OV_CONTROLS; }

void player_bar_show(int on)
{
    if (!pl.open) return;
    if (on) pl_show_overlay(OV_CONTROLS);
    else if (pl.ov == OV_CONTROLS) pl_dismiss_overlay();
}

int player_is_open(void) { return pl.open; }

int player_current(Item *out)
{
    if (!pl.open || !pl.has_item) return 0;
    if (out) *out = pl.cur;
    return 1;
}

int player_overlay_open(void) { return pl.open && pl.ov != OV_NONE; }

/* ---- hub (P16): snapshot and command sinks ---- */

void pl_publish(void)
{
    if (!pl.open) return;
    HubState h;
    hub_idle(&h);
    h.player_open = 1;
    if (pl.has_item) {
        int vod = pl.builtin == 2 || (pl.mode && strcmp(pl.mode->name, "live"));
        long pos = media_position_ms(), dur = media_duration_ms();
        hub_fill_item(&h, &pl.cur, vod, pos, dur, media_live_offset_ms());
        static const HubStatus map[] = { HUB_IDLE, HUB_BUFFERING, HUB_PLAYING, HUB_PAUSED, HUB_ENDED, HUB_ERROR };
        h.status = map[pl.status];
        h.playing = pl.status == PS_PLAYING;
        h.paused = pl.status == PS_PAUSED;
        /* the cause of a failure or of an offline end, for HA */
        if (pl.status == PS_ERROR || pl.status == PS_ENDED)
            snprintf(h.error, sizeof h.error, "%s", perr_name((PerrCause)pl.perr));
        snprintf(h.avatar_url, sizeof h.avatar_url, "%s", pl.cur.avatar);
        char q[64];
        snprintf(h.quality, sizeof h.quality, "%s", pl_quality_label(q, sizeof q));
        for (int i = 0; i < pl.nq && i < 16; i++) snprintf(h.qualities[i], sizeof h.qualities[i], "%s", pl.q[i].name);
        h.n_qualities = pl.nq < 16 ? pl.nq : 16;
        h.audio_only = pl.q_cur >= 0 && pl.q_cur < pl.nq && pl.q[pl.q_cur].height == -1;
        h.chat_visible = pl.chat_on;
        snprintf(h.chat_layout, sizeof h.chat_layout, "%s", pref_str(PREF_pref_chat_layout));
        h.followed = pl.followed == 1;
        h.multiview = pl_multi_on();
        h.volume = h.multiview ? 100 : vol_logical();
        if (pl.mode && pl.mode->fill_hub) pl.mode->fill_hub(&h);
    }
    hub_publish(&h);
}

static Item watch_item(const struct HubCmd *c)
{
    Item it;
    memset(&it, 0, sizeof it);
    it.offset_s = it.progress_pct = -1;
    it.row = ROW_DEEPLINK;
    if (!strcmp(c->name, "watchVod")) {
        it.kind = IT_VOD;
        it.vod_id = c->vod_id;
        snprintf(it.id, sizeof it.id, "%lld", c->vod_id);
    } else if (!strcmp(c->name, "watchClip")) {
        it.kind = IT_CLIP;
        snprintf(it.id, sizeof it.id, "%s", c->clip);
    } else {
        it.kind = IT_STREAM;
        it.live = 1;
        int i = 0;
        for (; c->login[i] && i < (int)sizeof it.login - 1; i++)
            it.login[i] = (char)(c->login[i] >= 'A' && c->login[i] <= 'Z' ? c->login[i] + 32 : c->login[i]);
        it.login[i] = 0;
        snprintf(it.name, sizeof it.name, "%s", it.login);
    }
    return it;
}

REGISTER_HUB("play_pause", hub_play_pause);
int hub_play_pause(const struct HubCmd *hcmd_) { (void)hcmd_; pl_toggle_pause(); return 1; }
REGISTER_HUB("play", hub_play);
int hub_play(const struct HubCmd *hcmd_) { (void)hcmd_; pl_resume(); return 1; }
REGISTER_HUB("pause", hub_pause);
int hub_pause(const struct HubCmd *hcmd_) { (void)hcmd_; pl_pause(); return 1; }
REGISTER_HUB("live", hub_live);
int hub_live(const struct HubCmd *hcmd_) { (void)hcmd_; pl_jump_live(); return 1; }
REGISTER_HUB("next", hub_next);
int hub_next(const struct HubCmd *hcmd_) { (void)hcmd_; if (pl.builtin == 1) pl_zap(1); return 1; }
REGISTER_HUB("previous", hub_previous);
int hub_previous(const struct HubCmd *hcmd_) { (void)hcmd_; if (pl.builtin == 1) pl_zap(-1); return 1; }
REGISTER_HUB("close", hub_close);
int hub_close(const struct HubCmd *hcmd_) { (void)hcmd_; pl_leave(); return 1; }
REGISTER_HUB("audio_only", hub_audio_only);
int hub_audio_only(const struct HubCmd *hcmd_)
{
    int on = pl.q_cur >= 0 && pl.q_cur < pl.nq && pl.q[pl.q_cur].height == -1;
    if (hcmd_->on >= 0 && (hcmd_->on != 0) != on) pl_toggle_audio_only();
    return 1;
}
REGISTER_HUB("watch", hub_watch);
int hub_watch(const struct HubCmd *hcmd_) { Item it = watch_item(hcmd_); player_switch(&it, NULL, 0, -1); return 1; }
REGISTER_HUB("watchVod", hub_watch_vod);
int hub_watch_vod(const struct HubCmd *hcmd_)
{
    Item it = watch_item(hcmd_);
    player_switch(&it, NULL, 0, hcmd_->position_s >= 0 ? hcmd_->position_s * 1000L : -1);
    return 1;
}
REGISTER_HUB("watchClip", hub_watch_clip);
int hub_watch_clip(const struct HubCmd *hcmd_) { Item it = watch_item(hcmd_); player_switch(&it, NULL, 0, -1); return 1; }
REGISTER_HUB("quality", hub_quality);
int hub_quality(const struct HubCmd *hcmd_)
{
    /* selectQualityByName: the list's name, ignoring case */
    for (int i = 0; i < pl.nq; i++)
        if (!SDL_strcasecmp(pl.q[i].name, hcmd_->text)) { pl_quality_select(i); return 1; }
    LOGI("player", "no quality %s", hcmd_->text);
    return 1;
}
REGISTER_HUB("chat", hub_chat);
int hub_chat(const struct HubCmd *hcmd_)
{
    if (hcmd_->on >= 0 && (hcmd_->on != 0) != pl.chat_on) pl_toggle_chat();
    return 1;
}
REGISTER_HUB("chat_layout", hub_chat_layout);
int hub_chat_layout(const struct HubCmd *hcmd_)
{
    pref_set_str(PREF_pref_chat_layout, hcmd_->text);
    app_dirty();
    return 1;
}
REGISTER_HUB("volume", hub_volume);
int hub_volume(const struct HubCmd *hcmd_)
{
    if (hcmd_->volume >= 0) pl_set_volume(hcmd_->volume);
    pl_publish();
    return 1;
}
REGISTER_HUB("notify", hub_notify);
int hub_notify(const struct HubCmd *hcmd_)
{
    pl_notice(hcmd_->title, hcmd_->text, hcmd_->image, hcmd_->seconds > 0 ? hcmd_->seconds : 8);
    return 1;
}
REGISTER_HUB("chat_message", hub_chat_message);
int hub_chat_message(const struct HubCmd *hcmd_) { chat_panel_send(hcmd_->text, 0, 0); return 1; }

REGISTER_INIT(player_init, INIT_SERVICES + 50);
int player_init(void)
{
    memset(&pl, 0, sizeof pl);
    return 0;
}
