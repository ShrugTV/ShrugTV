/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/log.h.
 * App log: stderr (and PmLog on the TV) plus an in-memory ring with Android's AppLog redaction for /api/log
 * (companion-13). Any thread. The redaction runs when a line enters the ring, so tokens never sit in memory twice. */
#ifndef SHRUG_LOG_H
#define SHRUG_LOG_H

#include <stddef.h>

struct JsonW;

enum { LOG_TRACE = -1, LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR };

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

/* v2 append: the diagnostic log. Areas with their own lowest level (info by default, so debug
 * and trace cost one byte compare and nothing is formatted); switched by the setting "Detailed log" (debug for all)
 * and SHRUG_LOG (log_configure). A line goes to stderr as "<L>/<area> [<s>.<ms> <thread>] <msg>" (L = V D I W E,
 * V = trace; thread "main" or the OS id) and into the ring like log_write, redacted the same way. Debug and trace lines
 * share a byte budget per run (64 MB, SHRUG_LOG "budget=<MB>"): past it the levels drop back to info with one line
 * saying so. Never pass tokens, passwords, cookies or what a user typed (test_logscan.c checks the calls). */
typedef enum { LA_APP, LA_NAV, LA_DRAW, LA_INPUT, LA_MEDIA, LA_NET, LA_CHAT, LA_IMG, LA_WINDOW, LA_MEM, LA__N } LogArea;
extern signed char log_min[LA__N];
#define LOG_ON(area, level) ((level) >= log_min[(area)])
#define LOGA(area, level, ...) do { if (LOG_ON(area, level)) log_area((area), (level), __VA_ARGS__); } while (0)
#define LOGAI(area, ...) LOGA(area, LOG_INFO, __VA_ARGS__)
#define LOGAD(area, ...) LOGA(area, LOG_DEBUG, __VA_ARGS__)
#define LOGAT(area, ...) LOGA(area, LOG_TRACE, __VA_ARGS__)
void log_area(int area, int level, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
/* "debug" | "trace" | "info" (all areas), "<area>=<level>", "<area>" (= debug), "all=<level>", "budget=<MB>";
 * separated by commas or spaces, applied left to right on top of the current levels. "on"/"1" = debug, "off"/"0" =
 * info. Returns the number of tokens not understood (the others apply). */
int  log_configure(const char *spec);
void log_reset_levels(void);                          /* every area back to info, budget 64 MB */
const char *log_area_name(int area);                  /* "media", ...; "?" out of range */
int  log_levels_text(char *out, size_t n);            /* "info" or "debug" or "info media=trace net=debug" */
void log_set_main_thread(void);                       /* app.c, on the main thread: names it "main" */
/* host + path of a URL, without scheme, query and fragment, at most 60 bytes (like net_log_url) */
void log_short_url(const char *url, char *out, size_t n);
/* A call into the media layer (media.h) at debug in the area media: "media <what> [slot <n>] [<arg>] [<short URL>]";
 * slot < 0 and arg < 0 are left out. Each media_<platform>.c calls it on entry. */
#define LOG_MEDIA_CALL(what, url, slot, arg) \
    do { if (LOG_ON(LA_MEDIA, LOG_DEBUG)) log_media_call((what), (url), (slot), (arg)); } while (0)
void log_media_call(const char *what, const char *url, int slot, long arg);
/* media_set_window: logged only when the rectangle changes; while it moves every frame (an animation) only the first
 * step and, through log_media_flush (app.c, every loop pass at debug), the rectangle it settles on. Main thread. */
#define LOG_MEDIA_WINDOW(r) do { if (LOG_ON(LA_MEDIA, LOG_DEBUG)) log_media_window((r).x, (r).y, (r).w, (r).h); } while (0)
void log_media_window(float x, float y, float w, float h);
void log_media_flush(void);

#endif
