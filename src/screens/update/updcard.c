/*
 * The update card: downloads, checks and installs the version the user chose with "Install
 * now" in the update notice (update.c), and says what it does. Nothing here starts by itself.
 *
 *   permit   Android only, when "Install unknown apps" is off for ShrugTV: the system page opens; back from it the
 *            card goes on by itself when the switch is on, else "Try again" opens the page once more
 *   load     percent, bar and "Cancel"; the download and its checks run as one background job (updget.c)
 *   hand     checked and given to the system. Windows: the setup runs, the app ends and the setup opens it again.
 *            Android: the system asks the user, its answer comes back as update_card_answer
 *   error    what went wrong, with "Try again" and the way by hand: on Android the QR code of the release page, on
 *            Windows "Open in browser"
 *
 * Never over the player: the card opens only from the notice, and a stream that starts above it (phone page, Home
 * Assistant, a link) ends the update when the download is done, the notice comes again later.
 * Look: the confirmation card of dialog.c; with the QR code the card of followqr.c.
 */
#include "update.h"

#ifdef UPDATE_IN_APP
#include "app.h"
#include "dialog.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "icons_ids.h"
#include "jobs.h"
#include "keys.h"
#include "log.h"
#include "player.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "updget.h"
#include "updinst.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "Update"
#define QUIT_MS 1500            /* the sentence of "hand" stays readable while the setup unpacks itself */

typedef enum { UC_PERMIT, UC_LOAD, UC_HAND, UC_ERROR } Phase;

/* one job after the other: the download, then the hand-over. Owned by the job until its done() */
typedef struct {
    UpgState st;
    unsigned gen;               /* the card that waits for it */
    int hand_over;
    char base[200], name[80];
    UpgResult rc;
    int inst_rc;
    unsigned char sha[32];
    char err[200];
} Work;

typedef struct {
    char version[32];
    Phase phase;
    int focus;
    Work *work;                 /* the running job, NULL = none */
    char error[320];
} Card;

typedef enum { BT_RETRY, BT_BROWSER, BT_CLOSE, BT_CANCEL } Button;

static const ScreenDef updcard_def;     /* not registered: only the notice opens it, no link and no phone page */

static void begin(Screen *s);

/* ---- the job ---- */

static void redraw(void *ud) { (void)ud; app_dirty(); }
static void on_piece(void *ud) { (void)ud; app_post(redraw, NULL); }        /* worker thread, about once a second */

static void work_run(void *ud)
{
    Work *w = ud;
    if (w->hand_over) w->inst_rc = updinst_start(w->sha, w->err, sizeof w->err);
    else w->rc = upg_fetch(w->base, w->name, update_pubkey(), updinst_path(), &w->st, w->sha);
}

static void quit_now(void *ud) { (void)ud; app_quit(); }

static void fail(Screen *s, const char *text)
{
    Card *c = s->st;
    snprintf(c->error, sizeof c->error, "%s", text);
    c->phase = UC_ERROR;
    c->focus = 0;
    app_dirty();
}

static const char *reason(UpgResult r)
{
    switch (r) {
    case UPG_NO_FILE: return tr(S_webos_updcard_no_file);
    case UPG_SIGNATURE: return tr(S_webos_updcard_signature);
    case UPG_CHECKSUM: return tr(S_update_bad_checksum);
    case UPG_DISK: return tr(S_webos_updcard_disk);
    default: return tr(S_update_download_failed);
    }
}

static void work_done(void *ud, int dropped)
{
    Work *w = ud;
    Screen *s = nav_find(&updcard_def);
    if (s && s->gen != w->gen) s = NULL;
    if (s) ((Card *)s->st)->work = NULL;
    if (w->hand_over) {
#ifdef SHRUG_WINDOWS
        /* the setup waits for the end of this process, so nothing may keep it now */
        if (!w->inst_rc) app_timer(QUIT_MS, quit_now, NULL);
#else
        (void)quit_now;
#endif
        if (w->inst_rc) {
            char text[320];
            LOGW(TAG, "The system did not take the update: %s", w->err);
            updinst_drop();
            TRF(text, sizeof text, S_update_install_failed, TA_S(w->err));
            if (s) fail(s, text);
        }
        free(w);
        return;
    }
    if (dropped || !s || w->rc != UPG_OK) {
        if (w->rc == UPG_OK) updinst_drop();                /* closed in the last moment */
        if (!dropped && s) fail(s, reason(w->rc));
        free(w);
        return;
    }
    if (s != nav_top() || player_is_open()) {               /* something else took the screen: not now */
        LOGI(TAG, "The app is in use, the update waits");
        updinst_drop();
        free(w);
        if (s == nav_top()) nav_pop();
        else nav_close(s);
        return;
    }
    Card *c = s->st;
    c->phase = UC_HAND;
    c->focus = 0;
    w->hand_over = 1;
    if (jobs_submit(JP_VISIBLE, s->gen, "updcard", work_run, work_done, w)) c->work = w;
    else { free(w); fail(s, tr(S_update_download_failed)); }
    app_dirty();
}

/* ---- the card ---- */

static void ask_permission(Screen *s)
{
    Card *c = s->st;
    c->phase = UC_PERMIT;
    c->focus = 0;
    update_expect_return();                                 /* Android may end the app when the switch is turned */
    if (!updinst_permit()) fail(s, tr(S_update_permission_unavailable));
    app_dirty();
}

static void begin(Screen *s)
{
    Card *c = s->st;
    if (c->work) return;
    if (!updinst_allowed()) { ask_permission(s); return; }
    Work *w = calloc(1, sizeof *w);
    c->phase = UC_LOAD;
    c->focus = 0;
    app_dirty();
    if (w) {
        w->gen = s->gen;
        w->st.progress = on_piece;
        w->rc = UPG_CANCELLED;
        snprintf(w->base, sizeof w->base, "%s/download/v%s/", UPDATE_RELEASES, c->version);
        if (updinst_name(c->version, w->name, sizeof w->name) &&
            jobs_submit(JP_BACKGROUND, s->gen, "updcard", work_run, work_done, w)) {
            c->work = w;
            return;
        }
        free(w);
    }
    fail(s, tr(S_update_download_failed));
}

/* Android TV shows that page as a panel beside the app, which stays visible: no EV_FOREGROUND then, only the window
 * gets the focus back. */
static void go_on(void *ud)
{
    (void)ud;
    Screen *s = nav_find(&updcard_def);
    if (s && ((Card *)s->st)->phase == UC_PERMIT && updinst_allowed()) begin(s);
}

static int SDLCALL focus_watch(void *ud, SDL_Event *e)      /* Java's main thread */
{
    (void)ud;
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) app_post(go_on, NULL);
    return 0;
}

static int covers(void)
{
    Screen *t = nav_top();
    return t && t->def == &updcard_def;
}

static void card_enter(Screen *s, const void *arg)
{
    Card *c = s->st;
    focus_cover(covers);                                    /* the page beneath shows no focus (followqr.c) */
    snprintf(c->version, sizeof c->version, "%s", (const char *)arg);
    if (updinst_asks()) SDL_AddEventWatch(focus_watch, NULL);
    begin(s);
}

static void card_leave(Screen *s)
{
    Card *c = s->st;
    SDL_DelEventWatch(focus_watch, NULL);
    if (c->work) c->work->st.cancel = 1;                    /* its done() frees it */
}

static int card_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(covers);
    return 0;
}

static void card_event(Screen *s, int ev, int a, void *data)
{
    (void)s; (void)data;
    if (ev == EV_FOREGROUND && a) go_on(NULL);
}

void update_card_open(const char *version)
{
    if (!nav_find(&updcard_def)) nav_push(&updcard_def, version);
}

void update_card_answer(UpdInstAnswer what, const char *msg)
{
    char text[320];
    Screen *s = nav_find(&updcard_def);
    LOGI(TAG, "The installer answered: %s %s", what == UPDI_CANCELLED ? "cancelled" : "failed", msg);
    updinst_drop();
    if (!s || ((Card *)s->st)->phase != UC_HAND) return;
    if (what == UPDI_CANCELLED) snprintf(text, sizeof text, "%s", tr(S_webos_updcard_cancelled));
    else TRF(text, sizeof text, S_update_install_failed, TA_S(msg[0] ? msg : "?"));
    fail(s, text);
}

/* ---- buttons ---- */

static int buttons(const Card *c, Button out[3])
{
    int n = 0, sys = updinst_asks();
    switch (c->phase) {
    case UC_LOAD: out[n++] = BT_CANCEL; break;
    case UC_PERMIT: out[n++] = BT_RETRY; out[n++] = BT_CANCEL; break;
    case UC_HAND: if (sys) { out[n++] = BT_RETRY; out[n++] = BT_CLOSE; } break;
    case UC_ERROR:
        out[n++] = BT_RETRY;
        if (!sys) out[n++] = BT_BROWSER;
        out[n++] = BT_CLOSE;
        break;
    }
    return n;
}

static void press(Screen *s, Button b)
{
    switch (b) {
    case BT_RETRY: begin(s); break;
    case BT_BROWSER:
        if (SDL_OpenURL(UPDATE_RELEASES "/latest")) LOGW(TAG, "No browser for the release page: %s", SDL_GetError());
        nav_pop();
        break;
    case BT_CLOSE: case BT_CANCEL: nav_pop(); break;
    }
}

static int card_key(Screen *s, const KeyEv *k)
{
    Card *c = s->st;
    Button b[3];
    int n = buttons(c, b), step = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (k->code == K_BACK && k->act == KA_DOWN) nav_pop();
    else if (k->code == K_LEFT && step && c->focus > 0) { c->focus--; app_dirty(); }
    else if (k->code == K_RIGHT && step && c->focus < n - 1) { c->focus++; app_dirty(); }
    else if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK && c->focus < n) press(s, b[c->focus]);
    return 1;
}

/* ---- drawing ---- */

static float button_h(void)
{
    TextStyle ts = text_style(14, FW_MEDIUM);
    float h = text_line_height(&ts) + dp(20);
    return h > dp(40) ? h : dp(40);
}

static float para(const char *text, DlgTextKind kind, float w, float x, float y, Argb col, int draw)
{
    return dialog_para(text, kind, w, x, y, col, draw) + dp(10);
}

/* title, text, bar and buttons, w wide; returns the height */
static float column(Screen *s, float x, float y, float w, int draw)
{
    Card *c = s->st;
    char text[500];
    float y0 = y;
    Button b[3];
    int n = buttons(c, b), sys = updinst_asks();
    TRF(text, sizeof text, S_update_title, TA_S(c->version));
    y += para(text, DLG_TS_TITLE, w, x, y, T.c.text, draw);
    switch (c->phase) {
    case UC_PERMIT: y += para(tr(S_update_need_permission), DLG_TS_BODY, w, x, y, T.c.textMedium, draw); break;
    case UC_LOAD: {
        long got = c->work ? c->work->st.got : 0, total = c->work ? c->work->st.total : 0;
        float f = total > 0 ? (float)((double)got / total) : 0;
        if (total > 0 && got >= total) snprintf(text, sizeof text, "%s", tr(S_update_verifying));
        else TRF(text, sizeof text, S_update_downloading, TA_D(f * 100));
        y += para(text, DLG_TS_BODY, w, x, y, T.c.textMedium, draw);
        if (draw) w_progress(rectf(x, y, w, dp(4)), f, glass(0.25f), T.c.accent);
        y += dp(4) + dp(10);
        break;
    }
    case UC_HAND:
        y += para(tr(sys ? S_webos_updcard_system : S_webos_updcard_setup), DLG_TS_BODY, w, x, y, T.c.textMedium, draw);
        break;
    case UC_ERROR:
        y += para(c->error, DLG_TS_BODY, w, x, y, T.c.text, draw);
        if (sys) y += para(tr(S_update_hint), DLG_TS_BODY, w, x, y, T.c.textMuted, draw);
        else {
            snprintf(text, sizeof text, "%s %s", tr(S_webos_updcard_by_hand), UPDATE_RELEASES);
            y += para(text, DLG_TS_BODY, w, x, y, T.c.textMuted, draw);
        }
        break;
    }
    if (!n) return y - dp(10) - y0;
    y += dp(12);
    for (int i = 0; i < n && draw; i++) {
        static const StrId LABEL[] = { S_status_retry, S_login_open_browser, S_webos_whatsnew_close, S_dialog_cancel };
        ButtonSpec p;
        memset(&p, 0, sizeof p);
        p.label = tr(LABEL[b[i]]);
        p.icon = IC_NONE;
        p.kind = BTN_PLAIN;
        p.bold = b[i] == BT_RETRY;
        x += w_button(fid(s->st, 2, i), &p, x, y, c->focus == i, 0) + dp(10);
    }
    return y + button_h() - y0;
}

static void card_draw(Screen *s)
{
    Card *c = s->st;
    if (s == nav_top()) focus_cover_drawn();
    gfx_tag("updcard");
    gfx_scrim(0xB3000000u);
    int qr = c->phase == UC_ERROR && updinst_asks();
    const float pad = dp(qr ? 32 : 28), box = dp(220), gap = dp(32), w = qr ? dp(320) : dp(520) - 2 * pad;
    float h = column(s, 0, 0, w, 0), inner = qr && h < box ? box : h;
    float cw = 2 * pad + w + (qr ? box + gap : 0), ch = 2 * pad + inner;
    float x = (SCREEN_W - cw) / 2, y = (SCREEN_H - ch) / 2;
    dialog_card(rectf(x, y, cw, ch));
    x += pad;
    if (qr) {
        float by = y + pad + (inner - box) / 2;
        gfx_rrect(rectf(x, by, box, box), rad(12), 0xFFFFFFFFu);
        w_qr(UPDATE_RELEASES "/latest", x + dp(8), by + dp(8), dp(204));
        x += box + gap;
    }
    gfx_tag("updcard");
    column(s, x, y + pad + (inner - h) / 2, w, 1);
    gfx_tag(NULL);
}

static const ScreenDef updcard_def = {
    "updcard", sizeof(Card), SCR_OVERLAY | SCR_MODAL, TRANS_NONE, TRANS_NONE,
    card_enter, card_leave, NULL, NULL, card_key, NULL, card_tick, card_draw, card_event, NULL
};

#ifdef SHRUG_DESKTOP
/* testdrive "update_card_at <bytes> <total>": the running download shows that progress (for a picture while
 * "net_delay" holds the answers) */
REGISTER_TD("update_card_at", td_update_card_at);
int td_update_card_at(const char *td_args_)
{
    long got = 0, total = 0;
    Screen *s = nav_find(&updcard_def);
    Card *c = s ? s->st : NULL;
    if (!c || !c->work || sscanf(td_args_ ? td_args_ : "", "%ld %ld", &got, &total) != 2) {
        td_fail("update_card_at: no download runs");
        return 1;
    }
    c->work->st.got = got;
    c->work->st.total = total;
    app_dirty();
    return 0;
}

/* testdrive "update_card_say cancelled|failed <text>": the answer of Android's installer */
REGISTER_TD("update_card_say", td_update_card_say);
int td_update_card_say(const char *td_args_)
{
    char *av[2] = { 0 }, buf[300];
    if (td_args(td_args_ ? td_args_ : "", av, 2, buf, sizeof buf) < 1) return 1;
    update_card_answer(!strcmp(av[0], "cancelled") ? UPDI_CANCELLED : UPDI_FAILED, av[1] ? av[1] : "");
    return 0;
}
#endif
#endif
