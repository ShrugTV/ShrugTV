/* CONTRACT v1 - owner: P00b, implemented by P01. Destination: src/i18n/fmt.h.
 * Locale formats of the UI language (not the TV's), tables U2.1 of uncovered.md generated with the strings
 * (group/decimal signs, minimum grouping, month and weekday names). Pure apart from tr_lang(). */
#ifndef SHRUG_FMT_H
#define SHRUG_FMT_H

#include <stddef.h>
#include <stdint.h>

void fmt_int_nf(long long v, char *out, size_t n);       /* NumberFormat: minimum grouping (es/it/pl: 4 digits) */
void fmt_int_grouped(long long v, char *out, size_t n);  /* %,d: always groups of three */
void fmt_dec1(double v, char *out, size_t n);            /* %.1f with the locale decimal sign */
void fmt_compact(long long v, char *out, size_t n);      /* ClipsFormat: 950 / 1.2K / 12K / 1.2M */
void fmt_hms(long sec, char *out, size_t n);             /* 07:13:47 */
void fmt_clock(long ms, char *out, size_t n);            /* timeline 1:02:03 / 04:05 */
void fmt_hhmm(int hour, int minute, char *out, size_t n);   /* clock plate, quiet hours 22:00 */
void fmt_uptime_short(int64_t started_ms, int64_t now_ms, char *out, size_t n);   /* "3:51 h" */
void fmt_uptime_hm(int64_t started_ms, int64_t now_ms, char *out, size_t n);      /* Widgets.duration "01:44" (home hero) */
void fmt_duration_short(long sec, char *out, size_t n);  /* VOD card pill "1:44:02" / "44:02" */
void fmt_date_medium(int y, int m, int d, char *out, size_t n);   /* DateFormat.MEDIUM of the UI locale */
void fmt_date_short(int64_t epoch_ms, char *out, size_t n);       /* TimeUtil.date "Oct 28, 2026" ("MMM dd, yyyy", UTC) */
const char *fmt_month(int m0, int style);                /* style 0 short, 1 full, 2 narrow */
const char *fmt_weekday_short(int dow_mon0);
void fmt_ago(int64_t then_ms, int64_t now_ms, char *out, size_t n);   /* DateUtils relative time */

/* v1 append (P01, cr_P01.md 1) */
void fmt_hmm(long sec, char *out, size_t n);             /* StreamInfoText.uptime: "3:56" (player info corner) */

#endif
