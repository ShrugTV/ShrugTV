/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/log.h.
 * App log: stderr (and PmLog on the TV) plus an in-memory ring with Android's AppLog redaction for /api/log
 * (companion-13). Any thread. The redaction runs when a line enters the ring, so tokens never sit in memory twice. */
#ifndef SHRUG_LOG_H
#define SHRUG_LOG_H

#include <stddef.h>

struct JsonW;

enum { LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR };

void log_init(const char *data_dir);
void log_write(int level, const char *tag, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
#define LOGD(tag, ...) log_write(LOG_DEBUG, (tag), __VA_ARGS__)
#define LOGI(tag, ...) log_write(LOG_INFO, (tag), __VA_ARGS__)
#define LOGW(tag, ...) log_write(LOG_WARN, (tag), __VA_ARGS__)
#define LOGE(tag, ...) log_write(LOG_ERROR, (tag), __VA_ARGS__)

/* AppLog.redact 1:1 (OAuth tokens, client secrets, ?token=/sig= query values, Authorization headers). */
int  log_redact(const char *in, char *out, size_t n);
/* The ring as the /api/log answer of Android (field names and order as AppLog.snapshot). */
int  log_snapshot_json(struct JsonW *w, int max_lines);
void log_clear(void);

/* v1 append (P06, cr_P06.md 2) */
/* CompanionServer.log(): lines after `after` (sequence number), at most `limit` of the newest (coerced 1..5000), as
 * {"first":..,"running":true,"version":..,"device":..,"lines":[[seq,ms,"L","tag","msg",pid,tid],...]}.
 * log_snapshot_json writes the same object with after = 0, SHRUG_VERSION and "webOS"/"PC". */
int log_since_json(struct JsonW *w, long long after, int limit, const char *version, const char *device);

#endif
