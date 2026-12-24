#include "bridgeutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

long bu_live_start(long next, int lead, int exact)
{
    long n = lead - 1;
    if (n < 2 && !exact) n = 2;
    return next > n ? next - n : 0;
}

long bu_live_first(long next, long at, int keep)
{
    long first = next > keep ? next - keep : 0;
    return at >= 0 && at < first ? at : first;
}

int bu_adts_cut(const unsigned char *p, int size)
{
    if (size < 7 || p[0] != 0xFF || (p[1] & 0xF6) != 0xF0) return 0;
    int h = (p[1] & 1) ? 7 : 9;
    return size > h ? h : -1;
}

void bu_adts_config(const unsigned char *p, unsigned char out[2])
{
    int profile = (p[2] >> 6) & 3, sf = (p[2] >> 2) & 15, ch = ((p[2] & 1) << 2) | (p[3] >> 6);
    out[0] = (unsigned char)(((profile + 1) << 3) | (sf >> 1));
    out[1] = (unsigned char)(((sf & 1) << 7) | (ch << 3));
}

void bu_asc_read(const unsigned char asc[2], int *rate, int *channels)
{
    static const int R[16] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    int ch = asc[1] >> 3 & 15;
    *rate = R[(asc[0] & 7) << 1 | asc[1] >> 7];
    *channels = ch == 7 ? 8 : ch < 7 ? ch : 0;
}

int bu_keep(const double *lengths, int n, double secs, int least)
{
    int k = 0;
    for (double sum = 0; k < n && (k < least || sum < secs); k++) sum += lengths[k];
    return k < least ? least : k;
}

/* ---- the live media playlist ---- */

void bu_walk(BuWalk *w, const char *text, int prefetches)
{
    memset(w, 0, sizeof *w);
    w->at = text;
    w->dur = 2.0;
    int total = 0;
    for (const char *p = text; (p = strstr(p, "#EXTINF")) != NULL; p++) total++;
    w->complete = total - prefetches;
}

int bu_walk_next(BuWalk *w)
{
    while (*w->at) {
        const char *l = w->at;
        size_t n = strcspn(l, "\r\n");
        w->at = l + n + strspn(l + n, "\r\n");
        if (!n) continue;
        if (!strncmp(l, "#EXT-X-MEDIA-SEQUENCE:", 22)) {
            w->next_seq = atol(l + 22);
        } else if (!strncmp(l, "#EXT-X-PROGRAM-DATE-TIME:", 25)) {
            snprintf(w->pdt, sizeof w->pdt, "%.*s", (int)(n - 25), l + 25);
        } else if (!strncmp(l, "#EXTINF:", 8)) {
            w->dur = atof(l + 8);
        } else if (l[0] != '#') {
            w->seq = w->next_seq++;
            w->index++;
            w->url = l;
            w->len = n;
            w->prefetch = w->index > w->complete;
            return 1;
        }
    }
    return 0;
}

int bu_join(int complete, int lead)
{
    int at = complete - (lead - 1);
    return at < 1 ? 1 : at;
}

int bu_map_uri(const char *text, char *out, size_t n)
{
    const char *p = strstr(text, "#EXT-X-MAP:URI=\"");
    if (!p) return 0;
    p += 16;
    size_t len = strcspn(p, "\"\r\n");
    if (p[len] != '"' || len == 0 || len >= n) return 0;
    memcpy(out, p, len);
    out[len] = 0;
    return 1;
}

/* Days since 1970-01-01 of a Gregorian date and back (no timegm on Windows) */
static long long days_of(int y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400), doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

double bu_pdt_secs(const char *s)
{
    int y, mo, d, h, mi;
    double sec = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%lf", &y, &mo, &d, &h, &mi, &sec) < 6) return 0;
    return (double)(days_of(y, mo, d) * 86400 + h * 3600 + mi * 60) + sec;
}

void bu_pdt_text(double secs, char *out, size_t n)
{
    long long whole = (long long)secs, days = whole / 86400;
    int rest = (int)(whole % 86400);
    long long z = days + 719468, era = z / 146097;
    int doe = (int)(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int m = mp < 10 ? mp + 3 : mp - 9;
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", (int)(yoe + era * 400) + (m <= 2), m,
             doy - (153 * mp + 2) / 5 + 1, rest / 3600, rest / 60 % 60, rest % 60,
             (int)((secs - (double)whole) * 1000));
}

/* ---- timestamps ---- */

void bu_ts_reset(BuTs *t, int64_t skip)
{
    memset(t, 0, sizeof *t);
    t->skip = skip;
    t->first = t->offset = t->cut = BU_NONE;
}

BuTsWhat bu_ts_packet(BuTs *t, int video, int key, int64_t *dts, int64_t *pts, double *start, double *secs)
{
    if (t->offset == BU_NONE) {
        if (t->skip >= 0 && video && t->first == BU_NONE) t->first = *dts;
        if (!video || !key) return BU_DROP;
        if (t->skip >= 0 && *dts - t->first < t->skip) return BU_DROP;
        t->offset = *dts;
        t->key_pts = *pts;
    }
    if (!video && *pts < t->key_pts) return BU_DROP;    /* audio before the picture */
    int64_t d = *dts - t->offset, p = *pts - t->offset;
    int64_t *last = &t->last[video ? 0 : 1];
    if (d <= *last && *last) d = *last + 1;             /* the muxer refuses going back */
    if (p < d) p = d;
    *last = d;
    *dts = d;
    *pts = p;
    if (!video || !key) return BU_KEEP;
    if (t->cut == BU_NONE) {
        t->cut = p;
        return BU_KEEP;
    }
    if (p - t->cut < 90000) return BU_KEEP;
    *start = (double)t->cut / 90000.0;
    *secs = (double)(p - t->cut) / 90000.0;
    t->cut = p;
    return BU_CUT;
}

int bu_ts_end(const BuTs *t, double *start, double *secs)
{
    if (t->cut == BU_NONE || t->last[0] <= t->cut) return 0;
    *start = (double)t->cut / 90000.0;
    *secs = (double)(t->last[0] - t->cut) / 90000.0;
    return 1;
}

/* ---- the token in a master URL ---- */

long bu_token_until(const char *url, long long wall_s, long now, long margin_s, long max_ms)
{
    const char *e = strstr(url, "%22expires%22%3A");
    long long exp = e ? strtoll(e + 16, NULL, 10) : 0;
    if (exp <= 0) return now + max_ms;
    long long left = exp - wall_s - margin_s;
    if (left < 90) left = 90;
    return left * 1000 < (long long)max_ms * 50 ? now + (long)(left * 1000) : now + max_ms * 50;
}
