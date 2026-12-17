/* The pure rules of the tour and the "What's new" card (P29): version compare, the start
 * decision from the marker file and the first sentence of a changelog bullet. No SDL, no app state: tests/test_tour_rules.c
 * runs them alone. */
#include "tour_int.h"

#include "sj.h"

#include <stdio.h>
#include <string.h>

static const char *part(const char *p, long *v)
{
    *v = 0;
    while (*p && (*p < '0' || *p > '9') && *p != '.') p++;        /* "v3.1" and the like */
    while (*p >= '0' && *p <= '9') { if (*v < 1000000) *v = *v * 10 + (*p - '0'); p++; }
    while (*p && *p != '.') p++;                                  /* "0-r2": the suffix ends the number */
    if (*p == '.') p++;
    return p;
}

int tour_vercmp(const char *a, const char *b)
{
    const char *p = a ? a : "", *q = b ? b : "";
    for (int i = 0; i < 4; i++) {
        long x, y;
        p = part(p, &x);
        q = part(q, &y);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

int tour_minor_newer(const char *cur, const char *seen)
{
    long a[2], b[2];
    const char *p = cur ? cur : "", *q = seen ? seen : "";
    for (int i = 0; i < 2; i++) { p = part(p, &a[i]); q = part(q, &b[i]); }
    return a[0] > b[0] || (a[0] == b[0] && a[1] > b[1]);
}

TourDecision tour_decide(const char *marker_json, const char *cur, char *seen, char *tour_ver, size_t n)
{
    if (!n) return TD_NOTHING;
    seen[0] = tour_ver[0] = 0;
    if (!marker_json) return TD_TOUR;
    Sj *j = sj_parse(marker_json);
    if (!j) return TD_TOUR;                                       /* a broken file counts as none */
    snprintf(seen, n, "%s", sj_str(j, "seen"));
    snprintf(tour_ver, n, "%s", sj_str(j, "tour"));
    sj_free(j);
    if (!tour_ver[0]) return TD_TOUR;
    if (!seen[0]) return TD_QUIET;
    if (tour_minor_newer(cur, seen)) return TD_NEWS;
    return tour_vercmp(cur, seen) == 0 && strcmp(cur ? cur : "", seen) == 0 ? TD_NOTHING : TD_QUIET;
}

static void clean(const char *v, char *out, size_t n)
{
    size_t o = 0;
    for (const char *p = v ? v : ""; *p && o + 1 < n && o < 31; p++)
        if ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '.' || *p == '-')
            out[o++] = *p;
    out[o] = 0;
}

void tour_marker(const char *tour_ver, const char *seen_ver, char *out, size_t n)
{
    char t[32], s[32];
    clean(tour_ver, t, sizeof t);
    clean(seen_ver, s, sizeof s);
    snprintf(out, n, "{\"tour\":\"%s\",\"seen\":\"%s\"}", t, s);
}

static int count(const char *s, size_t len, const char *mark)
{
    int c = 0;
    size_t ml = strlen(mark);
    for (size_t i = 0; i + ml <= len;) {
        if (!strncmp(s + i, mark, ml)) { c++; i += ml; }
        else i++;
    }
    return c;
}

void tour_first_sentence(const char *in, char *out, size_t n)
{
    if (!n) return;
    const char *s = in ? in : "";
    size_t len = strlen(s), cut = len;
    int paren = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '(') paren++;
        else if (s[i] == ')' && paren) paren--;
        else if (!paren && (s[i] == '.' || s[i] == '!' || s[i] == '?') && (s[i + 1] == ' ' || !s[i + 1])) {
            /* "e.g. x" or "3.1. x" are no end: a sentence ends after a word of two or more letters or a closing mark */
            if (s[i] == '.' && i >= 2 && s[i - 2] == '.') continue;
            cut = i + 1;
            break;
        }
    }
    size_t o = cut < n - 1 ? cut : n - 1;
    memcpy(out, s, o);
    out[o] = 0;
    /* an odd number of ** or ` means the cut (or the buffer) split a pair: close it */
    if (count(out, o, "**") % 2 && o + 2 < n) { memcpy(out + o, "**", 3); o += 2; }
    int ticks = 0;
    for (size_t i = 0; i < o; i++) ticks += out[i] == '`';
    if (ticks % 2 && o + 1 < n) { out[o] = '`'; out[o + 1] = 0; }
}
