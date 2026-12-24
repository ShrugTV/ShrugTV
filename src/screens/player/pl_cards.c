/*
 * Cards and notes over the picture (player_live.md 5, 11, 12.4; PlayerCards.kt, PlayerCardsController.kt,
 * RestScreen.kt): the notice card (hub "notify"), the raid card, the centre column (seek HUD and status card with the
 * end-of-stream suggestion), the rest screen with its once-a-minute moving box, the audio-only screen and the leaving
 * note. OK and Back keep the player's rules in the picture (player.c).
 *
 *: the raid card, the notice card and the centre notes ("No further channel in this row", the
 * quality notes) sit in the shared note stack top right under the clock (notestack.h), at most three at once, in one
 * glass box; the toast joins them there. The raid card has two real buttons (Join focused, Stay); the status card is
 * no longer a framed box but a dimmed picture (70 %) with a 64 px symbol, the title, the cause and one or two pills
 * (the cause's action focused, then what Back does); Left/Right move between them and pass on at the first and last
 * one, so Left/Right still zap from the default focus. A start without a picture for 4 s shows a turning ring around
 * the channel's avatar. Cards and notes are drawn after the control bar, whose gradient had greyed them.
 */
#include "player_int.h"

#include "clock.h"
#include "fmt.h"
#include "gfx.h"
#include "hub.h"
#include "img.h"
#include "jobs.h"
#include "log.h"
#include "media.h"
#include "playerr.h"
#include "playstart.h"
#include "pl_notes.h"
#include "notestack.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAID_MS 15000
#define COUNTDOWN_S 15

static Argb white_a(float a) { return argb_fade(0xFFFFFFFF, a); }
static void rest_move(void);

/*: when a note came (its fade-in), and the focus on the raid card's buttons and the status card's
 * pills (0 = the first: what OK did before there were buttons) */
static Uint32 raid_at, raid_seen, notice_at;   /* raid_seen: its first frame on screen, 0 = none yet */
static int raid_sel, card_sel, card_sig = -1;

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
    raid_at = app_now();
    raid_seen = 0;
    raid_sel = 0;
    pl.raid_until = raid_at + RAID_MS;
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
    if (!pl.notice_until) notice_at = app_now();      /* a new text in a shown card does not fade in again */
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
    raid_sel = card_sel = 0;
    card_sig = -1;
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

/* the status card's pills: the cause's action (or the suggestion) first, then what Back does */
typedef enum { PILL_RETRY, PILL_LOWER, PILL_LAST_VOD, PILL_LEAVE, PILL_SWITCH, PILL_STAY } PillAct;
typedef struct { PillAct act; char label[96]; } Pill;

static int card_pills(Pill p[2])
{
    int n = 0, sig, cap = 0;
    if (pl.sugg_state == 2) {
        p[n].act = PILL_SWITCH;
        snprintf(p[n++].label, sizeof p[0].label, "%s", tr(S_webos_card_switch));
        p[n].act = PILL_STAY;
        snprintf(p[n++].label, sizeof p[0].label, "%s", tr(S_webos_card_stay));
        sig = 1 << 20;
    } else {
        PerrAction a = pl.perr != PERR_NONE ? card_action(&cap) : PERR_ACT_RETRY;
        if (a == PERR_ACT_LOWER) {
            char hd[16];
            snprintf(hd, sizeof hd, "%dp", cap);
            p[n].act = PILL_LOWER;
            TRF(p[n++].label, sizeof p[0].label, S_webos_card_lower, TA_S(hd));
        } else if (a == PERR_ACT_LAST_VOD) {
            p[n].act = PILL_LAST_VOD;
            snprintf(p[n++].label, sizeof p[0].label, "%s", tr(S_webos_card_last_vod));
        } else if (a != PERR_ACT_BACK) {
            p[n].act = PILL_RETRY;
            snprintf(p[n++].label, sizeof p[0].label, "%s", tr(S_status_retry));
        }
        p[n].act = PILL_LEAVE;
        snprintf(p[n++].label, sizeof p[0].label, "%s", tr(S_webos_card_leave));
        sig = (int)a * 10000 + cap;
    }
    /* other pills (a new cause, the last recording found): the focus goes back to the first */
    if (sig != card_sig) { card_sig = sig; card_sel = 0; }
    if (card_sel >= n) card_sel = n - 1;
    return n;
}

void pl_card_ok(void)
{
    Pill p[2];
    int n = card_pills(p), cap;
    PillAct act = p[card_sel >= 0 && card_sel < n ? card_sel : 0].act;
    switch (act) {
    case PILL_SWITCH: { Item s = pl.sugg; pl_play_item(&s, NULL, 0); return; }
    case PILL_STAY: pl_suggest_cancel(); return;
    case PILL_LEAVE: pl_leave(); return;
    case PILL_RETRY: pl_retry(); return;
    default: break;
    }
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
 * long over by then and never sees it. In the background the stream is stopped on purpose
 * (player.c, EV_FOREGROUND): nothing waits there, the 4 s start over in front. */
#define SLOW_MS 4000
static void wake(void *ud) { (void)ud; }

static int slow_tick(Uint32 now)
{
    int was = slow;
    /* IDLE with an item: the start waits for its next retry */
    int waiting = pl.status == PS_BUFFERING || (pl.status == PS_IDLE && pl.has_item);
    if (!waiting || pl.mode || pl.covered || pl.bg_paused || pl.hidden) {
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
    if (!pl_status_card_shown() && pl.sugg_state != 2) card_sig = -1;   /* a card that comes again starts on its first pill */
    if (pl.raid_until && (Sint32)(now - pl.raid_until) >= 0) { pl.raid_until = 0; r = 1; }
    if (pl.notice_until && (Sint32)(now - pl.notice_until) >= 0) { pl.notice_until = 0; r = 1; }
    /* the countdown counts only while its card is on screen: a suggestion from a failure that was then retried had
     * run out unseen and switched the moment the next failure showed the card */
    static int card_was;
    int card_now = pl_status_card_shown() && !pl.covered;
    if (pl.sugg_state == 2 && card_now && !card_was) pl.sugg_at = now;
    card_was = card_now;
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

/* ---- the note stack top right ---- */

#define NOTE_PAD_H dp(16)
#define NOTE_PAD_V dp(12)

/* Under the clock of the control bar (pl_bar.c clock_draw: 28 dp from the top, its time and date lines, 8 dp padding)
 * and under the info corner's plate, whose third line (game and title) runs almost across the video and would lie
 * under the notes (pl_info_corner_draw: 24 dp from the top, three lines of at least 56 dp, 12 dp padding, up to 8 dp
 * burn-in drift). Whether the bar shows them or not, so a note does not move when the bar opens. */
static float stack_top(void)
{
    float y = dp(28);
    if (strcmp(pref_str(PREF_pref_clock_time_format), "off")) {
        TextStyle ts = text_style(22, FW_SEMIBOLD), ds = text_style(12, FW_REGULAR);
        y += text_line_height(&ts) + dp(16);
        if (pref_bool(PREF_pref_clock_show_date_v2)) y += text_line_height(&ds);
    }
    if (pref_bool(PREF_pref_player_info_corner)) {
        TextStyle ns = text_style(20, FW_BOLD), ps = text_style(12, FW_BOLD), ts = text_style(14, FW_REGULAR);
        float lh3 = text_line_height(&ts), pill = text_line_height(&ps) + dp(2);
        float ch = text_line_height(&ns) + dp(3) + (pill > lh3 ? pill : lh3) + dp(3) + (dp(24) > lh3 ? dp(24) : lh3);
        float info = dp(24) + (ch > dp(56) ? ch : dp(56)) + dp(24) + dp(8);
        if (info > y) y = info;
    }
    return y + NS_GAP;
}

/* the buttons of the raid card and the pills of the status card: the shared glass button (widgets.c BTN_GLASS) */
static void pill_spec(ButtonSpec *b, const char *label, float pad_v_dp, float min_h_dp)
{
    memset(b, 0, sizeof *b);
    b->label = label;
    b->icon = IC_NONE;
    b->kind = BTN_GLASS;
    b->sp = 14;
    b->bold = 1;
    b->pad_h_dp = 18;
    b->pad_v_dp = pad_v_dp;
    b->min_h_dp = min_h_dp;
}

static float pill_h(float pad_v_dp, float min_h_dp)
{
    TextStyle s = text_style(14, FW_BOLD);
    float h = text_line_height(&s) + 2 * dp(pad_v_dp);
    return h < dp(min_h_dp) ? dp(min_h_dp) : h;
}

/* a row of pills from (x, y); the focused one is white (widgets.c), the hit rects let the pointer steer to them */
static void pill_row(const ButtonSpec *b, int n, float x, float y, float h, int sel, const void *scope)
{
    /* with the bar or a menu open the keys are theirs: no pill is focused; so with a live card above, which takes the
     * keys first (ns_keys) */
    int keys = pl.ov == OV_NONE && !chat_panel_field_focused() && ns_keys(scope);   /* the chat field types (#657) */
    for (int i = 0; i < n; i++) {
        FocusId id = fid(scope, 0, i);
        int foc = keys && sel == i;
        float w = w_button_width(&b[i]);
        if (keys) focus_hit_rect(id, rectf(x, y, w, h), foc);
        w_button(id, &b[i], x, y, foc, 0);
        x += w + dp(8);
    }
}

static void note_raid(Uint32 now)
{
    if (!pl.raid_until) return;
    char title[300];
    TRF(title, sizeof title, S_player_raid_title, TA_S(pl.raid_name), TA_S(pl.raid_target));
    TextStyle ts = text_style(16, FW_BOLD);
    TextBox tb = { NS_MAX_W - 2 * NOTE_PAD_H, 2, TXT_LEFT };
    TextMetrics mt = text_measure(title, &ts, &tb);
    ButtonSpec b[2];
    pill_spec(&b[0], tr(S_webos_card_join), 6, 32);
    pill_spec(&b[1], tr(S_webos_card_stay), 6, 32);
    float bh = pill_h(6, 32), bw = w_button_width(&b[0]) + dp(8) + w_button_width(&b[1]);
    float w = (mt.w > bw ? mt.w : bw) + 2 * NOTE_PAD_H, h = NOTE_PAD_V + mt.h + dp(10) + bh + NOTE_PAD_V;
    Rectf r;
    if (!ns_place(w, h, &r)) return;
    if (!raid_seen) raid_seen = now;
    float a = ns_fade(raid_at, now);
    gfx_tag("pl_note_raid");
    gfx_push_alpha(a);
    gfx_push_translate(0, (1 - a) * -dp(8));
    ns_box(r, 1.0f);
    text_draw(title, &ts, &tb, r.x + NOTE_PAD_H, r.y + NOTE_PAD_V, 0xFFFFFFFF);
    pill_row(b, 2, r.x + NOTE_PAD_H, r.y + NOTE_PAD_V + mt.h + dp(10), bh, raid_sel, &raid_sel);
    gfx_pop_translate();
    gfx_pop_alpha();
    gfx_tag(NULL);
}

static void note_notice(Uint32 now)
{
    if (!pl.notice_until) return;
    int pic = pl.notice_image[0] != 0;
    float pw = dp(96), ph = dp(54);                  /* 16:9, 192 x 108 px */
    TextStyle ts = text_style(16, FW_BOLD), xs = text_style(13, FW_REGULAR);
    TextBox tb = { NS_MAX_W - 2 * NOTE_PAD_H - (pic ? pw + dp(12) : 0), 2, TXT_LEFT };
    TextBox xb = { tb.max_w, 3, TXT_LEFT };
    TextMetrics mt = pl.notice_title[0] ? text_measure(pl.notice_title, &ts, &tb) : (TextMetrics){ 0 };
    TextMetrics mx = pl.notice_text[0] ? text_measure(pl.notice_text, &xs, &xb) : (TextMetrics){ 0 };
    float gap = mt.h > 0 && mx.h > 0 ? dp(2) : 0;
    float cw = mt.w > mx.w ? mt.w : mx.w, ch = mt.h + gap + mx.h;
    float w = 2 * NOTE_PAD_H + (pic ? pw + dp(12) : 0) + cw;
    float h = 2 * NOTE_PAD_V + (pic && ph > ch ? ph : ch);
    Rectf r;
    if (!ns_place(w, h, &r)) return;
    float a = ns_fade(notice_at, now);
    gfx_tag("pl_note_notice");
    gfx_push_alpha(a);
    gfx_push_translate(0, (1 - a) * -dp(8));
    ns_box(r, 1.0f);
    float cx = r.x + NOTE_PAD_H;
    if (pic) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = (int)pw;
        rq.h = (int)ph;
        rq.radius = rad(8);
        rq.group = pl.gen;
        rq.visible = 1;
        img_draw(pl.notice_image, &rq, rectf(cx, r.y + (h - ph) / 2, pw, ph), 0x00000000, 1.0f);
        cx += pw + dp(12);
    }
    float cy = r.y + (h - ch) / 2;
    if (pl.notice_title[0]) text_draw(pl.notice_title, &ts, &tb, cx, cy, 0xFFFFFFFF);
    if (pl.notice_text[0]) text_draw(pl.notice_text, &xs, &xb, cx, cy + mt.h + gap, white_a(0.8f));
    gfx_pop_translate();
    gfx_pop_alpha();
    gfx_tag(NULL);
}

/* a zap or quality note (pl_hud_is_note): one line or a short sentence, fading with the HUD */
static void note_hud(void)
{
    float a = tween_value(&pl.hud_fade);
    if (a <= 0.001f || !pl.hud[0] || !pl_hud_is_note()) return;
    TextStyle ts = text_style(16, FW_SEMIBOLD);
    TextBox tb = { NS_MAX_W - 2 * NOTE_PAD_H, 3, TXT_LEFT };
    TextMetrics m = text_measure(pl.hud, &ts, &tb);
    Rectf r;
    if (!ns_place(m.w + 2 * NOTE_PAD_H, m.h + 2 * NOTE_PAD_V, &r)) return;
    gfx_tag("pl_note_hud");
    gfx_push_alpha(a);
    gfx_push_translate(0, (1 - a) * -dp(8));
    ns_box(r, 1.0f);
    text_draw(pl.hud, &ts, &tb, r.x + NOTE_PAD_H, r.y + NOTE_PAD_V, 0xFFFFFFFF);
    gfx_pop_translate();
    gfx_pop_alpha();
    gfx_tag(NULL);
}

/* ---- centre column: seek HUD, status card, loading ring ---- */

enum { ICON_ERROR, ICON_ENDED, ICON_NEXT };

/* the card's 64 px symbol from cached circle and line primitives (no 64 px icon PNG exists) */
static void card_icon(float cx, float cy, int kind)
{
    float r = 32;
    gfx_circle(cx, cy, r, kind == ICON_ERROR ? argb_fade(T.c.live, 0.9f) : 0x33FFFFFF);
    gfx_circle_stroke(cx, cy, r, dp(1.5f), kind == ICON_ERROR ? 0x40FFFFFF : 0x80FFFFFF);
    if (kind == ICON_ERROR) {
        gfx_line(cx, cy - 14, cx, cy + 3, 6, 1, 0xFFFFFFFF);
        gfx_circle(cx, cy + 13, 3.5f, 0xFFFFFFFF);
    } else if (kind == ICON_NEXT) {
        SDL_FPoint t[3] = { { cx - 8, cy - 12 }, { cx + 13, cy }, { cx - 8, cy + 12 } };
        gfx_poly(t, 3, 0xFFFFFFFF);
    } else {
        gfx_rrect(rectf(cx - 10, cy - 10, 20, 20), 4, 0xFFFFFFFF);
    }
}

/* No picture for 4 s: the channel's avatar in a turning ring (one revolution in 1.1 s), "Loading" below. The arc is one
 * baked texture (gfx_arc) and the page is drawn 20 times a second for it, not as often as it can be: a stalled stream
 * is no reason to load the CPU. */
#define RING_TURN_MS 1100
#define RING_STEP_MS 50
static void loading_ring(Rectf va, Uint32 now)
{
    float ar = dp(28), rr = ar + dp(8), cx = va.x + va.w / 2, cy = va.y + va.h / 2 - dp(12);
    if (pl.cur.avatar[0]) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = rq.h = (int)(2 * ar);
        rq.circle = 1;
        rq.group = pl.gen;
        rq.visible = 1;
        rq.tick = IMG_TICK_DAY;      /* the info corner's request: the same texture */
        img_draw(pl.cur.avatar, &rq, rectf(cx - ar, cy - ar, 2 * ar, 2 * ar), 0x00000000, 1.0f);
    } else {
        gfx_circle(cx, cy, ar, 0x26FFFFFF);
    }
    gfx_circle_stroke(cx, cy, rr + dp(1), dp(2), 0x33FFFFFF);
    gfx_arc(cx, cy, rr, dp(2), 97, 0.35f, (float)(now % RING_TURN_MS) / RING_TURN_MS, 0xFFFFFFFF);
    app_dirty_at(now + RING_STEP_MS);
    TextStyle ls = text_style(13, FW_REGULAR);
    TextMetrics ml = text_measure(tr(S_home_loading), &ls, NULL);
    text_draw(tr(S_home_loading), &ls, NULL, cx - ml.w / 2, cy + rr + dp(12), white_a(0.7f));
}

static void centre_column(Rectf va, Uint32 now)
{
    float hud_a = tween_value(&pl.hud_fade);
    int card = pl_status_card_shown();
    TextStyle hs = text_style(24, FW_BOLD);
    /* a sentence (player_zap_unavailable) is wider than the video beside the chat: it wraps */
    TextBox hb = { va.w - dp(96), 3, TXT_CENTER };
    int hud = hud_a > 0.001f && pl.hud[0] && !pl_hud_is_note();   /* notes go to the stack */
    TextMetrics mh = hud ? text_measure(pl.hud, &hs, &hb) : (TextMetrics){ 0 };
    float hud_w = mh.w + dp(48), hud_h = mh.h + dp(24);
    /* status card */
    char title[160] = "", next[400] = "", cause[200] = "";
    const char *game = "";
    TextStyle ts = text_style(18, FW_BOLD), cs = text_style(13, FW_REGULAR), ns = text_style(16, FW_SEMIBOLD),
              gs = text_style(13, FW_REGULAR);
    float tw = va.w - dp(96) < dp(320) ? va.w - dp(96) : dp(320);
    TextBox cb = { tw, 3, TXT_CENTER }, nb = { tw, 2, TXT_CENTER };
    TextMetrics mt = { 0 }, mn = { 0 }, mg = { 0 }, mc = { 0 };
    Pill p[2];
    ButtonSpec b[2];
    int np = 0, icon = ICON_ERROR;
    float card_h = 0, bh = pill_h(8, 36), bw = 0;
    if (card) {
        snprintf(title, sizeof title, "%s", tr(pl.status == PS_ERROR ? S_player_playback_error
                                                : pl_is_live() ? S_player_stream_ended : S_player_vod_ended));
        icon = pl.status == PS_ERROR ? ICON_ERROR : ICON_ENDED;
        int cause_id = perr_text((PerrCause)pl.perr);
        if (cause_id >= 0) snprintf(cause, sizeof cause, "%s", tr(cause_id));
        if (pl.sugg_state == 2) {
            const char *nm = pl.sugg.name[0] ? pl.sugg.name : pl.sugg.login;
            if (pl.sugg_countdown) {
                int left = COUNTDOWN_S - (int)((now - pl.sugg_at) / 1000);
                if (left < 1) left = 1;
                TRF(next, sizeof next, S_player_next_channel, TA_S(nm), TA_D(left));
            } else {
                TRF(next, sizeof next, S_player_next_channel_suggest, TA_S(nm));
            }
            game = pl.sugg.game;
            icon = ICON_NEXT;
        }
        np = card_pills(p);
        for (int i = 0; i < np; i++) {
            pill_spec(&b[i], p[i].label, 8, 36);
            bw += w_button_width(&b[i]) + (i ? dp(12) : 0);
        }
        mt = text_measure(title, &ts, NULL);
        if (cause[0]) mc = text_measure(cause, &cs, &cb);
        if (next[0]) mn = text_measure(next, &ns, &nb);
        if (game[0]) mg = text_measure(game, &gs, NULL);
        card_h = 64 + dp(12) + mt.h + (cause[0] ? dp(4) + mc.h : 0) + (next[0] ? dp(10) + mn.h : 0) + (game[0] ? mg.h : 0) +
                 dp(20) + bh;
    }
    float total = (hud ? hud_h : 0) + card_h + (hud && card ? dp(16) : 0);
    if (total <= 0) {
        if (slow) loading_ring(va, now);
        return;
    }
    float y = va.y + (va.h - total) / 2, cx = va.x + va.w / 2;
    if (hud) {
        float x = va.x + (va.w - hud_w) / 2;
        gfx_push_alpha(hud_a);
        gfx_rrect(rectf(x, y, hud_w, hud_h), rad(12), 0xCC000000);
        gfx_rrect_stroke(rectf(x, y, hud_w, hud_h), rad(12), 2, glass_tv(0.2f));
        text_draw(pl.hud, &hs, &hb, va.x + (va.w - hb.max_w) / 2, y + dp(12), 0xFFFFFFFF);
        gfx_pop_alpha();
        y += hud_h + dp(16);
    }
    if (!card) return;
    gfx_tag("pl_status_card");
    card_icon(cx, y + 32, icon);
    y += 64 + dp(12);
    text_draw(title, &ts, NULL, cx - mt.w / 2, y, 0xFFFFFFFF);
    y += mt.h;
    if (cause[0]) {
        y += dp(4);
        text_draw(cause, &cs, &cb, cx - cb.max_w / 2, y, white_a(0.8f));
        y += mc.h;
    }
    if (next[0]) {
        y += dp(10);
        text_draw(next, &ns, &nb, cx - nb.max_w / 2, y, 0xFFFFFFFF);
        y += mn.h;
    }
    if (game[0]) { text_draw(game, &gs, NULL, cx - mg.w / 2, y, white_a(0.7f)); y += mg.h; }
    y += dp(20);
    /* pill_row spaces by 8 dp; the card's pills stand 12 dp apart */
    float x = cx - bw / 2;
    /* a raid card has the keys first, a live card before it (ns_keys): only one pill on screen is white */
    int keys = pl.ov == OV_NONE && !chat_panel_field_focused() && !(pl.raid_until && pl.raid_target_id[0]) &&
               ns_keys(&card_sel);
    for (int i = 0; i < np; i++) {
        FocusId id = fid(&card_sel, 0, i);
        int foc = keys && card_sel == i;
        float w = w_button_width(&b[i]);
        if (keys) focus_hit_rect(id, rectf(x, y, w, bh), foc);
        w_button(id, &b[i], x, y, foc, 0);
        x += w + dp(12);
    }
    gfx_tag(NULL);
}

/* under the chat and the bar: the status card dims the picture (70 %) */
void pl_cards_draw(Rectf va)
{
    if (pl_status_card_shown()) gfx_fill(va, 0xB3000000);
}

void pl_cards_stack_open(void)
{
    if (pl.rest) return;     /* the rest screen covers everything: no stack, the toasts keep their place */
    Rectf ca = player_card_area();
    ns_open(ca.x + ca.w - dp(40), stack_top());
    /* the status card's text runs under the stack beside a side chat: the notes cover it fully */
    if (pl_status_card_shown()) ns_solid(1);
}

void pl_cards_draw_top(Rectf va)
{
    Uint32 now = app_now();
    centre_column(va, now);
    if (pl.rest) return;     /* the rest screen covers everything: no stack, the toasts keep their place */
    note_raid(now);
    note_notice(now);
    note_hud();
}

/* ---- keys of the raid card and the status card ---- */

int pl_cards_key(const KeyEv *k)
{
    if ((k->code != K_LEFT && k->code != K_RIGHT) || (k->act != KA_DOWN && k->act != KA_REPEAT)) return 0;
    int *sel, n;
    if (pl.raid_until && pl.raid_target_id[0]) {
        sel = &raid_sel;
        n = 2;
    } else if (pl_status_card_shown() || pl.sugg_state == 2) {
        Pill p[2];
        n = card_pills(p);
        sel = &card_sel;
    } else {
        return 0;
    }
    const void *owner = ns_last_keys();
    if (owner && owner != sel) return 0;   /* a live card above has the keys: past its pills Left/Right zap or seek */
    int to = *sel + (k->code == K_RIGHT ? 1 : -1);
    if (to < 0 || to >= n) return 0;   /* past the first or last one: the picture's key (zap, seek) */
    *sel = to;
    app_dirty();
    return 1;
}

int pl_raid_ready(void) { return raid_sel == 1 || (raid_seen && app_now() - raid_seen >= NS_OK_AFTER_MS); }

void pl_raid_ok(void)
{
    if (raid_sel == 1) {             /* Stay: as Back */
        pl.raid_until = 0;
        app_dirty();
        return;
    }
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    it.live = 1;
    it.offset_s = it.progress_pct = -1;
    snprintf(it.user_id, sizeof it.user_id, "%s", pl.raid_target_id);
    snprintf(it.name, sizeof it.name, "%s", pl.raid_target);
    pl.raid_until = 0;
    pl_play_item(&it, NULL, 0);   /* the login is looked up by the info corner's lookup job */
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
    fmt_time_of_day(tm.tm_hour, tm.tm_min, pref_str(PREF_pref_clock_time_format), t, sizeof t);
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
