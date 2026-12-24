/* A few lines a minute (minutelog.h) */
#include "minutelog.h"

#include <stdio.h>
#include <string.h>

#define PERIOD_MS 60000

int minutelog_add(MinuteLog *m, uint32_t now_ms, const char *name, unsigned ms)
{
    if (!name || !*name) name = "?";
    if (!m->n) m->since = now_ms;
    m->n++;
    int k = 0;
    /* the last slot takes the names that find no room */
    while (k < MINUTELOG_NAMES - 1 && m->by[k].n && strncmp(m->by[k].name, name, MINUTELOG_NAME - 1)) k++;
    if (!m->by[k].n) snprintf(m->by[k].name, MINUTELOG_NAME, "%s", k < MINUTELOG_NAMES - 1 ? name : "others");
    m->by[k].n++;
    int worse = ms > m->worst + m->worst / 4;
    if (ms > m->worst) {
        m->worst = ms;
        snprintf(m->worst_at, sizeof m->worst_at, "%s", name);
    }
    int own = m->by[k].n <= m->lines || worse;
    m->written += own;
    return own;
}

int minutelog_sum(MinuteLog *m, uint32_t now_ms, int force, char *out, size_t n)
{
    int32_t ms = (int32_t)(now_ms - m->since);     /* negative: a clock read before the event it is compared with */
    if (!m->n || (!force && ms < PERIOD_MS)) return 0;
    int more = m->n > m->written;
    if (more && n) {
        int s = ms > 0 ? (ms + 500) / 1000 : 0;
        size_t k = 0;
#define PUT(...) do { if (k < n) { int w_ = snprintf(out + k, n - k, __VA_ARGS__); if (w_ > 0) k += (size_t)w_; } } while (0)
        PUT("%s: %d in %d s", m->what, m->n, s < 1 ? 1 : s);
        if (m->worst) PUT(", worst %u ms in %s", m->worst, m->worst_at);
        for (int i = 0; i < MINUTELOG_NAMES && m->by[i].n; i++)
            PUT("%s%s %d", i ? ", " : " (", m->by[i].name, m->by[i].n);
        PUT(")");
#undef PUT
    }
    const char *what = m->what;
    int lines = m->lines;
    memset(m, 0, sizeof *m);
    m->what = what;
    m->lines = lines;
    return more;
}

void minutelog_shape(const char *text, char *out, size_t n)
{
    size_t k = 0;
    for (const char *p = text; *p && *p != '\n' && *p != '\r' && k + 1 < n; p++) {
        int digit = *p >= '0' && *p <= '9';
        if (digit && k && out[k - 1] == 'N' && p > text && p[-1] >= '0' && p[-1] <= '9') continue;
        out[k++] = digit ? 'N' : *p;
    }
    if (n) out[k] = 0;
}
