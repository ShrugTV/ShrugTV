/*
 * JSON writer (jw.h). Compact mode is byte-compatible with Gson 2.15 JsonObject.toString() (the companion's answers,
 * companion.md 1.1 and 9), pretty mode (2) with the browser's JSON.stringify(x, null, 2) (the settings export,
 * data.md 2.1). Fixtures: tests/fixtures/P06/gson_cases.h and js_cases.h, generated from Gson 2.15.0 and node.
 *
 * Differences between the two modes, all measured from the fixtures:
 *   - strings: Gson escapes U+2028/U+2029 as  / , JSON.stringify writes them raw;
 *   - jw_num: Gson writes Double.toString ("1.0", "1.0E7", "9.9E-4", "NaN"), JSON.stringify writes the JS number form
 *     ("1", "10000000", "0.00099", "1e+21") and null for NaN/Infinity.
 * Invalid UTF-8 in a string is written as U+FFFD, as Java's UTF-8 decoder would have read it.
 */
#include "jw.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LVL_EMPTY 0x01   /* no member written yet at this depth */
#define LVL_KEY   0x40   /* a key was just written, the value follows without a comma */
#define LVL_ARR   0x80   /* this level is an array */

static void add(JsonW *w, const char *s, size_t n)
{
    if (w->oom) return;
    if (w->len + n + 1 > w->cap) {
        size_t cap = w->cap ? w->cap : 256;
        while (w->len + n + 1 > cap) cap *= 2;
        char *b = realloc(w->buf, cap);
        if (!b) { w->oom = 1; return; }
        w->buf = b;
        w->cap = cap;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = 0;
}

static void adds(JsonW *w, const char *s) { add(w, s, strlen(s)); }

static unsigned char *lvl(JsonW *w)
{
    int d = w->depth < (int)sizeof w->first ? w->depth : (int)sizeof w->first - 1;
    return &w->first[d];
}

static void newline(JsonW *w)
{
    static const char spaces[] = "                                ";
    if (!w->pretty) return;
    adds(w, "\n");
    int n = w->depth * w->pretty;
    while (n > 0) {
        int k = n < 32 ? n : 32;
        add(w, spaces, (size_t)k);
        n -= k;
    }
}

/* Before a value or a key: comma and line break unless a key was just written */
static void before_value(JsonW *w)
{
    if (w->depth <= 0) return;
    unsigned char *f = lvl(w);
    if (*f & LVL_KEY) { *f &= (unsigned char)~LVL_KEY; return; }
    if (!(*f & LVL_EMPTY)) adds(w, ",");
    *f &= (unsigned char)~LVL_EMPTY;
    newline(w);
}

void jw_init(JsonW *w, int pretty)
{
    memset(w, 0, sizeof *w);
    w->pretty = pretty < 0 ? 0 : pretty;
}

static void open_(JsonW *w, const char *c, int arr)
{
    before_value(w);
    adds(w, c);
    w->depth++;
    *lvl(w) = (unsigned char)(LVL_EMPTY | (arr ? LVL_ARR : 0));
}

void jw_obj(JsonW *w) { open_(w, "{", 0); }
void jw_arr(JsonW *w) { open_(w, "[", 1); }

void jw_end(JsonW *w)
{
    if (w->depth <= 0) return;
    unsigned char f = *lvl(w);
    w->depth--;
    if (!(f & LVL_EMPTY)) newline(w);
    adds(w, f & LVL_ARR ? "]" : "}");
}

/* Length of a valid UTF-8 sequence at s (at most n bytes), 0 if invalid (overlong, surrogate, > U+10FFFF, cut) */
static int utf8_seq(const unsigned char *s, size_t n)
{
    unsigned c = s[0];
    int len;
    unsigned cp;
    if (c < 0xC2) return 0;
    else if (c < 0xE0) { len = 2; cp = c & 0x1F; }
    else if (c < 0xF0) { len = 3; cp = c & 0x0F; }
    else if (c < 0xF5) { len = 4; cp = c & 0x07; }
    else return 0;
    if ((size_t)len > n) return 0;
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = cp << 6 | (s[i] & 0x3F);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF))
        return 0;
    return len;
}

static void str(JsonW *w, const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    adds(w, "\"");
    size_t run = 0;   /* bytes copied as they are, flushed in one piece */
    for (size_t i = 0; i < n;) {
        unsigned char c = p[i];
        const char *esc = NULL;
        char e[8];
        int adv = 1;
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\n') esc = "\\n";
        else if (c == '\t') esc = "\\t";
        else if (c == '\b') esc = "\\b";
        else if (c == '\f') esc = "\\f";
        else if (c == '\r') esc = "\\r";
        else if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); esc = e; }
        else if (c >= 0x80) {
            adv = utf8_seq(p + i, n - i);
            if (!adv) { esc = "\xEF\xBF\xBD"; adv = 1; }
            else if (!w->pretty && adv == 3 && c == 0xE2 && p[i + 1] == 0x80 && (p[i + 2] == 0xA8 || p[i + 2] == 0xA9))
                esc = p[i + 2] == 0xA8 ? "\\u2028" : "\\u2029";
        }
        if (esc) {
            add(w, s + i - run, run);
            run = 0;
            adds(w, esc);
        } else {
            run += (size_t)adv;
        }
        i += (size_t)adv;
    }
    add(w, s + n - run, run);
    adds(w, "\"");
}

void jw_key(JsonW *w, const char *k)
{
    before_value(w);
    str(w, k ? k : "null", k ? strlen(k) : 4);
    adds(w, w->pretty ? ": " : ":");
    if (w->depth > 0) *lvl(w) |= LVL_KEY;
}

void jw_str(JsonW *w, const char *utf8)
{
    if (!utf8) { jw_null(w); return; }
    jw_str_n(w, utf8, strlen(utf8));
}

void jw_str_n(JsonW *w, const char *utf8, size_t n)
{
    if (!utf8) { jw_null(w); return; }
    before_value(w);
    str(w, utf8, n);
}

void jw_bool(JsonW *w, int b) { before_value(w); adds(w, b ? "true" : "false"); }
void jw_null(JsonW *w) { before_value(w); adds(w, "null"); }
void jw_raw(JsonW *w, const char *json) { before_value(w); adds(w, json ? json : "null"); }

void jw_int(JsonW *w, long long v)
{
    char b[32];
    snprintf(b, sizeof b, "%lld", v);
    before_value(w);
    adds(w, b);
}

/*
 * Shortest decimal digits that read back as v (|v| > 0, finite): digits without a point into dig, returns their
 * count, *exp10 = exponent of the first digit (v = d.ddd x 10^exp10). min_digits 2 gives Java's Double.toString
 * choice (JDK 19+ and Gson's output: at least two digits, of those the closest), 1 the JS Number::toString choice.
 */
static int shortest(double v, int min_digits, char dig[20], int *exp10)
{
    char buf[40];
    for (int p = min_digits; p <= 17; p++) {
        snprintf(buf, sizeof buf, "%.*e", p - 1, v);
        if (strtod(buf, NULL) == v || p == 17) break;
    }
    /* buf: [-]d[.ddd]e[+-]xx */
    const char *s = buf + (buf[0] == '-');
    int n = 0;
    for (; *s && *s != 'e'; s++)
        if (*s >= '0' && *s <= '9') dig[n++] = *s;
    *exp10 = atoi(s + 1);
    while (n > 1 && dig[n - 1] == '0') n--;   /* trailing zeros carry no information */
    dig[n] = 0;
    return n;
}

static void num_java(double v, char *out, size_t cap)
{
    if (isnan(v)) { snprintf(out, cap, "NaN"); return; }
    if (isinf(v)) { snprintf(out, cap, v > 0 ? "Infinity" : "-Infinity"); return; }
    if (v == 0) { snprintf(out, cap, signbit(v) ? "-0.0" : "0.0"); return; }
    char dig[20];
    int e, n = shortest(v, 2, dig, &e);
    size_t o = 0;
    char b[64];
    if (v < 0) b[o++] = '-';
    double a = fabs(v);
    if (a >= 1e-3 && a < 1e7) {
        if (e >= 0) {
            for (int i = 0; i <= e; i++) b[o++] = i < n ? dig[i] : '0';
            b[o++] = '.';
            if (e + 1 >= n) b[o++] = '0';
            for (int i = e + 1; i < n; i++) b[o++] = dig[i];
        } else {
            b[o++] = '0';
            b[o++] = '.';
            for (int i = 0; i < -e - 1; i++) b[o++] = '0';
            for (int i = 0; i < n; i++) b[o++] = dig[i];
        }
        b[o] = 0;
    } else {
        b[o++] = dig[0];
        b[o++] = '.';
        if (n == 1) b[o++] = '0';
        for (int i = 1; i < n; i++) b[o++] = dig[i];
        snprintf(b + o, sizeof b - o, "E%d", e);
    }
    snprintf(out, cap, "%s", b);
}

static void num_js(double v, char *out, size_t cap)
{
    if (isnan(v) || isinf(v)) { snprintf(out, cap, "null"); return; }
    if (v == 0) { snprintf(out, cap, "0"); return; }
    char dig[20];
    int e, k = shortest(v, 1, dig, &e);
    int n = e + 1;   /* ECMA-262 Number::toString: v = 0.d1..dk x 10^n */
    size_t o = 0;
    char b[64];
    if (v < 0) b[o++] = '-';
    if (k <= n && n <= 21) {
        for (int i = 0; i < n; i++) b[o++] = i < k ? dig[i] : '0';
        b[o] = 0;
    } else if (0 < n && n <= 21) {
        for (int i = 0; i < k; i++) {
            if (i == n) b[o++] = '.';
            b[o++] = dig[i];
        }
        b[o] = 0;
    } else if (-6 < n && n <= 0) {
        b[o++] = '0';
        b[o++] = '.';
        for (int i = 0; i < -n; i++) b[o++] = '0';
        for (int i = 0; i < k; i++) b[o++] = dig[i];
        b[o] = 0;
    } else {
        b[o++] = dig[0];
        if (k > 1) {
            b[o++] = '.';
            for (int i = 1; i < k; i++) b[o++] = dig[i];
        }
        snprintf(b + o, sizeof b - o, "e%c%d", n - 1 < 0 ? '-' : '+', abs(n - 1));
    }
    snprintf(out, cap, "%s", b);
}

void jw_num(JsonW *w, double v)
{
    char b[64];
    if (w->pretty) num_js(v, b, sizeof b);
    else num_java(v, b, sizeof b);
    before_value(w);
    adds(w, b);
}

void jw_kstr(JsonW *w, const char *k, const char *v) { jw_key(w, k); jw_str(w, v); }
void jw_kint(JsonW *w, const char *k, long long v) { jw_key(w, k); jw_int(w, v); }
void jw_kbool(JsonW *w, const char *k, int v) { jw_key(w, k); jw_bool(w, v); }
void jw_knull(JsonW *w, const char *k) { jw_key(w, k); jw_null(w); }

const char *jw_cstr(const JsonW *w) { return w->buf && !w->oom ? w->buf : ""; }

char *jw_take(JsonW *w, size_t *len)
{
    char *b = NULL;
    size_t l = 0;
    if (w->oom) {
        free(w->buf);
    } else {
        b = w->buf ? w->buf : calloc(1, 1);   /* nothing written yet: "", so the caller can always free() */
        l = w->buf ? w->len : 0;
    }
    if (len) *len = l;
    memset(w, 0, sizeof *w);
    return b;
}

void jw_free(JsonW *w)
{
    free(w->buf);
    memset(w, 0, sizeof *w);
}
