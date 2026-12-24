/*
 * The home hero (P21; home.md 2, 3.1, 3.2, 5.1, 5.3; Android HomeScreen.kt L233-L323, HomeActivity.kt L149-L161,
 * L258-L262, L320-L411, HeroPreview.kt, NetImage.kt).
 *
 * The top 1920 x 680 px of the home screen: the hero stream's still picture (crop, placeholder #2A2340, 150 ms
 * cross-fade; sharper after a rest where no live preview follows), the baked gradient (backdrop.c) and the info block at
 * x 160 / y 72 with its four states (signed out, Twitch not reachable, loading / nobody live, the hero stream with
 * LIVE + stats, avatar, name, category, title and the buttons Watch / Go to channel / Multiview).
 *
 * EMBEDDED, NOT PUSHED. The hero is part of the home screen (P20): its picture lies under the rows and its buttons are
 * one zone of home's focus model. There is no contract header between the two packages, so the hero is a ScreenDef
 * named "hero" that the home screen hosts through scr.h/reg.h only (no include of a P21 header), with the protocol
 * home wrote down in docs/arch/P20.md ("Hero plug-in", EV_PKG(20, k)); docs/arch/archive/cr_P21.md repeats it:
 *
 *     const ScreenDef *hd = reg_screen_by_name("hero");       // NULL: no hero in this build
 *     Screen hs = { hd, calloc(1, hd->state_size), home->gen, home->depth, app_now() };
 *     hd->enter(&hs, NULL);                                    // leave(&hs) + free(hs.st) when home leaves
 *     hd->event(&hs, HERO_STATE, phase, err_text);             // inputs, synchronous, data valid during the call
 *     dirty |= hd->tick(&hs, now);  hd->draw(&hs);             // draw after the page background, before the rows
 *     if (hero_has_focus && hd->key(&hs, k)) return 1;         // 0 = not used: Down / Left / Up are home's
 *
 * Inputs: HERO_STATE (phase, error text), HERO_ROWS (visible rows flattened, a = still loading), HERO_CARD (focused
 * card, a = list scrolling), HERO_SCROLL, HERO_FOCUS, HERO_ACTIVE, HERO_LAYOUT. Outputs on the bus: HERO_RETRY ("Try again"),
 * HERO_FOCUSABLE (0 none, 1 a hero stream appeared = Android's focus request on Watch, 2 focusable without a request)
 * and this package's HERO_CHANGED (EV_PKG(21, 52), the new hero stream for P35's preview). dev_hero.c's host screen
 * "hero_host" is the reference embedding. The hero opens the player (Watch, Multiview), the channel page and the
 * sign-in page itself with nav_go.
 *
 * CPU rule: nothing is drawn while nothing changes. The uptime text changes once a minute (app_dirty_at on the exact
 * minute of the uptime, not Android's 15 s ticker), pictures arrive through img.c, the cross-fade animates through it.
 */
#include "accent.h"
#include "account.h"
#include "anim.h"
#include "app.h"
#include "backdrop.h"
#include "clock.h"
#include "emptystate.h"
#include "events.h"
#include "fmt.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "keys.h"
#include "model.h"
#include "channel.h"
#include "playstart.h"
#include "media.h"
#include "preview.h"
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

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- protocol ids: home's (docs/arch/P20.md "Hero plug-in"), plus HERO_CHANGED of this package ---- */
enum {
    HERO_STATE = EV_PKG(20, 0),       /* a: HERO_LOADING / HERO_SIGNED_IN / HERO_SIGNED_OUT / HERO_ERROR, data: text */
    HERO_ROWS = EV_PKG(20, 1),        /* a: 1 still loading; data: const ItemList * (visible rows, row order) */
    HERO_CARD = EV_PKG(20, 2),        /* a: 1 the row list scrolls; data: const Item * focused card */
    HERO_SCROLL = EV_PKG(20, 3),      /* a: 1 scrolling, 0 at rest */
    HERO_FOCUS = EV_PKG(20, 4),       /* a: 1 the hero gets the focus (first button), 0 it lost it */
    HERO_ACTIVE = EV_PKG(20, 5),      /* a: 1 home in front, 0 covered */
    HERO_LAYOUT = EV_PKG(20, 6),      /* a: y where the rows start; data: const int *, 1 = the layout "Cinema" */
    HERO_RETRY = EV_PKG(20, 50),      /* out: "Try again" */
    HERO_FOCUSABLE = EV_PKG(20, 51),  /* out: a 0 nothing focusable, 1 a hero stream appeared (focus request),
                                         2 focusable without a request (Sign in, Try again) */
    HERO_CHANGED = EV_PKG(21, 52)     /* out: data Item * copy of the new hero stream (freed by the bus) or NULL */
};
enum { HERO_LOADING = 0, HERO_SIGNED_IN = 1, HERO_SIGNED_OUT = 2, HERO_ERROR = 3 };

/* ---- geometry (px of the 1920 x 1080 frame; home.md 2.1, 3.1, 3.2) ---- */
#define HERO_W ((float)SCREEN_W)          /* the frame's width: wider in the Windows app */
#define HERO_H 680.0f                     /* HeroHeight 340 dp */
#define INFO_X 160.0f                     /* padding(start = 80 dp) */
#define INFO_Y 72.0f                      /* padding(top = 36 dp) */
#define INFO_W 880.0f                     /* width(440 dp) */
#define GAP 16.0f                         /* Arrangement.spacedBy(8 dp) */
#define BTN_GAP 28.0f                     /* 14 dp between the buttons: a lit one grows by 5 % a side (buttons B,
) and must not touch its neighbour */
#define AVATAR 72.0f                      /* 36 dp circle */
#define BTN_H 80.0f                       /* a button's height (widgets.c) */
#define TITLE_GAP 28.0f                   /* title to buttons: more than between the texts */
#define ROWS_Y 444                        /* where the rows start until the host says it (HERO_LAYOUT) */
#define BROWSE_UP 72.0f                   /* "Or look around without an account": this far above the rows */
#define PLACEHOLDER 0xFF2A2340u           /* HeroPreview.kt L122 */
#define SELECT_MS 250                     /* HERO_IDLE_MS */
#define FADE_MS 150                       /* cross-fade between two streams' pictures */
#define CIN_SELECT_MS 300                 /* Cinema: the picture is the whole page, so it changes more calmly */
#define CIN_FADE_MS 200
#define CIN_GAP 28.0f                     /* Cinema: buttons to the rows' top edge */
#define CIN_PIC_H 720                     /* Cinema: the picture's decoded height (16:9 at the frame's width) */
#define SHARP_MS 800                      /* rest before the still picture's 1280x720 version, as the preview's */
#define SCROLL_RETRY_MS 60                /* applyHero while the list scrolls */

typedef enum { M_HERO, M_SIGN_IN, M_ERROR, M_EMPTY } Mode;

typedef struct {
    int phase;                    /* HERO_LOADING .. HERO_ERROR */
    char err[256];
    ItemList rows;                /* visible rows, flattened (multiview partner) */
    Item hero;
    int has_hero;
    int selected;                 /* heroSelected: the user picked one, reloads keep it */
    Item pending;                 /* the focused stream card waiting for its 250 ms */
    int has_pending;
    AppTimer timer;
    int scrolling;
    int focused;                  /* the hero zone has the focus */
    int btn;                      /* focused button */
    int pressed;                  /* OK held on the focused button */
    int active;
    int rows_y;                   /* HERO_LAYOUT */
    int cinema;                   /* the picture over the whole frame, the texts right above the rows */
    int rows_loading;             /* HERO_ROWS a = 1: "Loading ..." instead of "nobody live" */
    int focusable;                /* what home was told last (HERO_FOCUSABLE) */
    long shown_min;               /* uptime minute last drawn (-1 none) */
    int sharp;                    /* this stream's still picture stays: its 1280x720 version is loaded and shown */
    Uint32 since;                 /* app_now() when this stream became the hero */
    Uint32 card_t;                /* app_now() of the last stream card focus (testdrive: dwell) */
} Hero;

extern const ScreenDef hero_def;

#ifdef SHRUG_DESKTOP
static Hero *td_last;             /* the instance drawn last (testdrive words) */
static int td_partner_n;          /* multiview: the partner found at the last press (1) or none (0) */
static char td_partner[64];
static Uint32 td_fade_t0;         /* app_now() of the first frame of a running cross-fade */
static int td_opened = -1;        /* the NavRoute the hero opened last (-1 none): the route, not the screen that
                                     serves it (legacy 0.6.x or a ported page), so the script holds for both */
#endif

static Mode mode(const Hero *st)
{
    if (st->phase == HERO_SIGNED_OUT) return M_SIGN_IN;
    if (st->phase == HERO_ERROR && !st->has_hero) return M_ERROR;
    if (!st->has_hero) return M_EMPTY;
    return M_HERO;
}

static int buttons(const Hero *st)
{
    switch (mode(st)) {
    case M_HERO: return media2_supported() ? 3 : 2;      /* Multiview needs a second video */
    case M_SIGN_IN: case M_ERROR: return 1;
    default: return 0;
    }
}

static void free_item(void *p) { free(p); }
static void wake(void *ud) { (void)ud; }

static long uptime_min(const Hero *st);
static void hero_dwell(Hero *st);

/* The hero becomes it (NULL = none). A new stream (other id) tells the host; none -> one asks for the focus. */
static void set_hero(Hero *st, const Item *it)
{
    int had = st->has_hero;
    int same = had && it && it->kind == st->hero.kind && !strcmp(it->id, st->hero.id) &&
               !strcmp(it->login, st->hero.login);
    if (it) {
        st->hero = *it;           /* fresh viewers / title of the same stream are taken over */
        st->has_hero = 1;
    } else {
        st->has_hero = 0;
    }
    st->shown_min = it ? uptime_min(st) : -1;   /* the frame app_dirty() asks for shows this minute */
    if (!same) {
        st->sharp = 0;
        st->since = app_now();
        if (it) app_timer(SHARP_MS + 5, wake, NULL);      /* hero_tick looks then */
    }
    if (!same && (had || it)) {
        Item *copy = NULL;
        if (it) {
            copy = malloc(sizeof *copy);
            if (copy) *copy = *it;
        }
        app_emit(HERO_CHANGED, it ? 1 : 0, copy, copy ? free_item : NULL);
    }
    if (!had && it) {
        st->btn = 0;              /* LaunchedEffect(Unit) { heroFocus.requestFocus() }: Watch */
        st->focusable = 1;
        app_emit(HERO_FOCUSABLE, 1, NULL, NULL);
    }
    int n = buttons(st);
    if (st->btn >= n) st->btn = n ? n - 1 : 0;
    /* another stream while Watch has the focus (the fresh row after the cached one): that one is prepared, not the
     * old one */
    if (!same && st->focused && st->active) hero_dwell(st);
    app_dirty();
}

/* Tells home when the hero's focusability changed (HERO_FOCUSABLE 0 / 2; 1 is set_hero's focus request). */
static void notify_focusable(Hero *st)
{
    int f = buttons(st) > 0;
    if (f == st->focusable) return;
    st->focusable = f;
    if (!f) st->focused = 0;
    app_emit(HERO_FOCUSABLE, f ? 2 : 0, NULL, NULL);
}

static const Item *first_stream(const ItemList *l)
{
    if (!l) return NULL;
    for (int i = 0; i < l->n; i++)
        if (l->v[i].kind == IT_STREAM) return &l->v[i];
    return NULL;
}

/* h's channel in the rows; from h's own row when it is there, so zapping in the player goes on along that row */
static const Item *same_channel(const ItemList *l, const Item *h)
{
    const Item *any = NULL;
    for (int i = 0; i < l->n; i++) {
        const Item *it = &l->v[i];
        if (it->kind != IT_STREAM || strcmp(it->login, h->login)) continue;
        if (it->row == h->row) return it;
        if (!any) any = it;
    }
    return any;
}

/* The rows are new. The stream the user picked stays, with the fresh numbers, as long as a row has its channel. Gone
 * from all of them (offline, hidden), the card waiting for its dwell takes over at once, else the first stream: the
 * hero went on showing, and Watch went on opening, a channel no row had. No live stream in
 * any row after a finished load: none. */
static void rows_changed(Hero *st)
{
    const Item *to = st->selected && st->has_hero ? same_channel(&st->rows, &st->hero) : NULL;
    const Item *next = st->has_pending ? same_channel(&st->rows, &st->pending) : NULL;
    if (!to || !next) {                   /* nothing to wait for: it is the hero now, or gone as well */
        st->has_pending = 0;
        if (st->timer) app_timer_cancel(st->timer);
        st->timer = 0;
    }
    if (!to) to = next;
    if (!to) {
        st->selected = 0;
        to = first_stream(&st->rows);
    }
    if (to || !st->rows_loading) set_hero(st, to);
}

/* applyHero: wait while the row list scrolls (the hero change redraws texts and picture mid-animation) */
static void on_select(void *ud)
{
    Hero *st = ud;
    st->timer = 0;
    if (!st->has_pending) return;
    if (st->scrolling) {
        st->timer = app_timer(SCROLL_RETRY_MS, on_select, st);
        return;
    }
    st->has_pending = 0;
#ifdef SHRUG_DESKTOP
    td_metric("hero_select_ms", (double)(app_now() - st->card_t));
#endif
    set_hero(st, &st->pending);
}

static void hero_enter(Screen *s, const void *arg)
{
    (void)arg;
    Hero *st = s->st;
    memset(st, 0, sizeof *st);
    st->active = 1;
    st->rows_y = ROWS_Y;
    st->shown_min = -1;
}

static void hero_leave(Screen *s)
{
    Hero *st = s->st;
    preview_want(s->gen, NULL, rectf(0, 0, 0, 0), 1);
    if (st->timer) app_timer_cancel(st->timer);
    st->timer = 0;
    items_free(&st->rows);
#ifdef SHRUG_DESKTOP
    if (td_last == st) td_last = NULL;
#endif
}

static void hero_dwell(Hero *st);

static void hero_event(Screen *s, int ev, int a, void *data)
{
    Hero *st = s->st;
    switch (ev) {
    case HERO_STATE:
        st->phase = a;
        snprintf(st->err, sizeof st->err, "%s", (a == HERO_ERROR || a == HERO_SIGNED_OUT) && data ? (const char *)data : "");
        /* LoggedOut / Error: HomeState(loginState) and hero = null (HomeActivity.kt L345-L351) */
        if (a == HERO_SIGNED_OUT || a == HERO_ERROR) {
            st->has_pending = 0;
            set_hero(st, NULL);
        }
        if (st->btn >= buttons(st)) st->btn = 0;
        notify_focusable(st);
        app_dirty();
        break;
    case HERO_ROWS: {
        const ItemList *l = data;
        st->rows_loading = a ? 1 : 0;
        items_free(&st->rows);
        if (l) items_copy(&st->rows, l);
        if (st->phase != HERO_SIGNED_OUT) rows_changed(st);
        notify_focusable(st);
        app_dirty();
        break;
    }
    case HERO_CARD: {
        const Item *it = data;
        st->scrolling = a ? 1 : 0;
        /* only stream cards report focus to the hero (Widgets.kt L96-L104, HomeScreen.kt L353-L356); signed out the
         * sign-in block stays above the rows everybody sees */
        if (!it || it->kind != IT_STREAM || st->phase == HERO_SIGNED_OUT) break;
        st->selected = 1;                 /* heroSelected is set at once, the hero after the rest */
        st->pending = *it;
        st->has_pending = 1;
        st->card_t = app_now();
        if (st->timer) app_timer_cancel(st->timer);
        st->timer = app_timer(st->cinema ? CIN_SELECT_MS : SELECT_MS, on_select, st);
        break;
    }
    case HERO_SCROLL:
        st->scrolling = a ? 1 : 0;
        break;
    case HERO_FOCUS:
        st->focused = a && buttons(st) > 0;
        st->btn = 0;
        st->pressed = 0;
        hero_dwell(st);
        app_dirty();
        break;
    case HERO_ACTIVE:
        st->active = a ? 1 : 0;
        break;
    case HERO_LAYOUT:
        st->rows_y = a;
        st->cinema = data && *(const int *)data;
        app_dirty();
        break;
    default:
        break;
    }
}

/* Watch focused on a live stream: prepare its start like a focused card does (ps_dwell). Without it the hero, the
 * app's first focus, always started cold: about 1.9 s instead of 0.3 s */
static void hero_dwell(Hero *st)
{
    if (st->focused && st->btn == 0 && mode(st) == M_HERO && st->hero.kind == IT_STREAM) ps_dwell(&st->hero);
    else if (st->focused) ps_dwell_clear();
    /* "Go to channel" focused: its page loads now and opens at once */
    if (st->focused) channel_prefetch(st->btn == 1 && mode(st) == M_HERO ? &st->hero : NULL);
}

static void open_item(NavRoute r, const Item *it)
{
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.index = 0;
    a.row = it->row;
    a.start_ms = -1;
#ifdef SHRUG_DESKTOP
    td_opened = (int)r;
#endif
    nav_go(r, &a);
}

/* Multiview: the first other live stream (different login) of the visible rows in row order (HomeActivity.kt
 * L393-L397) beside the hero stream (NAVF_MULTIVIEW); without one the player opens with the hero stream alone. */
static void multiview(Hero *st)
{
    const Item *partner = NULL;
    for (int i = 0; i < st->rows.n; i++) {
        const Item *it = &st->rows.v[i];
        if (it->kind == IT_STREAM && strcmp(it->login, st->hero.login)) { partner = it; break; }
    }
#ifdef SHRUG_DESKTOP
    td_partner_n = partner ? 1 : 0;
    snprintf(td_partner, sizeof td_partner, "%s", partner ? partner->login : "");
#endif
    if (!partner) { open_item(NAV_PLAYER, &st->hero); return; }
    ItemList two;
    memset(&two, 0, sizeof two);
    Item *a = items_add(&two);
    if (a) *a = st->hero;
    Item *b = a ? items_add(&two) : NULL;
    if (b) {
        *b = *partner;
        NavArg n;
        memset(&n, 0, sizeof n);
        n.queue = &two;
        n.row = st->hero.row;
        n.start_ms = -1;
        n.flags = NAVF_MULTIVIEW;
#ifdef SHRUG_DESKTOP
        td_opened = (int)NAV_PLAYER;
#endif
        nav_go(NAV_PLAYER, &n);
    }
    items_free(&two);
}

static void activate(Hero *st)
{
    switch (mode(st)) {
    case M_HERO: {
        Item it = st->hero;       /* nav_go may change the stack; the copy outlives the call */
        if (st->btn == 0) open_item(NAV_PLAYER, &it);
        else if (st->btn == 1) open_item(NAV_CHANNEL, &it);
        else multiview(st);
        break;
    }
    case M_SIGN_IN:
#ifdef SHRUG_DESKTOP
        td_opened = (int)NAV_LOGIN;
#endif
        nav_go(NAV_LOGIN, NULL);
        break;
    case M_ERROR: app_emit(HERO_RETRY, 0, NULL, NULL); break;
    default: break;
    }
}

static int hero_key(Screen *s, const KeyEv *k)
{
    Hero *st = s->st;
    int n = buttons(st);
    if (!st->focused || !n) return 0;
    if (st->btn >= n) st->btn = n - 1;
    int act = k->act == KA_DOWN || k->act == KA_REPEAT;
    switch (k->code) {
    case K_LEFT:
        if (!act) return 1;
        if (st->btn == 0) return 0;      /* home: the nav bar's Home button */
        st->btn--;
        st->pressed = 0;
        hero_dwell(st);
        app_dirty();
        return 1;
    case K_RIGHT:
        if (!act) return 1;
        if (st->btn < n - 1) { st->btn++; st->pressed = 0; hero_dwell(st); app_dirty(); }
        return 1;                         /* after the last button nothing (home.md 5.1) */
    case K_OK:
        if (k->act == KA_DOWN) { st->pressed = 1; app_dirty(); }
        else if (k->act == KA_CLICK) { st->pressed = 0; app_dirty(); activate(st); }
        else if (k->act == KA_UP || k->act == KA_LONG) { st->pressed = 0; app_dirty(); }
        return 1;
    default:
        return 0;                         /* Up, Down, Back, Menu: home's */
    }
}

/* ---- drawing ---- */

/* the gradient over the picture: backdrop.c (shared with the channel page) */

static long uptime_min(const Hero *st)
{
    if (st->hero.started_ms <= 0) return -1;
    int64_t d = wall_ms() - st->hero.started_ms;
    return d < 0 ? 0 : (long)(d / 60000);
}

static void draw_buttons(const Hero *st, float y)
{
    ButtonSpec b[3];
    float bx[3] = { 0 }, x = INFO_X;
    static const StrId labels[3] = { S_home_watch, S_home_to_channel, S_home_multiview };
    int n = buttons(st);
    for (int i = 0; i < n; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].label = tr(labels[i]);
        b[i].icon = i == 0 ? IC_home_play : IC_NONE;
        b[i].kind = i == 0 ? BTN_PRIMARY : BTN_PLAIN;
        b[i].bold = i == 0;
        bx[i] = x;
        x += w_button_width(&b[i]) + BTN_GAP;
    }
    /* the focused one last: its shadow lies over the neighbours, not under them */
    int fb = st->focused ? st->btn : -1;
    for (int k = 0; k < n; k++) {
        int i = focus_draw_order(k, fb, n);
        int f = i == fb;
        w_button(fid(st, 1, i), &b[i], bx[i], y, f, f && st->pressed && keys_ok_down());
    }
}

/* A child's height in the Column as Compose lays it out: whole px. Measured against ref 05 (2026-12-01): the badge row
 * is 27 px (27.4 measured), the avatar row 89 (89.6), a one-line title 31 (31.5): the column advances by the floor. */
static float px_h(float h) { return floorf(h); }

/* Where the info block of height h starts: in Cinema it ends CIN_GAP above the rows and grows upwards */
static float info_y(const Hero *st, float h) { return st->cinema ? floorf(st->rows_y - CIN_GAP - h) : INFO_Y; }

static void draw_info_hero(Screen *s, const Hero *st)
{
    const Item *h = &st->hero;
    TextStyle ts = text_style(13, FW_REGULAR);
    TextBox tb = { INFO_W, 2, TXT_LEFT };
    TextStyle ns = text_style(26, FW_EXTRABOLD);
    TextStyle cs = text_style(11, FW_SEMIBOLD);
    float nh = text_line_height(&ns), ch = text_line_height(&cs);
    /* 1. LIVE badge + "10.978 viewers · live for 03:57 h", centred, gap 6 dp */
    float badge_h = w_live_badge_h();
    TextStyle ss = text_style(10, FW_REGULAR);
    float ss_h = text_line_height(&ss);
    float row1 = px_h(badge_h > ss_h ? badge_h : ss_h);
    float col = nh + ch, row2 = px_h(col > AVATAR ? col : AVATAR);
    float y = info_y(st, st->cinema ? row1 + GAP + row2 + GAP + px_h(text_measure(h->title, &ts, &tb).h) + TITLE_GAP + BTN_H
                                    : 0);
    float bw = w_live_badge(INFO_X, y + roundf((row1 - badge_h) / 2), 0);
    char viewers[32], up[16], stats[160];
    fmt_int_nf(h->viewers, viewers, sizeof viewers);
    fmt_uptime_hm(h->started_ms, wall_ms(), up, sizeof up);
    TRF(stats, sizeof stats, S_home_hero_stats, TA_S(viewers), TA_S(up));
    text_draw(stats, &ss, NULL, INFO_X + bw + dp(6), y + roundf((row1 - ss_h) / 2), T.c.textMedium);
    y += row1 + GAP;
    /* 2. avatar 36 dp + column (name 26 sp ExtraBold, category 11 sp SemiBold accentLight), centred, gap 10 dp */
    ImgReq ar;
    memset(&ar, 0, sizeof ar);
    ar.w = (int)AVATAR;
    ar.h = (int)AVATAR;
    ar.circle = 1;
    ar.crossfade_ms = 1;          /* NetImage without cross-fade keeps the old avatar until the new one is there */
    ar.group = s->gen;
    ar.visible = 1;
    img_draw(h->avatar, &ar, rectf(INFO_X, y + roundf((row2 - AVATAR) / 2), AVATAR, AVATAR), T.c.placeholder, 1);
    accent_learn(h->login, h->avatar, &ar, 0);           /* stream accent */
    float tx = INFO_X + AVATAR + dp(10), ty = y + roundf((row2 - col) / 2);
    gfx_push_clip(rectf(tx, ty, INFO_X + INFO_W - tx, col));   /* maxLines = 1 */
    TextBox one = { INFO_X + INFO_W - tx, 1, TXT_LEFT };        /* a long name ends in "…" (H10) */
    text_draw(h->name, &ns, &one, tx, ty, T.c.text);
    text_draw(h->game, &cs, &one, tx, ty + nh, T.c.accentLight);
    gfx_pop_clip();
    y += row2 + GAP;
    /* 3. title 13 sp textMedium, at most 2 lines, ellipsis. The row always keeps room for both lines so the buttons
       stay where they are when the hero changes between a one- and a two-line title (31 px jump,
       H11). Cinema fixes the buttons from below and needs no room for a second line. */
    TextMetrics tm = text_draw(h->title, &ts, &tb, INFO_X, y, T.c.textMedium);
    float two = st->cinema ? 0 : 2 * text_line_height(&ts);
    y += px_h(tm.h > two ? tm.h : two) + TITLE_GAP;
    /* 4. Watch / Go to channel / Multiview */
    draw_buttons(st, y);
}

static void draw_info(Screen *s, Hero *st)
{
    switch (mode(st)) {
    case M_SIGN_IN: {
        /* signed out, or Twitch ended the sign-in: then it says what happened and what is kept */
        int dead = acc_login_dead();
        const char *head = tr(dead ? S_webos_signin_expired_title : S_home_sign_in_title);
        const char *why = tr(dead ? S_webos_signin_expired_text : S_home_sign_in_hint);
        /* right above the first row: the rows below need no account, or why there are none */
        const char *below = st->rows.n ? tr(S_webos_signin_browse) : st->err;
        TextStyle t1 = text_style(26, FW_EXTRABOLD), t2 = text_style(13, FW_REGULAR);
        TextBox box = { INFO_W, 0, TXT_LEFT };
        float y = info_y(st, st->cinema ? px_h(text_measure(head, &t1, &box).h) + GAP + px_h(text_measure(why, &t2, &box).h)
                                          + TITLE_GAP + BTN_H + (*below ? BROWSE_UP : 0) : 0);
        y += px_h(text_draw(head, &t1, &box, INFO_X, y, T.c.text).h) + GAP;
        y += px_h(text_draw(why, &t2, &box, INFO_X, y, T.c.textMedium).h) + TITLE_GAP;
        ButtonSpec b;
        memset(&b, 0, sizeof b);
        b.label = tr(dead ? S_webos_signin_again : S_home_sign_in);
        b.icon = IC_NONE;
        b.kind = BTN_PRIMARY;
        b.bold = 1;
        w_button(fid(st, 2, 0), &b, INFO_X, y, st->focused, st->focused && st->pressed && keys_ok_down());
        if (*below) {
            TextStyle t3 = text_style(13, FW_REGULAR);
            text_draw(below, &t3, NULL, INFO_X, st->rows_y - BROWSE_UP, T.c.textMuted);
        }
        break;
    }
    case M_ERROR: {
        /* the shared empty/error state (reload symbol, heading, "Try again"; H17), centred on
           the page like on the clips, categories and statistics pages: home cleared its rows, nothing else is on it
. errorText = loginState.text.ifBlank { null } */
        EmptyState e = { NOTE_ERROR, IC_NONE, NULL, st->err[0] ? st->err : NULL, NULL, 0 };
        w_empty_state(fid(st, 3, 0), &e, rectf(INFO_X, 0, SCREEN_W - INFO_X - dp(48), SCREEN_H), st->focused,
                      st->focused && st->pressed && keys_ok_down(), NULL);
        break;
    }
    case M_EMPTY: {
        TextStyle t = text_style(22, FW_BOLD);
        TextBox box = { INFO_W, 0, TXT_LEFT };
        StrId id = st->phase == HERO_LOADING || st->rows_loading ? S_home_loading : S_home_nobody_live;
        float y = info_y(st, st->cinema ? text_measure(tr(id), &t, &box).h : 0);
        text_draw(tr(id), &t, &box, INFO_X, y, T.c.text);
        break;
    }
    case M_HERO:
        draw_info_hero(s, st);
        break;
    }
}

/* where the stream's picture lies: the top of the page, or the whole of it */
static Rectf pic_box(const Hero *st) { return rectf(0, 0, HERO_W, st->cinema ? (float)SCREEN_H : HERO_H); }

static void draw_background(Screen *s, Hero *st)
{
    Rectf box = pic_box(st);
    /* the muted live preview runs under a hole in the page; the still picture fades out over it (HeroPreview.kt) */
    float live = preview_shown(s->gen);
    if (live > 0) gfx_punch(box);
    else if (mode(st) == M_ERROR) {
        /* the page itself: an empty picture area behind the error looked like a crash */
        if (T.s.background != BG_SOLID) gfx_page_part(rectf(0, 0, SCREEN_W, SCREEN_H), box);
        return;
    }
    char url[sizeof st->hero.thumb + 16], big[sizeof url];
    const char *pic = url;
    url[0] = 0;
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    /* still picture: the stream's thumbnail at 800 x 450, crop into the hero, 150 ms cross-fade with animations on
     * (crossfade_ms 1 with them off: the old picture stays until the new one is there, then an instant switch) */
    if (st->has_hero && st->hero.thumb[0]) {
        item_pic_url(st->hero.thumb, 800, 450, url, sizeof url);
        /* Cinema draws it 1.5 times as large as it is decoded: 3.7 MB instead of 8.3, and Twitch has no larger one */
        rq.w = st->cinema ? SCREEN_W * CIN_PIC_H / SCREEN_H : (int)HERO_W;
        rq.h = st->cinema ? CIN_PIC_H : (int)HERO_H;
        rq.crossfade_ms = !anim_enabled() ? 1 : st->cinema ? CIN_FADE_MS : FADE_MS;
        rq.group = s->gen;
        rq.visible = 1;
        /* No preview will cover it (hero_tick): 800 x 450 is 2.4 times too small for the hero, so 1280 x 720 loads
         * behind it and fades in when it is there. Twitch has none (a redirect), or it fails: the small one stays
         *. Asked without a cross-fade: that site belongs to the picture on show. */
        if (st->sharp && live < 1) {
            ImgReq b = rq;
            b.crossfade_ms = 0;
            b.no_redirect = 1;
            item_pic_url(st->hero.thumb, 1280, 720, big, sizeof big);
            if (img_get(big, &b).state == IMG_READY) pic = big;
        }
#ifdef SHRUG_DESKTOP
        td_metric("hero_sharp", pic == big);
        ImgView v = img_get(pic, &rq);
        /* testdrive: the cross-fade's run time (hero_fading while it runs, hero_fade_ms when it ended) */
        if (v.fade < 1) {
            if (!td_fade_t0) td_fade_t0 = app_now() ? app_now() : 1;
            td_metric("hero_fading", 1);
        } else if (td_fade_t0) {
            td_metric("hero_fade_ms", (double)(app_now() - td_fade_t0));
            td_metric("hero_fading", 0);
            td_fade_t0 = 0;
        }
#endif
    }
    if (url[0]) accent_learn(st->hero.login, url, &rq, 1);   /* the avatar's colour first, this one if it has none */
    if (live >= 1) { /* only the video */ }
    else if (url[0]) img_draw(pic, &rq, box, PLACEHOLDER, 1 - live);
    else gfx_fill(box, argb_fade(PLACEHOLDER, 1 - live));
    if (st->cinema) backdrop_full();
    else backdrop_gradient(0, 0);
}

/* The uptime text changes on its own minute: one frame then, none in between and none while another screen covers the
 * hero (app_redraw_at). */
static void next_minute(const Hero *st)
{
    if (!st->has_hero || mode(st) != M_HERO || st->hero.started_ms <= 0) return;
    int64_t wait = st->hero.started_ms + (int64_t)(uptime_min(st) + 1) * 60000 - wall_ms();
    if (wait < 0) wait = 0;
    if (wait > 60000) wait = 60000;
    app_redraw_at(app_now() + (Uint32)wait);
}

static void hero_draw(Screen *s)
{
    Hero *st = s->st;
#ifdef SHRUG_DESKTOP
    td_last = st;
#endif
    gfx_tag("hero");
    draw_background(s, st);
    accent_follow(s->gen, mode(st) == M_HERO ? st->hero.login : "");   /* before the buttons */
    draw_info(s, st);
    next_minute(st);
    gfx_tag(NULL);
}

static int hero_tick(Screen *s, Uint32 now)
{
    Hero *st = s->st;
    /* the 16:9 picture fills the hero's width; its middle 680 of 1080 px show, the page covers the rest (Cinema: all) */
    const float ph = st->cinema ? SCREEN_H : HERO_H;
    preview_want(s->gen, st->active && mode(st) == M_HERO && st->hero.kind == IT_STREAM ? &st->hero : NULL,
                 rectf(0, (ph - SCREEN_W * 9 / 16) / 2, SCREEN_W, SCREEN_W * 9 / 16), 1);
    /* nothing will move here (the preview is off, failed or ended unwatched): after a rest, and once the rest of the
     * page has its pictures, the still one gets sharp (draw_background) */
    if (!st->sharp && st->active && mode(st) == M_HERO && (Sint32)(now - st->since) >= SHARP_MS &&
        img_is_live_preview(st->hero.thumb) && !preview_coming(s->gen) && !img_waiting()) {
        st->sharp = 1;
        return 1;
    }
    if (st->cinema ? backdrop_full_bake() : backdrop_bake()) return 1;      /* once per skin; draw() never rasterises */
    if (!st->has_hero || mode(st) != M_HERO || st->hero.started_ms <= 0) return 0;
    long m = uptime_min(st);
    if (m != st->shown_min) {
        st->shown_min = m;        /* tick keeps the state, draw() only reads it (scr.h) */
        return 1;
    }
    return 0;
}

/* home's pause/resume (an opaque screen covers home / home is back): the same as HERO_ACTIVE */
static void hero_pause(Screen *s)
{
    ((Hero *)s->st)->active = 0;
    preview_want(s->gen, NULL, rectf(0, 0, 0, 0), 1);
}
static void hero_resume(Screen *s)
{
    Hero *st = s->st;
    st->active = 1;
    /* home's pause cleared the dwell: Watch, if it still has the focus, is prepared again; the
     * channel page of "Go to channel" is not asked for again */
    if (st->focused && st->btn == 0 && mode(st) == M_HERO && st->hero.kind == IT_STREAM) ps_dwell(&st->hero);
}

const ScreenDef hero_def = {
    "hero", sizeof(Hero), SCR_OVERLAY, TRANS_NONE, TRANS_NONE,
    hero_enter, hero_leave, hero_pause, hero_resume, hero_key, NULL, hero_tick, hero_draw, hero_event, NULL
};
REGISTER_SCREEN(hero_def);

/* ---- testdrive words (PC build) ---- */
#ifdef SHRUG_DESKTOP
/* hero_btn <i>: the focused button of the hero drawn last (-1 = the hero has no focus) */
REGISTER_TD("hero_btn", td_hero_btn);
int td_hero_btn(const char *args)
{
    int want = args ? atoi(args) : 0;
    int got = td_last && td_last->focused ? td_last->btn : -1;
    if (got != want) { td_fail("hero_btn: %d, expected %d", got, want); return 1; }
    return 0;
}

/* hero_mode <hero|signin|error|empty>: the state the info block shows */
REGISTER_TD("hero_mode", td_hero_mode);
int td_hero_mode(const char *args)
{
    static const char *const names[] = { "hero", "signin", "error", "empty" };
    const char *got = td_last ? names[mode(td_last)] : "none";
    if (!args || strcmp(got, args)) { td_fail("hero_mode: %s, expected %s", got, args ? args : ""); return 1; }
    return 0;
}

/* hero_partner <login|->: the multiview partner found at the last Multiview press ("-" none) */
REGISTER_TD("hero_partner", td_hero_partner);
int td_hero_partner(const char *args)
{
    const char *got = td_partner_n ? td_partner : "-";
    if (!args || strcmp(got, args)) { td_fail("hero_partner: %s, expected %s", got, args ? args : ""); return 1; }
    return 0;
}

/* hero_opened <player|channel|login|->: the route the hero opened last ("-" none); resets it */
REGISTER_TD("hero_opened", td_hero_opened);
int td_hero_opened(const char *args)
{
    const char *got = td_opened == (int)NAV_PLAYER ? "player" : td_opened == (int)NAV_CHANNEL ? "channel"
                    : td_opened == (int)NAV_LOGIN ? "login" : td_opened < 0 ? "-" : "?";
    td_opened = -1;
    if (!args || strcmp(got, args)) { td_fail("hero_opened: %s, expected %s", got, args ? args : ""); return 1; }
    return 0;
}
#endif
