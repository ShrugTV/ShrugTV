/*
 * Watch statistics (store.h, P09): the Room table watch_session (WatchStatsDatabase v2) as watch_stats.json
 * (data.md 5.2, browse.md 10.12). Rows are kept ordered by id (session start, epoch ms), the order of the DAO's
 * "ORDER BY id"; the member names are the column names, the booleans as JSON true/false (data.md 7.3):
 *   [{"id":1764435600000,"channel_id":123,"channel_login":"login","channel_name":"Name","category":"Just Chatting",
 *     "is_vod":false,"is_clip":false,"played_sec":1800,"day":"2026-11-29","hour":18}]
 * Rules ported from Android (WatchStatsStore.kt, WatchSessionDao.java, StatsPrefs.kt):
 * - stats_upsert = @Insert(onConflict = REPLACE) by id.
 * - stats_range = WHERE day >= from AND day <= to ORDER BY id (text comparison; a row without a day never matches).
 * - stats_oldest_day = MIN(day), read with LocalDate.parse (an unparsable minimum counts as "no data").
 * - stats_prune = DELETE WHERE day < (today - keepMonths months) at start; keepMonths = pref_stats_keep_months when it
 *   is one of 12, 25, 60 (Kotlin toIntOrNull), else 25. LocalDate.minusMonths keeps the day, clamped to the month end.
 */
#include "store.h"
#include "clock.h"
#include "jw.h"
#include "prefs.h"
#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void store__changed(StoreKind k);

static WatchSession *rows;
static int n_rows, cap_rows;

void stats__reset(void)
{
    free(rows);
    rows = NULL;
    n_rows = cap_rows = 0;
}

static int find(long long id, int *at)
{
    int lo = 0, hi = n_rows;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (rows[mid].id < id) lo = mid + 1; else hi = mid;
    }
    *at = lo;
    return lo < n_rows && rows[lo].id == id;
}

static void put(const WatchSession *w)
{
    int at;
    if (find(w->id, &at)) { rows[at] = *w; return; }
    if (n_rows == cap_rows) {
        int c = cap_rows ? cap_rows * 2 : 256;
        WatchSession *nv = realloc(rows, (size_t)c * sizeof *nv);
        if (!nv) return;
        rows = nv;
        cap_rows = c;
    }
    memmove(&rows[at + 1], &rows[at], (size_t)(n_rows - at) * sizeof rows[0]);
    rows[at] = *w;
    n_rows++;
}

void stats_upsert(const WatchSession *w)
{
    if (!w) return;
    WatchSession c = *w;
    c.channel_id[sizeof c.channel_id - 1] = 0;
    c.channel_login[sizeof c.channel_login - 1] = 0;
    c.channel_name[sizeof c.channel_name - 1] = 0;
    c.category[sizeof c.category - 1] = 0;
    c.day[sizeof c.day - 1] = 0;
    c.is_vod = !!c.is_vod;
    c.is_clip = !!c.is_clip;
    put(&c);
    store__changed(ST_STATS);
}

int stats_range(const char *from_day, const char *to_day, WatchSession **out)
{
    *out = NULL;
    if (!from_day || !to_day) return 0;
    int n = 0;
    for (int i = 0; i < n_rows; i++)
        if (rows[i].day[0] && strcmp(rows[i].day, from_day) >= 0 && strcmp(rows[i].day, to_day) <= 0) n++;
    if (!n) return 0;
    WatchSession *r = malloc((size_t)n * sizeof *r);
    if (!r) return 0;
    int k = 0;
    for (int i = 0; i < n_rows; i++)
        if (rows[i].day[0] && strcmp(rows[i].day, from_day) >= 0 && strcmp(rows[i].day, to_day) <= 0) r[k++] = rows[i];
    *out = r;
    return n;
}

static int leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int month_len(int y, int m)
{
    static const int len[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && leap(y) ? 29 : len[m - 1];
}

/* LocalDate.parse (ISO_LOCAL_DATE, four-digit years) */
static int parse_day(const char *s, int *y, int *m, int *d)
{
    if (strlen(s) != 10 || s[4] != '-' || s[7] != '-') return 0;
    for (int i = 0; i < 10; i++) if (i != 4 && i != 7 && (s[i] < '0' || s[i] > '9')) return 0;
    *y = atoi(s); *m = atoi(s + 5); *d = atoi(s + 8);
    return *m >= 1 && *m <= 12 && *d >= 1 && *d <= month_len(*y, *m);
}

int stats_oldest_day(char out[11])
{
    out[0] = 0;
    const char *min = NULL;
    for (int i = 0; i < n_rows; i++)
        if (rows[i].day[0] && (!min || strcmp(rows[i].day, min) < 0)) min = rows[i].day;
    int y, m, d;
    if (!min || !parse_day(min, &y, &m, &d)) return 0;
    snprintf(out, 11, "%s", min);
    return 1;
}

void stats_clear(void)
{
    n_rows = 0;
    store__changed(ST_STATS);
}

/* Kotlin String.toIntOrNull for the small numbers of the setting */
static int to_int_or(const char *s, int def)
{
    if (!s || !*s) return def;
    const char *p = s;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; if (!*p) return def; }
    long long v = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return def;
        v = v * 10 + (*p - '0');
        if (v > 2147483648LL) return def;
    }
    if (neg) v = -v;
    if (v > 2147483647LL || v < -2147483648LL) return def;
    return (int)v;
}

static int keep_months(void)
{
    PrefId p = pref_id("pref_stats_keep_months");
    int v = p == PREF_NONE ? 25 : to_int_or(pref_str(p), -1);
    return v == 12 || v == 25 || v == 60 ? v : 25;
}

void stats_prune(void)
{
    struct tm t;
    local_time(wall_ms(), &t);
    int y = t.tm_year + 1900, m = t.tm_mon + 1, d = t.tm_mday;
    int months = y * 12 + (m - 1) - keep_months();
    y = months / 12;
    m = months % 12 + 1;
    if (d > month_len(y, m)) d = month_len(y, m);
    char before[16];
    snprintf(before, sizeof before, "%04d-%02d-%02d", y, m, d);
    int k = 0;
    for (int i = 0; i < n_rows; i++)
        if (!(rows[i].day[0] && strcmp(rows[i].day, before) < 0)) rows[k++] = rows[i];
    if (k != n_rows) {
        n_rows = k;
        store__changed(ST_STATS);
    }
}

/* ---- file ---- */

char *stats__serialise(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < n_rows; i++) {
        const WatchSession *s = &rows[i];
        jw_obj(&w);
        jw_kint(&w, "id", s->id);
        jw_kint(&w, "channel_id", strtoll(s->channel_id, NULL, 10));
        jw_kstr(&w, "channel_login", s->channel_login);
        jw_kstr(&w, "channel_name", s->channel_name);
        jw_kstr(&w, "category", s->category);
        jw_kbool(&w, "is_vod", s->is_vod);
        jw_kbool(&w, "is_clip", s->is_clip);
        jw_kint(&w, "played_sec", s->played_sec);
        jw_kstr(&w, "day", s->day[0] ? s->day : NULL);
        jw_kint(&w, "hour", s->hour);
        jw_end(&w);
    }
    jw_end(&w);
    if (w.oom) { jw_free(&w); return NULL; }
    return jw_take(&w, NULL);
}

/* a 0/1 column (Room) or a JSON boolean */
static int flag(const Sj *o, const char *k)
{
    const Sj *v = sj_get(o, k);
    if (!v) return 0;
    if (v->type == SJ_BOOL || v->type == SJ_NUM) return v->num != 0;
    return 0;
}

void stats__load(const char *text, int *bad)
{
    Sj *root = sj_parse(text);
    if (!root || root->type != SJ_ARR) { *bad = 1; sj_free(root); return; }
    for (Sj *e = root->child; e; e = e->next) {
        if (e->type != SJ_OBJ || !sj_has(e, "id")) continue;
        WatchSession s;
        memset(&s, 0, sizeof s);
        s.id = sj_ll(e, "id", 0);
        long long cid = sj_ll(e, "channel_id", 0);
        snprintf(s.channel_id, sizeof s.channel_id, "%d", (int)cid);   /* WatchSession.channelId is an int */
        snprintf(s.channel_login, sizeof s.channel_login, "%s", sj_str(e, "channel_login"));
        snprintf(s.channel_name, sizeof s.channel_name, "%s", sj_str(e, "channel_name"));
        snprintf(s.category, sizeof s.category, "%s", sj_str(e, "category"));
        s.is_vod = flag(e, "is_vod");
        s.is_clip = flag(e, "is_clip");
        s.played_sec = sj_ll(e, "played_sec", 0);
        snprintf(s.day, sizeof s.day, "%s", sj_str(e, "day"));
        s.hour = (int)sj_ll(e, "hour", 0);
        put(&s);
    }
    sj_free(root);
}
