/*
 * testdrive words of P25 (PC build only; tests/drive/P25/).
 *   stats_today <yyyy-mm-dd>            the day the statistics page treats as today (the reference shots were taken on
 *                                       2026-11-30; the drive clock is fixed at 2026-12-01)
 *   stats_player <event> [kind id user_id login name game]
 *                                       emits EV_PLAYER like the player does (opened, changed, playing, paused,
 *                                       checkpoint, closed; kind stream|vod|clip), to drive the recording
 *   stats_rows_is <n>                   the store holds n watch sessions
 *   stats_last_is <played_sec> [is_vod is_clip day hour login name category]
 *                                       the newest session's figures
 *   stats_page_is <tab> <style> [<area> <chip>]
 *                                       the open page: tab week|days30|year|month, style tiles|..., focus area
 *                                       header|body|footer and header chip index
 *   stats_page_is closed                no statistics page is on the stack (whatever screen lies below it)
 *   stats_compute_log                   logs the last compute time of the open page (us)
 *   stats_hint_log                      metrics stats_hint_right (px, right edge of the footer hint last drawn) and
 *                                       stats_hint_lines
 */
#include "app.h"
#include "events.h"
#include "model.h"
#include "player.h"
#include "reg.h"
#include "stats_calc.h"
#include "stats_draw.h"
#include "store.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int stats__page_info(int *tab, int *style, int *area, int *chip, int *confirm, int *sessions, unsigned *compute_us,
                     float *scroll);
int stats__hint_info(float *right, int *lines);

REGISTER_TD("stats_today", td_stats_today);
int td_stats_today(const char *args)
{
    long long d;
    if (!args || !sc_parse_day(args, &d)) { td_fail("stats_today: usage stats_today yyyy-mm-dd"); return 1; }
    stats__set_today(d);
    return 0;
}

REGISTER_TD("stats_player", td_stats_player);
int td_stats_player(const char *args)
{
    char *av[8], buf[600];
    int n = td_args(args, av, 8, buf, sizeof buf);
    static const char *const names[] = { "", "opened", "closed", "changed", "playing", "paused", "checkpoint" };
    int ev = 0;
    for (int i = 1; i < COUNT_OF(names); i++) if (n > 0 && !strcmp(av[0], names[i])) ev = i;
    if (!ev) { td_fail("stats_player: unknown event %s", n > 0 ? av[0] : ""); return 1; }
    Item *it = calloc(1, sizeof *it);
    if (!it) return 1;
    it->offset_s = it->progress_pct = -1;
    if (n > 1) it->kind = !strcmp(av[1], "vod") ? IT_VOD : !strcmp(av[1], "clip") ? IT_CLIP : IT_STREAM;
    if (n > 2) snprintf(it->id, sizeof it->id, "%s", av[2]);
    if (n > 3) snprintf(it->user_id, sizeof it->user_id, "%s", av[3]);
    if (n > 4) snprintf(it->login, sizeof it->login, "%s", av[4]);
    if (n > 5) snprintf(it->name, sizeof it->name, "%s", av[5]);
    if (n > 6) snprintf(it->game, sizeof it->game, "%s", av[6]);
    app_emit(EV_PLAYER, ev, it, free);
    return 0;
}

static int all_rows(WatchSession **out) { return stats_range("0000-01-01", "9999-12-31", out); }

REGISTER_TD("stats_rows_is", td_stats_rows_is);
int td_stats_rows_is(const char *args)
{
    WatchSession *r = NULL;
    int n = all_rows(&r);
    free(r);
    int want = args ? atoi(args) : 0;
    if (n != want) { td_fail("stats_rows_is: %d rows, expected %d", n, want); return 1; }
    return 0;
}

REGISTER_TD("stats_last_is", td_stats_last_is);
int td_stats_last_is(const char *args)
{
    char *av[8], buf[300];
    int n = td_args(args, av, 8, buf, sizeof buf);
    WatchSession *r = NULL;
    int k = all_rows(&r);
    if (!k) { td_fail("stats_last_is: no rows"); free(r); return 1; }
    const WatchSession *w = &r[k - 1];
    int bad = 0;
    if (n > 0 && w->played_sec != atoll(av[0])) bad = 1;
    if (n > 1 && w->is_vod != atoi(av[1])) bad = 1;
    if (n > 2 && w->is_clip != atoi(av[2])) bad = 1;
    if (n > 3 && strcmp(w->day, av[3])) bad = 1;
    if (n > 4 && w->hour != atoi(av[4])) bad = 1;
    if (n > 5 && strcmp(w->channel_login, av[5])) bad = 1;
    if (n > 6 && strcmp(w->channel_name, av[6])) bad = 1;
    if (n > 7 && strcmp(w->category, av[7])) bad = 1;
    if (bad)
        td_fail("stats_last_is: played %lld vod %d clip %d day %s hour %d login %s name %s category %s", w->played_sec,
                w->is_vod, w->is_clip, w->day, w->hour, w->channel_login, w->channel_name, w->category);
    free(r);
    return bad;
}

REGISTER_TD("stats_page_is", td_stats_page_is);
int td_stats_page_is(const char *args)
{
    char *av[4], buf[200];
    int n = td_args(args, av, 4, buf, sizeof buf);
    int tab, style, area, chip, confirm, sessions;
    unsigned us;
    float scroll;
    int open = stats__page_info(&tab, &style, &area, &chip, &confirm, &sessions, &us, &scroll);
    if (n > 0 && !strcmp(av[0], "closed")) {
        if (open) td_fail("stats_page_is: the statistics page is still open");
        return open;
    }
    if (!open) {
        td_fail("stats_page_is: no statistics page");
        return 1;
    }
    static const char *const tabs[] = { "week", "days30", "year", "month" };
    static const char *const areas[] = { "header", "body", "footer" };
    int bad = (n > 0 && strcmp(av[0], tabs[tab])) || (n > 1 && strcmp(av[1], stats_style_value((StatsStyle)style))) ||
              (n > 2 && strcmp(av[2], areas[area])) || (n > 3 && atoi(av[3]) != chip);
    if (bad)
        td_fail("stats_page_is: tab %s style %s focus %s chip %d", tabs[tab], stats_style_value((StatsStyle)style),
                areas[area], chip);
    return bad;
}

REGISTER_TD("stats_compute_log", td_stats_compute_log);
int td_stats_compute_log(const char *args)
{
    (void)args;
    int tab, style, area, chip, confirm, sessions;
    unsigned us;
    float scroll;
    if (!stats__page_info(&tab, &style, &area, &chip, &confirm, &sessions, &us, &scroll)) return 1;
    td_log("stats: compute %u us, %d sessions, scroll %.0f", us, sessions, scroll);
    td_metric("stats_compute_us", (double)us);
    return 0;
}

REGISTER_TD("stats_hint_log", td_stats_hint_log);
int td_stats_hint_log(const char *args)
{
    (void)args;
    float right;
    int lines;
    if (!stats__hint_info(&right, &lines)) return 1;
    td_log("stats: hint right edge %.1f px, %d line(s)", right, lines);
    td_metric("stats_hint_right", right);
    td_metric("stats_hint_lines", lines);
    return 0;
}
