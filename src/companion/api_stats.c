/*
 * GET /api/stats: the short view of the watch statistics in the find tab (P30; companion.md 4 row 9, companion-12;
 * Android BrowseApi.stats, CompanionServer api()).
 *
 * {"today":{total_s,sessions,live_s,vod_s,channel?,category?},"week":{...}}: WatchStats.compute over the rows of the
 * last 14 days (WatchStatsStore.load with StatsRange.WEEK: the week and the one before it) for Rolling(1) and WEEK,
 * top 1, ranked by time; channel/category only when there is one. A store that cannot be read (a day that does not
 * parse) or a main thread that does not answer within 8 s (listTimeoutMs) -> 502 {"error":"twitch"}, like Android.
 * The store is main-thread API (store.h): the work runs there through app_call_sync; it takes well under a
 * millisecond for a year of rows.
 * The computation is P25's stats_calc.c (its package-local header; cr_P30.md 2 asks to make that official), so the
 * phone and the statistics page can never disagree.
 */
#include "app.h"
#include "clock.h"
#include "httpd.h"
#include "jw.h"
#include "reg.h"
#include "store.h"
#include "../screens/stats/stats_calc.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    long long today;              /* -1 = the device's date */
    int rc;
    PeriodStats day, week;
} StatsCall;

static void period_json(JsonW *w, const char *key, const PeriodStats *p)
{
    jw_key(w, key);
    jw_obj(w);
    jw_kint(w, "total_s", p->total_sec);
    jw_kint(w, "sessions", p->sessions);
    jw_kint(w, "live_s", p->live_sec);
    jw_kint(w, "vod_s", p->vod_sec);
    if (p->n_channels > 0) jw_kstr(w, "channel", p->top_channels[0].name);
    if (p->n_categories > 0) jw_kstr(w, "category", p->top_categories[0].name);
    jw_end(w);
}

/* main thread: WatchStatsStore.load(WEEK, today) + two WatchStats.compute */
void api_stats_compute(void *ud)
{
    StatsCall *c = ud;
    if (c->today < 0) {
        struct tm tm;
        local_time(wall_ms(), &tm);
        c->today = sc_days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    }
    StatsRange week = stats_range_of(SP_WEEK, 0, 0), day = week;
    day.days = 1;                                       /* StatsRange.Rolling(1) */
    char a[11], b[11], oldest_s[11];
    sc_format_day(c->today - 13, a);
    sc_format_day(c->today, b);
    WatchSession *rows = NULL;
    int n = stats_range(a, b, &rows);
    long long oldest = -1;
    if (stats_oldest_day(oldest_s)) sc_parse_day(oldest_s, &oldest);
    c->rc = stats_compute(rows, n, &day, c->today, oldest, 1, 0, &c->day);
    if (c->rc == 0) c->rc = stats_compute(rows, n, &week, c->today, oldest, 1, 0, &c->week);
    free(rows);
}

/* the answer of a computed call; 0 = written */
int api_stats_json(JsonW *w, const void *call)
{
    const StatsCall *c = call;
    if (c->rc != 0) return -1;
    jw_obj(w);
    period_json(w, "today", &c->day);
    period_json(w, "week", &c->week);
    jw_end(w);
    return 0;
}

size_t api_stats_call_size(void) { return sizeof(StatsCall); }

REGISTER_HTTP("*", "/api/stats", api_stats, 0);
int api_stats(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    StatsCall *c = calloc(1, sizeof *c);
    if (!c) { http_err(resp_, 502, "twitch"); return HTTP_DONE; }
    c->today = -1;
    c->rc = -1;
    JsonW w;
    jw_init(&w, 0);
    if (app_call_sync(api_stats_compute, c, 8000) != 0 || api_stats_json(&w, c) != 0) {
        jw_free(&w);
        free(c);
        http_err(resp_, 502, "twitch");
        return HTTP_DONE;
    }
    free(c);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}
