/* The area log of log.h as no-ops, for tests that link an instrumented module (scr.c, keys.c,
 * net.c, img.c, chat.c) without log.c, whose clock they replace. Include once, in the test's own file. Every area
 * stays at info, so the modules' LOGAD/LOGAT calls are skipped as in a normal run; log_last is the last info line. */
#ifndef SHRUG_TEST_LOG_STUB_H
#define SHRUG_TEST_LOG_STUB_H
#include "log.h"

#include <stdarg.h>
#include <stdio.h>

static char log_last[200];
signed char log_min[LA__N] = { [0 ... LA__N - 1] = LOG_INFO };
void log_area(int area, int level, const char *fmt, ...)
{
    (void)area; (void)level;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_last, sizeof log_last, fmt, ap);
    va_end(ap);
}
void log_short_url(const char *url, char *out, size_t n) { (void)url; if (n) out[0] = 0; }
void log_media_call(const char *what, const char *url, int slot, long arg) { (void)what; (void)url; (void)slot; (void)arg; }
void log_media_window(float x, float y, float w, float h) { (void)x; (void)y; (void)w; (void)h; }
void log_media_flush(void) { }
#endif
