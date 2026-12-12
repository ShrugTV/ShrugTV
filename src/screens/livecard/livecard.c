/*
 * The "X is live" card in the player (P31; player_live.md 5.2, login_misc.md 6.4, player_live-22, login_misc-14;
 * Android ui/tv/player/PlayerCards.kt PlayerLiveCard, PlayerCardsController.kt onFollowedLive, PlayerScreen.kt).
 *
 * A PlayerExt (player.h), so P26's player is not edited for it. The ticker (notify.c) offers a newly live followed
 * channel while a player is open and pref_notification_player_card is on. The gate (quiet.c, LiveCardGate) refuses it
 * while a card is up, for the playing channel, without a channel id, or within 120 s of the last card (monotonic
 * app_now(); counted per player instance like the ViewModel's controller: a new player starts with no last card). A
 * refused channel is dropped. The card stays 10 s, also while an overlay hides it (it reappears if the overlay closes
 * in time); every new item, a new player and closing the player dismiss it.
 * Keys only while no overlay is open: OK switches to that channel (player_switch), Back dismisses it. Both are taken
 * before the player's own keys (extensions come first), as PlayerScreen.kt checks the card before the overlay/Back
 * cascade. Android also checks a raid card and the end-of-stream suggestion before it; player.h exposes neither, so
 * those two do not block the gate here (cr_P31.md 1; the raid card has no source yet, cr_P26.md 7).
 * Look: top right, 24 dp from the top (80 dp while P32's ad-break sign is up: EV_PKG(32, 0), cr_P31.md 2) and 24 dp
 * from the right edge
 * of player_card_area() (left of the chat when the chat is on the right); radius 16 dp, Panel #F017171C, 1 dp (2 px)
 * border in the Live colour, padding 18 x 12 dp; avatar 44 dp with corner 22 dp (only with an avatar URL) and a 12 dp
 * gap; column at most 360 dp: "%1$s is live" Bold 17 sp white, the game 14 sp glass(0.8) (only when set), the hint
 * "OK: switch · Back: stay" 13 sp glass(0.6) 2 dp below. Drawn after the chat (extensions draw after the mode).
 */
#include "livecard.h"

#include "app.h"
#include "events.h"
#include "gfx.h"
#include "img.h"
#include "keys.h"
#include "player.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_FILL 0xF017171Cu        /* TvColors.Panel: the player keeps the dark default on light skins */
/* P32 emits it when its ad-break sign comes (a = 1) or goes (a = 0); the card then sits below the sign
 * (PlayerScreen.kt: top 80 dp instead of 24 dp) */
#define EV_P32_ADSIGN EV_PKG(32, 0)

static int adsign;

static struct {
    int up;
    Item it;
    Uint32 until;                     /* app_now() when it hides */
    long long last_ms;                /* liveCardShownAt (0 = none in this player) */
    int shown_total;                  /* testdrive */
} lc;

static Argb white_a(float a) { return argb_fade(0xFFFFFFFF, a); }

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

int livecard_offer(const Item *it)
{
    if (!it || !player_is_open()) return 0;
    Item cur;
    long long cur_id = player_current(&cur) ? atoll(cur.user_id) : 0;
    long long now = (long long)app_now();
    if (!livecard_gate(now, lc.last_ms, atoll(it->user_id), cur_id, lc.up)) return 0;
    LOGI("Player", "Live card: %s went live", it->login);
    lc.last_ms = now > 0 ? now : 1;
    lc.it = *it;
    lc.up = 1;
    lc.until = app_now() + LIVECARD_SHOW_MS;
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
        Item it = lc.it;
        dismiss();
        player_switch(&it, NULL, 0, -1);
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
    if (!lc.up || player_overlay_open()) return;
    const Item *m = &lc.it;
    char title[300];
    TRF(title, sizeof title, S_player_live_card_title, TA_S(m->name[0] ? m->name : m->login));
    TextStyle ts = text_style(17, FW_BOLD), gs = text_style(14, FW_REGULAR), hs = text_style(13, FW_REGULAR);
    TextBox one = { dp(360), 1, TXT_LEFT };
    const char *hint = tr(S_player_live_card_hint);
    int game = m->game[0] != 0;
    TextMetrics mt = text_measure(title, &ts, &one);
    TextMetrics mg = game ? text_measure(m->game, &gs, &one) : (TextMetrics){ 0 };
    TextMetrics mh = text_measure(hint, &hs, &one);
    float colw = mt.w;
    if (mg.w > colw) colw = mg.w;
    if (mh.w > colw) colw = mh.w;
    if (colw > dp(360)) colw = dp(360);
    float colh = mt.h + mg.h + dp(2) + mh.h;
    int avatar = m->avatar[0] != 0;
    float av = avatar ? dp(44) : 0, gap = avatar ? dp(12) : 0;
    float inner = colh > av ? colh : av;
    float w = dp(18) + av + gap + colw + dp(18), h = dp(12) + inner + dp(12);
    Rectf area = player_card_area();
    float x = area.x + area.w - dp(24) - w, y = dp(adsign ? 80 : 24);
    gfx_rrect(rectf(x, y, w, h), rad(16), PANEL_FILL);
    gfx_rrect_stroke(rectf(x, y, w, h), rad(16), dp(1), TV.c.live);
    float cx = x + dp(18);
    if (avatar) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = rq.h = (int)dp(44);
        rq.radius = rad(22);
        rq.visible = 1;
        img_draw(m->avatar, &rq, rectf(cx, y + (h - av) / 2, av, av), TV.c.placeholder, 1.0f);
        cx += av + gap;
    }
    float cy = y + (h - colh) / 2;
    text_draw(title, &ts, &one, cx, cy, 0xFFFFFFFF);
    cy += mt.h;
    if (game) {
        text_draw(m->game, &gs, &one, cx, cy, white_a(0.8f));
        cy += mg.h;
    }
    text_draw(hint, &hs, &one, cx, cy + dp(2), white_a(0.6f));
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
static void on_adsign(int ev, int a, void *data, void *ud)
{
    (void)ev;
    (void)data;
    (void)ud;
    if (adsign == (a != 0)) return;
    adsign = a != 0;
    if (lc.up) app_dirty();
}

int livecard_init(void)
{
    player_register_ext(&livecard_ext);
    app_listen(EV_P32_ADSIGN, on_adsign, NULL);
    return 0;
}

#ifdef SHRUG_DESKTOP
int livecard__shown_total(void) { return lc.shown_total; }
Uint32 livecard__left_ms(void) { return lc.up ? lc.until - app_now() : 0; }
#endif
