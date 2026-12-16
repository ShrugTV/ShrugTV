/*
 * Screen stack and routes (scr.h, docs/arch/ARCHITECTURE.md 1-2): screens are pushed and popped here only; keys go
 * to the top (and through SCR_PASS_UNHANDLED overlays to the one below), ticks to what is visible plus
 * SCR_TICK_BELOW screens, drawing starts at the topmost opaque screen. A screen's gen is its job and image group:
 * leaving drops both. Routes come from REGISTER_ROUTE (registry_gen.c: one winner per NavRoute); a route nobody
 * registered opens the "not ported yet" screen (notported.c). Main thread only.
 * A covering overlay (nav_cover, the start splash) paints every pixel itself but must not pause or stop the screens
 * below: they keep ticking, and they are drawn under it only as a warm pass (pictures asked for, texts composed), not
 * in its first frame and at most every COVER_WARM_MS.
 */
#include "scr.h"
#include "app.h"
#include "gfx.h"
#include "img.h"
#include "jobs.h"
#include "reg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_SCREENS 16
#define COVER_WARM_MS 100
#define COVER_WARM_US 6000                /* a warm pass bakes shapes and texts for this long, the next frame goes on */

extern const ScreenDef notported_def;     /* notported.c */

static Screen *stack[MAX_SCREENS];
static unsigned char paused[MAX_SCREENS];
static int n;
static unsigned last_gen, version;

/* nav_cover: the overlay that covers everything below it (0 = none), frames drawn since, the last warm pass */
static struct { unsigned gen; unsigned frames; int warmed, unfinished; Uint32 warm_at; } cover;
static int warm_below;                    /* this frame is a warm pass: the screens below this index are not seen */
static int cover_only;

int nav_cover_only(void) { return cover_only; }

static int top_opaque(void)
{
    for (int i = n - 1; i >= 0; i--)
        if (stack[i]->def->flags & SCR_OPAQUE) return i;
    return 0;
}

/* Screens at or above the topmost opaque one are visible: resume those that were paused */
static void resume_uncovered(void)
{
    for (int i = top_opaque(); i < n; i++) {
        if (!paused[i]) continue;
        paused[i] = 0;
        if (stack[i]->def->resume) stack[i]->def->resume(stack[i]);
    }
}

static void renumber(void)
{
    for (int i = 0; i < n; i++) stack[i]->depth = i;
}

/* Frees an instance that is already off the stack */
static void destroy(Screen *s)
{
    unsigned g = s->gen;
    if (s->def->leave) s->def->leave(s);
    jobs_drop_group(g);
    img_forget_group(g);
    free(s->st);
    free(s);
}

/* Takes the top off the stack without resuming the one below */
static Screen *take_top(void)
{
    if (!n) return NULL;
    Screen *s = stack[--n];
    paused[n] = 0;
    version++;
    return s;
}

Screen *nav_push(const ScreenDef *d, const void *arg)
{
    ASSERT_MAIN();
    if (!d) return NULL;
    if (n == MAX_SCREENS) {
        fprintf(stderr, "scr: stack full, %s not opened\n", d->name);
        return NULL;
    }
    Screen *s = calloc(1, sizeof *s);
    void *st = calloc(1, d->state_size ? d->state_size : 1);
    if (!s || !st) { free(s); free(st); return NULL; }
    s->def = d;
    s->st = st;
    if (++last_gen == 0) last_gen = 1;
    s->gen = last_gen;
    s->depth = n;
    s->entered_at = app_now();
    stack[n] = s;
    paused[n] = 0;
    n++;
    version++;
    if (d->flags & SCR_OPAQUE)
        for (int i = 0; i < n - 1; i++) {
            if (paused[i]) continue;
            paused[i] = 1;
            if (stack[i]->def->pause) stack[i]->def->pause(stack[i]);
        }
    if (d->enter) d->enter(s, arg);
    app_dirty();
    return s;
}

void nav_pop(void)
{
    ASSERT_MAIN();
    Screen *s = take_top();
    if (!s) return;
    destroy(s);
    resume_uncovered();
    app_dirty();
}

void nav_pop_result(int code, const void *data)
{
    ASSERT_MAIN();
    Screen *s = take_top();
    if (!s) return;
    destroy(s);
    resume_uncovered();
    Screen *t = nav_top();
    if (t && t->def->result) t->def->result(t, code, data);
    app_dirty();
}

void nav_close(Screen *s)
{
    ASSERT_MAIN();
    for (int i = 0; i < n; i++) {
        if (stack[i] != s) continue;
        memmove(&stack[i], &stack[i + 1], (size_t)(n - i - 1) * sizeof stack[0]);
        memmove(&paused[i], &paused[i + 1], (size_t)(n - i - 1));
        n--;
        version++;
        renumber();
        destroy(s);
        resume_uncovered();
        app_dirty();
        return;
    }
}

void nav_replace(const ScreenDef *d, const void *arg)
{
    ASSERT_MAIN();
    Screen *s = take_top();
    if (s) destroy(s);
    nav_push(d, arg);
}

void nav_reset(const ScreenDef *root, const void *arg)
{
    ASSERT_MAIN();
    Screen *s;
    while ((s = take_top())) destroy(s);
    nav_push(root, arg);
}

Screen *nav_top(void) { return n ? stack[n - 1] : NULL; }

Screen *nav_find(const ScreenDef *d)
{
    for (int i = n - 1; i >= 0; i--)
        if (stack[i]->def == d) return stack[i];
    return NULL;
}

int nav_alive(unsigned gen)
{
    for (int i = 0; gen && i < n; i++)
        if (stack[i]->gen == gen) return 1;
    return 0;
}

int nav_depth(void) { return n; }
unsigned nav_version(void) { return version; }

/* OK on the press (SCR_OK_ON_DOWN, nav_ok_on_down) */
static int ok_click_now, ok_swallow;

void nav_ok_on_down(void) { ok_click_now = 1; }

static void route_key(const KeyEv *k);

void nav_key(const KeyEv *k)
{
    ASSERT_MAIN();
    int ok = k->code == K_OK || k->code == K_ENTER;
    if (ok && k->act == KA_CLICK && ok_swallow) { ok_swallow = 0; return; }
    if (ok && k->act == KA_DOWN) {
        ok_swallow = 0;
        Screen *t = nav_top();
        ok_click_now = t && (t->def->flags & SCR_OK_ON_DOWN);
    }
    route_key(k);
    if (ok && k->act == KA_DOWN && ok_click_now) {
        ok_click_now = 0;
        ok_swallow = 1;
        KeyEv c = *k;
        c.act = KA_CLICK;
        route_key(&c);
    }
}

static void route_key(const KeyEv *k)
{
    unsigned v = version;
    for (int i = n - 1; i >= 0; i--) {
        Screen *s = stack[i];
        int used = s->def->key ? s->def->key(s, k) : 0;
        if (used || version != v) return;
        unsigned f = s->def->flags;
        if ((f & SCR_MODAL) || !(f & SCR_PASS_UNHANDLED)) return;
    }
}

void nav_text(const char *utf8)
{
    ASSERT_MAIN();
    Screen *s = nav_top();
    if (s && s->def->text) s->def->text(s, utf8);
}

int nav_tick(Uint32 now)
{
    ASSERT_MAIN();
    int redraw = 0;
    unsigned v = version;
    int o = top_opaque();
    for (int i = 0; i < n; i++) {
        Screen *s = stack[i];
        if (!s->def->tick || (i < o && !(s->def->flags & SCR_TICK_BELOW))) continue;
        if (s->def->tick(s, now)) redraw = 1;
        if (version != v) return 1;   /* the stack changed under us: draw, the next pass ticks the rest */
    }
    return redraw;
}

/* Not in scr.h yet (a contract append, P00b): declared where it is used (splash.c). on = 1: s paints every pixel
 * from now on, so the screens below it are drawn only as a warm pass; on = 0 ends that (the splash starts to fade). */
void nav_cover(Screen *s, int on)
{
    ASSERT_MAIN();
    if (on && s) {
        cover.gen = s->gen;
        cover.frames = 0;
        cover.warmed = cover.unfinished = 0;
    } else if (!s || s->gen == cover.gen) {
        if (cover.gen) app_dirty();
        cover.gen = 0;
    }
}

/* The first screen to draw: the covering overlay itself, except in a warm pass. Frame 1 under a fresh cover draws it
 * alone (the cold start's first frame was 78-134 ms on the TV with the hidden home in it) and asks
 * for frame 2 at once, which warms; later frames warm at most every COVER_WARM_MS, and a frame that skipped asks for
 * the next warm pass so a change below is never left unwarmed. A warm pass works for COVER_WARM_US and goes on in the
 * next frame: home in one go held the splash for 61-131 ms. */
static int draw_from(int from)
{
    cover_only = 0;
    warm_below = 0;
    if (!cover.gen) return from;
    int c = -1;
    for (int i = n - 1; i >= from; i--)
        if (stack[i]->gen == cover.gen) { c = i; break; }
    if (c <= from) return from;
    Uint32 now = app_now();
    int warm = cover.frames > 0 && (!cover.warmed || cover.unfinished || (Uint32)(now - cover.warm_at) >= COVER_WARM_MS);
    if (warm) {
        cover.warmed = 1;
        cover.warm_at = now;
        warm_below = c;
    } else if (!cover.frames) {
        app_dirty();
    } else {
        app_dirty_at(cover.warm_at + COVER_WARM_MS);
    }
    cover.frames++;
    cover_only = !warm;
    return warm ? from : c;
}

void nav_draw(void)
{
    ASSERT_MAIN();
    int from = draw_from(top_opaque());
    if (warm_below) gfx_defer_begin(COVER_WARM_US);
    for (int i = from; i < n; i++) {
        if (warm_below && i == warm_below) {
            cover.unfinished = gfx_defer_end() > 0;
            if (cover.unfinished) app_dirty();
        }
        Screen *s = stack[i];
        unsigned f = s->def->flags;
        /* Dim behind a dialog-like overlay [assumption: Android dialog dim 0.6 until P12 measures it] */
        if ((f & SCR_SCRIM) && i > 0) gfx_scrim(ARGB(0x99, 0x000000));
        if (f & SCR_VIDEO) gfx_punch(rectf(0, 0, SCREEN_W, SCREEN_H));
        if (s->def->draw) s->def->draw(s);
    }
}

void nav_broadcast(int ev, int a, void *data)
{
    ASSERT_MAIN();
    /* A handler may change the stack: walk a copy and skip instances that went away */
    Screen *copy[MAX_SCREENS];
    unsigned gens[MAX_SCREENS];
    int m = n;
    for (int i = 0; i < m; i++) { copy[i] = stack[i]; gens[i] = stack[i]->gen; }
    for (int i = 0; i < m; i++)
        if (nav_alive(gens[i]) && copy[i]->def->event) copy[i]->def->event(copy[i], ev, a, data);
}

/* ---- routes ---- */

static const char *const ROUTE_NAMES[NAV__N] = {
    "NAV_SPLASH", "NAV_LOGIN", "NAV_HOME", "NAV_SEARCH", "NAV_CATEGORY", "NAV_CHANNEL", "NAV_CLIPS", "NAV_STATS",
    "NAV_SETTINGS", "NAV_SETTINGS_PAGE", "NAV_INFO_PAGE", "NAV_PLAYER", "NAV_CTXMENU", "NAV_FOLLOW_QR", "NAV_PAIR",
    "NAV_DEVICES", "NAV_SIGNOUT", "NAV_DEBUG", "NAV_GALLERY", "NAV_NOT_PORTED", "NAV_BROWSE"
};

const char *nav_route_name(NavRoute r) { return r >= 0 && r < NAV__N ? ROUTE_NAMES[r] : "NAV__N"; }

NavRoute nav_route_by_name(const char *name)
{
    if (!name) return NAV__N;
    for (int i = 0; i < NAV__N; i++)
        if (!strcasecmp(name, ROUTE_NAMES[i]) || !strcasecmp(name, ROUTE_NAMES[i] + 4)) return (NavRoute)i;
    return NAV__N;
}

void nav_go(NavRoute r, const NavArg *a)
{
    ASSERT_MAIN();
    NavArg none;
    memset(&none, 0, sizeof none);
    none.start_ms = -1;
    if (!a) a = &none;
    for (int i = 0; i < reg_n_routes; i++)
        if (reg_routes[i].route == (int)r && reg_routes[i].fn) {
            reg_routes[i].fn(a);
            return;
        }
    int route = (int)r;
    nav_push(&notported_def, &route);
}
