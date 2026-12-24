/* Testdrive words of the tour and the "What's new" card (P29,; PC build only).
 *   tour_check                  runs the start rule now (scripts skip it at the start, tour.c)
 *   tour_marker <seen> [<tour>] writes priv/tour.json ("none" = an empty marker: counts as a first start)
 *   tour_marker_is <seen>       the marker's "seen" version
 *                               (in both words "current" stands for the running version, tour_version())
 *   tour_fits                   every card's text fits above Back/Next, in this language, text size and input profile
 *   tour_is <state...>          the top screen's state: "tour <card>", "whatsnew <points> <focus>" or "none"
 *   tour_open                   opens the tour (as Settings -> App -> About -> Tour)
 *   tour_version <v|newest|off> the version the rule takes as the running one (the PC build is "dev"; newest = the
 *                               changelog's newest version) */
#include "tour_int.h"

#include "reg.h"
#include "sj.h"
#include "store.h"
#include "testdrive.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int tour_state(char *out, size_t n);
float tour_overflow(float *line_sp);
void tour_set_version(const char *v);

REGISTER_TD("tour_check", td_tour_check);
int td_tour_check(const char *args)
{
    (void)args;
    tour_start_check();
    return 0;
}

REGISTER_TD("tour_open", td_tour_open);
int td_tour_open(const char *args)
{
    (void)args;
    tour_open();
    return 0;
}

REGISTER_TD("tour_marker", td_tour_marker);
int td_tour_marker(const char *args)
{
    char *av[2], buf[160], m[160];
    int n = td_args(args, av, 2, buf, sizeof buf);
    if (n < 1) { td_fail("tour_marker: <seen> [<tour>]"); return 1; }
    const char *seen = !strcmp(av[0], "current") ? tour_version() : av[0];
    const char *tv = n > 1 ? (!strcmp(av[1], "current") ? tour_version() : av[1]) : seen;
    if (!strcmp(av[0], "none")) snprintf(m, sizeof m, "{}");
    else tour_marker(tv, seen, m, sizeof m);
    if (priv_write(TOUR_PRIV, m) != 0) { td_fail("tour_marker: could not write"); return 1; }
    return 0;
}

REGISTER_TD("tour_marker_is", td_tour_marker_is);
int td_tour_marker_is(const char *args)
{
    char *av[1], buf[64];
    if (td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("tour_marker_is: <seen>"); return 1; }
    char *json = NULL;
    priv_read(TOUR_PRIV, &json);
    Sj *j = json ? sj_parse(json) : NULL;
    const char *seen = j ? sj_str(j, "seen") : "";
    const char *want = !strcmp(av[0], "current") ? tour_version() : av[0];
    int ok = !strcmp(seen, want);
    if (!ok) td_fail("tour_marker_is: seen \"%s\", expected \"%s\" (%s)", seen, want, json ? json : "no file");
    sj_free(j);
    free(json);
    return ok ? 0 : 1;
}

REGISTER_TD("tour_is", td_tour_is);
int td_tour_is(const char *args)
{
    char st[64], want[64];
    tour_state(st, sizeof st);
    snprintf(want, sizeof want, "%s", args ? args : "");
    size_t l = strlen(want);
    while (l && (want[l - 1] == ' ' || want[l - 1] == '\r')) want[--l] = 0;
    if (strcmp(st, want)) { td_fail("tour_is: \"%s\", expected \"%s\"", st, want); return 1; }
    return 0;
}

REGISTER_TD("tour_fits", td_tour_fits);
int td_tour_fits(const char *args)
{
    (void)args;
    float sp, over = tour_overflow(&sp);
    td_log("tour: %s, smallest lines %.1f sp, %.0f px to spare", tr_lang_code(tr_lang()), sp, -over);
    if (over > 0) { td_fail("tour_fits: %s runs %.0f px past the column", tr_lang_code(tr_lang()), over); return 1; }
    return 0;
}

REGISTER_TD("tour_version", td_tour_version);
int td_tour_version(const char *args)
{
    char *av[1], buf[64];
    if (td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("tour_version: <version|newest|off>"); return 1; }
    tour_set_version(av[0]);
    td_log("tour: version %s", tour_version());
    return 0;
}
