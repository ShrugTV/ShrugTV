/*
 * The sign-in page (P19; login_misc.md 2.1-2.4; Android LoginActivity.kt:80-239).
 *
 * NAV_LOGIN pushes it (home hero "Sign in", nav "Profile" when not signed in, settings "Account"). The device-code
 * loop is account.h's step machine (P13): it runs while the page is visible (enter/resume start it, pause/leave
 * cancel it; Android onStart/onStop, so coming back starts over with a new code). DF_DONE closes the page with
 * nav_pop_result(LOGIN_RESULT_OK); Back closes it with LOGIN_RESULT_CANCELLED and the caller stays as it was. No
 * other key does anything and nothing is focusable.
 *
 * Look (1920 x 1080, everything in Inter as Android names it): a Row spacedBy(70 dp, centre) of a 360 dp column and
 * the 280 dp code card, both centred vertically: header (app name 12 sp SemiBold accentLight, title 28 sp ExtraBold,
 * intro 12 sp / 18 sp line height textMuted), 3 numbered steps (24 dp circles accentLight 0.18), the status pill
 * (glass 0.08, 7 dp dot, 11 sp textMedium, "Code valid for n more min" while waiting); the card (Surface, r 16 dp,
 * 1 dp glass 0.08 border, padding 20 dp): one 25 dp box per code letter (SurfaceHigh, r 6 dp, 17 sp ExtraBold), the
 * QR 150 dp on white r 10 dp (QrCode.generate(uri, 150 dp, margin 4)), the scan hint 11 sp textMuted.
 */
#include "account.h"
#include "app.h"
#include "gfx.h"
#include "keys.h"
#include "log.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "utf.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* widgets.c, requested for widgets.h in cr_P10.md 2 (declared locally until the integrator appends it) */
void w_qr_ex(const char *text, float x, float y, float size_px, int bitmap_px, int margin);

/* nav_pop_result codes of this page (RESULT_OK / RESULT_CANCELED of the activity) */
enum { LOGIN_RESULT_CANCELLED = 0, LOGIN_RESULT_OK = 1 };

typedef struct {
    DeviceFlow df;                /* what is drawn */
    int running;                  /* the step machine was started by this page */
    int close_posted;
} Login;

extern const ScreenDef login_def;

#ifdef SHRUG_DESKTOP
static int fake_on;               /* testdrive: a fixed flow state instead of account.h's */
static DeviceFlow fake_df;
#endif

static void flow_state(DeviceFlow *out)
{
#ifdef SHRUG_DESKTOP
    if (fake_on) { *out = fake_df; return; }
#endif
    acc_login_state(out);
}

static void flow_start(Login *st)
{
#ifdef SHRUG_DESKTOP
    if (fake_on) return;
#endif
    if (st->running) return;
    acc_login_start();
    st->running = 1;
}

static void flow_stop(Login *st)
{
    if (!st->running) return;
    acc_login_cancel();
    st->running = 0;
}

/* status resource of the pill (LoginActivity's `status`) */
static StrId status_id(DeviceFlowStatus s)
{
    switch (s) {
    case DF_WAITING: case DF_SLOW_DOWN: return S_login_status_waiting;
    case DF_DENIED: return S_login_status_denied;
    case DF_EXPIRED: return S_login_status_expired;
    case DF_ERROR: return S_login_status_unreachable;
    case DF_DONE: return S_login_status_signed_in;
    default: return S_login_status_requesting;
    }
}

/* the status dot: a failure red, an expired code amber, waiting and the rest the accent, so "Twitch unreachable" no
 * longer looks like "waiting for approval" */
static Argb status_dot(DeviceFlowStatus s)
{
    switch (s) {
    case DF_ERROR: case DF_DENIED: return W_DANGER;
    case DF_EXPIRED: return 0xFFF5A524u;
    default: return T.c.accentLight;
    }
}

static void status_text(const DeviceFlow *df, char *out, size_t n)
{
    StrId id = status_id(df->status);
    if (id == S_login_status_waiting && df->user_code[0]) {
        char rest[96];
        TRF(rest, sizeof rest, S_login_code_valid, TA_D(df->remaining_min < 0 ? 0 : df->remaining_min));
        snprintf(out, n, "%s %s", tr(id), rest);
    } else {
        snprintf(out, n, "%s", tr(id));
    }
}

static void close_page(void *ud)
{
    unsigned gen = (unsigned)(uintptr_t)ud;
    Screen *t = nav_top();
    if (t && t->gen == gen) nav_pop_result(LOGIN_RESULT_OK, NULL);
}

static void lg_enter(Screen *s, const void *arg)
{
    (void)arg;
    Login *st = s->st;
    flow_start(st);
    flow_state(&st->df);
}

static void lg_leave(Screen *s) { flow_stop(s->st); }
static void lg_pause(Screen *s) { flow_stop(s->st); }

static void lg_resume(Screen *s)
{
    Login *st = s->st;
    flow_start(st);
    flow_state(&st->df);
}

/* the desktop app (keyboard profile: the Windows app; a drive script with "input_profile keyboard") signs in on the
 * same PC: a button opens the activation page with the code, step 3 names the app, not the TV */
static int pc_link(void)
{
#ifdef SHRUG_DESKTOP
    return keys_profile() == KP_KEYBOARD;
#else
    return 0;
#endif
}

static int lg_key(Screen *s, const KeyEv *k)
{
    /* the only element: OK or a click opens the activation page in the default browser */
    Login *lg = s->st;
    if (pc_link() && k->code == K_OK && k->act == KA_DOWN && lg->df.verification_uri[0]) {
        if (SDL_OpenURL(lg->df.verification_uri) != 0) LOGW("Login", "cannot open the browser: %s", SDL_GetError());
        else LOGI("Login", "activation page opened in the browser");
        return 1;
    }
    if (k->code == K_BACK && k->act == KA_DOWN) {
        nav_pop_result(LOGIN_RESULT_CANCELLED, NULL);
        return 1;
    }
    return 1;                     /* a full page: nothing below reacts */
}

static int lg_tick(Screen *s, Uint32 now)
{
    (void)now;
    Login *st = s->st;
    DeviceFlow d;
    flow_state(&d);
    int changed = d.status != st->df.status || d.remaining_min != st->df.remaining_min ||
                  strcmp(d.user_code, st->df.user_code) || strcmp(d.verification_uri, st->df.verification_uri);
    st->df = d;
    if (d.status == DF_DONE && !st->close_posted) {
        /* "Signed in." shows for the instant until the page closes */
        st->close_posted = 1;
        st->running = 0;
        app_post(close_page, (void *)(uintptr_t)s->gen);
    }
    return changed;
}

/* ---- drawing ---- */

static TextStyle inter(float sp, int weight)
{
    TextStyle t = text_style(sp, weight);
    t.family = FONT_INTER;
    return t;
}

static const TextBox ONE_LINE = { 0, 1, TXT_LEFT };

/* Android's Texts wrap inside the 360 dp column and the 280 dp card (Turkish step 1, French scan hint, Russian
 * statuses are wider than one line); every text of the page gets the width Compose gives it. */
static const float STEP_TEXT_W = 360 - 24 - 10;                 /* column - circle - spacedBy(10) */
static const float PILL_TEXT_W = 360 - 12 - 7 - 8 - 12;         /* column - padding - dot - spacedBy(8) - padding */
static const float CARD_TEXT_W = 280 - 2 * 20;                  /* card - padding(20) */

static void draw_step(const char *digit, const char *text, float x, float y, float h)
{
    float cy = y + h / 2;
    gfx_circle(x + dp(12), cy, dp(12), argb_fade(T.c.accentLight, 0.18f));
    TextStyle ds = inter(11, FW_EXTRABOLD);
    TextMetrics dm = text_measure(digit, &ds, &ONE_LINE);
    text_draw(digit, &ds, &ONE_LINE, x + dp(12) - dm.w / 2, cy - dm.h / 2, T.c.accentLight);
    TextStyle ts = inter(12, FW_REGULAR);
    TextBox tb = { dp(STEP_TEXT_W), 0, TXT_LEFT };
    TextMetrics tm = text_measure(text, &ts, &tb);
    text_draw(text, &ts, &tb, x + dp(24) + dp(10), cy - tm.h / 2, T.c.text);
}

static void draw_column(const DeviceFlow *df)
{
    const float x = (SCREEN_W - dp(360 + 70 + 280)) / 2, w = dp(360);
    TextStyle an = inter(12, FW_SEMIBOLD), ti = inter(28, FW_EXTRABOLD), in = inter(12, FW_REGULAR);
    in.line_h = (float)sp_px(18);
    TextStyle st = inter(12, FW_REGULAR), ps = inter(11, FW_REGULAR);
    TextBox wrap = { w, 0, TXT_LEFT }, step_box = { dp(STEP_TEXT_W), 0, TXT_LEFT };
    TextBox pill_box = { dp(PILL_TEXT_W), 0, TXT_LEFT };
    int pc = pc_link();
    const char *steps[3] = { tr(S_login_step_1), tr(S_login_step_2), tr(pc ? S_login_step_3_pc : S_login_step_3) };
    ButtonSpec ob = { 0 };
    ob.label = tr(S_login_open_browser);
    ob.icon = IC_NONE;
    ob.kind = BTN_PRIMARY;
    ob.bold = 1;
    float h_btn = pc && df->verification_uri[0] ? dp(16) + dp(40) : 0;
    char status[256];
    status_text(df, status, sizeof status);

    /* heights first: the column is centred vertically */
    float h_an = text_measure(tr(S_app_name), &an, &wrap).h;
    float h_ti = text_measure(tr(S_login_title), &ti, &wrap).h;
    float h_in = text_measure(tr(S_login_intro), &in, &wrap).h;
    float h_header = h_an + dp(6) + h_ti + dp(6) + h_in;
    float h_step[3], h_steps = 2 * dp(10);
    for (int i = 0; i < 3; i++) {
        float th = text_measure(steps[i], &st, &step_box).h;
        h_step[i] = th > dp(24) ? th : dp(24);
        h_steps += h_step[i];
    }
    TextMetrics pm = text_measure(status, &ps, &pill_box);
    float pill_inner = pm.h > dp(7) ? pm.h : dp(7);
    float h_pill = pill_inner + 2 * dp(7);
    float y = (SCREEN_H - (h_header + dp(20) + h_steps + dp(20) + h_pill + h_btn)) / 2;

    text_draw(tr(S_app_name), &an, &wrap, x, y, T.c.accentLight);
    y += h_an + dp(6);
    text_draw(tr(S_login_title), &ti, &wrap, x, y, T.c.text);
    y += h_ti + dp(6);
    text_draw(tr(S_login_intro), &in, &wrap, x, y, T.c.textMuted);
    y += h_in + dp(20);
    static const char *digits[3] = { "1", "2", "3" };
    for (int i = 0; i < 3; i++) {
        draw_step(digits[i], steps[i], x, y, h_step[i]);
        y += h_step[i] + dp(10);
    }
    y += dp(20) - dp(10);

    /* status pill: RoundedCornerShape(50), as wide as its content */
    float pw = dp(12) + dp(7) + dp(8) + pm.w + dp(12);
    gfx_rrect(rectf(x, y, pw, h_pill), h_pill / 2, glass(0.08f));
    gfx_circle(x + dp(12) + dp(3.5f), y + h_pill / 2, dp(3.5f), status_dot(df->status));
    text_draw(status, &ps, &pill_box, x + dp(12) + dp(7) + dp(8), y + (h_pill - pm.h) / 2, T.c.textMedium);
    if (h_btn > 0) w_button(fid(&login_def, 'o', 0), &ob, x, y + h_pill + dp(16), 1, 0);
}

static void draw_card(const DeviceFlow *df)
{
    const float x = (SCREEN_W - dp(360 + 70 + 280)) / 2 + dp(360 + 70), w = dp(280);
    TextStyle cs = inter(17, FW_EXTRABOLD), hs = inter(11, FW_REGULAR);
    const char *code = df->user_code[0] ? df->user_code : "\xE2\x80\xA6";   /* "…" while there is no code */
    float h_letter = text_measure(code, &cs, &ONE_LINE).h;
    float h_box = h_letter + 2 * dp(6);
    /* every line centred under the code (Android starts them all at the left edge of the longest) */
    TextBox hb = { dp(CARD_TEXT_W), 0, TXT_CENTER };
    TextMetrics hm = text_measure(tr(S_login_scan_hint), &hs, &hb);
    float h = dp(20) + h_box + dp(14) + dp(150) + dp(14) + hm.h + dp(20);
    float y = (SCREEN_H - h) / 2;

    Rectf card = rectf(x, y, w, h);
    gfx_rrect(card, rad(16), T.c.surface);
    gfx_rrect_stroke(card, rad(16), dp(1), glass(0.08f));

    /* code letters: one 25 dp box per character, spacedBy(5 dp), the row centred */
    int n = 0;
    for (const char *p = code; *p; ) { utf8_next(&p); n++; }
    float row_w = n * dp(25) + (n > 1 ? (n - 1) * dp(5) : 0);
    float bx = x + (w - row_w) / 2, by = y + dp(20);
    for (const char *p = code; *p; ) {
        const char *start = p;
        utf8_next(&p);
        char ch[8];
        size_t len = (size_t)(p - start) < sizeof ch - 1 ? (size_t)(p - start) : sizeof ch - 1;
        memcpy(ch, start, len);
        ch[len] = 0;
        gfx_rrect(rectf(bx, by, dp(25), h_box), rad(6), T.c.surfaceHigh);
        TextMetrics lm = text_measure(ch, &cs, &ONE_LINE);
        text_draw(ch, &cs, &ONE_LINE, bx + (dp(25) - lm.w) / 2, by + dp(6), T.c.text);
        bx += dp(25) + dp(5);
    }

    /* QR: white box r 10 dp; the bitmap (white quiet zone of 4 modules) fills it inside the rounded clip */
    float qx = x + (w - dp(150)) / 2, qy = by + h_box + dp(14), q = dp(150), r = rad(10);
    gfx_rrect(rectf(qx, qy, q, q), r, 0xFFFFFFFFu);
    if (df->verification_uri[0]) {
        /* two clipped draws form the box without its corners (the corner squares are quiet zone, white anyway) */
        gfx_push_clip(rectf(qx + r, qy, q - 2 * r, q));
        w_qr_ex(df->verification_uri, qx, qy, q, (int)q, 4);
        gfx_pop_clip();
        gfx_push_clip(rectf(qx, qy + r, q, q - 2 * r));
        w_qr_ex(df->verification_uri, qx, qy, q, (int)q, 4);
        gfx_pop_clip();
    }
    text_draw(tr(S_login_scan_hint), &hs, &hb, x + (w - hb.max_w) / 2, qy + q + dp(14), T.c.textMuted);
}

static void lg_draw(Screen *s)
{
    Login *st = s->st;
    gfx_tag("login");
    /* plain Background, not the theme's page background */
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), T.c.background);
    draw_column(&st->df);
    draw_card(&st->df);
    gfx_tag(NULL);
}

/* Android: a 500 ms cross-fade (res/transition/activity_fade.xml); the kernel fades every TRANS_* page in 160 ms (scr.c,
 *) */
const ScreenDef login_def = {
    "login", sizeof(Login), SCR_OPAQUE | SCR_OK_ON_DOWN, TRANS_FADE, TRANS_FADE,
    lg_enter, lg_leave, lg_pause, lg_resume, lg_key, NULL, lg_tick, lg_draw, NULL, NULL
};
REGISTER_SCREEN(login_def);

REGISTER_ROUTE(NAV_LOGIN, login_route, 10);
void login_route(const struct NavArg *a)
{
    (void)a;
    Screen *t = nav_top();
    if (t && t->def == &login_def) return;
    nav_push(&login_def, NULL);
}

#ifdef SHRUG_DESKTOP
/* ---- testdrive (PC build) ---- */

/* login_fake <requesting|waiting|denied|expired|error|done|off> [code] [uri] [min]: a fixed flow state for shots */
REGISTER_TD("login_fake", td_login_fake);
int td_login_fake(const char *args)
{
    char *av[4], buf[400];
    int n = td_args(args, av, 4, buf, sizeof buf);
    if (n < 1) { td_fail("login_fake: usage login_fake <status> [code] [uri] [min]"); return 1; }
    static const char *names[] = { "idle", "requesting", "waiting", "slow_down", "denied", "expired", "error", "done" };
    if (!strcmp(av[0], "off")) { fake_on = 0; return 0; }
    int st = -1;
    for (int i = 0; i < COUNT_OF(names); i++)
        if (!strcmp(av[0], names[i])) st = i;
    if (st < 0) { td_fail("login_fake: unknown status %s", av[0]); return 1; }
    fake_on = 1;
    fake_df.status = (DeviceFlowStatus)st;
    snprintf(fake_df.user_code, sizeof fake_df.user_code, "%s", n > 1 && strcmp(av[1], "-") ? av[1] : "");
    snprintf(fake_df.verification_uri, sizeof fake_df.verification_uri, "%s", n > 2 && strcmp(av[2], "-") ? av[2] : "");
    fake_df.remaining_min = n > 3 ? atoi(av[3]) : 0;
    app_dirty();
    return 0;
}

/* login_text "<expected pill text>": the status pill as composed now */
REGISTER_TD("login_status_is", td_login_status_is);
int td_login_status_is(const char *args)
{
    char *av[2], buf[300], got[256];
    extern const ScreenDef login_def;
    Screen *s = nav_find(&login_def);
    if (!s || td_args(args, av, 2, buf, sizeof buf) < 1) { td_fail("login_status_is: no login page"); return 1; }
    status_text(&((Login *)s->st)->df, got, sizeof got);
    if (strcmp(got, av[0])) { td_fail("login_status_is: \"%s\", expected \"%s\"", got, av[0]); return 1; }
    return 0;
}

#endif
