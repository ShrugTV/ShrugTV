/*
 * The figures of the statistics page (P25; browse.md 5.1-5.2): a port of the Android app's StatsPrefs.parse,
 * StatsRange, WatchStats.compute / months / dayParts and formatDuration. No SDL, no screen state: tested by
 * tests/test_statstrack.c with the cases of the Android unit tests (WatchStatsTest, StatsPrefsTest).
 */
#include "stats_calc.h"
#include "strings_ids.h"
#include "tr.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- settings ---- */

static const char *const PERIODS[] = { "week", "days30", "year", "month" };
static const char *const FORMATS[] = { "hm", "colon", "decimal" };
static const char *const STYLES[] = { "tiles", "grid", "magazine", "clock", "arcade" };

static int choice(const char *v, const char *const *all, int n, int def)
{
    if (!v) return def;
    for (int i = 0; i < n; i++) if (!strcmp(v, all[i])) return i;
    return def;
}

/* Kotlin String.toIntOrNull for the small numbers of pref_stats_top_count */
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
    return (int)(neg ? -v : v);
}

const char *stats_style_value(StatsStyle s) { return s >= 0 && s < SS__N ? STYLES[s] : STYLES[0]; }

void stats_prefs_parse(StatsPrefs *o, const char *(*str)(const char *, void *), int (*boolf)(const char *, int, void *),
                       void *ud)
{
    memset(o, 0, sizeof *o);
    o->period = (StatsPeriodKind)choice(str("pref_stats_default_period", ud), PERIODS, 4, SP_WEEK);
    o->time_format = (TimeFormat)choice(str("pref_stats_time_format", ud), FORMATS, 3, TF_HOURS_MINUTES);
    o->compare = boolf("pref_stats_compare", 1, ud);
    o->show_tiles = boolf("pref_stats_show_tiles", 1, ud);
    o->show_activity = boolf("pref_stats_show_activity", 1, ud);
    o->show_hours = boolf("pref_stats_show_hours", 1, ud);
    o->show_channels = boolf("pref_stats_show_channels", 1, ud);
    o->show_categories = boolf("pref_stats_show_categories", 1, ud);
    o->show_live = boolf("pref_stats_show_live", 1, ud);
    o->show_clips = boolf("pref_stats_show_clips", 1, ud);
    int top = to_int_or(str("pref_stats_top_count", ud), 5);
    o->top_count = top == 3 || top == 5 || top == 8 || top == 10 ? top : 5;
    /* RankBy by its lower-cased enum name */
    const char *rank = str("pref_stats_rank_by", ud);
    o->rank_sessions = rank && !strcmp(rank, "sessions");
    const char *act = str("pref_stats_activity_style", ud);
    o->activity_line = act && !strcmp(act, "line");
    o->highlight_busiest = boolf("pref_stats_highlight_busiest", 1, ud);
    const char *hrs = str("pref_stats_hours_style", ud);
    o->hours_parts = hrs && !strcmp(hrs, "dayparts");
    const char *live = str("pref_stats_live_style", ud);
    o->live_bar = live && !strcmp(live, "bar");
    o->style = (StatsStyle)choice(str("pref_stats_style", ud), STYLES, SS__N, SS_TILES);
}

/* ---- calendar ---- */

long long sc_days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

void sc_civil_from_days(long long z, int *y, int *m, int *d)
{
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)((long long)yoe + era * 400 + (*m <= 2));
}

int sc_month_len(int y, int m)
{
    static const int len[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return m == 2 && leap ? 29 : len[(m - 1) % 12];
}

int sc_parse_day(const char *s, long long *days)
{
    if (!s || strlen(s) != 10 || s[4] != '-' || s[7] != '-') return 0;
    for (int i = 0; i < 10; i++) if (i != 4 && i != 7 && (s[i] < '0' || s[i] > '9')) return 0;
    int y = atoi(s), m = atoi(s + 5), d = atoi(s + 8);
    if (m < 1 || m > 12 || d < 1 || d > sc_month_len(y, m)) return 0;
    *days = sc_days_from_civil(y, m, d);
    return 1;
}

void sc_format_day(long long days, char out[11])
{
    int y, m, d;
    sc_civil_from_days(days, &y, &m, &d);
    snprintf(out, 11, "%04d-%02d-%02d", y % 10000, m, d);
}

int sc_weekday(long long days)
{
    /* 1970-01-01 was a Thursday (Monday = 0 -> Thursday = 3) */
    long long w = (days + 3) % 7;
    return (int)(w < 0 ? w + 7 : w);
}

/* ---- periods ---- */

StatsRange stats_range_of(StatsPeriodKind kind, int y, int m)
{
    StatsRange r;
    memset(&r, 0, sizeof r);
    r.kind = kind;
    r.days = kind == SP_WEEK ? 7 : kind == SP_DAYS_30 ? 30 : kind == SP_YEAR ? 365 : 0;
    r.y = y;
    r.m = m;
    return r;
}

static void month_bounds(int y, int m, long long *from, long long *to)
{
    *from = sc_days_from_civil(y, m, 1);
    *to = sc_days_from_civil(y, m, sc_month_len(y, m));
}

void stats_bounds(const StatsRange *r, long long today, long long *from, long long *to)
{
    if (r->kind == SP_MONTH) { month_bounds(r->y, r->m, from, to); return; }
    *from = today - (r->days - 1);
    *to = today;
}

void stats_previous(const StatsRange *r, long long today, long long *from, long long *to)
{
    if (r->kind == SP_MONTH) {
        int y = r->y, m = r->m - 1;
        if (m < 1) { m = 12; y--; }
        month_bounds(y, m, from, to);
        return;
    }
    *from = today - (2LL * r->days - 1);
    *to = today - r->days;
}

/* ---- compute ---- */

static int blank(const char *s)
{
    for (; s && *s; s++) if (*s != ' ' && *s != '\t' && *s != '\n' && *s != '\r' && *s != '\f' && *s != '\v') return 0;
    return 1;
}

static long long channel_num(const char *id) { return id && *id ? atoll(id) : 0; }

/* String.lowercase() for keys and sorting: ASCII inline (nearly every login), the Unicode fold otherwise */
static void lower(const char *in, char *out, size_t n)
{
    if (!in) in = "";
    size_t i = 0;
    for (; in[i] && i + 1 < n; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c >= 0x80) { utf8_casefold(in, out, n); return; }
        out[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    out[i] = 0;
}

typedef struct {
    uint64_t key;
    char label[96];
    long long newest_id, seconds;
    int sessions;
} Group;

typedef struct { Ranked r; char fold[100]; } SortItem;
static int cmp_sessions;

static int rank_cmp(const void *a, const void *b)
{
    const SortItem *x = a, *y = b;
    if (cmp_sessions && x->r.sessions != y->r.sessions) return x->r.sessions > y->r.sessions ? -1 : 1;
    if (x->r.seconds != y->r.seconds) return x->r.seconds > y->r.seconds ? -1 : 1;
    int c = strcmp(x->fold, y->fold);
    return c ? c : (x < y ? -1 : 1);
}

static uint64_t fnv(const char *s, uint64_t h)
{
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
    return h;
}
#define FNV0 1469598103934665603ULL

/* channel key (WatchStats.channelKey): the id, or the id another row of the same login has;
 * kept as a 64-bit hash of "id:<n>" / "login:<lower>", so grouping a year of sessions is integer compares */
typedef struct { uint64_t login; long long id, newest; } LoginId;
typedef struct { const WatchSession *s; long long day; uint64_t login, ch, cat; } Row;

/* WatchStats.rank: rows grouped by key, summed, sorted, cut at top. kind: 0 channels / clip channels, 1 categories */
static int rank(Row *const *rows, int n, int kind, int top, int by_sessions, Ranked *out)
{
    if (n <= 0) return 0;
    Group *g = calloc((size_t)n, sizeof *g);
    if (!g) return 0;
    int ng = 0;
    for (int i = 0; i < n; i++) {
        const WatchSession *s = rows[i]->s;
        uint64_t key = kind == 1 ? rows[i]->cat : rows[i]->ch;
        int k = 0;
        while (k < ng && g[k].key != key) k++;
        if (k == ng) { g[k].key = key; ng++; }
        g[k].seconds += s->played_sec;
        g[k].sessions++;
        /* maxByOrNull { it.id }: the first of equal ids wins */
        if (g[k].sessions == 1 || s->id > g[k].newest_id) {
            g[k].newest_id = s->id;
            const char *label = kind == 1 ? s->category : (!blank(s->channel_name) ? s->channel_name : s->channel_login);
            snprintf(g[k].label, sizeof g[k].label, "%s", label);
        }
    }
    SortItem *all = calloc((size_t)ng, sizeof *all);
    if (!all) { free(g); return 0; }
    for (int i = 0; i < ng; i++) {
        snprintf(all[i].r.name, sizeof all[i].r.name, "%s", g[i].label);
        all[i].r.seconds = g[i].seconds;
        all[i].r.sessions = g[i].sessions;
        lower(g[i].label, all[i].fold, sizeof all[i].fold);
    }
    cmp_sessions = by_sessions;
    /* sortedWith is stable: the address breaks ties, so equal entries keep the groupBy order */
    qsort(all, (size_t)ng, sizeof *all, rank_cmp);
    if (top < 1) top = 1;
    if (top > STATS_TOP_MAX) top = STATS_TOP_MAX;
    int k = ng < top ? ng : top;
    for (int i = 0; i < k; i++) out[i] = all[i].r;
    free(all);
    free(g);
    return k;
}

int stats_argmax(const long long *v, int n)
{
    int best = -1;
    for (int i = 0; i < n; i++) if (best < 0 || v[i] > v[best]) best = i;
    return best;
}

int stats_busiest(const PeriodStats *p)
{
    int best = -1;
    for (int i = 0; i < p->n_buckets; i++) if (best < 0 || p->buckets[i].seconds > p->buckets[best].seconds) best = i;
    return best >= 0 && p->buckets[best].seconds > 0 ? best : -1;
}

int stats_peak_hour(const PeriodStats *p)
{
    int h = stats_argmax(p->sec_per_hour, 24);
    return h >= 0 && p->sec_per_hour[h] > 0 ? h : -1;
}

long long stats_clip_average(const PeriodStats *p) { return p->clip_count > 0 ? p->clip_sec / p->clip_count : 0; }

void stats_day_parts(const long long per_hour[24], long long out[4])
{
    for (int part = 0; part < 4; part++) {
        out[part] = 0;
        for (int h = part * 6; h < part * 6 + 6; h++) out[part] += per_hour[h];
    }
}

static int clamp_hour(int h) { return h < 0 ? 0 : h > 23 ? 23 : h; }

int stats_compute(const WatchSession *rows, int n, const StatsRange *range, long long today, long long oldest,
                  int top, int rank_sessions, PeriodStats *o)
{
    memset(o, 0, sizeof *o);
    long long from, to, pfrom, pto;
    stats_bounds(range, today, &from, &to);
    stats_previous(range, today, &pfrom, &pto);
    o->previous_total_sec = -1;
    o->period_days = (int)(to - from + 1);

    Row *in = n > 0 ? malloc((size_t)n * sizeof *in) : NULL;
    Row **ptr = n > 0 ? malloc((size_t)n * sizeof *ptr) : NULL;
    if (n > 0 && (!in || !ptr)) { free(in); free(ptr); return -1; }
    /* every row's day is parsed (Android filters with LocalDate.parse on every row, which throws on garbage) */
    long long before = 0;
    int m = 0;
    for (int i = 0; i < n; i++) {
        long long d;
        if (!sc_parse_day(rows[i].day, &d)) { free(in); free(ptr); return -1; }
        if (d >= pfrom && d <= pto) before += rows[i].played_sec;
        if (d >= from && d <= to) { in[m].s = &rows[i]; in[m].day = d; m++; }
    }
    if (oldest >= 0 && oldest <= pto) o->previous_total_sec = before;

    /* keys: the lower-cased login and category, once per row */
    for (int i = 0; i < m; i++) {
        char f[200];
        lower(in[i].s->channel_login, f, sizeof f);
        in[i].login = fnv(f, FNV0);
        lower(in[i].s->category, f, sizeof f);
        in[i].cat = fnv(f, FNV0);
    }
    /* idOfLogin: the channel id of the newest row of each login (rows with an id and a login) */
    LoginId *map = m > 0 ? calloc((size_t)m, sizeof *map) : NULL;
    int nmap = 0;
    for (int i = 0; i < m && map; i++) {
        long long id = channel_num(in[i].s->channel_id);
        if (id <= 0 || blank(in[i].s->channel_login)) continue;
        int k = 0;
        while (k < nmap && map[k].login != in[i].login) k++;
        if (k == nmap) { map[k].login = in[i].login; map[k].newest = in[i].s->id; map[k].id = id; nmap++; }
        else if (in[i].s->id > map[k].newest) { map[k].newest = in[i].s->id; map[k].id = id; }
    }
    for (int i = 0; i < m; i++) {
        long long id = channel_num(in[i].s->channel_id);
        if (id <= 0)
            for (int k = 0; k < nmap; k++) if (map[k].login == in[i].login) { id = map[k].id; break; }
        char key[40];
        if (id > 0) { snprintf(key, sizeof key, "id:%lld", id); in[i].ch = fnv(key, FNV0); }
        else in[i].ch = fnv("login:", in[i].login);
    }

    unsigned char seen[STATS_BUCKETS_MAX] = { 0 };
    for (int i = 0; i < m; i++) {
        const WatchSession *s = in[i].s;
        int h = clamp_hour(s->hour);
        o->total_sec += s->played_sec;
        o->sessions++;
        if (s->played_sec > o->longest_sec) o->longest_sec = s->played_sec;
        if (!s->is_vod) o->live_sec += s->played_sec;
        if (s->is_vod && !s->is_clip) o->vod_sec += s->played_sec;
        if (s->is_clip) { o->clip_count++; o->clip_sec += s->played_sec; o->clip_sec_per_hour[h] += s->played_sec; }
        o->sec_per_hour[h] += s->played_sec;
        o->sec_per_weekday_hour[sc_weekday(in[i].day)][h] += s->played_sec;
        long long di = in[i].day - from;
        if (di >= 0 && di < STATS_BUCKETS_MAX && !seen[di]) { seen[di] = 1; o->days_watched++; }
    }

    int k = 0;
    for (int i = 0; i < m; i++) ptr[k++] = &in[i];
    o->n_channels = rank(ptr, k, 0, top, rank_sessions, o->top_channels);
    k = 0;
    for (int i = 0; i < m; i++) if (!blank(in[i].s->category)) ptr[k++] = &in[i];
    o->n_categories = rank(ptr, k, 1, top, rank_sessions, o->top_categories);
    k = 0;
    for (int i = 0; i < m; i++) if (in[i].s->is_clip) ptr[k++] = &in[i];
    o->n_clip_channels = rank(ptr, k, 0, top, 1, o->top_clip_channels);

    /* buckets: one per calendar month for rolling periods wider than 62 days, else one per day */
    o->bucket_month = range->kind != SP_MONTH && range->days > 62;
    if (o->bucket_month) {
        int fy, fm, fd, ty, tm, td;
        sc_civil_from_days(from, &fy, &fm, &fd);
        sc_civil_from_days(to, &ty, &tm, &td);
        for (int ym = fy * 12 + fm - 1; ym <= ty * 12 + tm - 1 && o->n_buckets < STATS_BUCKETS_MAX; ym++) {
            Bucket *b = &o->buckets[o->n_buckets++];
            b->start = sc_days_from_civil(ym / 12, ym % 12 + 1, 1);
            b->seconds = 0;
        }
        for (int i = 0; i < m; i++) {
            int y, mo, dd;
            sc_civil_from_days(in[i].day, &y, &mo, &dd);
            int idx = (y * 12 + mo - 1) - (fy * 12 + fm - 1);
            if (idx >= 0 && idx < o->n_buckets) o->buckets[idx].seconds += in[i].s->played_sec;
        }
    } else {
        for (long long d = from; d <= to && o->n_buckets < STATS_BUCKETS_MAX; d++) {
            o->buckets[o->n_buckets].start = d;
            o->buckets[o->n_buckets].seconds = 0;
            o->n_buckets++;
        }
        for (int i = 0; i < m; i++) {
            long long idx = in[i].day - from;
            if (idx >= 0 && idx < o->n_buckets) o->buckets[idx].seconds += in[i].s->played_sec;
        }
    }
    free(map);
    free(ptr);
    free(in);
    return 0;
}

int stats_months(long long oldest, long long today, int *out, int max)
{
    int ty, tm, td;
    sc_civil_from_days(today, &ty, &tm, &td);
    int last = ty * 12 + tm - 1, first = last;
    if (oldest >= 0) {
        int oy, om, od;
        sc_civil_from_days(oldest, &oy, &om, &od);
        first = oy * 12 + om - 1;
    }
    int n = 0;
    for (int ym = first; ym <= last && n < max; ym++) out[n++] = ym;
    return n;
}

/* ---- texts ---- */

void stats_duration(long long sec, TimeFormat f, char *out, size_t n)
{
    long long min = sec / 60;
    if (min < 1) snprintf(out, n, "%s", tr(S_webos_stats_under_minute));
    else if (f == TF_COLON) TRF(out, n, S_webos_stats_colon, TA_D(min / 60), TA_D(min % 60));
    else if (f == TF_DECIMAL) TRF(out, n, S_webos_stats_decimal, TA_F((double)sec / 3600.0));
    else if (min < 60) TRF(out, n, S_webos_stats_minutes, TA_D(min));
    else TRF(out, n, S_webos_stats_hours_minutes, TA_D(min / 60), TA_D(min % 60));
}

void stats_short_duration(long long sec, TimeFormat f, char *out, size_t n)
{
    if (sec < 60) TRF(out, n, S_webos_stats_seconds, TA_D(sec));
    else stats_duration(sec, f, out, n);
}
