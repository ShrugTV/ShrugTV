/*
 * Cards and notes over the picture (player_live.md 5, 11, 12.4; PlayerCards.kt, PlayerCardsController.kt,
 * RestScreen.kt): the notice card (hub "notify"), the raid card, the centre column (seek HUD and status card with the
 * end-of-stream suggestion), the rest screen with its once-a-minute moving box, the audio-only screen and the leaving
 * note. None of them takes the focus; their keys are the player's OK/Back rules in the picture (player.c).
 */
#include "player_int.h"

#include "clock.h"
#include "gfx.h"
#include "hub.h"
#include "img.h"
#include "jobs.h"
#include "log.h"
#include "media.h"
#include "playerr.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_FILL 0xF017171Cu
#define RAID_MS 15000
#define COUNTDOWN_S 15

static Argb white_a(float a) { return argb_fade(0xFFFFFFFF, a); }
static void rest_move(void);

/* ---- raid card (5.1) ---- */

void pl_raid_offer(const char *target_id, const char *target_name)
{
    if (!target_id || !target_id[0]) return;   /* a raid without a target id is ignored completely */
    hub_event("raid", NULL);
    if (!pref_bool(PREF_pref_stream_show_incoming_raid_notification)) return;
    for (const char *p = target_id; *p; p++) if (*p < '0' || *p > '9') return;   /* no numeric user id: dropped */
    snprintf(pl.raid_name, sizeof pl.raid_name, "%s", pl.cur.name[0] ? pl.cur.name : pl.cur.login);
    snprintf(pl.raid_target, sizeof pl.raid_target, "%s", target_name ? target_name : "");
    snprintf(pl.raid_target_id, sizeof pl.raid_target_id, "%s", target_id);
    pl.raid_until = app_now() + RAID_MS;
    app_dirty_at(pl.raid_until);
    app_dirty();
}

/* ---- notice card (5.3) ---- */

void pl_notice(const char *title, const char *text, const char *image, int seconds)
{
    if (seconds < 2) seconds = 2;
    if (seconds > 60) seconds = 60;
    snprintf(pl.notice_title, sizeof pl.notice_title, "%s", title ? title : "");
    snprintf(pl.notice_text, sizeof pl.notice_text, "%s", text ? text : "");
    snprintf(pl.notice_image, sizeof pl.notice_image, "%s", image && !strncmp(image, "http", 4) ? image : "");
    pl.notice_until = app_now() + (Uint32)seconds * 1000;
    app_dirty_at(pl.notice_until);
    app_dirty();
}

/* ---- end of stream (12.4) ---- */

typedef struct { Item playing; ItemList out; int ok; } SuggJob;

static void sugg_run(void *ud)
{
    SuggJob *j = ud;
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    j->ok = tw_followed_live(&o, &j->out) >= 0 && j->out.n > 0;
}

static void sugg_done(void *ud, int dropped)
{
    SuggJob *j = ud;
    int same = pl.open && pl.has_item && pl.sugg_state == 1 &&
               !strcmp(pl.cur.login, j->playing.login) && !strcmp(pl.cur.user_id, j->playing.user_id);
    if (!dropped && same) {
        pl.sugg_state = 0;
        if (j->ok) {
            /* drop the current one, favourites first (stable), take the first */
            int pick = -1;
            for (int pass = 0; pass < 2 && pick < 0; pass++)
                for (int i = 0; i < j->out.n; i++) {
                    const Item *c = &j->out.v[i];
                    if (c->user_id[0] && !strcmp(c->user_id, pl.cur.user_id)) continue;
                    if (!SDL_strcasecmp(c->login, pl.cur.login)) continue;
                    if (pass == 0 && !fav_has(c->user_id)) continue;
                    pick = i;
                    break;
                }
            if (pick >= 0 && !pl.raid_until) {
                pl.sugg = j->out.v[pick];
                pl.sugg.row = ROW_FOLLOWED_LIVE;
                pl.sugg_state = 2;
                pl.sugg_at = app_now();
                pl.sugg_countdown = !strcmp(pref_str(PREF_pref_player_end_of_stream), "countdown");
            }
        }
        app_dirty();
    }
    items_free(&j->out);
    free(j);
}

void pl_suggest_next(void)
{
    if (!strcmp(pref_str(PREF_pref_player_end_of_stream), "off")) return;
    if (pl.raid_until || pl.sugg_state == 1 || pl.sugg_state == 2) return;
    SuggJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->playing = pl.cur;
    pl.sugg_state = 1;
    if (!jobs_submit(JP_BACKGROUND, pl.gen, "pl_sugg", sugg_run, sugg_done, j)) { free(j); pl.sugg_state = 0; }
}

void pl_suggest_cancel(void)
{
    if (pl.sugg_state == 2) pl.sugg_state = 3;
    app_dirty();
}

/* no picture yet: since when, and for longer than SLOW_MS (slow_tick) */
static Uint32 wait_at;
static int slow;

void pl_cards_clear(void)
{
    wait_at = 0;                  /* another item: its own 4 s */
    slow = 0;
    pl.raid_until = 0;
    pl.sugg_state = 0;
    pl.perr = PERR_NONE;
    pl.perr_cap = 0;              /* pl_retry keeps it for the same item */
    pl.perr_vod_state = 0;
}

/* ---- the failure's cause and OK's action ---- */

typedef struct { Item channel, vod; int rc; } ArchJob;

static void arch_run(void *ud)
{
    ArchJob *j = ud;
    j->rc = twp_last_archive(&j->channel, &j->vod);
}

static void arch_done(void *ud, int dropped)
{
    ArchJob *j = ud;
    if (!dropped && pl.open && pl.has_item && pl.perr_vod_state == 1 && !strcmp(pl.cur.login, j->channel.login)) {
        pl.perr_vod_state = j->rc == 0 ? 2 : 3;
        if (j->rc == 0) pl.perr_vod = j->vod;
        app_dirty();
    }
    free(j);
}

void pl_cause_update(void)
{
    PerrCause c = PERR_NONE;
    const char *why = "";
    if (!pl.mode) {
        why = ps_error();
        if (!why[0]) why = media_error();
        c = perr_classify(why, pl_is_live());
        if (pl.status == PS_ENDED && c != PERR_OFFLINE) c = PERR_NONE;    /* a stream that ended: no failure */
        else if (pl.status == PS_ERROR && c == PERR_NONE) c = PERR_GENERIC;
    }
    if ((int)c != pl.perr && c != PERR_NONE) LOGI("player", "failure cause %s (%s)", perr_name(c), why);
    pl.perr = c;
    /* an offline channel: its last recording is the offer, looked up once (a rare moment, nothing waits on it) */
    if (c == PERR_OFFLINE && pl.builtin == 1 && !pl.perr_vod_state) {
        ArchJob *j = calloc(1, sizeof *j);
        if (!j) return;
        j->channel = pl.cur;
        pl.perr_vod_state = 1;
        if (!jobs_submit(JP_BACKGROUND, pl.gen, "pl_arch", arch_run, arch_done, j)) { free(j); pl.perr_vod_state = 3; }
    }
}

static int lower_cap(void)
{
    int h[PL_QMAX], n = 0;
    for (int i = 0; i < pl.nq && i < PL_QMAX; i++) h[n++] = pl.q[i].height;
    return perr_lower_cap(pl_quality_cap(), h, n);
}

static PerrAction card_action(int *cap)
{
    *cap = lower_cap();
    return perr_action((PerrCause)pl.perr, *cap, pl.perr_vod_state == 2);
}

void pl_card_ok(void)
{
    int cap;
    switch (card_action(&cap)) {
    case PERR_ACT_LOWER: {
        /* the same item with the next lower cap; the menu shows that variant when the list is known */
        media_set_quality(cap);
        pl.perr_cap = cap;
        for (int i = 0; i < pl.nq; i++)
            if (pl.q[i].height == cap) { pl.q_cur = i; pl.q_last_picture = i; }
        char hd[16], msg[64];
        snprintf(hd, sizeof hd, "%dp", cap);
        TRF(msg, sizeof msg, S_webos_perr_lowered, TA_S(hd));
        LOGI("player", "error card: lower quality to %dp", cap);
        pl_retry();
        pl_hud(msg, 2500);
        break;
    }
    case PERR_ACT_LAST_VOD: {
        Item v = pl.perr_vod;
        LOGI("player", "error card: last recording %s", v.id);
        player_switch(&v, NULL, 0, -1);
        break;
    }
    case PERR_ACT_BACK:
        pl_leave();
        break;
    default:
        pl_retry();
        break;
    }
}

int pl_status_card_shown(void)
{
    if (pl.status == PS_ERROR) return 1;
    if (pl.status != PS_ENDED) return 0;
    return pl.builtin == 1 || pl.sugg_state == 2;
}

/* No picture for 4 s (no network, a retry that waits): "Loading" instead of a bare black screen. A normal start is
 * long over by then and never sees it. */
#define SLOW_MS 4000
static void wake(void *ud) { (void)ud; }

static int slow_tick(Uint32 now)
{
    int was = slow;
    /* IDLE with an item: the start waits for its next retry */
    int waiting = pl.status == PS_BUFFERING || (pl.status == PS_IDLE && pl.has_item);
    if (!waiting || pl.mode || pl.covered || pl.bg_paused) {
        wait_at = 0;
        slow = 0;
    } else if (!wait_at) {
        wait_at = now ? now : 1;
        app_timer(SLOW_MS + 5, wake, NULL);
    } else if (now - wait_at >= SLOW_MS) {
        slow = 1;
    }
    return slow != was;
}

int pl_cards_tick(Uint32 now)
{
    int r = slow_tick(now);
    if (pl.raid_until && (Sint32)(now - pl.raid_until) >= 0) { pl.raid_until = 0; r = 1; }
    if (pl.notice_until && (Sint32)(now - pl.notice_until) >= 0) { pl.notice_until = 0; r = 1; }
    if (pl.sugg_state == 2 && pl.sugg_countdown && pl_status_card_shown() && !pl.covered) {
        Uint32 el = now - pl.sugg_at;
        if (el >= COUNTDOWN_S * 1000) {
            Item s = pl.sugg;
            pl.sugg_state = 0;
            pl_play_item(&s, NULL, 0);
            return 1;
        }
        /* the card counts 15, 14, ... 1 */
        Uint32 next = pl.sugg_at + (el / 1000 + 1) * 1000;
        app_dirty_at(next);
        static Uint32 shown;
        if (el / 1000 != shown) { shown = el / 1000; r = 1; }
    }
    if (pl.rest || (pl.q_cur >= 0 && pl.q_cur < pl.nq && pl.q[pl.q_cur].height == -1)) {
        long slot = (long)(wall_ms() / 60000);
        if (slot != pl.rest_slot) { rest_move(); r = 1; }
        if (!tween_done(&pl.rest_x) || !tween_done(&pl.rest_y)) r = 1;
        int64_t w = wall_ms();
        app_dirty_at(app_now() + (Uint32)(60000 - w % 60000 + 50));
    }
    return r;
}

/* ---- drawing ---- */

static float card_raid(Rectf va, float top)
{
    if (!pl.raid_until) return 0;
    char title[300];
    TRF(title, sizeof title, S_player_raid_title, TA_S(pl.raid_name), TA_S(pl.raid_target));
    TextStyle ts = text_style(18, FW_BOLD), hs = text_style(14, FW_REGULAR);
    TextMetrics mt = text_measure(title, &ts, NULL), mh = text_measure(tr(S_player_raid_hint), &hs, NULL);
    float cw = mt.w > mh.w ? mt.w : mh.w;
    float w = cw + dp(48), h = mt.h + dp(4) + mh.h + dp(28);
    float x = va.x + (va.w - w) / 2, y = top;
    gfx_rrect(rectf(x, y, w, h), rad(16), PANEL_FILL);
    gfx_rrect_stroke(rectf(x, y, w, h), rad(16), 2, TV.c.accentSoft);
    text_draw(title, &ts, NULL, x + (w - mt.w) / 2, y + dp(14), 0xFFFFFFFF);
    text_draw(tr(S_player_raid_hint), &hs, NULL, x + (w - mh.w) / 2, y + dp(14) + mt.h + dp(4), white_a(0.7f));
    return h;
}

static void card_notice(Rectf va, float top)
{
    if (!pl.notice_until) return;
    TextStyle ts = text_style(18, FW_BOLD), xs = text_style(14, FW_REGULAR);
    TextBox tb = { dp(420), 0, TXT_LEFT };
    TextMetrics mt = pl.notice_title[0] ? text_measure(pl.notice_title, &ts, &tb) : (TextMetrics){ 0 };
    TextMetrics mx = pl.notice_text[0] ? text_measure(pl.notice_text, &xs, &tb) : (TextMetrics){ 0 };
    int pic = pl.notice_image[0] != 0;
    float cw = mt.w > mx.w ? mt.w : mx.w, ch = mt.h + mx.h;
    float w = dp(14) * 2 + (pic ? dp(192) + dp(16) : 0) + cw;
    float h = dp(14) * 2 + (pic && dp(108) > ch ? dp(108) : ch);
    float x = va.x + (va.w - w) / 2, y = top;
    gfx_rrect(rectf(x, y, w, h), rad(16), PANEL_FILL);
    gfx_rrect_stroke(rectf(x, y, w, h), rad(16), 2, glass(0.25f));
    float cx = x + dp(14);
    if (pic) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = 384;
        rq.h = 216;
        rq.radius = rad(10);
        rq.group = pl.gen;
        rq.visible = 1;
        img_draw(pl.notice_image, &rq, rectf(cx, y + (h - dp(108)) / 2, dp(192), dp(108)), 0x00000000, 1.0f);
        cx += dp(192) + dp(16);
    }
    float cy = y + (h - ch) / 2;
    if (pl.notice_title[0]) text_draw(pl.notice_title, &ts, &tb, cx, cy, 0xFFFFFFFF);
    if (pl.notice_text[0]) text_draw(pl.notice_text, &xs, &tb, cx, cy + mt.h, white_a(0.8f));
}

static void centre_column(Rectf va)
{
    float hud_a = tween_value(&pl.hud_fade);
    int card = pl_status_card_shown();
    TextStyle hs = text_style(24, FW_BOLD);
    /* a sentence (player_zap_unavailable) is wider than the video beside the chat: it wraps */
    TextBox hb = { va.w - dp(96), 3, TXT_CENTER };
    TextMetrics mh = hud_a > 0.001f && pl.hud[0] ? text_measure(pl.hud, &hs, &hb) : (TextMetrics){ 0 };
    float hud_w = mh.w + dp(48), hud_h = mh.h + dp(24);
    /* status card */
    char title[160], next[400] = "", hint[160], cause[200] = "";
    const char *game = "";
    TextStyle ts = text_style(20, FW_BOLD), ns = text_style(16, FW_SEMIBOLD), gs = text_style(14, FW_REGULAR);
    TextBox nb = { dp(640), 2, TXT_CENTER };
    TextMetrics mt = { 0 }, mn = { 0 }, mg = { 0 }, mi = { 0 }, mc = { 0 };
    float card_w = 0, card_h = 0;
    if (card) {
        snprintf(title, sizeof title, "%s", tr(pl.status == PS_ERROR ? S_player_playback_error
                                                : pl_is_live() ? S_player_stream_ended : S_player_vod_ended));
        int cause_id = perr_text((PerrCause)pl.perr);
        if (cause_id >= 0) snprintf(cause, sizeof cause, "%s", tr(cause_id));
        if (pl.sugg_state == 2) {
            const char *nm = pl.sugg.name[0] ? pl.sugg.name : pl.sugg.login;
            if (pl.sugg_countdown) {
                int left = COUNTDOWN_S - (int)((app_now() - pl.sugg_at) / 1000);
                if (left < 1) left = 1;
                TRF(next, sizeof next, S_player_next_channel, TA_S(nm), TA_D(left));
            } else {
                TRF(next, sizeof next, S_player_next_channel_suggest, TA_S(nm));
            }
            game = pl.sugg.game;
        }
        if (pl.sugg_state == 2) {
            snprintf(hint, sizeof hint, "%s", tr(S_player_next_hint));
        } else {
            int cap;
            PerrAction a = pl.perr != PERR_NONE ? card_action(&cap) : PERR_ACT_RETRY;
            if (a == PERR_ACT_LOWER) {
                char hd[16];
                snprintf(hd, sizeof hd, "%dp", cap);
                TRF(hint, sizeof hint, S_webos_perr_hint_lower, TA_S(hd));
            } else {
                snprintf(hint, sizeof hint, "%s", tr(a == PERR_ACT_LAST_VOD ? S_webos_perr_hint_last_vod
                                                     : a == PERR_ACT_BACK ? S_webos_perr_hint_back
                                                     : S_player_status_hint));
            }
        }
        mt = text_measure(title, &ts, NULL);
        if (cause[0]) mc = text_measure(cause, &ns, &nb);
        if (next[0]) mn = text_measure(next, &ns, &nb);
        if (game[0]) mg = text_measure(game, &gs, NULL);
        mi = text_measure(hint, &gs, NULL);
        float cw = mt.w;
        if (mc.w > cw) cw = mc.w;
        if (mn.w > cw) cw = mn.w;
        if (mg.w > cw) cw = mg.w;
        if (mi.w > cw) cw = mi.w;
        card_w = cw + dp(64);
        card_h = dp(40) + mt.h + (cause[0] ? dp(6) + mc.h : 0) + (next[0] ? dp(10) + mn.h : 0) + (game[0] ? mg.h : 0) +
                 dp(8) + mi.h;
    }
    float total = (mh.w > 0 ? hud_h : 0) + (card ? card_h : 0) + (mh.w > 0 && card ? dp(12) : 0);
    if (total <= 0) {
        if (slow) {
            TextMetrics ml = text_measure(tr(S_home_loading), &ns, NULL);
            text_draw(tr(S_home_loading), &ns, NULL, va.x + (va.w - ml.w) / 2, va.y + (va.h - ml.h) / 2, white_a(0.8f));
        }
        return;
    }
    float y = va.y + (va.h - total) / 2;
    if (mh.w > 0) {
        float x = va.x + (va.w - hud_w) / 2;
        gfx_push_alpha(hud_a);
        gfx_rrect(rectf(x, y, hud_w, hud_h), rad(12), 0xCC000000);
        gfx_rrect_stroke(rectf(x, y, hud_w, hud_h), rad(12), 2, glass(0.2f));
        text_draw(pl.hud, &hs, &hb, va.x + (va.w - hb.max_w) / 2, y + dp(12), 0xFFFFFFFF);
        gfx_pop_alpha();
        y += hud_h + dp(12);
    }
    if (card) {
        float x = va.x + (va.w - card_w) / 2;
        gfx_rrect(rectf(x, y, card_w, card_h), rad(16), 0xCC000000);
        gfx_rrect_stroke(rectf(x, y, card_w, card_h), rad(16), 2, glass(0.2f));
        float cy = y + dp(20), cx = x + card_w / 2;
        text_draw(title, &ts, NULL, cx - mt.w / 2, cy, 0xFFFFFFFF);
        cy += mt.h;
        if (cause[0]) {
            cy += dp(6);
            text_draw(cause, &ns, &nb, cx - nb.max_w / 2, cy, white_a(0.85f));
            cy += mc.h;
        }
        if (next[0]) {
            cy += dp(10);
            text_draw(next, &ns, &nb, cx - nb.max_w / 2, cy, 0xFFFFFFFF);
            cy += mn.h;
        }
        if (game[0]) { text_draw(game, &gs, NULL, cx - mg.w / 2, cy, white_a(0.7f)); cy += mg.h; }
        cy += dp(8);
        text_draw(hint, &gs, NULL, cx - mi.w / 2, cy, white_a(0.7f));
    }
}

void pl_cards_draw(Rectf va)
{
    Rectf ca = player_card_area();
    float raid_h = card_raid(ca, dp(24));
    card_notice(ca, pl.raid_until ? dp(110) : dp(24));
    (void)raid_h;
    centre_column(va);
}

/* ---- rest screen (11.1) and audio only (7.4) ---- */

/* BurnIn.restSpot (in dp, slot = epoch minutes) for the 420 x 190 dp box */
static void rest_spot(long slot, Rectf area, float *tx, float *ty)
{
    double fx = fmod(slot * 0.6180339887, 1.0), fy = fmod(slot * 0.7548776662 + 0.3, 1.0);
    *tx = area.x + (float)floor(fx * (area.w / 2 - 420) + 0.5) * 2;
    *ty = area.y + (float)floor(fy * (area.h / 2 - 190) + 0.5) * 2;
}

static Rectf rest_area(void)
{
    return pl.rest ? rectf(0, 0, SCREEN_W, SCREEN_H) : pl_video_area();
}

/* tick: a new minute glides the box to its new spot in 3000 ms */
static void rest_move(void)
{
    long slot = (long)(wall_ms() / 60000);
    if (slot == pl.rest_slot) return;
    float tx, ty;
    rest_spot(slot, rest_area(), &tx, &ty);
    if (pl.rest_slot <= 0) { tween_set(&pl.rest_x, tx); tween_set(&pl.rest_y, ty); }
    else { tween_to(&pl.rest_x, tx, 3000, EASE_FAST_OUT_SLOW_IN); tween_to(&pl.rest_y, ty, 3000, EASE_FAST_OUT_SLOW_IN); }
    pl.rest_slot = slot;
}

static void rest_box(Rectf area, const char *hint)
{
    float bw = dp(420), bh = dp(190);
    (void)area;
    float x = tween_value(&pl.rest_x), y = tween_value(&pl.rest_y);
    char t[32];
    struct tm tm;
    local_time(wall_ms(), &tm);
    if (!strcmp(pref_str(PREF_pref_clock_time_format), "h:mm a")) {
        int h = tm.tm_hour % 12;
        snprintf(t, sizeof t, "%d:%02d %s", h ? h : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
    } else {
        snprintf(t, sizeof t, "%d:%02d", tm.tm_hour, tm.tm_min);
    }
    TextStyle cs = text_style(56, FW_REGULAR), ns = text_style(22, FW_SEMIBOLD), ts = text_style(15, FW_REGULAR),
              hs = text_style(13, FW_REGULAR);
    float cx = x + dp(8), cy = y + dp(8), cw = bw - dp(16);
    gfx_push_clip(rectf(x, y, bw, bh));
    text_draw(t, &cs, NULL, cx, cy, argb_fade(TV.c.text, 0.55f));
    cy += text_line_height(&cs);
    TextBox one = { cw, 1, TXT_LEFT }, two = { cw, 2, TXT_LEFT };
    const char *name = pl.cur.name[0] ? pl.cur.name : pl.cur.login;
    cy += text_draw(name, &ns, &one, cx, cy, argb_fade(TV.c.accent, 0.6f)).h;
    if (pl.cur.title[0]) cy += text_draw(pl.cur.title, &ts, &two, cx, cy, argb_fade(TV.c.textMuted, 0.7f)).h;
    cy += dp(6);
    text_draw(hint, &hs, &two, cx, cy, argb_fade(TV.c.textMuted, 0.45f));
    gfx_pop_clip();
}

void pl_rest_draw(void)
{
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xFF000000);
    rest_box(rectf(0, 0, SCREEN_W, SCREEN_H), tr(S_player_rest_hint));
}

void pl_audio_only_draw(Rectf va)
{
    if (!pref_bool(PREF_pref_player_audio_only_screen)) { gfx_fill(va, 0xFF000000); return; }
    Rectf a = va;
    /* keeps to the side not covered by a chat over the video */
    if (!pl.chat_sbs && pl.chat_area.w > 0) {
        if (pl.chat_area.x > va.x + va.w / 2) a.w = pl.chat_area.x - a.x;
        else { a.x = pl.chat_area.x + pl.chat_area.w; a.w = va.x + va.w - a.x; }
    }
    gfx_fill(va, 0xFF000000);
    if (pl.rest) return;
    rest_box(a, tr(S_player_audio_only_hint));
}

void pl_leaving_draw(void)
{
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xFF000000);
    TextStyle s = text_style(18, FW_REGULAR);
    TextMetrics m = text_measure(tr(S_player_leaving), &s, NULL);
    text_draw(tr(S_player_leaving), &s, NULL, (SCREEN_W - m.w) / 2, (SCREEN_H - m.h) / 2, TV.c.textMuted);
}
