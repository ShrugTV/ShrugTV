/*
 * PC-only testdrive words of the home screen (P20):
 *   home_focus_is <hero | nav <i> | rows <row-id> <col> | none>   the focus
 *   home_rows_is <id:n,id:n,...>                                     the visible rows and their card counts ("-" = none)
 *   home_state                                                       logs login/loading/hero host
 *   home_order_is "<pref_row_order>" <id,id,...>                     HomeRowOrder.order (pure)
 *   home_duration_is <seconds> "<text>"                              formatDuration of the statistics card
 *   home_hero_draw <0|1>                                             0 = skip the hosted hero's draw (home's own
 *                                                                    frame time; the hero is P21's)
 *   home_row_alpha <row-id> <op> <v>                                 the row's alpha in the last frame (row_alpha;
 *                                                                    -1 = not drawn at all), op < <= = >= >
 *   home_age <ms>                                                    the data on screen are that much older
 *   home_retry_ms <ms>                                               the wait before the one automatic reload of a
 *                                                                    failed load (30 s)
 *   home_loads_mark                                                  remember the count of full network loads
 *   home_loads_is <n>                                                full loads that went to the network since the
 *                                                                    mark
 *   home_plan_asked_is <n>                                           schedule requests so far
 *   home_perf [mark]                                                 mark: remember the PerfStats counters; without:
 *                                                                    log what rose since the mark (the work of a key)
 */
#ifdef SHRUG_DESKTOP
#include "home.h"

#include "reg.h"
#include "testdrive.h"
#include "tw_schedule.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int home_dbg_focus(char *out, size_t n);
int home_dbg_rows(char *out, size_t n);
int home_dbg_state(char *out, size_t n);
extern int home_dbg_no_hero;
extern int home_dbg_net_loads;
extern Uint32 home_retry_ms;
int home_dbg_age(Uint32 ms);

static int expect(const char *what, const char *got, const char *want)
{
    if (!strcmp(got, want)) { td_log("%s: %s", what, got); return 0; }
    td_fail("%s is \"%s\", expected \"%s\"", what, got, want);
    return 0;
}

REGISTER_TD("home_focus_is", td_home_focus_is);
int td_home_focus_is(const char *args)
{
    char got[160];
    if (home_dbg_focus(got, sizeof got)) { td_fail("home_focus_is: no home screen"); return 0; }
    return expect("home focus", got, args);
}

/* home_rest_is <0|1|2> [login]: home at rest (home_rest.h: awake, dark, pictures) and the channel shown */
REGISTER_TD("home_rest_is", td_home_rest_is);
int td_home_rest_is(const char *args)
{
    char got[96];
    if (home_dbg_rest(got, sizeof got)) { td_fail("home_rest_is: no home screen"); return 0; }
    if (!args || strncmp(got, args, strchr(args, ' ') ? sizeof got : 1)) td_fail("home_rest_is: %s, expected %s", got, args ? args : "");
    return 0;
}

REGISTER_TD("home_rows_is", td_home_rows_is);
int td_home_rows_is(const char *args)
{
    char got[1024];
    if (home_dbg_rows(got, sizeof got)) { td_fail("home_rows_is: no home screen"); return 0; }
    return expect("home rows", got[0] ? got : "-", args);
}

REGISTER_TD("home_age", td_home_age);
int td_home_age(const char *args)
{
    if (home_dbg_age((Uint32)strtoul(args, NULL, 10))) td_fail("home_age: no home screen");
    return 0;
}

/* home_rest_ms <ms>: home rests after this time instead of the setting's minutes (0 = these again), so that a script
 * repeated in real time does not take an hour */
extern Uint32 home_rest_ms;
REGISTER_TD("home_rest_ms", td_home_rest_ms);
int td_home_rest_ms(const char *args)
{
    home_rest_ms = (Uint32)strtoul(args ? args : "0", NULL, 10);
    return 0;
}

REGISTER_TD("home_retry_ms", td_home_retry_ms);
int td_home_retry_ms(const char *args)
{
    home_retry_ms = (Uint32)strtoul(args, NULL, 10);
    return 0;
}

static int loads_mark;

REGISTER_TD("home_loads_mark", td_home_loads_mark);
int td_home_loads_mark(const char *args)
{
    (void)args;
    loads_mark = home_dbg_net_loads;
    return 0;
}

REGISTER_TD("home_loads_is", td_home_loads_is);
int td_home_loads_is(const char *args)
{
    char got[16];
    snprintf(got, sizeof got, "%d", home_dbg_net_loads - loads_mark);
    return expect("home network loads", got, args);
}

REGISTER_TD("home_plan_asked_is", td_home_plan_asked_is);
int td_home_plan_asked_is(const char *args)
{
    char got[16];
    snprintf(got, sizeof got, "%d", tw_schedule_requests());
    return expect("schedule requests", got, args);
}

REGISTER_TD("home_state", td_home_state);
int td_home_state(const char *args)
{
    (void)args;
    char got[200];
    if (home_dbg_state(got, sizeof got)) { td_fail("home_state: no home screen"); return 0; }
    td_log("home state: %s", got);
    return 0;
}

REGISTER_TD("home_order_is", td_home_order_is);
int td_home_order_is(const char *args)
{
    char *argv[2], buf[1024];
    if (td_args(args, argv, 2, buf, sizeof buf) != 2) { td_fail("home_order_is \"<saved>\" <ids>"); return 0; }
    int o[RK__N], n = home_row_order_of(argv[0], o);
    char got[512] = "";
    size_t l = 0;
    for (int i = 0; i < n; i++) l += (size_t)snprintf(got + l, sizeof got - l, "%s%s", i ? "," : "", home_row_kind(o[i])->id);
    return expect("row order", got, argv[1]);
}

REGISTER_TD("home_duration_is", td_home_duration_is);
int td_home_duration_is(const char *args)
{
    char *argv[2], buf[256], got[64];
    if (td_args(args, argv, 2, buf, sizeof buf) != 2) { td_fail("home_duration_is <sec> \"<text>\""); return 0; }
    home_duration_text(atoll(argv[0]), got, sizeof got);
    return expect("duration", got, argv[1]);
}
#endif

#ifdef SHRUG_DESKTOP
extern float home_dbg_row_alpha[RK__N];

REGISTER_TD("home_row_alpha", td_home_row_alpha);
int td_home_row_alpha(const char *args)
{
    char *argv[3], buf[128];
    if (td_args(args, argv, 3, buf, sizeof buf) != 3) { td_fail("home_row_alpha <row-id> <op> <v>"); return 0; }
    int k = 0;
    while (k < RK__N && strcmp(home_row_kind(k)->id, argv[0])) k++;
    if (k == RK__N) { td_fail("home_row_alpha: no row %s", argv[0]); return 0; }
    float a = home_dbg_row_alpha[k], v = (float)atof(argv[2]);
    const char *op = argv[1];
    int ok = !strcmp(op, "<") ? a < v : !strcmp(op, "<=") ? a <= v + 0.001f : !strcmp(op, "=") ? fabsf(a - v) < 0.01f
           : !strcmp(op, ">=") ? a >= v - 0.001f : !strcmp(op, ">") ? a > v : -1;
    if (ok < 0) { td_fail("home_row_alpha: op %s", op); return 0; }
    if (ok) td_log("home row %s alpha %.3f", argv[0], a);
    else td_fail("home row %s alpha %.3f, expected %s %s", argv[0], a, op, argv[2]);
    return 0;
}

REGISTER_TD("home_hero_draw", td_home_hero_draw);
int td_home_hero_draw(const char *args)
{
    home_dbg_no_hero = atoi(args) == 0;
    td_log("home: hosted hero %s", home_dbg_no_hero ? "not drawn" : "drawn");
    return 0;
}
#endif

#ifdef SHRUG_DESKTOP
#include "app.h"

static PerfStats perf_mark;

REGISTER_TD("home_perf", td_home_perf);
int td_home_perf(const char *args)
{
    const PerfStats *p = app_perf();
    if (args && !strcmp(args, "mark")) { perf_mark = *p; return 0; }
    td_log("home perf: frames %llu text_renders %llu glyph_renders %llu creations %llu uploads %llu img_decodes %llu "
           "draw_calls %llu, text cache %zu KB, images %zu KB",
           (unsigned long long)(p->frames - perf_mark.frames),
           (unsigned long long)(p->text_renders - perf_mark.text_renders),
           (unsigned long long)(p->glyph_renders - perf_mark.glyph_renders),
           (unsigned long long)(p->tex_creations - perf_mark.tex_creations),
           (unsigned long long)(p->tex_uploads - perf_mark.tex_uploads),
           (unsigned long long)(p->img_decodes - perf_mark.img_decodes),
           (unsigned long long)(p->draw_calls - perf_mark.draw_calls), p->text_bytes >> 10, p->img_bytes >> 10);
    return 0;
}
#endif
