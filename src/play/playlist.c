/*
 * HLS playlist text helpers of the media engine (playlist.h): the two rewrites Android's Twitch playlist parser makes
 * (TwitchHlsPlaylistParser.java: rewriteUnmutedSegments, :401-415, and the prefetch segments, :1462-1471), the end
 * and length of a media playlist, the progressive-file test of ClipAwareMediaSourceFactory.isFile (uncovered-9) and
 * the rewrite of a recording's playlist for the bridge's VOD mode. Pure C: no SDL, no network.
 */
#include "playlist.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t pl_unmute(char *text, size_t len)
{
    static const char from[] = "unmuted.ts", to[] = "muted.ts";
    size_t r = 0, w = 0;
    while (r < len) {
        if (len - r >= sizeof from - 1 && !memcmp(text + r, from, sizeof from - 1)) {
            memcpy(text + w, to, sizeof to - 1);
            r += sizeof from - 1;
            w += sizeof to - 1;
        } else {
            text[w++] = text[r++];
        }
    }
    if (w < len) text[w] = 0;
    return w;
}

#define PREFETCH_TAG "#EXT-X-TWITCH-PREFETCH:"

int pl_prefetch_count(const char *text)
{
    int n = 0;
    for (const char *p = text; p && *p; ) {
        if (!strncmp(p, PREFETCH_TAG, sizeof PREFETCH_TAG - 1)) n++;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return n;
}

size_t pl_prefetch_to_segments(char *text, size_t len, size_t cap, int *converted)
{
    /* "#EXT-X-TWITCH-PREFETCH:" (23) -> "#EXTINF:2.000,\n" (15): every line shrinks by 8, so in place works */
    static const char seg[] = "#EXTINF:" PL_PREFETCH_SECONDS ",\n";
    const size_t tl = sizeof PREFETCH_TAG - 1, sl = sizeof seg - 1;
    int n = 0;
    size_t r = 0, w = 0;
    int line_start = 1;
    while (r < len) {
        if (line_start && len - r >= tl && !memcmp(text + r, PREFETCH_TAG, tl)) {
            memcpy(text + w, seg, sl);
            w += sl;
            r += tl;
            n++;
            line_start = 0;
            continue;
        }
        line_start = text[r] == '\n';
        text[w++] = text[r++];
    }
    if (w < cap) text[w] = 0;
    if (converted) *converted = n;
    return w;
}

int pl_has_endlist(const char *text)
{
    for (const char *p = text; p && (p = strstr(p, "#EXT-X-ENDLIST")); p++)
        if (p == text || p[-1] == '\n' || p[-1] == '\r') return 1;
    return 0;
}

long pl_duration_ms(const char *text)
{
    double total = 0;
    int any = 0;
    for (const char *p = text; p && (p = strstr(p, "#EXTINF:")); p += 8) {
        total += atof(p + 8);
        any = 1;
    }
    return any ? (long)(total * 1000.0 + 0.5) : -1;
}

int pl_is_file_url(const char *url)
{
    if (!url) return 0;
    size_t n = strcspn(url, "?#");
    if (n < 4) return 0;
    const char *e = url + n - 4;
    return e[0] == '.' && tolower((unsigned char)e[1]) == 'm' && tolower((unsigned char)e[2]) == 'p' && e[3] == '4';
}

int pl_resolve(const char *base, const char *ref, char *out, size_t n)
{
    if (!ref || !out || !n) return -1;
    const char *colon = strchr(ref, ':'), *slash = strchr(ref, '/');
    if (colon && (!slash || colon < slash)) {                     /* "https://..." */
        if (strlen(ref) >= n) return -1;
        snprintf(out, n, "%s", ref);
        return 0;
    }
    const char *scheme_end = base ? strstr(base, "://") : NULL;
    if (!scheme_end) return -1;
    const char *host = scheme_end + 3;
    size_t path_at = strcspn(host, "/?#") + (size_t)(host - base);
    int k;
    if (ref[0] == '/' && ref[1] == '/') {                         /* "//host/path" */
        k = snprintf(out, n, "%.*s:%s", (int)(scheme_end - base), base, ref);
    } else if (ref[0] == '/') {                                   /* "/path" */
        k = snprintf(out, n, "%.*s%s", (int)path_at, base, ref);
    } else {                                                      /* "seg.ts": next to the playlist */
        size_t q = strcspn(base, "?#");
        size_t dir = q;
        while (dir > path_at && base[dir - 1] != '/') dir--;
        if (dir <= path_at) k = snprintf(out, n, "%.*s/%s", (int)path_at, base, ref);
        else k = snprintf(out, n, "%.*s%s", (int)dir, base, ref);
    }
    return k < 0 || (size_t)k >= n ? -1 : 0;
}

/* Appends to a growing buffer; 0 on OOM */
static int put(char **buf, size_t *len, size_t *cap, const char *s, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t c = *cap ? *cap : 4096;
        while (c < *len + n + 1) c *= 2;
        char *g = realloc(*buf, c);
        if (!g) return 0;
        *buf = g;
        *cap = c;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
    return 1;
}

char *pl_vod_serveable(const char *playlist, const char *base)
{
    char *out = NULL;
    size_t len = 0, cap = 0;
    static const char map[] = "#EXT-X-MAP:URI=\"";
    char abs[4096];
    for (const char *p = playlist; p && *p; ) {
        size_t ll = strcspn(p, "\r\n");
        char line[4096];
        size_t cl = ll < sizeof line - 1 ? ll : sizeof line - 1;
        memcpy(line, p, cl);
        line[cl] = 0;
        size_t nl = pl_unmute(line, cl);
        line[nl] = 0;
        int ok = 1;
        if (!strncmp(line, map, sizeof map - 1)) {
            char *uri = line + sizeof map - 1, *q = strchr(uri, '"');
            if (q) {
                *q = 0;
                if (pl_resolve(base, uri, abs, sizeof abs) == 0) {
                    ok = put(&out, &len, &cap, map, sizeof map - 1) && put(&out, &len, &cap, abs, strlen(abs)) &&
                         put(&out, &len, &cap, "\"", 1) && put(&out, &len, &cap, q + 1, strlen(q + 1));
                } else {
                    *q = '"';
                    ok = put(&out, &len, &cap, line, strlen(line));
                }
            } else {
                ok = put(&out, &len, &cap, line, strlen(line));
            }
        } else if (line[0] && line[0] != '#' && pl_resolve(base, line, abs, sizeof abs) == 0) {
            ok = put(&out, &len, &cap, abs, strlen(abs));
        } else {
            ok = put(&out, &len, &cap, line, strlen(line));
        }
        if (!ok || !put(&out, &len, &cap, "\n", 1)) { free(out); return NULL; }
        p += ll;
        while (*p == '\r' || *p == '\n') p++;
    }
    if (!out) put(&out, &len, &cap, "", 0);
    return out;
}

int pl_vod_segments(const char *playlist, const char *base, PlSeg **out)
{
    *out = NULL;
    int n = 0, cap = 0;
    PlSeg *v = NULL;
    double t = 0, dur = 0;
    char abs[4096];
    for (const char *p = playlist; p && *p; ) {
        size_t ll = strcspn(p, "\r\n");
        char line[4096];
        size_t cl = ll < sizeof line - 1 ? ll : sizeof line - 1;
        memcpy(line, p, cl);
        line[cl] = 0;
        line[pl_unmute(line, cl)] = 0;
        if (!strncmp(line, "#EXTINF:", 8)) {
            dur = atof(line + 8);
        } else if (line[0] && line[0] != '#' && pl_resolve(base, line, abs, sizeof abs) == 0) {
            if (n == cap) {
                int nc = cap ? cap * 2 : 256;
                PlSeg *g = realloc(v, (size_t)nc * sizeof *g);
                if (!g) { pl_segs_free(v, n); return -1; }
                v = g;
                cap = nc;
            }
            v[n].url = strdup(abs);
            if (!v[n].url) { pl_segs_free(v, n); return -1; }
            v[n].start = t;
            v[n].dur = dur > 0 ? dur : 0;
            const char *name = strrchr(line, '/');
            v[n].muted = strstr(name ? name : line, "muted.") != NULL;
            t += v[n].dur;
            n++;
            dur = 0;
        }
        p += ll;
        while (*p == '\r' || *p == '\n') p++;
    }
    *out = v;
    return n;
}

void pl_segs_free(PlSeg *segs, int n)
{
    for (int i = 0; i < n; i++) free(segs[i].url);
    free(segs);
}

int pl_seg_at(const PlSeg *segs, int n, double t, double *skip)
{
    if (n <= 0) { *skip = 0; return -1; }
    if (t < 0) t = 0;
    int lo = 0, hi = n - 1;
    while (lo < hi) {               /* the last segment that starts at or before t */
        int mid = (lo + hi + 1) / 2;
        if (segs[mid].start <= t) lo = mid; else hi = mid - 1;
    }
    double k = t - segs[lo].start;
    if (k > segs[lo].dur) k = segs[lo].dur;
    *skip = k < 0 ? 0 : k;
    return lo;
}

int pl_muted_ranges(const PlSeg *segs, int n, PlRange *out, int max)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (!segs[i].muted) continue;
        long a = (long)(segs[i].start * 1000.0 + 0.5), b = (long)((segs[i].start + segs[i].dur) * 1000.0 + 0.5);
        if (k && a - out[k - 1].to_ms < 1000) { out[k - 1].to_ms = b; continue; }
        if (k == max) break;
        out[k++] = (PlRange){ a, b };
    }
    return k;
}
