/*
 * Follow QR dialog (P22; home.md 3.11, browse.md 6; Android ui/tv/dialogs/QrDialogs.kt FollowQrActivity, QrContent).
 *
 * Following works only in the official app, so the TV shows the channel's (or category's) web address as a QR code.
 * NAV_FOLLOW_QR with NavArg.item: the context menu (P22), the channel page's Follow/Unfollow and the category page's
 * Follow (P21, P23). Without an item or an address nothing opens (QrActivity finishes at once). Back closes with
 * nav_pop_result(36797): the opener's result() re-reads the follow state, whether or not something changed. Nothing
 * is focusable; OK and the arrows do nothing.
 *
 * Look: black 70 % over everything, a centred dialog card (dialog_card: surfaceHigh, dialog_radius; padding 32 dp) holding a row (spacing
 * 32 dp, centred vertically) of the white QR box (220 dp, radius r(12), the 512 px / margin 1 code shown at 204 dp,
 * nearest-neighbour) and a 320 dp column (spacing 10 dp): avatar 36 dp circle + name 15 sp Bold textMedium, then the
 * dialogs' text styles (Android: 22 sp title, 24 sp line height): title DLG_TS_TITLE text, hint
 * DLG_TS_BODY textMuted, the address 11 sp accentLight.
 * Improvement kept invisible: the code is encoded on the first frame from w_qr's cache (Android generates it off the
 * main thread and shows an empty box until then; qr_encode + upload take about a millisecond here).
 */
#include "app.h"
#include "dialog.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "img.h"
#include "keys.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <string.h>

#define FOLLOW_RESULT 36797

typedef struct {
    Item it;
    char url[400];
    char name[96];
    unsigned gen;                 /* image group */
} Qr;

extern const ScreenDef followqr_def;

/* Movie.webUrl: a channel's https://www.twitch.tv/<login>; a category's /directory/game/<URLEncoder.encode(name)>
 * with "+" as %20 (java.net.URLEncoder keeps a-z A-Z 0-9 . - * _ and writes every other byte as %XX upper case).
 * An empty login gives no address (Android would print "…/null"; such a code leads nowhere). */
static void web_url(const Item *it, char *out, size_t n)
{
    out[0] = 0;
    if (it->kind != IT_GAME) {
        if (it->login[0]) snprintf(out, n, "https://www.twitch.tv/%s", it->login);
        return;
    }
    const char *name = it->game[0] ? it->game : it->name;
    if (!*name) return;
    static const char hex[] = "0123456789ABCDEF";
    size_t len = (size_t)snprintf(out, n, "https://www.twitch.tv/directory/game/");
    for (const unsigned char *p = (const unsigned char *)name; *p && len + 4 < n; p++) {
        unsigned char ch = *p;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' ||
            ch == '*' || ch == '_') {
            out[len++] = (char)ch;
        } else {
            out[len++] = '%';
            out[len++] = hex[ch >> 4];
            out[len++] = hex[ch & 15];
        }
    }
    out[len] = 0;
}

/* no focus under this overlay (like dialog.c since): while it is on top the
 * page beneath draws no focus and no hover. focus.c keeps one probe; a dialog above replaces it, so tick (runs before
 * every draw) names ours again while we are on top: two stores, no draw. */
static int qr_covers(void)
{
    Screen *t = nav_top();
    return t && (t->def == &followqr_def);
}

static int qr_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(qr_covers);
    return 0;
}

static void qr_enter(Screen *s, const void *arg)
{
    Qr *q = s->st;
    focus_cover(qr_covers);   /* over the context menu: neither the menu nor the page shows a focus */
    q->it = *(const Item *)arg;
    q->gen = s->gen;
    web_url(&q->it, q->url, sizeof q->url);
    /* displayName ?: login; a category Movie carries neither */
    if (q->it.kind != IT_GAME) snprintf(q->name, sizeof q->name, "%s", q->it.name[0] ? q->it.name : q->it.login);
}

static int qr_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if (k->code == K_BACK && k->act == KA_DOWN) nav_pop_result(FOLLOW_RESULT, NULL);
    return 1;
}

static TextStyle inter(float sp, int weight)
{
    TextStyle t = text_style(sp, weight);
    t.family = FONT_INTER;
    t.tracking = 0.5f * 2.0f * T.s.textScale;   /* bodyLarge letter spacing */
    return t;
}

static float column(const Qr *q, float x, float y, int draw)
{
    const float w = dp(320), gap = dp(10), av = dp(36);
    TextStyle ns = inter(15, FW_BOLD), us = inter(11, FW_REGULAR);
    float y0 = y;
    float nh = text_line_height(&ns), rh = nh > av ? nh : av;
    if (draw) {
        ImgReq rq = { 0 };
        rq.w = rq.h = (int)av;
        rq.circle = 1;
        rq.tick = IMG_TICK_DAY;
        rq.group = q->gen;
        rq.visible = 1;
        if (q->it.avatar[0]) img_draw(q->it.avatar, &rq, rectf(x, y + (rh - av) / 2, av, av), T.c.placeholder, 1.0f);
        else gfx_circle(x + av / 2, y + rh / 2, av / 2, T.c.placeholder);
        /* the name Text has no width limit inside the Row; it is clipped by the column */
        TextBox nb = { w - av - gap, 1, TXT_LEFT };
        if (q->name[0]) text_draw(q->name, &ns, &nb, x + av + gap, y + (rh - nh) / 2, T.c.textMedium);
    }
    y += rh + gap;
    y += dialog_para(tr(S_dialog_qr_follow_title), DLG_TS_TITLE, w, x, y, T.c.text, draw) + gap;
    y += dialog_para(tr(S_dialog_qr_follow_hint), DLG_TS_BODY, w, x, y, T.c.textMuted, draw) + gap;
    TextBox ub = { w, 0, TXT_LEFT };
    float uh = text_measure(q->url, &us, &ub).h;
    if (draw) text_draw(q->url, &us, &ub, x, y, T.c.accentLight);
    y += uh > 0 ? uh : text_line_height(&us);
    return y - y0;
}

static void qr_draw(Screen *s)
{
    Qr *q = s->st;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    gfx_tag("followqr");
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xB3000000u);   /* black 70 %, like the confirmations */
    const float pad = dp(32), box = dp(220), gap = dp(32), col_w = dp(320);
    float ch = column(q, 0, 0, 0);
    float inner_h = ch > box ? ch : box;
    float pw = pad + box + gap + col_w + pad, ph = pad + inner_h + pad;
    float px = (SCREEN_W - pw) / 2, py = (SCREEN_H - ph) / 2;
    dialog_card(rectf(px, py, pw, ph));
    float bx = px + pad, by = py + pad + (inner_h - box) / 2;
    gfx_rrect(rectf(bx, by, box, box), rad(12), 0xFFFFFFFFu);
    /* 204 dp inside 220 dp: the code never reaches the rounded corners */
    w_qr(q->url, bx + (box - dp(204)) / 2, by + (box - dp(204)) / 2, dp(204));
    gfx_tag("followqr");
    column(q, bx + box + gap, py + pad + (inner_h - ch) / 2, 1);
    gfx_tag(NULL);
}

static void qr_event(Screen *s, int ev, int a, void *data)
{
    (void)s; (void)a; (void)data;
    if (ev == EV_IMAGE) app_dirty();
}

const ScreenDef followqr_def = {
    "followqr", sizeof(Qr), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_NONE, TRANS_NONE,
    qr_enter, NULL, NULL, NULL, qr_key, NULL, qr_tick, qr_draw, qr_event, NULL
};
REGISTER_SCREEN(followqr_def);

REGISTER_ROUTE(NAV_FOLLOW_QR, followqr_route, 10);
void followqr_route(const struct NavArg *a)
{
    if (!a || !a->item) return;
    char url[400];
    web_url(a->item, url, sizeof url);
    if (!url[0]) return;          /* QrActivity: no movie or no address -> finish() without a result */
    nav_push(&followqr_def, a->item);
}

#ifdef SHRUG_DESKTOP
/* followqr_url_is "<url>": the address the open dialog encodes */
REGISTER_TD("followqr_url_is", td_followqr_url_is);
int td_followqr_url_is(const char *args)
{
    char *av[1], buf[600];
    Screen *s = nav_find(&followqr_def);
    if (!s || td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("followqr_url_is: no follow QR dialog"); return 1; }
    const Qr *q = s->st;
    if (strcmp(q->url, av[0])) { td_fail("followqr_url_is: \"%s\", expected \"%s\"", q->url, av[0]); return 1; }
    return 0;
}

#endif
