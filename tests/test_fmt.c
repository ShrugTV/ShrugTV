/* LINK: tr.c strings_gen.c locale_gen.c syslang.c */
/* NEEDS-CONTRACT: fmt.h tr.h clock.h app.h prefs.h */
/*
 * Tests of src/i18n/fmt.c (P01): NumberFormat and the medium / yMMMd dates of all 12 languages against Node 24 Intl
 * (ICU 78, tests/fixtures/P01/fmt_cases.h from locale_probe.mjs), the tables of uncovered.md U2.1, ClipsFormat,
 * TimeUtil, Widgets.durationShort, StreamInfoText and DateUtils' relative times (expected values from the Kotlin
 * code and Node Intl.RelativeTimeFormat). python tools/build.py test --pkg P01 --only test_fmt
 */
#define SDL_MAIN_HANDLED   /* app.h pulls in SDL; no SDL_main here */
#include "fmt.h"
#include "tr.h"
#include "clock.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "fixtures/P01/fakes.h"
#include "fixtures/P01/fmt_cases.h"

static int failures, checks;
static char buf[256];

#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); checks++; \
    if (strcmp(g_, w_)) { printf("FAIL line %d: \"%s\", expected \"%s\"\n", __LINE__, esc(g_), esc(w_)); failures++; } } while (0)

#define FR_SEP "\xE2\x80\xAF"
#define NBSP "\xC2\xA0"

/* clock.h: the test runs in UTC */
void local_time(int64_t epoch_ms, struct tm *out)
{
    long long days = epoch_ms >= 0 ? epoch_ms / 86400000LL : -((-epoch_ms + 86399999LL) / 86400000LL);
    long long rem = epoch_ms - days * 86400000LL;
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    memset(out, 0, sizeof *out);
    out->tm_mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    out->tm_mon = (int)(mp < 10 ? mp + 3 : mp - 9) - 1;
    out->tm_year = (int)((long long)yoe + era * 400 + (out->tm_mon + 1 <= 2)) - 1900;
    out->tm_hour = (int)(rem / 3600000);
    out->tm_min = (int)(rem / 60000 % 60);
    out->tm_sec = (int)(rem / 1000 % 60);
}

static const char *L(Lang l) { tr_set_lang(l); return ""; }

static void test_numbers(void)
{
    for (int i = 0; i < (int)(sizeof fmt_nf_cases / sizeof fmt_nf_cases[0]); i++) {
        tr_set_lang((Lang)fmt_nf_cases[i].lang);
        fmt_int_nf(fmt_nf_cases[i].v, buf, sizeof buf);
        checks++;
        if (strcmp(buf, fmt_nf_cases[i].s)) {
            printf("FAIL nf %s %lld: \"%s\", expected \"%s\"\n", tr_lang_code(tr_lang()), fmt_nf_cases[i].v, esc(buf),
                   esc(fmt_nf_cases[i].s));
            failures++;
        }
    }
    /* uncovered.md U2.1 table: %,d always groups */
    static const char *const grouped[LANG__N] = {
        "1,234", "1.234", "1.234", "1" FR_SEP "234", "1.234", "1.234", "1" NBSP "234", "1.234", "1" NBSP "234", "1,234",
        "1,234", "1,234" };
    for (int l = 0; l < LANG__N; l++) {
        tr_set_lang((Lang)l);
        fmt_int_grouped(1234, buf, sizeof buf);
        CHECK_STR(buf, grouped[l]);
    }
    L(LANG_ES); fmt_int_nf(1234, buf, sizeof buf); CHECK_STR(buf, "1234");
    L(LANG_ES); fmt_int_nf(12345, buf, sizeof buf); CHECK_STR(buf, "12.345");
    L(LANG_DE); fmt_int_nf(21097, buf, sizeof buf); CHECK_STR(buf, "21.097");     /* home.md 947 */
    L(LANG_EN); fmt_int_nf(21097, buf, sizeof buf); CHECK_STR(buf, "21,097");
    L(LANG_EN); fmt_int_grouped(-1234567, buf, sizeof buf); CHECK_STR(buf, "-1,234,567");
    char small[4];
    L(LANG_EN); fmt_int_grouped(1234567, small, sizeof small); CHECK_STR(small, "1,2");

    /* %.1f with the locale decimal sign, HALF_UP */
    L(LANG_EN); fmt_dec1(1.25, buf, sizeof buf); CHECK_STR(buf, "1.3");
    L(LANG_DE); fmt_dec1(1.25, buf, sizeof buf); CHECK_STR(buf, "1,3");
    L(LANG_FR); fmt_dec1(-0.04, buf, sizeof buf); CHECK_STR(buf, "-0,0");
    L(LANG_ZH); fmt_dec1(12.0, buf, sizeof buf); CHECK_STR(buf, "12.0");

    /* ClipsFormat.compactCount (ClipsFormatTest: 950, 1.2K, 12K, 1.2M; de "1,2K") */
    static const struct { long long v; const char *en, *de; } cc[] = {
        { 0, "0", "0" }, { 950, "950", "950" }, { 999, "999", "999" }, { 1000, "1K", "1K" }, { 1200, "1.2K", "1,2K" },
        { 1249, "1.2K", "1,2K" }, { 1250, "1.3K", "1,3K" }, { 9949, "9.9K", "9,9K" }, { 9950, "10K", "10K" },
        { 9999, "10K", "10K" }, { 10000, "10K", "10K" }, { 12345, "12K", "12K" }, { 12500, "13K", "13K" },
        { 999499, "999K", "999K" }, { 999500, "1000K", "1000K" }, { 1000000, "1M", "1M" }, { 1234567, "1.2M", "1,2M" },
        { 1250000, "1.3M", "1,3M" }, { 25000000, "25M", "25M" }, { -5, "-5", "-5" },
    };
    for (int i = 0; i < (int)(sizeof cc / sizeof cc[0]); i++) {
        L(LANG_EN); fmt_compact(cc[i].v, buf, sizeof buf); CHECK_STR(buf, cc[i].en);
        L(LANG_DE); fmt_compact(cc[i].v, buf, sizeof buf); CHECK_STR(buf, cc[i].de);
    }
    L(LANG_FR); fmt_compact(1500, buf, sizeof buf); CHECK_STR(buf, "1,5K");
    L(LANG_JA); fmt_compact(1500, buf, sizeof buf); CHECK_STR(buf, "1.5K");
}

static void test_durations(void)
{
    L(LANG_DE);
    fmt_hms(3725, buf, sizeof buf); CHECK_STR(buf, "01:02:05");          /* TimeUtil.hms doc */
    fmt_hms(90000, buf, sizeof buf); CHECK_STR(buf, "25:00:00");
    fmt_hms(-5, buf, sizeof buf); CHECK_STR(buf, "00:00:00");
    fmt_hms(26027, buf, sizeof buf); CHECK_STR(buf, "07:13:47");
    fmt_clock(3723000, buf, sizeof buf); CHECK_STR(buf, "1:02:03");       /* PlayerControlsOverlay.formatTime */
    fmt_clock(245000, buf, sizeof buf); CHECK_STR(buf, "04:05");
    fmt_clock(999, buf, sizeof buf); CHECK_STR(buf, "00:00");
    fmt_hhmm(22, 0, buf, sizeof buf); CHECK_STR(buf, "22:00");
    fmt_hhmm(7, 5, buf, sizeof buf); CHECK_STR(buf, "07:05");
    fmt_duration_short(18, buf, sizeof buf); CHECK_STR(buf, "0:18");     /* ClipsFormat.duration doc */
    fmt_duration_short(65, buf, sizeof buf); CHECK_STR(buf, "1:05");
    fmt_duration_short(3723, buf, sizeof buf); CHECK_STR(buf, "1:02:03");
    fmt_duration_short(6242, buf, sizeof buf); CHECK_STR(buf, "1:44:02");
    fmt_duration_short(-1, buf, sizeof buf); CHECK_STR(buf, "0:00");

    /* Widgets.durationShort / duration (theme.md 5.6): 03:51 -> 3:51 h, 00:21 -> 0:21 h, 33:09 -> 33:09 h */
    const int64_t now = 1764590400000LL;                                  /* 2025-12-01T12:00:00Z */
    fmt_uptime_short(now - (3 * 3600 + 51 * 60 + 59) * 1000LL, now, buf, sizeof buf); CHECK_STR(buf, "3:51 h");
    fmt_uptime_short(now - 21 * 60 * 1000LL, now, buf, sizeof buf); CHECK_STR(buf, "0:21 h");
    fmt_uptime_short(now - (33 * 3600 + 9 * 60) * 1000LL, now, buf, sizeof buf); CHECK_STR(buf, "33:09 h");
    fmt_uptime_short(now - 30 * 1000LL, now, buf, sizeof buf); CHECK_STR(buf, "0:00 h");
    fmt_uptime_short(now + 60000, now, buf, sizeof buf); CHECK_STR(buf, "0:00 h");
    fmt_uptime_short(0, now, buf, sizeof buf); CHECK_STR(buf, "");
    /* the hour unit follows the language */
    static const struct { Lang l; const char *want; } UNIT[] = {
        { LANG_EN, "3:51 h" }, { LANG_PL, "3:51 h" }, { LANG_RU, "3:51 \xD1\x87" }, { LANG_JA, "3:51 \xE6\x99\x82\xE9\x96\x93" },
        { LANG_KO, "3:51\xEC\x8B\x9C\xEA\xB0\x84" }, { LANG_ZH, "3:51 \xE5\xB0\x8F\xE6\x97\xB6" }, { LANG_TR, "3:51 sa" },
    };
    for (size_t i = 0; i < sizeof UNIT / sizeof UNIT[0]; i++) {
        L(UNIT[i].l);
        fmt_uptime_short(now - (3 * 3600 + 51 * 60) * 1000LL, now, buf, sizeof buf);
        CHECK_STR(buf, UNIT[i].want);
    }
    /* the clock: "auto" is 12 hours in English and 24 everywhere else */
    L(LANG_DE);
    fmt_time_of_day(21, 5, "auto", buf, sizeof buf); CHECK_STR(buf, "21:05");
    fmt_time_of_day(9, 5, "off", buf, sizeof buf); CHECK_STR(buf, "9:05");
    fmt_time_of_day(9, 5, "HH:mm", buf, sizeof buf); CHECK_STR(buf, "09:05");
    fmt_time_of_day(21, 5, "h:mm a", buf, sizeof buf); CHECK_STR(buf, "9:05 PM");
    L(LANG_EN);
    fmt_time_of_day(21, 5, "auto", buf, sizeof buf); CHECK_STR(buf, "9:05 PM");
    fmt_time_of_day(0, 0, NULL, buf, sizeof buf); CHECK_STR(buf, "12:00 AM");
    fmt_time_of_day(12, 30, "h:mm a", buf, sizeof buf); CHECK_STR(buf, "12:30 PM");
    fmt_time_of_day(21, 5, "H:mm", buf, sizeof buf); CHECK_STR(buf, "21:05");
    L(LANG_DE);
    fmt_uptime_hm(now - (1 * 3600 + 44 * 60) * 1000LL, now, buf, sizeof buf); CHECK_STR(buf, "01:44");   /* hero */
    fmt_uptime_hm(0, now, buf, sizeof buf); CHECK_STR(buf, "");
    void fmt_hmm(long sec, char *out, size_t n);
    fmt_hmm(3 * 3600 + 56 * 60 + 30, buf, sizeof buf); CHECK_STR(buf, "3:56");                    /* StreamInfoText */
    fmt_hmm(59, buf, sizeof buf); CHECK_STR(buf, "0:00");
}

static void test_dates(void)
{
    for (int i = 0; i < (int)(sizeof fmt_medium_cases / sizeof fmt_medium_cases[0]); i++) {
        const FmtDate *c = &fmt_medium_cases[i];
        tr_set_lang((Lang)c->lang);
        fmt_date_medium(c->y, c->m, c->d, buf, sizeof buf);
        checks++;
        if (strcmp(buf, c->s)) {
            printf("FAIL medium %s %d-%d-%d: \"%s\", expected \"%s\"\n", tr_lang_code(tr_lang()), c->y, c->m, c->d, esc(buf), esc(c->s));
            failures++;
        }
    }
    /* uncovered.md U2.1 "Medium date (2026-01-05)" */
    static const char *const medium[LANG__N] = {
        "Jan 5, 2026", "05.01.2026", "5 ene 2026", "5 janv. 2026", "5 de jan. de 2026", "5 gen 2026", "5 sty 2026",
        "5 Oca 2026", "5 янв. 2026 г.", "2026/01/05", "2026. 1. 5.", "2026年1月5日" };
    for (int l = 0; l < LANG__N; l++) {
        tr_set_lang((Lang)l);
        fmt_date_medium(2026, 1, 5, buf, sizeof buf);
        CHECK_STR(buf, medium[l]);
    }
    /* month and weekday names (U2.1) */
    L(LANG_DE); CHECK_STR(fmt_month(8, 0), "Sept."); CHECK_STR(fmt_month(2, 1), "März"); CHECK_STR(fmt_weekday_short(0), "Mo.");
    L(LANG_RU); CHECK_STR(fmt_month(0, 1), "января"); CHECK_STR(fmt_month(0, 2), "Я"); CHECK_STR(fmt_weekday_short(6), "вс");
    L(LANG_PL); CHECK_STR(fmt_month(8, 0), "wrz"); CHECK_STR(fmt_weekday_short(6), "niedz.");
    L(LANG_IT); CHECK_STR(fmt_month(0, 2), "G");
    L(LANG_JA); CHECK_STR(fmt_month(11, 0), "12月"); CHECK_STR(fmt_weekday_short(0), "月");
    L(LANG_ZH); CHECK_STR(fmt_month(0, 2), "1"); CHECK_STR(fmt_weekday_short(6), "周日");
    L(LANG_TR); CHECK_STR(fmt_month(1, 0), "Şub");
    L(LANG_EN); CHECK_STR(fmt_month(12, 0), ""); CHECK_STR(fmt_weekday_short(7), ""); CHECK_STR(fmt_month(4, 1), "May");
    /* TimeUtil.date "MMM dd, yyyy", UTC */
    L(LANG_EN); fmt_date_short(1793145600000LL, buf, sizeof buf); CHECK_STR(buf, "Oct 28, 2026");  /* 2026-10-28 */
    L(LANG_DE); fmt_date_short(1793145600000LL, buf, sizeof buf); CHECK_STR(buf, "Okt. 28, 2026");
    L(LANG_EN); fmt_date_short(1767571200000LL, buf, sizeof buf); CHECK_STR(buf, "Jan 05, 2026");  /* 2026-01-05 */
}

static void test_ago(void)
{
    const int64_t now = 1796040000000LL;          /* 2026-11-30T12:00:00Z, a Monday */
    const int64_t MIN = 60000, H = 3600000, D = 86400000;
    static const struct { int lang; int64_t back; const char *s; } ago[] = {
        { LANG_EN, 0, "0 minutes ago" }, { LANG_EN, 59 * 1000, "0 minutes ago" }, { LANG_EN, MIN, "1 minute ago" },
        { LANG_EN, 59 * MIN, "59 minutes ago" }, { LANG_EN, H, "1 hour ago" }, { LANG_EN, 23 * H, "23 hours ago" },
        { LANG_EN, D, "Yesterday" }, { LANG_EN, 2 * D, "2 days ago" }, { LANG_EN, 6 * D, "6 days ago" },
        { LANG_EN, 7 * D, "Nov 23, 2026" }, { LANG_EN, 400 * D, "Oct 26, 2025" },
        { LANG_DE, 5 * MIN, "Vor 5 Minuten" }, { LANG_DE, 1 * MIN, "Vor 1 Minute" }, { LANG_DE, 2 * D, "Vorgestern" },
        { LANG_DE, 3 * D, "Vor 3 Tagen" }, { LANG_DE, 30 * D, "31. Okt. 2026" },
        { LANG_FR, 2 * H, "Il y a 2 heures" }, { LANG_FR, D, "Hier" },
        { LANG_RU, 21 * MIN, "21 минуту назад" }, { LANG_RU, 22 * MIN, "22 минуты назад" },
        { LANG_RU, 25 * MIN, "25 минут назад" }, { LANG_PL, 5 * D, "5 dni temu" }, { LANG_PL, 2 * MIN, "2 minuty temu" },
        { LANG_JA, 3 * H, "3 時間前" }, { LANG_ZH, 2 * D, "前天" }, { LANG_KO, 10 * MIN, "10분 전" },
        { LANG_ES, 20 * D, "10 nov 2026" }, { LANG_IT, D, "Ieri" }, { LANG_TR, 4 * D, "4 gün önce" },
        { LANG_PT, 1 * H, "Há 1 hora" },
    };
    for (int i = 0; i < (int)(sizeof ago / sizeof ago[0]); i++) {
        tr_set_lang((Lang)ago[i].lang);
        fmt_ago(now - ago[i].back, now, buf, sizeof buf);
        checks++;
        if (strcmp(buf, ago[i].s)) {
            printf("FAIL ago %s -%lld ms: \"%s\", expected \"%s\"\n", tr_lang_code(tr_lang()), (long long)ago[i].back,
                   esc(buf), esc(ago[i].s));
            failures++;
        }
    }
    /* under a day the hours count, even across midnight; from a day on, calendar days: 26 h back from 01:00 spans
     * two midnights -> "2 days ago" */
    L(LANG_EN);
    const int64_t early = 1796000400000LL;        /* 2026-11-30T01:00:00Z */
    fmt_ago(early - 2 * H, early, buf, sizeof buf); CHECK_STR(buf, "2 hours ago");
    fmt_ago(early - 26 * H, early, buf, sizeof buf); CHECK_STR(buf, "2 days ago");
    /* future */
    fmt_ago(now + 5 * MIN, now, buf, sizeof buf); CHECK_STR(buf, "In 5 minutes");
    fmt_ago(now + D, now, buf, sizeof buf); CHECK_STR(buf, "Tomorrow");
    L(LANG_DE);
    fmt_ago(now + 2 * D, now, buf, sizeof buf); CHECK_STR(buf, "Übermorgen");
    /* older than a week: skeleton yMMMd of every language and month (Node Intl, fmt_cases.h) */
    for (int i = 0; i < (int)(sizeof fmt_ymmmd_cases / sizeof fmt_ymmmd_cases[0]); i++) {
        const FmtDate *c = &fmt_ymmmd_cases[i];
        int y = c->y - (c->m <= 2);
        long long era = y / 400, yoe = y - era * 400;
        long long doy = (153 * (c->m + (c->m > 2 ? -3 : 9)) + 2) / 5 + c->d - 1;
        long long days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        int64_t then = days * D + 12 * H;
        tr_set_lang((Lang)c->lang);
        fmt_ago(then, then + 30 * D, buf, sizeof buf);
        checks++;
        if (strcmp(buf, c->s)) {
            printf("FAIL yMMMd %s %d-%d-%d: \"%s\", expected \"%s\"\n", tr_lang_code(tr_lang()), c->y, c->m, c->d, esc(buf),
                   esc(c->s));
            failures++;
        }
    }
}

/* fmt_when: the next planned stream */
static void test_when(void)
{
    const int64_t D = 86400000LL, H = 3600000LL, MIN = 60000LL, now = 1796040000000LL;    /* 2026-11-30T12:00:00Z, a Monday */
    static const struct { Lang l; int64_t min; const char *mode, *want; } W[] = {
        { LANG_DE, 8 * 60, "H:mm", "Heute, 20:00" }, { LANG_DE, 21 * 60 + 5, "H:mm", "Morgen, 9:05" },
        { LANG_DE, 21 * 60 + 5, "HH:mm", "Morgen, 09:05" }, { LANG_DE, 2 * 1440, "auto", "Mi., 12:00" },
        { LANG_DE, 6 * 1440, "H:mm", "So., 12:00" }, { LANG_DE, 7 * 1440, "H:mm", "07.12.2026, 12:00" },
        { LANG_DE, -20 * 60, "H:mm", "Gestern, 16:00" }, { LANG_DE, 8 * 60, "h:mm a", "Heute, 8:00 PM" },
        { LANG_EN, 8 * 60, "auto", "Today, 8:00 PM" }, { LANG_EN, 8 * 60, "H:mm", "Today, 20:00" },
        { LANG_EN, 12 * 60, "auto", "Tomorrow, 12:00 AM" }, { LANG_EN, 5 * 1440, "off", "Sat, 12:00 PM" },
        { LANG_FR, 8 * 60, "auto", "Aujourd\xE2\x80\x99hui, 20:00" }, { LANG_JA, 8 * 60, "auto", "\xE4\xBB\x8A\xE6\x97\xA5 20:00" },
    };
    for (int i = 0; i < (int)(sizeof W / sizeof W[0]); i++) {
        L(W[i].l);
        fmt_when(now + W[i].min * MIN, now, W[i].mode, buf, sizeof buf);
        CHECK_STR(buf, W[i].want);
    }
    L(LANG_DE);
    fmt_when(now + 12 * H + 10 * MIN - D, now + 12 * H + 20 * MIN - D, "H:mm", buf, sizeof buf);
    CHECK_STR(buf, "Heute, 0:10");
}

int main(void)
{
    test_numbers();
    test_durations();
    test_dates();
    test_ago();
    test_when();
    printf("test_fmt: %s (%d checks: %d NumberFormat, %d medium dates from Node ICU)\n", failures ? "FAILED" : "ok", checks,
           (int)(sizeof fmt_nf_cases / sizeof fmt_nf_cases[0]), (int)(sizeof fmt_medium_cases / sizeof fmt_medium_cases[0]));
    return failures != 0;
}
