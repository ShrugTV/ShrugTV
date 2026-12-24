/*
 * Start splash (P19; login_misc.md 1.2, home.md 1.2, theme.md 5.10; Android StartSplash.kt, SplashRules.kt).
 *
 * NAV_SPLASH (app.c's first route) opens home and lays the splash over it as an overlay that takes no keys: they go
 * to home underneath (home-v3, Compose: the splash Box is not focusable). Once per process (SplashRules.claim).
 * Hidden when elapsed >= 5000 ms or (home ready and elapsed >= pref_splash_min_ms), checked on a 50 ms grid like
 * Android's polling loop. "Ready" is EV_SPLASH_HOME_READY (home has rows or finished loading; P20 emits it, see
 * cr_P19.md 1) or, while home is still the 0.6.x screen, that screen being open (it shows its own "Loading").
 * Look (FULL): background, accent glow 1040 px, logo 320 px, greeting 18 sp SemiBold 208 px below the centre,
 * "v<version>" 11 sp 56 px above the bottom; the extras fade in over 450 ms, the exit fades out over 350 ms while
 * scaling to 1.04 about the centre. With the theme's animations off both are instant (anim.h: the splash is one of
 * the two things that switch gates).
 * Cost: until the exit the splash covers home (nav_cover), so the first frame draws the splash
 * alone and home underneath only as a warm pass; the exit fades with alpha and scale pushed per draw call, without a
 * full-screen layer (a frame of 22-28 ms on the TV). Each run logs "splash: ready <ms> hide <ms> closed <ms> min <ms>
 * late <ms>" from the splash's start (ready -1 = never; late = how far the hide came after its 50 ms grid point).
 */
#include "account.h"
#include "anim.h"
#include "app.h"
#include "clock.h"
#include "events.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "keys.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* scr.c, not in scr.h yet (contract append pending): s paints every pixel, the screens below only warm */
void nav_cover(Screen *s, int on);

/* The home screen is ready (rows or loading finished): the shared EV_HOME_READY of events.h (cr_P19.md 1). */
#define EV_SPLASH_HOME_READY EV_HOME_READY

enum { SPLASH_MAX_MS = 5000, SPLASH_POLL_MS = 50, EXTRAS_MS = 450, EXIT_MS = 350, EXIT_FAST_MS = 150 };
typedef enum { STYLE_FULL, STYLE_LOGO, STYLE_OFF } SplashStyle;

typedef struct {
    SplashStyle style;
    int greeting;
    Uint32 min_ms;
    Uint32 t0;
    int ready, exiting, close_posted, hold;
    int fast;                     /* home was ready: EXIT_FAST_MS fade */
    Tween extras, exit;
    AppTimer timer;
    Uint32 timer_due;             /* elapsed ms the timer wakes at */
    int listen;
    Sint32 ready_ms, hide_ms;     /* elapsed ms when home counted as ready / the exit began, -1 = not yet */
    Uint32 hide_due;              /* the grid point the hide was due at */
} Splash;

extern const ScreenDef splash_def;

static int claimed;               /* SplashRules.claim: once per process */
static int ready_seen;            /* EV_SPLASH_HOME_READY arrived before the splash was open */

/* ---- rules (SplashRules.kt), pure ---- */

static SplashStyle style_of(const char *v)
{
    if (v && !strcmp(v, "logo")) return STYLE_LOGO;
    if (v && !strcmp(v, "off")) return STYLE_OFF;
    return STYLE_FULL;            /* Style.of: unknown -> FULL */
}

static int splash_hide(Uint32 elapsed, int ready, Uint32 min_ms)
{
    return elapsed >= SPLASH_MAX_MS || (ready && elapsed >= min_ms);
}

static StrId greeting_id(int hour)
{
    if (hour >= 5 && hour <= 10) return S_splash_greeting_morning;
    if (hour >= 11 && hour <= 17) return S_splash_greeting_day;
    if (hour >= 18 && hour <= 22) return S_splash_greeting_evening;
    return S_splash_greeting_night;
}

/* greeting with the display name, else the login (HomeActivity.kt:114); at a cold start the kept display name */
static int is_blank(const char *s)
{
    for (; s && *s; s++)
        if (*s != ' ' && *s != '\t' && *s != '\n' && *s != '\r') return 0;
    return 1;
}

static void greeting_text(char *out, size_t n)
{
    struct tm tmv;
    local_time(wall_ms(), &tmv);
    const char *base = tr(greeting_id(tmv.tm_hour));
    const Account *a = acc_get();
    /* userDisplayName.ifBlank { userLogin }, then name.isBlank() -> the plain greeting */
    const char *name = a ? (!is_blank(a->display_name) ? a->display_name : a->login) : "";
    if (is_blank(name)) snprintf(out, n, "%s", base);
    else TRF(out, n, S_splash_greeting_named, TA_S(base), TA_S(name));
}

/* ---- the overlay ---- */

static int below_ready(void)
{
    return ready_seen;
}

static void on_wake(void *ud)
{
    Splash *st = ud;
    st->timer = 0;
}

static void on_ready(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data;
    Splash *st = ud;
    st->ready = 1;
    /* Home is ready (its cached rows come within about 0.1 s): a short fade, it is waiting time and nothing else
     *. pref_splash_min_ms still holds, as on Android: whoever sets it wants to see the splash */
    st->fast = 1;
    app_dirty();
}

static void close_splash(void *ud)
{
    unsigned gen = (unsigned)(uintptr_t)ud;
    if (!nav_alive(gen)) return;
    Screen *s = nav_find(&splash_def);
    if (!s || s->gen != gen) return;
    Splash *st = s->st;
    fprintf(stderr, "splash: ready %d hide %d closed %u min %u late %d\n", (int)st->ready_ms, (int)st->hide_ms,
            (unsigned)(app_now() - st->t0), (unsigned)st->min_ms,
            st->hide_ms < 0 ? -1 : (int)(st->hide_ms - (Sint32)st->hide_due));
    if (nav_top() == s) nav_pop();
    else nav_close(s);
}

static void sp_enter(Screen *s, const void *arg)
{
    Splash *st = s->st;
    st->style = style_of(pref_str(PREF_pref_splash_style));
    st->greeting = pref_bool(PREF_pref_splash_greeting);
    long long m = pref_int(PREF_pref_splash_min_ms);
    st->min_ms = (Uint32)(m < 0 ? 0 : m > SPLASH_MAX_MS ? SPLASH_MAX_MS : m);
    st->hold = arg ? *(const int *)arg : 0;
    st->t0 = app_now();
    st->ready = 0;
    st->fast = 0;
    st->ready_ms = st->hide_ms = -1;
    tween_set(&st->exit, 0);
    tween_set(&st->extras, 0);
    /* extras = true right away; animateFloatAsState(tween(450 or 0)), only FULL shows them */
    if (st->style == STYLE_FULL) tween_to(&st->extras, 1, anim_enabled() ? EXTRAS_MS : 0, EASE_FAST_OUT_SLOW_IN);
    st->listen = app_listen(EV_SPLASH_HOME_READY, on_ready, st);
    nav_cover(s, 1);
    icon_tex(IC_shrugtv_logo, dp(160), NULL, NULL);      /* read here, not by the loader: the first frame shows it */
}

static void sp_leave(Screen *s)
{
    Splash *st = s->st;
    if (st->timer) app_timer_cancel(st->timer);
    if (st->listen) app_unlisten(st->listen);
    nav_cover(s, 0);
}

/* no key of its own: everything goes to home underneath (SCR_PASS_UNHANDLED) */
static int sp_key(Screen *s, const KeyEv *k)
{
    (void)s; (void)k;
    return 0;
}

static int sp_tick(Screen *s, Uint32 now)
{
    Splash *st = s->st;
    int redraw = 0;
    if (!st->exiting) {
        int ready = !st->hold && (st->ready || below_ready());
        if (ready) st->fast = 1;
        Uint32 elapsed = now - st->t0;
        if (ready && st->ready_ms < 0) st->ready_ms = (Sint32)elapsed;
        /* Android checks every 50 ms from the start: the hide happens on that grid */
        Uint32 polled = elapsed / SPLASH_POLL_MS * SPLASH_POLL_MS;
        if (splash_hide(polled, ready, st->min_ms)) {
            st->exiting = 1;
            st->hide_ms = (Sint32)elapsed;
            /* the grid point it was due at: the cap, or the first one at or after both ready and min */
            Uint32 want = SPLASH_MAX_MS;
            if (ready) {
                Uint32 r = (Uint32)st->ready_ms > st->min_ms ? (Uint32)st->ready_ms : st->min_ms;
                r = (r + SPLASH_POLL_MS - 1) / SPLASH_POLL_MS * SPLASH_POLL_MS;
                if (r < want) want = r;
            }
            st->hide_due = want;
            nav_cover(s, 0);          /* home shows through the fade from now on */
            tween_to(&st->exit, 1, anim_enabled() ? (st->fast ? EXIT_FAST_MS : EXIT_MS) : 0, EASE_FAST_OUT_SLOW_IN);
            redraw = 1;
        } else {
            Uint32 due = ready && st->min_ms < SPLASH_MAX_MS ? st->min_ms : SPLASH_MAX_MS;
            if (due <= polled) due = polled + SPLASH_POLL_MS;
            due = (due + SPLASH_POLL_MS - 1) / SPLASH_POLL_MS * SPLASH_POLL_MS;
            if (st->timer && st->timer_due > due) { app_timer_cancel(st->timer); st->timer = 0; }
            if (!st->timer) {
                st->timer = app_timer(due - elapsed, on_wake, st);
                st->timer_due = due;
            }
        }
    }
    if (!tween_done(&st->extras)) redraw = 1;
    if (st->exiting) {
        if (!tween_done(&st->exit)) redraw = 1;
        else if (!st->close_posted) {
            st->close_posted = 1;
            app_post(close_splash, (void *)(uintptr_t)s->gen);
            redraw = 1;
        }
    }
    return redraw;
}

static void draw_content(Splash *st)
{
    gfx_tag("splash");
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), T.c.background);
    float ex = st->style == STYLE_FULL ? tween_value(&st->extras) : 0;
    if (st->style == STYLE_FULL && ex > 0) {
        /* Box(520 dp) with Brush.radialGradient(Accent alpha 0.28 -> Transparent), radius = half the box */
        gfx_push_alpha(ex);
        gfx_radial(SCREEN_W / 2.0f, SCREEN_H / 2.0f, dp(260), ARGB(lroundf(0.28f * 255), T.c.accent), 0x00000000u);
        gfx_pop_alpha();
    }
    /* the vector has a fixed white fill (not tinted by the theme) */
    icon_draw(IC_shrugtv_logo, (SCREEN_W - dp(160)) / 2, (SCREEN_H - dp(160)) / 2, dp(160), 0xFFFFFFFFu);
    if (st->style == STYLE_FULL && ex > 0) {
        if (st->greeting) {
            char g[200];
            greeting_text(g, sizeof g);
            TextStyle ts = text_style(18, FW_SEMIBOLD);
            ts.family = FONT_INTER;
            TextBox box = { 0, 1, TXT_LEFT };
            TextMetrics m = text_measure(g, &ts, &box);
            /* offset(y = 104.dp) on a text centred in the box */
            text_draw(g, &ts, &box, (SCREEN_W - m.w) / 2, (SCREEN_H - m.h) / 2 + dp(104), argb_fade(T.c.textMuted, ex));
        }
        char v[64];
        snprintf(v, sizeof v, "v%s", app_version());
        TextStyle vs = text_style(11, FW_REGULAR);
        vs.family = FONT_INTER;
        TextBox vb = { 0, 1, TXT_LEFT };
        TextMetrics vm = text_measure(v, &vs, &vb);
        Argb vc = argb_fade(T.c.textMuted, 0.6f * ex);
        text_draw(v, &vs, &vb, (SCREEN_W - vm.w) / 2, SCREEN_H - dp(28) - vm.h, vc);
    }
    gfx_tag(NULL);
}

static void sp_draw(Screen *s)
{
    Splash *st = s->st;
    /* the last frame of the fade ends the animation, and nothing else woke the loop: the invisible splash stayed for
     * another 40-560 ms on the C3 until some network answer did */
    if (st->exiting) app_dirty();
    if (!st->exiting) {
        draw_content(st);
        return;
    }
    float p = tween_value(&st->exit);
    if (p >= 1) return;
    float alpha = 1 - p, scale = 1 + 0.04f * p;
    /* fadeOut + scaleOut of the whole splash, alpha and scale per draw call: no full-screen render target (it cost a
     * frame of 22-28 ms on the TV). Not an exact group alpha - the logo and the texts blend over
     * the fading background instead of over home - accepted for a fade of 150-350 ms. */
    gfx_push_alpha(alpha);
    gfx_push_scale(SCREEN_W / 2.0f, SCREEN_H / 2.0f, scale);
    draw_content(st);
    gfx_pop_scale();
    gfx_pop_alpha();
}

const ScreenDef splash_def = {
    "splash", sizeof(Splash), SCR_OVERLAY | SCR_PASS_UNHANDLED, TRANS_NONE, TRANS_NONE,
    sp_enter, sp_leave, NULL, NULL, sp_key, NULL, sp_tick, sp_draw, NULL, NULL
};
REGISTER_SCREEN(splash_def);

static void on_ready_global(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data; (void)ud;
    ready_seen = 1;
}

REGISTER_INIT(splash_init, INIT_SCREENS);
int splash_init(void)
{
    app_listen(EV_SPLASH_HOME_READY, on_ready_global, NULL);
    return 0;
}

/* HomeActivity.onCreate: home first, the splash over it on a cold start */
REGISTER_ROUTE(NAV_SPLASH, splash_route, 10);
void splash_route(const struct NavArg *a)
{
    (void)a;
    nav_go(NAV_HOME, NULL);
    if (claimed) return;
    claimed = 1;
    if (style_of(pref_str(PREF_pref_splash_style)) == STYLE_OFF) return;
    nav_push(&splash_def, NULL);
}

#ifdef SHRUG_DESKTOP
/* ---- testdrive (PC build) ---- */

static Screen *find_splash(void) { return nav_find(&splash_def); }

/* splash_show [hold]: the splash again (claim ignored); hold = never ready, so it stays until 5000 ms */
REGISTER_TD("splash_show", td_splash_show);
int td_splash_show(const char *args)
{
    static int hold;
    hold = args && strstr(args, "hold") != NULL;
    ready_seen = 0;
    nav_push(&splash_def, &hold);
    return 0;
}

/* splash_is none|showing|exiting */
REGISTER_TD("splash_is", td_splash_is);
int td_splash_is(const char *args)
{
    Screen *s = find_splash();
    const char *now = !s ? "none" : ((Splash *)s->st)->exiting ? "exiting" : "showing";
    char *av[2], buf[64];
    if (td_args(args, av, 2, buf, sizeof buf) < 1 || strcmp(av[0], now)) {
        td_fail("splash_is: %s", now);
        return 1;
    }
    return 0;
}

/* splash_ready: what the home screen emits once it has rows */
REGISTER_TD("splash_ready", td_splash_ready);
int td_splash_ready(const char *args)
{
    (void)args;
    app_emit(EV_SPLASH_HOME_READY, 0, NULL, NULL);
    return 0;
}

/* splash_rules: SplashRules.hide/greeting/Style.of and the min clamp, without frames (SplashRulesTest cases) */
REGISTER_TD("splash_rules", td_splash_rules);
int td_splash_rules(const char *args)
{
    (void)args;
    int bad = 0;
#define CHECK(c) do { if (!(c)) { td_fail("splash_rules: %s", #c); bad = 1; } } while (0)
    CHECK(!splash_hide(0, 0, 600));
    CHECK(!splash_hide(599, 1, 600));
    CHECK(splash_hide(600, 1, 600));
    CHECK(!splash_hide(4999, 0, 600));
    CHECK(splash_hide(5000, 0, 600));
    CHECK(splash_hide(0, 1, 0));
    CHECK(greeting_id(4) == S_splash_greeting_night);
    CHECK(greeting_id(5) == S_splash_greeting_morning);
    CHECK(greeting_id(10) == S_splash_greeting_morning);
    CHECK(greeting_id(11) == S_splash_greeting_day);
    CHECK(greeting_id(17) == S_splash_greeting_day);
    CHECK(greeting_id(18) == S_splash_greeting_evening);
    CHECK(greeting_id(22) == S_splash_greeting_evening);
    CHECK(greeting_id(23) == S_splash_greeting_night);
    CHECK(greeting_id(0) == S_splash_greeting_night);
    CHECK(style_of("full") == STYLE_FULL);
    CHECK(style_of("logo") == STYLE_LOGO);
    CHECK(style_of("off") == STYLE_OFF);
    CHECK(style_of("bogus") == STYLE_FULL);
    CHECK(style_of(NULL) == STYLE_FULL);
#undef CHECK
    return bad;
}

#endif
