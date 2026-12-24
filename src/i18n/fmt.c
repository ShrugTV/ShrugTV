/*
 * Locale formats of the UI language (P01; contract src/i18n/fmt.h, spec docs/parity/uncovered.md U2, theme.md 5.6,
 * home.md 3.5/947). Android sets Locale.getDefault() together with the app language (AppLanguage.wrap), so numbers,
 * month and weekday names follow the app language, not the TV's. Data: gen_locale[] of tools/gen_strings.py.
 * Every function names the Android code it copies.
 */
#include "fmt.h"
#include "tr.h"
#include "clock.h"
#include "locale_tables.h"
#include "strings_ids.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const GenLocale *L(void)
{
    Lang l = tr_lang();
    return &gen_locale[l >= 0 && l < LANG__N ? l : LANG_EN];
}

/* Digits of |v| grouped by three with sep, a minus in front. */
static void grouped(long long v, const char *sep, char *out, size_t n)
{
    char d[24];
    unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v;
    snprintf(d, sizeof d, "%llu", u);
    size_t len = strlen(d), o = 0, sl = sep ? strlen(sep) : 0;
    if (!n) return;
    if (v < 0 && o + 1 < n) out[o++] = '-';
    for (size_t i = 0; i < len; i++) {
        if (i && sl && (len - i) % 3 == 0) {
            if (o + sl >= n) break;
            memcpy(out + o, sep, sl);
            o += sl;
        }
        if (o + 1 >= n) break;
        out[o++] = d[i];
    }
    out[o] = 0;
}

/* Widgets.number(): NumberFormat.getIntegerInstance(Locale.getDefault()). ICU's minimum grouping digits: es/it/pl
 * leave 4-digit numbers whole (1234, 12.345) [assumption: Android's java.text.NumberFormat honours it as Node/ICU 78
 * does; uncovered.md U2]. */
void fmt_int_nf(long long v, char *out, size_t n)
{
    const GenLocale *loc = L();
    long long a = v < 0 ? -v : v;
    grouped(v, loc->min_group > 1 && a < 10000 ? NULL : loc->group, out, n);
}

/* String.format(Locale.getDefault(), "%,d", n) (Movie.kt, plurals): always groups of three. */
void fmt_int_grouped(long long v, char *out, size_t n) { grouped(v, L()->group, out, n); }

/* String.format(locale, "%.1f", v) (stats overlay, StatsPrefs DECIMAL): HALF_UP, locale decimal sign. */
void fmt_dec1(double v, char *out, size_t n)
{
    TrArg a = TA_F(v);
    tr_format_in(tr_lang(), out, n, "%.1f", &a, 1);
}

/* ClipsFormat.compactCount: 950, 1.2K / 1,2K, 12K, 1.2M; no trailing ".0"; K and M untranslated. */
static void scaled(double v, const char *suffix, char *out, size_t n)
{
    long long tenths = (long long)floor(v * 10 + 0.5);          /* Math.round */
    if (tenths % 10 == 0) snprintf(out, n, "%lld%s", tenths / 10, suffix);
    else snprintf(out, n, "%lld%s%lld%s", tenths / 10, L()->dec, tenths % 10, suffix);
}

void fmt_compact(long long v, char *out, size_t n)
{
    if (v >= 1000000) scaled((double)v / 1000000.0, "M", out, n);
    else if (v >= 10000) snprintf(out, n, "%lldK", (long long)floor((double)v / 1000.0 + 0.5));
    else if (v >= 1000) scaled((double)v / 1000.0, "K", out, n);
    else snprintf(out, n, "%lld", v);
}

/* TimeUtil.hms: "%02d:%02d:%02d", negative -> 0, hours unbounded (90000 -> 25:00:00). */
void fmt_hms(long sec, char *out, size_t n)
{
    long s = sec < 0 ? 0 : sec;
    snprintf(out, n, "%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
}

/* PlayerControlsOverlay.formatTime: "1:02:03" with hours, else "04:05" (Kotlin Long division, no clamping). */
void fmt_clock(long ms, char *out, size_t n)
{
    long t = ms / 1000, h = t / 3600, m = t % 3600 / 60, s = t % 60;
    if (h > 0) snprintf(out, n, "%ld:%02ld:%02ld", h, m, s);
    else snprintf(out, n, "%02ld:%02ld", m, s);
}

void fmt_hhmm(int hour, int minute, char *out, size_t n) { snprintf(out, n, "%02d:%02d", hour, minute); }

void fmt_time_of_day(int hour, int minute, const char *mode, char *out, size_t n)
{
    int h24 = mode && !strcmp(mode, "H:mm"), two = mode && !strcmp(mode, "HH:mm");
    if (two) fmt_hhmm(hour, minute, out, n);
    else if (h24 || (tr_lang() != LANG_EN && !(mode && !strcmp(mode, "h:mm a")))) snprintf(out, n, "%d:%02d", hour, minute);
    else snprintf(out, n, "%d:%02d %s", hour % 12 ? hour % 12 : 12, minute, hour < 12 ? "AM" : "PM");
}

/* Duration.between(startedAt, now).seconds: floor of the difference. */
static long long secs_between(int64_t a_ms, int64_t b_ms)
{
    int64_t d = b_ms - a_ms;
    return d >= 0 ? d / 1000 : -((-d + 999) / 1000);
}

/* TimeUtil.hm: "%02d:%02d" of hours and minutes, negative -> 0. */
static void hm(long long sec, char *out, size_t n)
{
    long long s = sec < 0 ? 0 : sec;
    snprintf(out, n, "%02lld:%02lld", s / 3600, s / 60 % 60);
}

/* Widgets.durationShort(m): hm without leading zeros, ":" -> "0:", with the hour unit of the UI language ("3:51 h",
 * "3:51 ч"); "" without a start (started_ms <= 0 stands for Movie.startedAt == null). */
void fmt_uptime_short(int64_t started_ms, int64_t now_ms, char *out, size_t n)
{
    if (!n) return;
    if (started_ms <= 0) { out[0] = 0; return; }
    char t[32], u[32];
    hm(secs_between(started_ms, now_ms), t, sizeof t);
    const char *p = t;
    while (*p == '0') p++;
    snprintf(u, sizeof u, "%s%s", *p == ':' ? "0" : "", p);
    TRF(out, n, S_player_info_length, TA_S(u));
}

/* Widgets.duration(m) = TimeUtil.hm of the uptime: "01:44" (hero, home.md 3.5); "" without a start. The player's info
 * corner uses StreamInfoText.uptime ("3:56", no leading zero), see fmt_hmm below and docs/arch/archive/cr_P01.md 1. */
void fmt_uptime_hm(int64_t started_ms, int64_t now_ms, char *out, size_t n)
{
    if (!n) return;
    if (started_ms <= 0) { out[0] = 0; return; }
    hm(secs_between(started_ms, now_ms), out, n);
}

/* StreamInfoText.uptime(seconds): "3:56" (player info corner: player_info_since, player_info_length). Not in fmt.h yet
 * (contract request docs/arch/archive/cr_P01.md 1). */
void fmt_hmm(long sec, char *out, size_t n);
void fmt_hmm(long sec, char *out, size_t n)
{
    long s = sec < 0 ? 0 : sec;
    snprintf(out, n, "%ld:%02ld", s / 3600, s / 60 % 60);
}

/* ClipsFormat.duration (= StreamInfoText.behind): "1:02:03" / "0:18", negative -> 0. */
void fmt_duration_short(long sec, char *out, size_t n)
{
    long s = sec < 0 ? 0 : sec, h = s / 3600, m = s % 3600 / 60, r = s % 60;
    if (h > 0) snprintf(out, n, "%ld:%02ld:%02ld", h, m, r);
    else snprintf(out, n, "%ld:%02ld", m, r);
}

/* A CLDR pattern of gen_locale ({d} {dd} {M} {MM} {MMM} {y}, the rest literal). */
static void expand(const char *pat, int y, int m, int d, const GenLocale *loc, char *out, size_t n)
{
    size_t o = 0;
    if (!n) return;
    for (const char *p = pat; *p && o + 1 < n;) {
        char piece[64];
        const char *s = NULL;
        size_t len = 0;
        if (*p == '{') {
            const char *e = strchr(p, '}');
            size_t k = e ? (size_t)(e - p - 1) : 0;
            if (e && k == 1 && p[1] == 'd') snprintf(piece, sizeof piece, "%d", d);
            else if (e && k == 2 && !strncmp(p + 1, "dd", 2)) snprintf(piece, sizeof piece, "%02d", d);
            else if (e && k == 1 && p[1] == 'M') snprintf(piece, sizeof piece, "%d", m);
            else if (e && k == 2 && !strncmp(p + 1, "MM", 2)) snprintf(piece, sizeof piece, "%02d", m);
            else if (e && k == 3 && !strncmp(p + 1, "MMM", 3)) snprintf(piece, sizeof piece, "%s", m >= 1 && m <= 12 ? loc->mon_short[m - 1] : "");
            else if (e && k == 1 && p[1] == 'y') snprintf(piece, sizeof piece, "%d", y);
            else e = NULL;
            if (e) { s = piece; len = strlen(piece); p = e + 1; }
        }
        if (!s) { s = p; len = 1; p++; }
        for (size_t i = 0; i < len && o + 1 < n; i++) out[o++] = s[i];
    }
    out[o] = 0;
}

/* DateTimeFormatter.ofLocalizedDate(FormatStyle.MEDIUM).withLocale(locale) (PlayerStreamInfo VOD date):
 * "Jan 5, 2026", "05.01.2026", "5 janv. 2026", "2026/01/05" ... (uncovered.md U2.1). */
void fmt_date_medium(int y, int m, int d, char *out, size_t n)
{
    const GenLocale *loc = L();
    expand(loc->date_medium, y, m, d, loc, out, n);
}

static void civil(long long days, int *y, int *m, int *d)
{
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)((long long)yoe + era * 400 + (*m <= 2));
}

static long long days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static long long floor_div(long long a, long long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* TimeUtil.date (Movie.publishedDateText): pattern "MMM dd, yyyy" in the default locale, in UTC (parseIso).
 * (fmt.h's example "30.11.2026" predates the Android check; the app has no other short date.) */
void fmt_date_short(int64_t epoch_ms, char *out, size_t n)
{
    int y, m, d;
    civil(floor_div(epoch_ms, 86400000LL), &y, &m, &d);
    snprintf(out, n, "%s %02d, %04d", L()->mon_short[m - 1], d, y);
}

/* Month.getDisplayName(SHORT / FULL / NARROW, locale): format-context names (ru/pl FULL in the genitive). */
const char *fmt_month(int m0, int style)
{
    if (m0 < 0 || m0 > 11) return "";
    const GenLocale *loc = L();
    return style == 1 ? loc->mon_full[m0] : style == 2 ? loc->mon_narrow[m0] : loc->mon_short[m0];
}

/* DayOfWeek.getDisplayName(SHORT, locale), Monday = 0. */
const char *fmt_weekday_short(int dow_mon0) { return dow_mon0 >= 0 && dow_mon0 < 7 ? L()->wd_short[dow_mon0] : ""; }

static long long local_day(int64_t ms, struct tm *tm_out)
{
    struct tm tm;
    local_time(ms, &tm);
    if (tm_out) *tm_out = tm;
    return days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static void rel(const GenLocale *loc, int which, long long count, char *out, size_t n)
{
    const char *const *forms = loc->rel[which];
    const char *t = forms[plural_cat(tr_lang(), count)];
    if (!t) t = forms[PL_OTHER];
    if (!t) { snprintf(out, n, "%lld", count); return; }
    const char *ph = strstr(t, "{0}");
    if (!ph) { snprintf(out, n, "%s", t); return; }
    snprintf(out, n, "%.*s%lld%s", (int)(ph - t), t, count, ph + 3);
}

/* DateUtils.getRelativeTimeSpanString(time, now, MINUTE_IN_MILLIS) (clip age, companion devices), i.e. Android's
 * RelativeDateTimeFormatter with FORMAT_SHOW_DATE | FORMAT_SHOW_YEAR | FORMAT_ABBREV_MONTH, style LONG and
 * CAPITALIZATION_FOR_BEGINNING_OF_SENTENCE:
 *   < 1 h: "N minutes ago" (also "0 minutes ago"); < 1 day: "N hours ago";
 *   < 7 days: by calendar days in the local zone: "Today", "Yesterday", the locale's word for 2 days when it has one
 *   ("Vorgestern"), else "N days ago";
 *   older: the absolute date, skeleton yMMMd ("Nov 3, 2026", "3. Nov. 2026").
 * Future times get the "In N ..." / "Tomorrow" forms. */
void fmt_ago(int64_t then_ms, int64_t now_ms, char *out, size_t n)
{
    if (!n) return;
    const GenLocale *loc = L();
    int past = now_ms >= then_ms;
    int64_t dur = past ? now_ms - then_ms : then_ms - now_ms;
    if (dur < 3600000LL) { rel(loc, past ? GEN_REL_MIN_PAST : GEN_REL_MIN_FUTURE, dur / 60000, out, n); return; }
    if (dur < 86400000LL) { rel(loc, past ? GEN_REL_HOUR_PAST : GEN_REL_HOUR_FUTURE, dur / 3600000, out, n); return; }
    struct tm then_tm;
    long long dt = local_day(then_ms, &then_tm), dn = local_day(now_ms, NULL);
    if (dur < 7 * 86400000LL) {
        long long count = dn > dt ? dn - dt : dt - dn;
        if (count == 2) {
            const char *w = past ? loc->day_before_yesterday : loc->day_after_tomorrow;
            if (w && *w) { snprintf(out, n, "%s", w); return; }
        } else if (count == 1) {
            snprintf(out, n, "%s", past ? loc->yesterday : loc->tomorrow);
            return;
        } else if (count == 0) {
            snprintf(out, n, "%s", loc->today);
            return;
        }
        rel(loc, past ? GEN_REL_DAY_PAST : GEN_REL_DAY_FUTURE, count, out, n);
        return;
    }
    expand(loc->date_ymmmd, then_tm.tm_year + 1900, then_tm.tm_mon + 1, then_tm.tm_mday, loc, out, n);
}

void fmt_when(int64_t then_ms, int64_t now_ms, const char *clock_mode, char *out, size_t n)
{
    const GenLocale *loc = L();
    struct tm tm;
    char date[64], at[16];
    const char *day = date;
    long long d = local_day(then_ms, &tm), ahead = d - local_day(now_ms, NULL);
    if (ahead == -1) day = loc->yesterday;             /* a late start over midnight */
    else if (ahead == 0) day = loc->today;
    else if (ahead == 1) day = loc->tomorrow;
    else if (ahead > 1 && ahead < 7) day = loc->wd_short[(d % 7 + 10) % 7];    /* day 0 = 1970-01-01, a Thursday */
    else fmt_date_medium(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, date, sizeof date);
    fmt_time_of_day(tm.tm_hour, tm.tm_min, clock_mode, at, sizeof at);
    TRF(out, n, S_webos_plan_when, TA_S(day), TA_S(at));
}
