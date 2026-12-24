/*
 * The "X is live" card in the player (P31; player_live.md 5.2, login_misc.md 6.4, player_live-22, login_misc-14;
 * Android ui/tv/player/PlayerCards.kt PlayerLiveCard, PlayerCardsController.kt onFollowedLive, PlayerScreen.kt).
 *
 * A PlayerExt (player.h), so P26's player is not edited for it. The ticker (notify.c) offers a newly live followed
 * channel while a player is open and pref_notification_player_card is on. The gate (quiet.c, LiveCardGate) refuses it
 * while a card is up, for the playing channel, without a channel id, or within 120 s of the last card (monotonic
 * app_now(); counted per player instance like the ViewModel's controller: a new player starts with no last card). A
 * refused channel is dropped. A favorite's new category uses the same card and gate, but does not
 * start the 120 s of the live cards; notify.c keeps its own and offers a refused one again. The card stays 10 s, also
 * while an overlay hides it (it reappears if the overlay closes in time); every new item, a new player and closing the
 * player dismiss it.
 * Keys only while no overlay is open: OK switches to that channel (player_switch), Back dismisses it. In the first
 * NS_OK_AFTER_MS in which the card is seen (again after an overlay hid it) "Switch now" leaves OK to the picture, a
 * click too (a press on its way to the bar switched the channel). Both are taken
 * before the player's own keys (extensions come first), as PlayerScreen.kt checks the card before the overlay/Back
 * cascade. Android also checks a raid card and the end-of-stream suggestion before it; player.h exposes neither, so
 * those two do not block the gate here (cr_P31.md 1; the raid card has no source yet, cr_P26.md 7).
 * Look: a note of the player's stack (notestack.h, opened by pl_cards_stack_open before the
 * extensions draw), the same glass box and padding (16 x 12 dp) as the raid card; avatar 44 dp round (only with an
 * avatar URL) and a 12 dp gap; "%1$s is live" ("%1$s switched category") Bold 16 sp white, the
 * game 13 sp at 0.8 (only when set); below them the raid card's glass pills "Switch now" (focused: OK) and "Stay"
 * (Back). Left/Right move between the pills. The stack starts under the clock and the info corner, so the sign of P32
 * no longer moves the card down.
 */
#include "livecard.h"

#include "app.h"
#include "events.h"
#include "gfx.h"
#include "img.h"
#include "keys.h"
#include "player.h"
#include "prefs_ids.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "log.h"
#include "notestack.h"
#include "widgets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD_H dp(16)                  /* the padding of every note of the stack (pl_cards.c NOTE_PAD_H/V) */
#define PAD_V dp(12)

static struct {
    int up;
    Item it;
    Uint32 until;                     /* app_now() when it hides */
    long long last_ms;                /* liveCardShownAt (0 = none in this player) */
    int category;                     /* the channel switched its category, else it went live */
    int shown_total;                  /* testdrive */
    int sel;                          /* the focused pill: 0 "Switch now" (OK by default), 1 "Stay" */
    Uint32 shown_at;                  /* app_now() when it came: the stack's fade-in */
    Uint32 seen_at;                   /* its first frame on screen since it came or an overlay closed, 0 = hidden */
} lc;

static Argb white_a(float a) { return argb_fade(0xFFFFFFFF, a); }

/* the shared glass pill of the raid card (pl_cards.c pill_spec, widgets.c BTN_GLASS) */
static void pill(ButtonSpec *b, const char *label)
{
    memset(b, 0, sizeof *b);
    b->label = label;
    b->icon = IC_NONE;
    b->kind = BTN_GLASS;
    b->sp = 14;
    b->bold = 1;
    b->pad_h_dp = 18;
    b->pad_v_dp = 6;
    b->min_h_dp = 32;
}

static void dismiss(void)
{
    if (!lc.up) return;
    lc.up = 0;
    app_dirty();
}

int livecard_shown(Item *out)
{
    if (lc.up && out) *out = lc.it;
    return lc.up;
}

int livecard_offer(const Item *it, int category)
{
    if (!it || !player_is_open()) return 0;
    Item cur;
    long long cur_id = player_current(&cur) ? atoll(cur.user_id) : 0;
    long long now = (long long)app_now();
    if (!livecard_gate(now, lc.last_ms, atoll(it->user_id), cur_id, lc.up)) return 0;
    LOGI("Player", "Live card: %s %s", it->login, category ? "switched category" : "went live");
    lc.category = category;
    if (!category) lc.last_ms = now > 0 ? now : 1;    /* a category card never costs a live card its turn */
    lc.it = *it;
    lc.up = 1;
    lc.until = app_now() + LIVECARD_SHOW_MS;
    lc.sel = 0;
    lc.shown_at = app_now();
    lc.seen_at = 0;
    lc.shown_total++;
    app_dirty();
    app_dirty_at(lc.until);
    return 1;
}

static int lc_key(const KeyEv *k)
{
    if (!lc.up || player_overlay_open()) return 0;
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act != KA_DOWN) return 0;
        int stay = lc.sel == 1;
        if (!stay && (!lc.seen_at || app_now() - lc.seen_at < NS_OK_AFTER_MS)) return 0;
        Item it = lc.it;
        dismiss();
        if (!stay) player_switch(&it, NULL, 0, -1);   /* OK on "Stay" (picked with Right or the pointer): as Back */
        return 1;
    }
    /* Left/Right between the two pills; past the first or last one the key is the picture's (zap, seek) */
    if ((k->code == K_LEFT || k->code == K_RIGHT) && (k->act == KA_DOWN || k->act == KA_REPEAT)) {
        int to = lc.sel + (k->code == K_RIGHT ? 1 : -1);
        if (to < 0 || to > 1) return 0;
        lc.sel = to;
        app_dirty();
        return 1;
    }
    if (k->code == K_BACK && k->act == KA_DOWN) {
        dismiss();
        return 1;
    }
    return 0;
}

static int lc_tick(Uint32 now)
{
    if (lc.up && (Sint32)(now - lc.until) >= 0) {
        lc.up = 0;
        return 1;
    }
    return 0;
}

static void lc_event(int pev, const Item *it)
{
    (void)it;
    if (pev == PEV_OPENED) lc.last_ms = 0;
    if (pev == PEV_OPENED || pev == PEV_ITEM_CHANGED || pev == PEV_CLOSED) dismiss();
}

static void lc_draw(void)
{
    if (!lc.up || player_overlay_open()) { lc.seen_at = 0; return; }
    const Item *m = &lc.it;
    char title[300];
    TRF(title, sizeof title, lc.category ? S_webos_category_card : S_player_live_card_title,
        TA_S(m->name[0] ? m->name : m->login));
    TextStyle ts = text_style(16, FW_BOLD), gs = text_style(13, FW_REGULAR);
    int avatar = m->avatar[0] != 0;
    float av = avatar ? dp(44) : 0, gap = avatar ? dp(12) : 0;
    TextBox one = { NS_MAX_W - 2 * PAD_H - av - gap, 1, TXT_LEFT };
    int game = m->game[0] != 0;
    TextMetrics mt = text_measure(title, &ts, &one);
    TextMetrics mg = game ? text_measure(m->game, &gs, &one) : (TextMetrics){ 0 };
    ButtonSpec b[2];
    pill(&b[0], tr(S_webos_card_switch));
    pill(&b[1], tr(S_webos_card_stay));
    TextStyle ps = text_style(14, FW_BOLD);
    float bh = text_line_height(&ps) + 2 * dp(6);
    if (bh < dp(32)) bh = dp(32);
    float bw = w_button_width(&b[0]) + dp(8) + w_button_width(&b[1]);
    float textw = mt.w > mg.w ? mt.w : mg.w, texth = mt.h + mg.h;
    float head = texth > av ? texth : av;
    float colw = av + gap + textw;
    if (bw > colw) colw = bw;
    float w = 2 * PAD_H + colw, h = PAD_V + head + dp(10) + bh + PAD_V;
    Rectf r;
    if (!ns_place(w, h, &r)) return;
    if (!lc.seen_at) lc.seen_at = app_now();
    float a = ns_fade(lc.shown_at, app_now());
    gfx_tag("livecard");
    gfx_push_alpha(a);
    gfx_push_translate(0, (1 - a) * -dp(8));
    ns_box(r, 1.0f);
    float cx = r.x + PAD_H, top = r.y + PAD_V;
    if (avatar) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = rq.h = (int)dp(44);
        rq.radius = rad(22);
        rq.visible = 1;
        img_draw(m->avatar, &rq, rectf(cx, top + (head - av) / 2, av, av), TV.c.placeholder, 1.0f);
        cx += av + gap;
    }
    float cy = top + (head - texth) / 2;
    text_draw(title, &ts, &one, cx, cy, 0xFFFFFFFF);
    if (game) text_draw(m->game, &gs, &one, cx, cy + mt.h, white_a(0.8f));
    /* the pills like the raid card's: the focused one white (OK), the hit rects let the pointer steer to them */
    /* the live card takes the keys before the raid and status cards: it claims them (ns_keys), so theirs stay glass */
    float x = r.x + PAD_H, y = top + head + dp(10);
    int keys = ns_keys(&lc);
    for (int i = 0; i < 2; i++) {
        FocusId id = fid(&lc, 0, i);
        float bwi = w_button_width(&b[i]);
        if (keys) focus_hit_rect(id, rectf(x, y, bwi, bh), lc.sel == i);
        w_button(id, &b[i], x, y, keys && lc.sel == i, 0);
        x += bwi + dp(8);
    }
    gfx_pop_translate();
    gfx_pop_alpha();
    gfx_tag(NULL);
}

static const PlayerExt livecard_ext = {
    .name = "livecard",
    .order = 50,
    .key = lc_key,
    .tick = lc_tick,
    .draw = lc_draw,
    .event = lc_event,
};

REGISTER_INIT(livecard_init, INIT_SERVICES + 61);

int livecard_init(void)
{
    player_register_ext(&livecard_ext);
    return 0;
}

#ifdef SHRUG_DESKTOP
int livecard__shown_total(void) { return lc.shown_total; }
#endif
