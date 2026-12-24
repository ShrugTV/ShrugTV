/*
 * "Connect a phone" (P30; companion.md 2.2, login_misc.md 9, companion-6, login_misc-19; Android
 * companion/CompanionQrActivity.kt, Companion.newPairing/onPaired).
 *
 * NAV_PAIR (settings row pref_companion_pair) asks pairing.c for a fresh offer (pair_offer: valid 2 minutes, starts
 * the server only when the companion switch is on) and shows the one-time link as a QR code, the plain address and
 * the PIN. Without a server or a LAN address the panel says companion_no_network and shows no code. Back closes; the
 * offer stays valid until it runs out, as on Android. Nothing is focusable.
 * The toast "Phone connected: <device>" (Companion.onPaired, a long toast) is shown here on EV_COMPANION a = 1,
 * whatever screen is open: nobody controls the TV unnoticed.
 *
 * Look: black 80 % over everything; a centred surface panel (radius r(20), padding 32 dp) holding a row (spacing
 * 32 dp, centred vertically) of the white QR box (240 dp, radius r(12), the 512 px / margin 1 code shown at 224 dp,
 * nearest neighbour) and a 380 dp column: title 24 sp ExtraBold, then in the sign-in page's building blocks
 * (Android, ref/shots/p30_pair.png, has one paragraph, the address 18 sp and "PIN 123456" 28 sp
 * as plain text): three numbered steps, the address as an accentLight chip and the PIN in tiles under step 3, and
 * "valid for 2 minutes" as the status pill; Inter with 0.5 sp tracking.
 * Improvement kept invisible: the code is encoded on the first frame (w_qr_ex caches it); Android renders it on a
 * background thread and shows an empty white box until then.
 */
#include "app.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "httpd.h"
#include "keys.h"
#include "reg.h"
#include "scale.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "toast.h"
#include "tr.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int offer;                    /* an offer exists (pair_offer == 0) */
    char url[256];                /* QR: http://<ip>:8765/p/<token> */
    char base[96];                /* http://<ip>:8765 */
    char pin[16];
} Pair;

extern const ScreenDef pair_def;

/* no focus under this overlay (like dialog.c since): while it is on top the
 * page beneath draws no focus and no hover. focus.c keeps one probe; a dialog above replaces it, so tick (runs before
 * every draw) names ours again while we are on top: two stores, no draw. */
static int pair_covers(void)
{
    Screen *t = nav_top();
    return t && (t->def == &pair_def);
}

static int pair_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(pair_covers);
    return 0;
}

static void pair_enter(Screen *s, const void *arg)
{
    (void)arg;
    Pair *p = s->st;
    focus_cover(pair_covers);
    p->offer = pair_offer(p->pin, sizeof p->pin, p->url, sizeof p->url) == 0;
    if (!p->offer) return;
    snprintf(p->base, sizeof p->base, "%s", p->url);
    char *cut = strstr(p->base, "/p/");
    if (cut) *cut = 0;
    size_t n = strlen(p->base);
    if (n && p->base[n - 1] == '/') p->base[n - 1] = 0;
}

static int pair_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if (k->code == K_BACK && k->act == KA_DOWN) nav_pop();
    return 1;
}

static TextStyle inter(float sp, int weight)
{
    TextStyle t = text_style(sp, weight);
    t.family = FONT_INTER;
    t.tracking = 0.5f * 2.0f * T.s.textScale;   /* bodyLarge letter spacing */
    return t;
}

/* bodyLarge line height 24 sp with Trim.Both: n lines = (n - 1) * lh + the natural line (followqr.c) */
static float block(const char *s, const TextStyle *st0, float max_w, float x, float y, Argb col, int draw)
{
    if (!s || !*s) return text_line_height(st0);
    TextStyle st = *st0;
    TextBox box = { max_w, 0, TXT_LEFT };
    TextMetrics m = text_measure(s, &st, &box);
    float nat = text_line_height(&st);
    if (m.lines <= 1) {
        if (draw) text_draw(s, &st, &box, x, y, col);
        return nat;
    }
    float lh = 24 * 2.0f * T.s.textScale;
    float top = nat > 0 ? (lh - nat) * m.ascent / nat : 0;
    st.line_h = lh;
    if (draw) text_draw(s, &st, &box, x, y - top, col);
    return (m.lines - 1) * lh + nat;
}

/* The sign-in page's building blocks (login.c),: a numbered step (24 dp circle accentLight 0.18,
 * the digit 11 sp ExtraBold, the text 13 sp beside it), a pill (glass 0.08, RoundedCornerShape(50)) and code tiles
 * (surfaceHigh, r 6 dp, one per character). Each returns its height. */
#define STEP_D dp(24)
#define STEP_GAP dp(10)
#define TILE_W dp(34)
#define TILE_GAP dp(6)

static float step(int n, const char *text, float x, float y, float w, int draw)
{
    TextStyle ts = inter(13, FW_REGULAR);
    TextBox tb = { w - STEP_D - STEP_GAP, 0, TXT_LEFT };
    TextMetrics tm = text_measure(text, &ts, &tb);
    float h = tm.h > STEP_D ? tm.h : STEP_D;
    if (!draw) return h;
    float cy = y + h / 2;
    gfx_circle(x + STEP_D / 2, cy, STEP_D / 2, argb_fade(T.c.accentLight, 0.18f));
    char digit[4];
    snprintf(digit, sizeof digit, "%d", n);
    TextStyle ds = inter(11, FW_EXTRABOLD);
    TextMetrics dm = text_measure(digit, &ds, NULL);
    text_draw(digit, &ds, NULL, x + STEP_D / 2 - dm.w / 2, cy - dm.h / 2, T.c.accentLight);
    text_draw(text, &ts, &tb, x + STEP_D + STEP_GAP, cy - tm.h / 2, T.c.text);
    return h;
}

/* the address as a chip: accentLight 16 sp Bold on glass 0.08, 14 x 7 dp padding */
static float url_chip(const char *url, float x, float y, float max_w, int draw)
{
    TextStyle us = inter(16, FW_BOLD);
    TextBox one = { max_w - 2 * dp(14), 1, TXT_LEFT };
    TextMetrics m = text_measure(url, &us, &one);
    float h = text_line_height(&us) + 2 * dp(7);
    if (draw) {
        float w = m.w + 2 * dp(14);
        gfx_rrect(rectf(x, y, w, h), h / 2, glass(0.08f));
        text_draw(url, &us, &one, x + dp(14), y + dp(7), T.c.accentLight);
    }
    return h;
}

/* the PIN: a small label, then one tile per digit (the sign-in code's tiles, larger: 34 dp, 22 sp ExtraBold) */
static float pin_tiles(const char *pin, float x, float y, int draw)
{
    TextStyle ls = inter(11, FW_SEMIBOLD), cs = inter(22, FW_EXTRABOLD);
    char label[32];
    TRF(label, sizeof label, S_companion_pin, TA_S(""));   /* "PIN %1$s" without the number: the word alone */
    char *l = label;
    while (*l == ' ') l++;
    for (size_t k = strlen(l); k && l[k - 1] == ' '; k--) l[k - 1] = 0;
    float lh = text_line_height(&ls), th = text_line_height(&cs) + 2 * dp(8);
    if (!draw) return lh + dp(6) + th;
    text_draw(l, &ls, NULL, x, y, T.c.textMuted);
    y += lh + dp(6);
    for (const char *p = pin; *p; p++) {
        char ch[2] = { *p, 0 };
        gfx_rrect(rectf(x, y, TILE_W, th), rad(RAD_S), T.c.surfaceHigh);
        TextMetrics m = text_measure(ch, &cs, NULL);
        text_draw(ch, &cs, NULL, x + (TILE_W - m.w) / 2, y + dp(8), T.c.text);
        x += TILE_W + TILE_GAP;
    }
    return lh + dp(6) + th;
}

/* how long the offer lasts, as the sign-in page's status pill: a 7 dp accent dot and 11 sp textMedium */
static float status_pill(const char *text, float x, float y, float max_w, int draw)
{
    TextStyle ps = inter(11, FW_REGULAR);
    TextBox pb = { max_w - dp(12) - dp(7) - dp(8) - dp(12), 0, TXT_LEFT };
    TextMetrics pm = text_measure(text, &ps, &pb);
    float inner = pm.h > dp(7) ? pm.h : dp(7), h = inner + 2 * dp(7);
    if (draw) {
        float w = dp(12) + dp(7) + dp(8) + pm.w + dp(12);
        gfx_rrect(rectf(x, y, w, h), h / 2, glass(0.08f));
        gfx_circle(x + dp(12) + dp(3.5f), y + h / 2, dp(3.5f), T.c.accentLight);
        text_draw(text, &ps, &pb, x + dp(12) + dp(7) + dp(8), y + (h - pm.h) / 2, T.c.textMedium);
    }
    return h;
}

static float column(const Pair *p, float x, float y, int draw)
{
    const float w = dp(380), gap = dp(12);
    TextStyle title = inter(24, FW_EXTRABOLD), body = inter(14, FW_REGULAR);
    float y0 = y;
    y += block(tr(S_settings_companion_pair), &title, w, x, y, T.c.text, draw) + dp(16);
    if (!p->offer) {
        y += block(tr(S_companion_no_network), &body, w, x, y, T.c.textMedium, draw);
        return y - y0;
    }
    static const int steps[3] = { S_companion_pair_step_1, S_companion_pair_step_2, S_companion_pair_step_3 };
    for (int i = 0; i < 3; i++) y += step(i + 1, tr(steps[i]), x, y, w, draw) + STEP_GAP;
    /* the address and the PIN belong to step 3: indented under its text */
    float ix = x + STEP_D + STEP_GAP, iw = w - STEP_D - STEP_GAP;
    y += url_chip(p->base, ix, y, iw, draw) + gap;
    y += pin_tiles(p->pin, ix, y, draw) + dp(20);
    y += status_pill(tr(S_companion_qr_valid), x, y, w, draw);
    return y - y0;
}

static void pair_draw(Screen *s)
{
    Pair *p = s->st;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    gfx_tag("pair");
    gfx_scrim(0xCC000000u);
    const float pad = dp(32), box = dp(240), gap = dp(32), col_w = dp(380);
    float ch = column(p, 0, 0, 0);
    float qr_w = p->offer ? box + gap : 0;
    float inner_h = p->offer && box > ch ? box : ch;
    float pw = pad + qr_w + col_w + pad, ph = pad + inner_h + pad;
    float px = (SCREEN_W - pw) / 2, py = (SCREEN_H - ph) / 2;
    gfx_rrect(rectf(px, py, pw, ph), rad(RAD_L), T.c.surface);
    if (p->offer) {
        float bx = px + pad, by = py + pad + (inner_h - box) / 2;
        gfx_rrect(rectf(bx, by, box, box), rad(RAD_M), 0xFFFFFFFFu);
        w_qr_ex(p->url, bx + (box - dp(224)) / 2, by + (box - dp(224)) / 2, dp(224), 512, 1);
        gfx_tag("pair");
    }
    column(p, px + pad + qr_w, py + pad + (inner_h - ch) / 2, 1);
    gfx_tag(NULL);
}

const ScreenDef pair_def = {
    "pair", sizeof(Pair), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    pair_enter, NULL, NULL, NULL, pair_key, NULL, pair_tick, pair_draw, NULL, NULL
};
REGISTER_SCREEN(pair_def);

REGISTER_ROUTE(NAV_PAIR, pair_route, 10);
void pair_route(const struct NavArg *a)
{
    (void)a;
    nav_push(&pair_def, NULL);
}

/* ---- Companion.onPaired: the toast on every pairing ---- */

static void on_companion(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)ud;
    if (a != 1) return;
    char t[256];
    TRF(t, sizeof t, S_companion_phone_connected, TA_S(data ? (const char *)data : "?"));
    toast_system(t);
}

REGISTER_INIT(pair_init, INIT_SCREENS + 30);
int pair_init(void)
{
    app_listen(EV_COMPANION, on_companion, NULL);
    return 0;
}

#ifdef SHRUG_DESKTOP
/* pair_url_is "<prefix>": the open pairing screen encodes an address starting with prefix ("" = no offer shown) */
REGISTER_TD("pair_url_is", td_pair_url_is);
int td_pair_url_is(const char *args)
{
    char *av[1], buf[300];
    Screen *s = nav_find(&pair_def);
    if (!s || td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("pair_url_is: no pairing screen"); return 1; }
    const Pair *p = s->st;
    if (!av[0][0] ? p->offer : (!p->offer || strncmp(p->url, av[0], strlen(av[0])))) {
        td_fail("pair_url_is: \"%s\", expected \"%s...\"", p->offer ? p->url : "", av[0]);
        return 1;
    }
    return 0;
}

/* pair_label "<user agent>": as if a phone with that user agent had just paired (the toast of Companion.onPaired) */
REGISTER_TD("pair_toast", td_pair_toast);
int td_pair_toast(const char *args)
{
    char *av[1], buf[300];
    if (td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("pair_toast: <label>"); return 1; }
    char *d = malloc(strlen(av[0]) + 1);
    if (d) strcpy(d, av[0]);
    app_emit(EV_COMPANION, 1, d, d ? free : NULL);
    return 0;
}
#endif
