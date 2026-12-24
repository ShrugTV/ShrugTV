/* NEEDS-CONTRACT: scr.h reg.h app.h */
/*
 * Unit test of the screen stack and routes (src/app/scr.c, P00b): push/pop, unique gens and nav_alive, pause/resume
 * under opaque screens, key routing (modal, pass-unhandled), what ticks and what draws, results, close/replace/reset,
 * the job/image group drop on leave, routes (registered winner, "not ported yet", names) and a covering overlay
 * (nav_cover: frame 1 alone, then warm passes at most every 100 ms), the page transitions
 * (snapshot before the change, fade over the new page, never with a video screen or the switch off)
 * and dialogs coming in (TRANS_SLIDE_UP, rise.h).
 */
#define SDL_MAIN_HANDLED   /* a plain main(), not SDL_main */
#include "scr.h"
#include "app.h"
#include "reg.h"
#include "anim.h"
#include "gfx.h"
#include "theme.h"

#include <stdio.h>
#include <string.h>
#include "log_stub.h"   /* the area log as no-ops */

/* ---- fakes of the kernel around scr.c ---- */
static Uint32 fake_now = 1234;
static int dirties;
static Uint32 dirty_at;
Uint32 app_now(void) { return fake_now; }
void app_dirty(void) { dirties++; }
void app_dirty_at(Uint32 t) { dirty_at = t; }
void nav_cover(Screen *s, int on);   /* scr.c, not in scr.h yet */
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); }
static unsigned dropped_jobs[16], dropped_imgs[16];
static int n_dj, n_di;
void jobs_drop_group(unsigned g) { if (n_dj < 16) dropped_jobs[n_dj++] = g; }
void img_forget_group(unsigned g) { if (n_di < 16) dropped_imgs[n_di++] = g; }
static int scrims, punches;
void gfx_scrim(Argb c) { (void)c; scrims++; }
void gfx_punch(Rectf r) { (void)r; punches++; }
static int left_out, defers;         /* shapes the next deferring pass leaves out, passes begun */
void gfx_defer_begin(int us) { (void)us; defers++; }
int gfx_defer_end(void) { int n = left_out; left_out = 0; return n; }
static int spent = -1;
void gfx_defer_spent(int us) { spent = us; }
static char log_[2048];
/* the snapshot of the page transitions (one cached layer): what was drawn into it, how often it was laid over a frame
 * and with what alpha; snap_lost = another layer took its slot */
Theme T;
static int snap_ok = 1, snap_lost, snap_takes, snap_draws, animating, anim_on = 1;
static Uint64 perf_us;
static unsigned snap_gen;
static float snap_alpha;
static int fake_layer;
Layer *gfx_cached_layer(uint64_t key, int w, int h) { (void)key; (void)w; (void)h; return snap_ok ? (Layer *)&fake_layer : NULL; }
int gfx_cached_begin(Layer *l, unsigned gen)
{
    if (!l) return 0;
    if (!snap_lost && gen == snap_gen) return 0;
    snap_lost = 0;
    snap_gen = gen;
    snap_takes++;
    perf_us += 7000;
    strcat(log_, "[snap ");
    return 1;
}
void gfx_cached_end(void) { strcat(log_, "] "); }
void gfx_cached_draw(Layer *l, Rectf r, float a) { (void)l; (void)r; snap_draws++; snap_alpha = a; }
void gfx_cached_free(Layer *l) { (void)l; }
float preview_shown(unsigned owner) { (void)owner; return 0; }
void gfx_fill(Rectf r, Argb c) { (void)r; (void)c; }
int anim_enabled(void) { return anim_on; }
static Uint32 tick_ms;               /* how long the next tick takes */
Uint64 SDL_GetPerformanceCounter(void) { return perf_us; }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000; }
float ease(Ease e, float t) { (void)e; return t; }
void app_animating(void) { animating++; }
/* rise.h: how far in what came at `since` is, and what the drawing between begin and end gets */
static Uint32 rise_since;
static float rise_in = 0.5f, rise_alpha, rise_dy;
float anim_rise(Uint32 since) { rise_since = since; return rise_in; }
void gfx_push_alpha(float a) { rise_alpha = a; strcat(log_, "<"); }
void gfx_push_translate(float dx, float dy) { (void)dx; rise_dy = dy; }
void gfx_pop_translate(void) {}
void gfx_pop_alpha(void) { strcat(log_, "> "); }

/* ---- a log of callbacks (log_ above) ---- */
static void L(const char *who, const char *what)
{
    size_t n = strlen(log_);
    snprintf(log_ + n, sizeof log_ - n, "%s.%s ", who, what);
}

typedef struct { int consume; int ticks; } St;

static void s_enter(Screen *s, const void *arg) { L(s->def->name, "enter"); if (arg) ((St *)s->st)->consume = *(const int *)arg; }
static void s_leave(Screen *s) { L(s->def->name, "leave"); }
static void s_pause(Screen *s) { L(s->def->name, "pause"); }
static void s_resume(Screen *s) { L(s->def->name, "resume"); }
static int  s_key(Screen *s, const KeyEv *k) { (void)k; L(s->def->name, "key"); return ((St *)s->st)->consume; }
static int  s_tick(Screen *s, Uint32 now)
{
    (void)now;
    L(s->def->name, "tick");
    perf_us += tick_ms * 1000;
    return ++((St *)s->st)->ticks == 1;
}
static void s_draw(Screen *s) { L(s->def->name, "draw"); }
static void s_event(Screen *s, int ev, int a, void *d) { (void)ev; (void)a; (void)d; L(s->def->name, "event"); }
static int last_result = -99;
static void s_result(Screen *s, int code, const void *d) { (void)d; L(s->def->name, "result"); last_result = code; }

#define DEF(var, name, flags) \
    const ScreenDef var = { name, sizeof(St), flags, TRANS_NONE, TRANS_NONE, s_enter, s_leave, s_pause, s_resume, \
                            s_key, NULL, s_tick, s_draw, s_event, s_result }
DEF(home_def, "home", SCR_OPAQUE);
DEF(page_def, "page", SCR_OPAQUE);
DEF(over_def, "over", SCR_OVERLAY | SCR_PASS_UNHANDLED | SCR_SCRIM);
DEF(modal_def, "modal", SCR_OVERLAY | SCR_MODAL);
DEF(video_def, "video", SCR_OPAQUE | SCR_VIDEO | SCR_TICK_BELOW);
DEF(notported_def, "notported", SCR_OPAQUE);
static const ScreenDef dialog_def = { "dialog", sizeof(St), SCR_OVERLAY | SCR_SCRIM, TRANS_SLIDE_UP, TRANS_NONE, s_enter,
                                      s_leave, s_pause, s_resume, s_key, NULL, s_tick, s_draw, s_event, s_result };
static const ScreenDef fpage_def = { "fpage", sizeof(St), SCR_OPAQUE, TRANS_FADE, TRANS_FADE, s_enter, s_leave, s_pause,
                                     s_resume, s_key, NULL, s_tick, s_draw, s_event, s_result };

/* the generated route table: only NAV_HOME is registered */
static int home_routed;
static void route_home(const struct NavArg *a) { (void)a; home_routed++; }
const RegRoute reg_routes[] = { { NAV_HOME, 10, route_home, "test" }, { 0, 0, NULL, NULL } };
const int reg_n_routes = 1;

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define LOGIS(s) do { CHECK(!strcmp(log_, s)); if (strcmp(log_, s)) printf("  log: '%s'\n", log_); log_[0] = 0; } while (0)

/* OK on the press: a screen that logs the actions it gets */
static int q_key(Screen *s, const KeyEv *k)
{
    static const char *names[] = { "down", "repeat", "up", "long", "click" };
    L(s->def->name, names[k->act]);
    return 1;
}
const ScreenDef quick_def = { "quick", sizeof(St), SCR_OPAQUE | SCR_OK_ON_DOWN, TRANS_NONE, TRANS_NONE, s_enter, s_leave,
                              s_pause, s_resume, q_key, NULL, s_tick, s_draw, s_event, s_result };
static int asks_on_down;
static int a_key(Screen *s, const KeyEv *k)
{
    q_key(s, k);
    if (k->act == KA_DOWN && asks_on_down) nav_ok_on_down();
    return 1;
}
const ScreenDef ask_def = { "ask", sizeof(St), SCR_OPAQUE, TRANS_NONE, TRANS_NONE, s_enter, s_leave,
                            s_pause, s_resume, a_key, NULL, s_tick, s_draw, s_event, s_result };

static void ok_ev(KeyAction a)
{
    KeyEv k;
    memset(&k, 0, sizeof k);
    k.code = K_OK;
    k.act = a;
    nav_key(&k);
}

static void test_ok_on_down(void)
{
    nav_push(&quick_def, NULL);
    log_[0] = 0;
    /* the press clicks at once, the release's CLICK is dropped */
    ok_ev(KA_DOWN);
    LOGIS("quick.down quick.click ");
    ok_ev(KA_UP);
    ok_ev(KA_CLICK);
    LOGIS("quick.up ");
    /* a long press: LONG still comes, no CLICK after it, the next press starts clean */
    ok_ev(KA_DOWN);
    ok_ev(KA_LONG);
    ok_ev(KA_UP);
    LOGIS("quick.down quick.click quick.long quick.up ");
    ok_ev(KA_DOWN);
    LOGIS("quick.down quick.click ");
    ok_ev(KA_UP);
    ok_ev(KA_CLICK);
    log_[0] = 0;
    /* a screen without the flag asks for one element; without asking it clicks on the release */
    nav_push(&ask_def, NULL);
    log_[0] = 0;
    asks_on_down = 1;
    ok_ev(KA_DOWN);
    ok_ev(KA_UP);
    ok_ev(KA_CLICK);
    LOGIS("ask.down ask.click ask.up ");
    asks_on_down = 0;
    ok_ev(KA_DOWN);
    ok_ev(KA_UP);
    ok_ev(KA_CLICK);
    LOGIS("ask.down ask.up ask.click ");
    nav_pop();
    nav_pop();
    log_[0] = 0;
}

/* the start splash: an overlay over home that paints everything; home keeps ticking and is drawn only to warm */
static void test_cover(void)
{
    nav_reset(&home_def, NULL);
    Screen *c = nav_push(&over_def, NULL);
    nav_cover(c, 1);
    log_[0] = 0;
    nav_tick(0);
    LOGIS("home.tick over.tick ");      /* not paused: home loads under it */
    dirties = 0;
    nav_draw();                          /* frame 1: the cover alone, frame 2 asked for at once */
    LOGIS("over.draw ");
    CHECK(dirties == 1);
    nav_draw();                          /* frame 2 warms home */
    LOGIS("home.draw over.draw ");
    fake_now += 40;
    dirty_at = 0;
    nav_draw();                          /* 40 ms later: skipped, the next warm pass is asked for */
    LOGIS("over.draw ");
    CHECK(dirty_at == fake_now - 40 + 100);
    fake_now += 60;
    nav_draw();                          /* 100 ms after the last warm pass */
    LOGIS("home.draw over.draw ");
    log_[0] = 0;
    fake_now += 100;
    left_out = 3;
    dirties = defers = 0;
    nav_draw();                          /* over its time: the next frame goes on at once, not after 100 ms */
    CHECK(dirties == 1 && defers == 1);
    fake_now += 16;
    nav_draw();
    CHECK(defers == 2);
    fake_now += 16;
    nav_draw();                          /* finished: the 100 ms count again */
    CHECK(defers == 2);
    log_[0] = 0;
    nav_cover(c, 0);                     /* the exit: home shows through */
    nav_draw();
    LOGIS("home.draw over.draw ");
    nav_cover(c, 1);
    nav_draw();
    LOGIS("over.draw ");
    nav_pop();                           /* closing it ends the cover too */
    log_[0] = 0;
    nav_draw();
    LOGIS("home.draw ");
    Screen *o = nav_push(&over_def, NULL);
    log_[0] = 0;
    nav_draw();
    LOGIS("home.draw over.draw ");      /* another overlay later is not covered by the old gen */
    (void)o;
    nav_reset(&home_def, NULL);
    log_[0] = 0;
    fake_now = 1234;
}

/* a dialog fades in and rises from its first frame on, the page under it stands; it takes no snapshot, going it has
 * none of it */
static void test_rise(void)
{
    nav_reset(&home_def, NULL);
    log_[0] = 0;
    snap_takes = 0;
    fake_now = 5000;
    nav_push(&dialog_def, NULL);
    fake_now = 5040;
    scrims = 0;
    nav_draw();
    LOGIS("dialog.enter home.draw <dialog.draw > ");
    CHECK(rise_since == 5000 && rise_alpha == 0.5f && rise_dy == 6 && scrims == 1);
    nav_pop();
    LOGIS("dialog.leave ");
    nav_draw();
    LOGIS("home.draw ");
    CHECK(snap_takes == 0);
    fake_now = 1234;
}

/* page transitions */
static void test_fade(void)
{
    nav_reset(&home_def, NULL);
    log_[0] = 0;
    snap_takes = snap_draws = animating = 0;
    /* push of a fading page: the old page is drawn into the snapshot before the new one enters */
    Screen *f = nav_push(&fpage_def, NULL);
    LOGIS("[snap home.draw ] home.pause fpage.enter ");
    CHECK(snap_takes == 1);
    /* frame 0: the new page, then the snapshot over it, already one frame (16 of 160 ms) along; the time the snapshot
     * took is not there for new things */
    spent = -1;
    nav_draw();
    LOGIS("fpage.draw ");
    CHECK(snap_draws == 1 && animating == 1 && snap_alpha > 0.89f && snap_alpha < 0.91f && spent == 7000);
    spent = -1;
    /* keys go to the new page at once */
    KeyEv k;
    memset(&k, 0, sizeof k);
    k.code = K_LEFT;
    nav_key(&k);
    LOGIS("fpage.key ");
    fake_now += 72;
    nav_draw();
    CHECK(snap_draws == 2 && snap_alpha > 0.44f && snap_alpha < 0.46f && spent == -1);
    /* a second change while it runs keeps the snapshot and the clock */
    nav_pop();
    CHECK(snap_takes == 1);
    log_[0] = 0;
    fake_now += 72;
    nav_draw();
    LOGIS("home.draw ");
    CHECK(snap_draws == 2 && animating == 2);   /* 160 ms over: no snapshot, no further frame */
    /* pop of the fading page later: a fresh snapshot of it */
    nav_push(&fpage_def, NULL);
    nav_draw();
    fake_now += 200;
    nav_draw();
    log_[0] = 0;
    snap_takes = 0;
    nav_pop();
    LOGIS("[snap fpage.draw ] fpage.leave home.resume ");
    CHECK(snap_takes == 1);
    fake_now += 200;
    nav_draw();
    log_[0] = 0;
    /* no fade: a TRANS_NONE page, the switch off, no render targets, a video screen before or after */
    snap_takes = 0;
    nav_push(&page_def, NULL);
    nav_pop();
    anim_on = 0;
    nav_push(&fpage_def, NULL);
    nav_pop();
    anim_on = 1;
    snap_ok = 0;
    nav_push(&fpage_def, NULL);
    nav_pop();
    snap_ok = 1;
    CHECK(snap_takes == 0);
    nav_push(&video_def, NULL);
    nav_push(&fpage_def, NULL);                 /* over the player */
    nav_pop();                                  /* back to the player */
    CHECK(snap_takes == 0);
    nav_pop();
    /* a player pushed while a fade runs ends it at once */
    f = nav_push(&fpage_def, NULL);
    CHECK(snap_takes == 1);
    snap_draws = 0;
    nav_push(&video_def, NULL);
    nav_draw();
    CHECK(snap_draws == 0);
    (void)f;
    /* another cached layer took the snapshot's slot: the fade ends instead of showing foreign content */
    nav_reset(&home_def, NULL);
    nav_push(&fpage_def, NULL);
    snap_draws = 0;
    snap_lost = 1;
    log_[0] = 0;
    nav_draw();
    LOGIS("fpage.draw [snap ] ");
    CHECK(snap_draws == 0);
    nav_reset(&home_def, NULL);
    log_[0] = 0;
    fake_now = 1234;
}

int main(void)
{
    KeyEv k;
    memset(&k, 0, sizeof k);
    k.code = K_OK;

    /* push, gens, alive */
    Screen *h = nav_push(&home_def, NULL);
    unsigned v0 = nav_version();
    int consume = 1;
    Screen *p = nav_push(&page_def, &consume);
    LOGIS("home.enter home.pause page.enter ");   /* covered screens pause before the new one enters */
    CHECK(nav_depth() == 2 && nav_top() == p && p->depth == 1 && h->depth == 0);
    CHECK(h->gen && p->gen && h->gen != p->gen);
    CHECK(nav_alive(h->gen) && nav_alive(p->gen) && !nav_alive(0));
    CHECK(nav_version() != v0);
    CHECK(nav_find(&home_def) == h && nav_find(&modal_def) == NULL);

    /* the opaque top gets keys, ticks and draws alone; a slow tick is named, the first one from 10 ms on */
    nav_key(&k);
    LOGIS("page.key ");
    tick_ms = 12;
    CHECK(nav_tick(0) == 1);
    LOGIS("page.tick ");
    CHECK(!strcmp(log_last, "first tick of page: 12 ms"));
    log_last[0] = 0;
    nav_tick(0);
    CHECK(!log_last[0]);
    tick_ms = 50;
    nav_tick(0);
    CHECK(!strcmp(log_last, "tick of page: 50 ms"));
    tick_ms = 0;
    LOGIS("page.tick page.tick ");
    nav_draw();
    LOGIS("page.draw ");

    /* an overlay that passes unhandled keys down; drawn over the opaque one with a scrim */
    Screen *o = nav_push(&over_def, NULL);
    LOGIS("over.enter ");
    nav_key(&k);
    LOGIS("over.key page.key ");
    nav_draw();
    LOGIS("page.draw over.draw ");
    CHECK(scrims == 1);
    nav_tick(0);
    LOGIS("page.tick over.tick ");

    /* a modal takes every key */
    Screen *m = nav_push(&modal_def, NULL);
    LOGIS("modal.enter ");
    nav_key(&k);
    LOGIS("modal.key ");

    /* broadcast reaches every screen */
    nav_broadcast(1, 2, NULL);
    LOGIS("home.event page.event over.event modal.event ");

    /* pop with a result to the one below; the popped instance's groups are dropped */
    unsigned mg = m->gen;
    nav_pop_result(7, NULL);
    LOGIS("modal.leave over.result ");
    CHECK(last_result == 7);
    CHECK(!nav_alive(mg));
    CHECK(n_dj == 1 && dropped_jobs[0] == mg && n_di == 1 && dropped_imgs[0] == mg);
    (void)o;

    /* close a screen in the middle; depths follow */
    nav_close(p);
    LOGIS("page.leave home.resume ");
    CHECK(nav_depth() == 2 && nav_top()->def == &over_def && nav_top()->depth == 1);
    nav_pop();
    LOGIS("over.leave ");
    CHECK(nav_top() == h);

    /* an opaque video screen pauses home; it ticks while covered (SCR_TICK_BELOW) and punches the video plane */
    Screen *vid = nav_push(&video_def, NULL);
    unsigned vg = vid->gen;
    LOGIS("home.pause video.enter ");
    nav_tick(0);   /* home is covered and does not tick */
    LOGIS("video.tick ");
    nav_draw();
    CHECK(punches == 1);
    LOGIS("video.draw ");
    nav_replace(&page_def, NULL);
    LOGIS("video.leave page.enter ");
    CHECK(!nav_alive(vg));

    /* reset to a root */
    nav_reset(&home_def, NULL);
    CHECK(nav_depth() == 1 && nav_top()->def == &home_def);
    log_[0] = 0;

    /* routes */
    nav_go(NAV_HOME, NULL);
    CHECK(home_routed == 1);
    nav_go(NAV_STATS, NULL);
    CHECK(nav_top()->def == &notported_def);
    CHECK(((St *)nav_top()->st)->consume == NAV_STATS);
    CHECK(nav_route_by_name("NAV_STATS") == NAV_STATS && nav_route_by_name("home") == NAV_HOME);
    CHECK(nav_route_by_name("nothing") == NAV__N);
    CHECK(!strcmp(nav_route_name(NAV_PLAYER), "NAV_PLAYER"));

    test_ok_on_down();
    test_cover();
    test_rise();
    test_fade();

    if (fails) { printf("test_scr: %d failure(s)\n", fails); return 1; }
    printf("test_scr: ok\n");
    return 0;
}
