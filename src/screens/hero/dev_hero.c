/*
 * PC-build only (dev_*.c): "hero_host", the reference embedding of the hero (hero.c, docs/arch/archive/cr_P21.md), the
 * host of tests/drive/P21/hero.td. It does what the home screen (P20) does with the hero: looks the ScreenDef up by
 * name, keeps one embedded instance with its own gen, draws it under a row of fake cards, forwards keys while the hero
 * zone has the focus and passes state, rows, the focused card and the scroll state as the HERO_* events of
 * docs/arch/P20.md. Fixtures are built here (names of ref shots 03-05, public box-art pictures recorded in
 * tests/drive/P21/net/pics).
 */
#include "app.h"
#include "clock.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "img.h"
#include "keys.h"
#include "model.h"
#include "reg.h"
#include "scr.h"
#include "testdrive.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the protocol numbers of docs/arch/P20.md "Hero plug-in" (and HERO_CHANGED of hero.c) */
enum {
    HERO_STATE = EV_PKG(20, 0),
    HERO_ROWS = EV_PKG(20, 1),
    HERO_CARD = EV_PKG(20, 2),
    HERO_SCROLL = EV_PKG(20, 3),
    HERO_FOCUS = EV_PKG(20, 4),
    HERO_ACTIVE = EV_PKG(20, 5),
    HERO_RETRY = EV_PKG(20, 50),
    HERO_FOCUSABLE = EV_PKG(20, 51),
    HERO_CHANGED = EV_PKG(21, 52)
};

#define CARD_W 320.0f
#define CARD_H 180.0f
#define CARD_GAP 28.0f
#define ROW_X 160.0f
#define ROW_Y 590.0f

typedef struct {
    Screen hs;                    /* the embedded hero */
    const ScreenDef *hd;
    int zone;                     /* 0 hero, 1 rows */
    int card;
    int focusable;                /* the hero's last HERO_FOCUSABLE (0 none, else a button) */
    int scrolling;
    char last_hero[64];           /* login of the last HERO_CHANGED ("-" none) */
    int n_changed, n_focus_me, n_retry;   /* protocol messages since this host opened */
} Host;

static Host *host;                /* the host on top (testdrive words); a covered one still gets bus events */
static ItemList fixture;

static void send(int ev, int a, void *data)
{
    if (host && host->hd && host->hd->event) host->hd->event(&host->hs, ev, a, data);
}

static void focus_card(Host *h)
{
    if (h->card >= fixture.n) h->card = fixture.n ? fixture.n - 1 : 0;
    send(HERO_CARD, h->scrolling, fixture.n ? &fixture.v[h->card] : NULL);
}

static void host_enter(Screen *s, const void *arg)
{
    (void)arg;
    Host *h = s->st;
    memset(h, 0, sizeof *h);
    h->hd = reg_screen_by_name("hero");
    if (h->hd) {
        h->hs.def = h->hd;
        h->hs.st = calloc(1, h->hd->state_size);
        h->hs.gen = s->gen;       /* the host's job and image group */
        h->hs.depth = s->depth;
        h->hs.entered_at = app_now();
        if (h->hd->enter) h->hd->enter(&h->hs, NULL);
    }
    h->zone = 1;
    host = h;
    snprintf(h->last_hero, sizeof h->last_hero, "-");
}

static void host_leave(Screen *s)
{
    Host *h = s->st;
    if (h->hd && h->hd->leave) h->hd->leave(&h->hs);
    free(h->hs.st);
    h->hs.st = NULL;
    if (host == h) host = NULL;
}

static void host_pause(Screen *s) { Host *h = s->st; if (h->hd && h->hd->pause) h->hd->pause(&h->hs); }
static void host_resume(Screen *s)
{
    Host *h = s->st;
    host = h;
    if (h->hd && h->hd->resume) h->hd->resume(&h->hs);
}

static void to_hero(Host *h)
{
    if (!h->focusable) return;                   /* Up with no hero button: Compose does not move (home.md 5.1) */
    send(HERO_FOCUS, 1, NULL);
    h->zone = 0;
    app_dirty();
}

static int host_key(Screen *s, const KeyEv *k)
{
    Host *h = s->st;
    if (k->code == K_BACK && k->act == KA_DOWN) { nav_pop(); return 1; }
    if (h->zone == 0 && h->hd && h->hd->key(&h->hs, k)) return 1;
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    if (h->zone == 0) {
        if (k->code == K_DOWN && fixture.n) {    /* hero -> first row (its remembered card) */
            send(HERO_FOCUS, 0, NULL);
            h->zone = 1;
            focus_card(h);
            app_dirty();
        }
        return 1;                                /* Left -> nav Home on the real home screen */
    }
    if (k->code == K_UP) {                       /* first row -> Watch, nothing without a hero button */
        to_hero(h);
        return 1;
    }
    if (k->code == K_LEFT && h->card > 0) { h->card--; focus_card(h); app_dirty(); }
    if (k->code == K_RIGHT && h->card < fixture.n - 1) { h->card++; focus_card(h); app_dirty(); }
    return 1;
}

static int host_tick(Screen *s, Uint32 now)
{
    Host *h = s->st;
    return h->hd && h->hd->tick ? h->hd->tick(&h->hs, now) : 0;
}

static void host_draw(Screen *s)
{
    Host *h = s->st;
    gfx_page_part(rectf(0, 0, SCREEN_W, SCREEN_H), rectf(0, 680, SCREEN_W, SCREEN_H - 680));
    if (h->hd) h->hd->draw(&h->hs);
    /* a plain row of cards like home's first row: placeholder, name; the focused one framed */
    TextStyle ns = text_style(10, FW_BOLD);
    for (int i = 0; i < fixture.n && i < 6; i++) {
        float x = ROW_X + i * (CARD_W + CARD_GAP);
        Rectf r = rectf(x, ROW_Y, CARD_W, CARD_H);
        gfx_rrect(r, rad(10), T.c.placeholder);
        text_draw(fixture.v[i].name, &ns, NULL, x, ROW_Y + CARD_H + dp(8), T.c.text);
        if (h->zone == 1 && i == h->card) gfx_rrect_stroke(rectf(x - 6, ROW_Y - 6, CARD_W + 12, CARD_H + 12),
                                                          rad(10) + 6, 4, T.c.focus);
    }
}

static void host_event(Screen *s, int ev, int a, void *data)
{
    Host *h = s->st;
    /* the bus reaches every host on the stack; only the top one hosts the hero the script drives */
    if (ev >= EV_PKG(20, 0) && ev <= EV_PKG(21, 99) && nav_top() != s) return;
    if (ev == HERO_CHANGED) {
        const Item *it = data;
        h->n_changed++;
        snprintf(h->last_hero, sizeof h->last_hero, "%s", it ? it->login : "-");
    } else if (ev == HERO_FOCUSABLE) {
        h->focusable = a;
        if (a == 1) {                            /* a hero stream appeared: focus on Watch */
            h->n_focus_me++;
            to_hero(h);
        } else if (!a && h->zone == 0) {
            h->zone = 1;                         /* nothing left to focus in the hero */
        }
    } else if (ev == HERO_RETRY) {
        h->n_retry++;
    } else if (ev == EV_IMAGE) {
        app_dirty();
    }
}

const ScreenDef hero_host_def = {
    "hero_host", sizeof(Host), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    host_enter, host_leave, host_pause, host_resume, host_key, NULL, host_tick, host_draw, host_event, NULL
};
REGISTER_SCREEN(hero_host_def);

/* ---- fixtures ---- */

static void add(ItemKind kind, const char *login, const char *name, const char *game, const char *title,
                long long viewers, long up_s, const char *pic)
{
    Item *it = items_add(&fixture);
    if (!it) return;
    it->kind = kind;
    it->row = ROW_FOLLOWED_LIVE;
    snprintf(it->id, sizeof it->id, "%s-%d", login, fixture.n);
    snprintf(it->login, sizeof it->login, "%s", login);
    snprintf(it->user_id, sizeof it->user_id, "%d", 1000 + fixture.n);
    snprintf(it->name, sizeof it->name, "%s", name);
    snprintf(it->game, sizeof it->game, "%s", game);
    snprintf(it->title, sizeof it->title, "%s", title);
    if (pic) {
        snprintf(it->thumb, sizeof it->thumb, "https://static-cdn.jtvnw.net/ttv-boxart/%s-{width}x{height}.jpg", pic);
        snprintf(it->avatar, sizeof it->avatar, "https://static-cdn.jtvnw.net/ttv-boxart/%s-150x150.jpg", pic);
    }
    it->viewers = viewers;
    it->live = kind == IT_STREAM;
    if (up_s >= 0) it->started_ms = wall_ms() - (int64_t)up_s * 1000;
}

/* hero_rows <ref03|ref05|vods|long|empty> [loading]: rebuilds the fixture row and sends it as HERO_ROWS */
REGISTER_TD("hero_rows", td_hero_rows);
int td_hero_rows(const char *args)
{
    char *av[4], buf[128];
    int n = td_args(args, av, 4, buf, sizeof buf);
    if (!host || n < 1) { td_fail("hero_rows: no host or no fixture"); return 1; }
    items_free(&fixture);
    const char *f = av[0];
    if (!strcmp(f, "ref03") || !strcmp(f, "ref05")) {
        /* the first row of ref shots 03-05 (followed live, by viewers); uptimes as their hero stats */
        add(IT_STREAM, "ohnepixel", "ohnePixel", "Grand Theft Auto VI",
            "\xF0\x9F\x94\xB4[DROPS] GTA 6 FULL PLAYTHROUGH *FINAL MISSIONS*\xF0\x9F\x94\xB4", 27020,
            7 * 3600 + 23 * 60 + 5, "509658");
        add(IT_STREAM, "xaryu", "Xaryu", "World of Warcraft", "raid night", 12702, 5 * 3600 + 24 * 60, "18122");
        add(IT_STREAM, "lirik", "LIRIK", "ROB RUN", "Pogging", 10978, 3 * 3600 + 57 * 60 + 10, "21779");
        add(IT_STREAM, "bonjwa", "Bonjwa", "Just Chatting", "Bonjwa Chat", 9517, 6 * 3600 + 58 * 60, "509658");
        add(IT_CHANNEL, "forsen", "forsen", "World of Warcraft", "", 0, -1, NULL);
        add(IT_STREAM, "grubby", "Grubby", "World of Warcraft", "grubby", 2346, 3 * 3600 + 20 * 60, "18122");
    } else if (!strcmp(f, "long")) {
        add(IT_STREAM, "longtitle", "Kanal mit einem sehr langen Anzeigenamen der abgeschnitten wird", "Just Chatting",
            "A very long stream title that does not fit on one line of the hero and therefore wraps onto a second line "
            "and is then cut with an ellipsis because the hero shows at most two lines of it", 1234567, 61, "21779");
        add(IT_STREAM, "second", "Second", "Chess", "second stream", 10, 600, "18122");
    } else if (!strcmp(f, "vods")) {
        add(IT_VOD, "vodonly", "VodOnly", "Chess", "a recording", 0, -1, NULL);
        add(IT_CHANNEL, "chan", "Chan", "", "", 0, -1, NULL);
    } else if (strcmp(f, "empty")) {
        td_fail("hero_rows: unknown fixture %s", f);
        return 1;
    }
    int loading = n > 1 && !strcmp(av[1], "loading");
    send(HERO_ROWS, loading, &fixture);
    app_dirty();
    return 0;
}

/* hero_state <loading|signedin|signedout|error> ["error text"] */
REGISTER_TD("hero_state", td_hero_state);
int td_hero_state(const char *args)
{
    char *av[3], buf[300];
    int n = td_args(args, av, 3, buf, sizeof buf);
    static const char *const names[] = { "loading", "signedin", "signedout", "error" };
    for (int i = 0; n >= 1 && i < 4; i++)
        if (!strcmp(av[0], names[i])) { send(HERO_STATE, i, n > 1 ? av[1] : ""); app_dirty(); return 0; }
    td_fail("hero_state: %s?", n ? av[0] : "");
    return 1;
}

/* hero_scroll <0|1>: the row list scrolls / rests */
REGISTER_TD("hero_scroll", td_hero_scroll);
int td_hero_scroll(const char *args)
{
    if (host) host->scrolling = args ? atoi(args) : 0;
    send(HERO_SCROLL, args ? atoi(args) : 0, NULL);
    return 0;
}

/* hero_is <login|->: the last HERO_CHANGED named this stream ("-" none) */
REGISTER_TD("hero_is", td_hero_is);
int td_hero_is(const char *args)
{
    const char *got = host ? host->last_hero : "(no host)";
    if (!args || strcmp(args, got)) { td_fail("hero_is: %s, expected %s", got, args ? args : ""); return 1; }
    return 0;
}

/* hero_counts <changed> <focus_me> <retry>: protocol messages the host got since it opened */
REGISTER_TD("hero_counts", td_hero_counts);
int td_hero_counts(const char *args)
{
    int c = -1, f = -1, r = -1;
    if (args) sscanf(args, "%d %d %d", &c, &f, &r);
    if (!host || c != host->n_changed || f != host->n_focus_me || r != host->n_retry) {
        td_fail("hero_counts: %d %d %d, expected %d %d %d", host ? host->n_changed : -1, host ? host->n_focus_me : -1,
                host ? host->n_retry : -1, c, f, r);
        return 1;
    }
    return 0;
}

/* hero_zone <hero|rows> [card]: where the host's focus is */
REGISTER_TD("hero_zone", td_hero_zone);
int td_hero_zone(const char *args)
{
    char *av[3], buf[64];
    int n = td_args(args, av, 3, buf, sizeof buf);
    if (!host || n < 1) { td_fail("hero_zone: no host"); return 1; }
    const char *z = host->zone ? "rows" : "hero";
    if (strcmp(z, av[0]) || (n > 1 && host->zone == 1 && atoi(av[1]) != host->card)) {
        td_fail("hero_zone: %s %d, expected %s %s", z, host->card, av[0], n > 1 ? av[1] : "");
        return 1;
    }
    return 0;
}
