/*
 * The monthly statistics card of the home screen (home.md 1.4, 3.9; home-39): HomeActivity.maybeShowStatsCard,
 * stats/StatsCard.kt (StatsCardGate), stats/WatchStats.kt (compute: total and top channel of the last 30 days),
 * HomeScreen.kt StatsCardOverlay L190-L212. Shown on day 1-7 of a month once (watch_stats_card_month = "yyyy-MM",
 * marked even when there is nothing to show), for 15 s, top right, no focus and no keys.
 */
#include "home.h"

#include "clock.h"
#include "gfx.h"
#include "keyhints.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* days since 1970-01-01 of a civil date and back (proleptic Gregorian) */
static long days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(long z, int *y, int *m, int *d)
{
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

void home_duration_text(long long sec, char *out, size_t n)
{
    long long min = sec / 60;
    char mm[8];
    snprintf(mm, sizeof mm, "%02lld", min % 60);                   /* "%02d".format(min % 60) */
    if (min < 1) snprintf(out, n, "%s", tr(S_webos_p20_duration_lt_min));
    else if (min < 60) TRF(out, n, S_webos_p20_duration_min, TA_D(min));
    else TRF(out, n, S_webos_p20_duration_h_min, TA_D(min / 60), TA_S(mm));
}

/* WatchStats.channelKey + rank(TIME): by channel id, a session without id joins the id another session of the same
 * login has; label of the newest session (channel name, else login); most seconds first, then the name. */
typedef struct { char key[96]; char label[96]; long long sec, newest; } Rank;

static void lower(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

static int top_channel(const WatchSession *w, int n, char *out, size_t on)
{
    Rank *r = calloc((size_t)(n > 0 ? n : 1), sizeof *r);
    if (!r) return 0;
    int nr = 0;
    for (int i = 0; i < n; i++) {
        char key[96];
        const char *id = w[i].channel_id;
        int has_id = id[0] && strcmp(id, "0");
        if (!has_id && w[i].channel_login[0]) {
            /* the id of the newest other session with that login (any case) */
            long long best = -1;
            for (int j = 0; j < n; j++) {
                const char *jid = w[j].channel_id;
                if (!jid[0] || !strcmp(jid, "0") || !w[j].channel_login[0]) continue;
                char a[64], b[64];
                snprintf(a, sizeof a, "%s", w[i].channel_login);
                snprintf(b, sizeof b, "%s", w[j].channel_login);
                lower(a);
                lower(b);
                if (!strcmp(a, b) && w[j].id > best) { best = w[j].id; id = jid; has_id = 1; }
            }
        }
        if (has_id) snprintf(key, sizeof key, "id:%s", id);
        else {
            snprintf(key, sizeof key, "login:%s", w[i].channel_login);
            lower(key);
        }
        int k = 0;
        while (k < nr && strcmp(r[k].key, key)) k++;
        if (k == nr) { snprintf(r[nr].key, sizeof r[nr].key, "%s", key); r[nr].newest = -1; nr++; }
        r[k].sec += w[i].played_sec;
        if (w[i].id > r[k].newest) {
            r[k].newest = w[i].id;
            snprintf(r[k].label, sizeof r[k].label, "%s", w[i].channel_name[0] ? w[i].channel_name : w[i].channel_login);
        }
    }
    int best = -1;
    for (int k = 0; k < nr; k++) {
        if (best < 0 || r[k].sec > r[best].sec) { best = k; continue; }
        if (r[k].sec == r[best].sec) {
            char a[96], b[96];
            snprintf(a, sizeof a, "%s", r[k].label);
            snprintf(b, sizeof b, "%s", r[best].label);
            lower(a);
            lower(b);
            if (strcmp(a, b) < 0) best = k;
        }
    }
    if (best >= 0) snprintf(out, on, "%s", r[best].label);
    free(r);
    return best >= 0;
}

int home_stats_card_due(HomeStatsCard *c)
{
    memset(c, 0, sizeof *c);
    if (!pref_bool(PREF_pref_watch_stats) || !pref_bool(PREF_pref_watch_stats_card)) return 0;
    struct tm tm;
    local_time(wall_ms(), &tm);
    int y = tm.tm_year + 1900, m = tm.tm_mon + 1, d = tm.tm_mday;
    char month[16];
    snprintf(month, sizeof month, "%04d-%02d", y, m);
    if (d > 7 || !strcmp(pref_str(PREF_watch_stats_card_month), month)) return 0;   /* StatsCardGate.due */
    long today = days_from_civil(y, m, d);
    int fy, fm, fd;
    civil_from_days(today - 29, &fy, &fm, &fd);                                      /* Rolling(30).bounds */
    char from[11], to[11];
    snprintf(from, sizeof from, "%04d-%02d-%02d", fy, fm, fd);
    snprintf(to, sizeof to, "%04d-%02d-%02d", y, m, d);
    WatchSession *w = NULL;
    int n = stats_range(from, to, &w);
    pref_set_str(PREF_watch_stats_card_month, month);   /* checked for this month, also with nothing to say */
    if (n <= 0 || !w) { free(w); return 0; }
    for (int i = 0; i < n; i++) c->total_sec += w[i].played_sec;
    top_channel(w, n, c->top, sizeof c->top);
    free(w);
    c->shown = 1;
    return 1;
}

/* Column(padding top 28 dp, here below the key legend, which it overlapped / end 40 dp, clip r16, Panel, glass edge 1.5 dp, padding 22 x 14 dp) */
void home_stats_card_draw(const HomeStatsCard *c)
{
    if (!c->shown) return;
    char dur[64], title[160], top[200];
    home_duration_text(c->total_sec, dur, sizeof dur);
    TRF(title, sizeof title, S_home_stats_card_title, TA_S(dur));
    if (c->top[0]) TRF(top, sizeof top, S_home_stats_card_top, TA_S(c->top));
    TextStyle t1 = text_style(17, FW_BOLD), t2 = text_style(14, FW_REGULAR), t3 = text_style(12, FW_REGULAR);
    const char *hint = tr(S_home_stats_card_hint);
    TextMetrics m1 = text_measure(title, &t1, NULL), m3 = text_measure(hint, &t3, NULL);
    TextMetrics m2 = c->top[0] ? text_measure(top, &t2, NULL) : (TextMetrics){ 0 };
    float w = m1.w;
    if (m2.w > w) w = m2.w;
    if (m3.w > w) w = m3.w;
    float h = m1.h + (c->top[0] ? m2.h : 0) + dp(2) + m3.h;
    Rectf r = rectf(SCREEN_W - dp(40) - (w + dp(44)), KEYHINTS_BOTTOM + dp(7), w + dp(44), h + dp(28));
    gfx_rrect(r, rad(16), ARGB(0xF0, T.c.surface));
    /* the glass edge of buttons B instead of a 1 dp accent frame, which read as a focus ring (H18) */
    gfx_rrect_stroke(r, rad(16), dp(1.5f), w_glass_edge(0));
    float x = r.x + dp(22), y = r.y + dp(14);
    text_draw(title, &t1, NULL, x, y, T.c.text);
    y += m1.h;
    if (c->top[0]) { text_draw(top, &t2, NULL, x, y, glass(0.85f)); y += m2.h; }
    text_draw(hint, &t3, NULL, x, y + dp(2), glass(0.6f));
}
