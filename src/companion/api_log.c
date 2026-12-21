/*
 * GET /api/log: the app log for the browser's Log tab (P30; companion.md 4 row 19, companion-13, login_misc-20;
 * Android CompanionServer.log, AppLog.since).
 *
 * Always a real pairing (a QR/PIN session or a remembered device), also with the PIN off: HTTP_AUTH answers
 * 401 {"error":"not paired"} otherwise (the log may hold more than its redaction knows).
 * pref_companion_log off -> 403 {"error":"disabled"}. after = Kotlin toLongOrNull ?: 0, limit = toIntOrNull ?: 5000
 * (log.c coerces it to 1..5000 and redacts every line when it enters the ring). version = app_version(), device =
 * "webOS" or "PC" as log_snapshot_json.
 */
#include "app.h"
#include "httpd.h"
#include "jw.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"

#include <limits.h>
#include <string.h>

/* Kotlin String.toLongOrNull (radix 10): an optional sign and at least one ASCII digit, no overflow; 0 = parsed */
int api_parse_long(const char *s, long long lo, long long hi, long long *out)
{
    if (!s || !*s) return -1;
    int neg = 0;
    if (*s == '+' || *s == '-') { neg = *s == '-'; s++; }
    if (!*s) return -1;
    unsigned long long v = 0, lim = neg ? (unsigned long long)(-(lo + 1)) + 1 : (unsigned long long)hi;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        unsigned d = (unsigned)(*s - '0');
        if (v > (lim - d) / 10) return -1;
        v = v * 10 + d;
    }
    *out = neg ? (long long)(0 - v) : (long long)v;
    return 0;
}

REGISTER_HTTP("*", "/api/log", api_log, HTTP_AUTH);
int api_log(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (!pref_bool(PREF_pref_companion_log)) { http_err(resp_, 403, "disabled"); return HTTP_DONE; }
    char b[48];
    long long after = 0, limit = 5000;
    if (api_parse_long(http_query(req_, "after", b, sizeof b), LLONG_MIN, LLONG_MAX, &after)) after = 0;
    if (api_parse_long(http_query(req_, "limit", b, sizeof b), INT_MIN, INT_MAX, &limit)) limit = 5000;
    JsonW w;
    jw_init(&w, 0);
#ifdef SHRUG_WINDOWS
    log_since_json(&w, after, (int)limit, app_version(), "Windows");   /* */
#else
    log_since_json(&w, after, (int)limit, app_version(), app_is_tv() ? "webOS" : "PC");
#endif
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}
