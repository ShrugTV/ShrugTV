/*
 * PC-only testdrive words of the home screen (P20):
 *   home_focus_is <hero | nav <i> | rows <row-id> <col> | none>   the focus
 *   home_rows_is <id:n,id:n,...>                                     the visible rows and their card counts ("-" = none)
 *   home_state                                                       logs login/loading/hero host
 *   home_order_is "<pref_row_order>" <id,id,...>                     HomeRowOrder.order (pure)
 *   home_duration_is <seconds> "<text>"                              formatDuration of the statistics card
 *   home_hero_draw <0|1>                                             0 = skip the hosted hero's draw (home's own
 *                                                                    frame time; the hero is P21's)
 *   home_perf [mark]                                                 mark: remember the PerfStats counters; without:
 *                                                                    log what rose since the mark (the work of a key)
 */
#ifdef SHRUG_DESKTOP
#include "home.h"

#include "reg.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int home_dbg_focus(char *out, size_t n);
int home_dbg_rows(char *out, size_t n);
int home_dbg_state(char *out, size_t n);
extern int home_dbg_no_hero;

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

REGISTER_TD("home_rows_is", td_home_rows_is);
int td_home_rows_is(const char *args)
{
    char got[1024];
    if (home_dbg_rows(got, sizeof got)) { td_fail("home_rows_is: no home screen"); return 0; }
    return expect("home rows", got[0] ? got : "-", args);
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
