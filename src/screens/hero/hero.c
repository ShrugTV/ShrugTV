/*
 * The home hero (P21; home.md 2, 3.1, 3.2, 5.1, 5.3; Android HomeScreen.kt L233-L323, HomeActivity.kt L149-L161,
 * L258-L262, L320-L411, HeroPreview.kt, NetImage.kt).
 *
 * The top 1920 x 680 px of the home screen: the hero stream's still picture (crop, placeholder #2A2340, 150 ms
 * cross-fade), the baked gradient and the info block at x 160 / y 72 with its four states (signed out, Twitch not
 * reachable, loading / nobody live, the hero stream with LIVE + stats, avatar, name, category, title and the buttons
 * Watch / Go to channel / Multiview).
 *
 * EMBEDDED, NOT PUSHED. The hero is part of the home screen (P20): its picture lies under the rows and its buttons are
 * one zone of home's focus model. There is no contract header between the two packages, so the hero is a ScreenDef
 * named "hero" that the home screen hosts through scr.h/reg.h only (no include of a P21 header), with the protocol
 * home wrote down in docs/arch/P20.md ("Hero plug-in", EV_PKG(20, k)); docs/arch/cr_P21.md repeats it:
 *
 *     const ScreenDef *hd = reg_screen_by_name("hero");       // NULL: no hero in this build
 *     Screen hs = { hd, calloc(1, hd->state_size), home->gen, home->depth, app_now() };
 *     hd->enter(&hs, NULL);                                    // leave(&hs) + free(hs.st) when home leaves
 *     hd->event(&hs, HERO_STATE, phase, err_text);             // inputs, synchronous, data valid during the call
 *     dirty |= hd->tick(&hs, now);  hd->draw(&hs);             // draw after the page background, before the rows
 *     if (hero_has_focus && hd->key(&hs, k)) return 1;         // 0 = not used: Down / Left / Up are home's
 *
 * Inputs: HERO_STATE (phase, error text), HERO_ROWS (visible rows flattened, a = still loading), HERO_CARD (focused
 * card, a = list scrolling), HERO_SCROLL, HERO_FOCUS, HERO_ACTIVE. Outputs on the bus: HERO_RETRY ("Try again"),
 * HERO_FOCUSABLE (0 none, 1 a hero stream appeared = Android's focus request on Watch, 2 focusable without a request)
 * and this package's HERO_CHANGED (EV_PKG(21, 52), the new hero stream for P35's preview). dev_hero.c's host screen
 * "hero_host" is the reference embedding. The hero opens the player (Watch, Multiview), the channel page and the
 * sign-in page itself with nav_go.
 *
 * CPU rule: nothing is drawn while nothing changes. The uptime text changes once a minute (app_dirty_at on the exact
 * minute of the uptime, not Android's 15 s ticker), pictures arrive through img.c, the cross-fade animates through it.
 */
#include "anim.h"
#include "app.h"
#include "clock.h"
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
    HERO_RETRY = EV_PKG(20, 50),      /* out: "Try again" */
    HERO_FOCUSABLE = EV_PKG(20, 51),  /* out: a 0 nothing focusable, 1 a hero stream appeared (focus request),
                                         2 focusable without a request (Sign in, Try again) */
    HERO_CHANGED = EV_PKG(21, 52)     /* out: data Item * copy of the new hero stream (freed by the bus) or NULL */
};
enum { HERO_LOADING = 0, HERO_SIGNED_IN = 1, HERO_SIGNED_OUT = 2, HERO_ERROR = 3 };

/* ---- geometry (px of the 1920 x 1080 frame; home.md 2.1, 3.1, 3.2) ---- */
#define HERO_W 1920.0f
#define HERO_H 680.0f                     /* HeroHeight 340 dp */
#define INFO_X 160.0f                     /* padding(start = 80 dp) */
#define INFO_Y 72.0f                      /* padding(top = 36 dp) */
#define INFO_W 880.0f                     /* width(440 dp) */
#define GAP 16.0f                         /* Arrangement.spacedBy(8 dp) */
#define AVATAR 72.0f                      /* 36 dp circle */
#define PLACEHOLDER 0xFF2A2340u           /* HeroPreview.kt L122 */
#define SELECT_MS 250                     /* HERO_IDLE_MS */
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
    int rows_loading;             /* HERO_ROWS a = 1: "Loading ..." instead of "nobody live" */
    int focusable;                /* what home was told last (HERO_FOCUSABLE) */
    long shown_min;               /* uptime minute last drawn (-1 none) */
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
        snprintf(st->err, sizeof st->err, "%s", a == HERO_ERROR && data ? (const char *)data : "");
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
        /* without a selection a (re)load sets the first stream of the rows: firstStream(rows) ?: hero */
        if (!st->selected && st->phase != HERO_SIGNED_OUT) {
            const Item *f = first_stream(&st->rows);
            if (f) set_hero(st, f);
        }
        notify_focusable(st);
        app_dirty();
        break;
    }
    case HERO_CARD: {
        const Item *it = data;
        st->scrolling = a ? 1 : 0;
        /* only stream cards report focus to the hero (Widgets.kt L96-L104, HomeScreen.kt L353-L356) */
        if (!it || it->kind != IT_STREAM) break;
        st->selected = 1;                 /* heroSelected is set at once, the hero after the rest */
        st->pending = *it;
        st->has_pending = 1;
        st->card_t = app_now();
        if (st->timer) app_timer_cancel(st->timer);
        st->timer = app_timer(SELECT_MS, on_select, st);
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

/* HeroGradient (HomeScreen.kt L258-L276): Android paints a 240 x 85 bitmap and stretches it to 1920 x 680. Pass 1 over
 * x 0..0.7 w: B at 0.96 x heroDim, 0.75 x heroDim at 0.543, transparent; pass 2 over y 0.55 h..h: transparent to B,
 * source-over. Here the same two passes are computed once per (background, heroDim) at the drawn size, so a frame
 * draws one unscaled texture: stretched, the two shades cost 9 ms per frame in the software renderer (measured
 * 2026-12-01: 13.4 ms with them, 4.5 ms without); one unscaled texture is a plain copy on the TV's GPU as well.
 * Skia interpolates gradient colours unpremultiplied; Color.Transparent is transparent black. */
static SDL_Texture *grad_tex;
static Argb grad_bg;
static float grad_dim = -1;

static void grad_stop(float t, const float *pos, const float *al, const float (*rgb)[3], int n, float out[4])
{
    int i = 0;
    while (i < n - 2 && t > pos[i + 1]) i++;
    float u = pos[i + 1] > pos[i] ? (t - pos[i]) / (pos[i + 1] - pos[i]) : 0;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    for (int c = 0; c < 3; c++) out[c] = rgb[i][c] + (rgb[i + 1][c] - rgb[i][c]) * u;
    out[3] = al[i] + (al[i + 1] - al[i]) * u;
}

static void bake_gradient(void)
{
    Argb b = T.c.background;
    float dim = T.s.heroDim;
    if (grad_tex && b == grad_bg && dim == grad_dim) return;
    int w = (int)HERO_W, h = (int)HERO_H;
    SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!sf) return;
    float br = ARGB_R(b) / 255.0f, bg = ARGB_G(b) / 255.0f, bb = ARGB_B(b) / 255.0f;
    float a0 = 0.96f * dim > 1 ? 1 : 0.96f * dim, a1 = 0.75f * dim > 1 ? 1 : 0.75f * dim;
    const float hpos[3] = { 0, 0.543f, 1 }, hal[3] = { a0, a1, 0 };
    const float hrgb[3][3] = { { br, bg, bb }, { br, bg, bb }, { 0, 0, 0 } };
    const float vpos[2] = { 0, 1 }, val[2] = { 0, 1 };
    const float vrgb[2][3] = { { 0, 0, 0 }, { br, bg, bb } };
    /* bitmap coordinates (240 x 85) of each pixel centre, as the stretched bitmap samples them */
    float *row = malloc(sizeof(float) * 4 * (size_t)w);
    if (!row) { SDL_FreeSurface(sf); return; }
    for (int x = 0; x < w; x++) {
        float bx = (x + 0.5f) * 240.0f / w;
        float *o = row + 4 * x;
        if (bx < 168.0f) grad_stop(bx / 168.0f, hpos, hal, hrgb, 3, o);
        else o[0] = o[1] = o[2] = o[3] = 0;
    }
    for (int y = 0; y < h; y++) {
        float by = (y + 0.5f) * 85.0f / h, v[4] = { 0, 0, 0, 0 };
        if (by >= 46.75f) grad_stop((by - 46.75f) / 38.25f, vpos, val, vrgb, 2, v);
        Uint32 *px = (Uint32 *)((Uint8 *)sf->pixels + (size_t)y * (size_t)sf->pitch);
        for (int x = 0; x < w; x++) {
            const float *d = row + 4 * x;
            /* premultiplied source-over: pass 2 over pass 1 */
            float oa = v[3] + d[3] * (1 - v[3]);
            float pr = v[0] * v[3] + d[0] * d[3] * (1 - v[3]);
            float pg = v[1] * v[3] + d[1] * d[3] * (1 - v[3]);
            float pb = v[2] * v[3] + d[2] * d[3] * (1 - v[3]);
            Uint32 A = (Uint32)(oa * 255 + 0.5f), R = 0, G = 0, B = 0;
            if (oa > 0) {
                R = (Uint32)(pr / oa * 255 + 0.5f);
                G = (Uint32)(pg / oa * 255 + 0.5f);
                B = (Uint32)(pb / oa * 255 + 0.5f);
            }
            px[x] = A << 24 | (R > 255 ? 255 : R) << 16 | (G > 255 ? 255 : G) << 8 | (B > 255 ? 255 : B);
        }
    }
    free(row);
    SDL_Texture *t = gfx_create_texture(sf);
    SDL_FreeSurface(sf);
    if (!t) return;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (grad_tex) gfx_destroy_texture(grad_tex, (size_t)w * (size_t)h * 4);
    grad_tex = t;
    grad_bg = b;
    grad_dim = dim;
}

/* The two stretched shades: only until the baked texture exists (first frame before a tick) */
static void draw_gradient(void)
{
    if (grad_tex && grad_bg == T.c.background && grad_dim == T.s.heroDim) {
        /* only where it has alpha: the left 0.7 w, and the bottom 0.45 h to the right of it (16 % fewer pixels) */
        const int xs = (int)(HERO_W * 0.7f), ys = (int)(HERO_H * 0.55f);
        SDL_Rect a = { 0, 0, xs, (int)HERO_H }, b = { xs, ys, (int)HERO_W - xs, (int)HERO_H - ys };
        gfx_tex(grad_tex, &a, rectf(0, 0, (float)a.w, (float)a.h), 0xFFFFFFFFu);
        gfx_tex(grad_tex, &b, rectf((float)b.x, (float)b.y, (float)b.w, (float)b.h), 0xFFFFFFFFu);
        return;
    }
    Argb b = T.c.background;
    float dim = T.s.heroDim;
    float a0 = 0.96f * dim, a1 = 0.75f * dim;
    if (a0 > 1) a0 = 1;
    if (a1 > 1) a1 = 1;
    Shade h;
    memset(&h, 0, sizeof h);
    h.horizontal = 1;
    h.from = 0;
    h.to = 1;
    h.n = 3;
    h.s[0].pos = 0; h.s[0].c = argb_fade(b, a0);
    h.s[1].pos = 0.543f; h.s[1].c = argb_fade(b, a1);
    h.s[2].pos = 1; h.s[2].c = 0x00000000u;           /* Color.Transparent */
    gfx_shade(rectf(0, 0, HERO_W * 0.7f, HERO_H), &h);
    Shade v;
    memset(&v, 0, sizeof v);
    v.horizontal = 0;
    v.from = 0;
    v.to = 1;
    v.n = 2;
    v.s[0].pos = 0; v.s[0].c = 0x00000000u;
    v.s[1].pos = 1; v.s[1].c = b | 0xFF000000u;
    gfx_shade(rectf(0, HERO_H * 0.55f, HERO_W, HERO_H * 0.45f), &v);
}

static long uptime_min(const Hero *st)
{
    if (st->hero.started_ms <= 0) return -1;
    int64_t d = wall_ms() - st->hero.started_ms;
    return d < 0 ? 0 : (long)(d / 60000);
}

static void draw_buttons(const Hero *st, float y)
{
    ButtonSpec b;
    float x = INFO_X;
    static const StrId labels[3] = { S_home_watch, S_home_to_channel, S_home_multiview };
    for (int i = 0; i < buttons(st); i++) {
        memset(&b, 0, sizeof b);
        b.label = tr(labels[i]);
        b.icon = i == 0 ? IC_home_play : IC_NONE;
        b.kind = i == 0 ? BTN_PRIMARY : BTN_PLAIN;
        b.bold = i == 0;
        int f = st->focused && st->btn == i;
        x += w_button(fid(st, 1, i), &b, x, y, f, f && st->pressed) + GAP;
    }
}

/* A child's height in the Column as Compose lays it out: whole px. Measured against ref 05 (2026-12-01): the badge row
 * is 27 px (27.4 measured), the avatar row 89 (89.6), a one-line title 31 (31.5): the column advances by the floor. */
static float px_h(float h) { return floorf(h); }

static void draw_info_hero(Screen *s, const Hero *st)
{
    const Item *h = &st->hero;
    float y = INFO_Y;
    /* 1. LIVE badge + "10.978 viewers · live for 03:57 h", centred, gap 6 dp */
    TextStyle bs = text_style(8, FW_BOLD);
    float badge_h = text_line_height(&bs) + dp(4);
    TextStyle ss = text_style(10, FW_REGULAR);
    float ss_h = text_line_height(&ss);
    float row1 = px_h(badge_h > ss_h ? badge_h : ss_h);
    float bw = w_live_badge(INFO_X, y + roundf((row1 - badge_h) / 2), 0);
    char viewers[32], up[16], stats[160];
    fmt_int_nf(h->viewers, viewers, sizeof viewers);
    fmt_uptime_hm(h->started_ms, wall_ms(), up, sizeof up);
    TRF(stats, sizeof stats, S_home_hero_stats, TA_S(viewers), TA_S(up));
    text_draw(stats, &ss, NULL, INFO_X + bw + dp(6), y + roundf((row1 - ss_h) / 2), T.c.textMedium);
    y += row1 + GAP;
    /* 2. avatar 36 dp + column (name 26 sp ExtraBold, category 11 sp SemiBold accentLight), centred, gap 10 dp */
    TextStyle ns = text_style(26, FW_EXTRABOLD);
    TextStyle cs = text_style(11, FW_SEMIBOLD);
    float nh = text_line_height(&ns), ch = text_line_height(&cs);
    float col = nh + ch, row2 = px_h(col > AVATAR ? col : AVATAR);
    ImgReq ar;
    memset(&ar, 0, sizeof ar);
    ar.w = (int)AVATAR;
    ar.h = (int)AVATAR;
    ar.circle = 1;
    ar.crossfade_ms = 1;          /* NetImage without cross-fade keeps the old avatar until the new one is there */
    ar.group = s->gen;
    ar.visible = 1;
    img_draw(h->avatar, &ar, rectf(INFO_X, y + roundf((row2 - AVATAR) / 2), AVATAR, AVATAR), T.c.placeholder, 1);
    float tx = INFO_X + AVATAR + dp(10), ty = y + roundf((row2 - col) / 2);
    gfx_push_clip(rectf(tx, ty, INFO_X + INFO_W - tx, col));   /* maxLines = 1, overflow Clip */
    text_draw(h->name, &ns, NULL, tx, ty, T.c.text);
    text_draw(h->game, &cs, NULL, tx, ty + nh, T.c.accentLight);
    gfx_pop_clip();
    y += row2 + GAP;
    /* 3. title 13 sp textMedium, at most 2 lines, ellipsis */
    TextStyle ts = text_style(13, FW_REGULAR);
    TextBox tb = { INFO_W, 2, TXT_LEFT };
    TextMetrics tm = text_draw(h->title, &ts, &tb, INFO_X, y, T.c.textMedium);
    y += px_h(h->title[0] ? tm.h : text_line_height(&ts)) + GAP;
    /* 4. Watch / Go to channel / Multiview */
    draw_buttons(st, y);
}

static void draw_info(Screen *s, Hero *st)
{
    switch (mode(st)) {
    case M_SIGN_IN: {
        float y = INFO_Y;
        TextStyle t1 = text_style(26, FW_EXTRABOLD);
        TextBox box = { INFO_W, 0, TXT_LEFT };
        y += px_h(text_draw(tr(S_home_sign_in_title), &t1, &box, INFO_X, y, T.c.text).h) + GAP;
        TextStyle t2 = text_style(13, FW_REGULAR);
        y += px_h(text_draw(tr(S_home_sign_in_hint), &t2, &box, INFO_X, y, T.c.textMedium).h) + GAP;
        ButtonSpec b;
        memset(&b, 0, sizeof b);
        b.label = tr(S_home_sign_in);
        b.icon = IC_NONE;
        b.kind = BTN_PRIMARY;
        b.bold = 1;
        w_button(fid(st, 2, 0), &b, INFO_X, y, st->focused, st->focused && st->pressed);
        break;
    }
    case M_ERROR:
        /* StatusNote(ERROR, "", retry, errorText = loginState.text.ifBlank { null }) */
        w_status_note_ex(fid(st, 3, 0), NOTE_ERROR, "", st->err[0] ? st->err : NULL, 1,
                         rectf(INFO_X, INFO_Y, INFO_W, 0), st->focused, st->focused && st->pressed);
        break;
    case M_EMPTY: {
        TextStyle t = text_style(22, FW_BOLD);
        TextBox box = { INFO_W, 0, TXT_LEFT };
        StrId id = st->phase == HERO_LOADING || st->rows_loading ? S_home_loading : S_home_nobody_live;
        text_draw(tr(id), &t, &box, INFO_X, INFO_Y, T.c.text);
        break;
    }
    case M_HERO:
        draw_info_hero(s, st);
        break;
    }
}

static void draw_background(Screen *s, Hero *st)
{
    Rectf box = rectf(0, 0, HERO_W, HERO_H);
    /* the muted live preview runs under a hole in the page; the still picture fades out over it (HeroPreview.kt) */
    float live = preview_shown(s->gen);
    if (live > 0) gfx_punch(box);
    char url[sizeof st->hero.thumb + 16];
    url[0] = 0;
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    /* still picture: the stream's thumbnail at 800 x 450, crop into the hero, 150 ms cross-fade with animations on
     * (crossfade_ms 1 with them off: the old picture stays until the new one is there, then an instant switch) */
    if (st->has_hero && st->hero.thumb[0]) {
        item_pic_url(st->hero.thumb, 800, 450, url, sizeof url);
        rq.w = (int)HERO_W;
        rq.h = (int)HERO_H;
        rq.crossfade_ms = anim_enabled() ? 150 : 1;
        rq.group = s->gen;
        rq.visible = 1;
#ifdef SHRUG_DESKTOP
        ImgView v = img_get(url, &rq);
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
    if (live >= 1) { /* only the video */ }
    else if (url[0]) img_draw(url, &rq, box, PLACEHOLDER, 1 - live);
    else gfx_fill(box, argb_fade(PLACEHOLDER, 1 - live));
    draw_gradient();
}

static void hero_draw(Screen *s)
{
    Hero *st = s->st;
#ifdef SHRUG_DESKTOP
    td_last = st;
#endif
    gfx_tag("hero");
    draw_background(s, st);
    draw_info(s, st);
    gfx_tag(NULL);
}

/* The uptime text changes on its own minute: one frame then (app_dirty_at), none in between. */
static int hero_tick(Screen *s, Uint32 now)
{
    Hero *st = s->st;
    (void)now;
    /* the picture fills the hero's width; its middle 680 of 1080 px show, the page covers the rest */
    preview_want(s->gen, st->active && mode(st) == M_HERO && st->hero.kind == IT_STREAM ? &st->hero : NULL,
                 rectf(0, (HERO_H - SCREEN_H) / 2, SCREEN_W, SCREEN_H), 1);
    if (!grad_tex || grad_bg != T.c.background || grad_dim != T.s.heroDim) {
        bake_gradient();          /* once per skin; draw() never rasterises */
        if (grad_tex) return 1;
    }
    if (!st->has_hero || mode(st) != M_HERO || st->hero.started_ms <= 0) return 0;
    long m = uptime_min(st);
    if (m != st->shown_min) {
        st->shown_min = m;        /* tick keeps the state, draw() only reads it (scr.h) */
        return 1;
    }
    int64_t next = st->hero.started_ms + (int64_t)(m + 1) * 60000;
    int64_t wait = next - wall_ms();
    if (wait < 0) wait = 0;
    if (wait > 60000) wait = 60000;
    app_dirty_at(app_now() + (Uint32)wait);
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
