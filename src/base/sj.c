/*
 * A small JSON reader (sj.h), same code on the TV and the PC. Gson semantics where they differ from a plain reader:
 * the LAST member of a duplicate key wins (data-17), a number keeps its source text (exact 64-bit ids), a lone
 * surrogate escape reads as U+FFFD (what Java's UTF-8 encoder writes for it).
 */
#include "sj.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p;
    int depth;
} P;

static Sj *value(P *p);

static void ws(P *p)
{
    while (*p->p == ' ' || *p->p == '\t' || *p->p == '\n' || *p->p == '\r') p->p++;
}

static Sj *node(int type)
{
    Sj *v = calloc(1, sizeof *v);
    if (v) v->type = type;
    return v;
}

static void utf8(char **o, unsigned cp)
{
    char *s = *o;
    if (cp < 0x80) *s++ = (char)cp;
    else if (cp < 0x800) { *s++ = (char)(0xC0 | cp >> 6); *s++ = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { *s++ = (char)(0xE0 | cp >> 12); *s++ = (char)(0x80 | ((cp >> 6) & 63)); *s++ = (char)(0x80 | (cp & 63)); }
    else { *s++ = (char)(0xF0 | cp >> 18); *s++ = (char)(0x80 | ((cp >> 12) & 63)); *s++ = (char)(0x80 | ((cp >> 6) & 63)); *s++ = (char)(0x80 | (cp & 63)); }
    *o = s;
}

static int hex4(const char *s, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

/* Reads a string at p->p (on the opening quote); the result never grows past the source length. */
static char *string(P *p)
{
    const char *s = ++p->p;
    size_t cap = 0;
    while (s[cap] && s[cap] != '"') cap += (s[cap] == '\\' && s[cap + 1]) ? 2 : 1;
    char *out = malloc(cap + 1), *o = out;
    if (!out) return NULL;
    while (*p->p && *p->p != '"') {
        char c = *p->p++;
        if (c != '\\') { *o++ = c; continue; }
        c = *p->p++;
        switch (c) {
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': *o++ = '\r'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'u': {
            unsigned cp, lo;
            if (hex4(p->p, &cp)) goto bad;
            p->p += 4;
            if (cp >= 0xD800 && cp < 0xDC00) {
                if (p->p[0] == '\\' && p->p[1] == 'u' && !hex4(p->p + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    p->p += 6;
                } else {
                    cp = 0xFFFD;   /* high surrogate without its low half */
                }
            } else if (cp >= 0xDC00 && cp < 0xE000) {
                cp = 0xFFFD;       /* low surrogate alone */
            }
            utf8(&o, cp);          /* \uXXXX is 6 source bytes, its UTF-8 at most 3 (a pair: 12 -> 4) */
            break;
        }
        case 0: goto bad;
        default: *o++ = c; /* \" \\ \/ */
        }
    }
    if (*p->p != '"') goto bad;
    p->p++;
    *o = 0;
    return out;
bad:
    free(out);
    return NULL;
}

static Sj *container(P *p, int type)
{
    char close = type == SJ_OBJ ? '}' : ']';
    if (++p->depth > 64) return NULL;
    Sj *v = node(type), **tail = &v->child;
    if (!v) return NULL;
    p->p++;
    ws(p);
    if (*p->p == close) { p->p++; p->depth--; return v; }
    for (;;) {
        char *key = NULL;
        ws(p);
        if (type == SJ_OBJ) {
            if (*p->p != '"' || !(key = string(p))) goto bad;
            ws(p);
            if (*p->p++ != ':') { free(key); goto bad; }
        }
        Sj *item = value(p);
        if (!item) { free(key); goto bad; }
        item->key = key;
        *tail = item;
        tail = &item->next;
        ws(p);
        if (*p->p == ',') { p->p++; continue; }
        if (*p->p == close) { p->p++; p->depth--; return v; }
        goto bad;
    }
bad:
    sj_free(v);
    return NULL;
}

/* A JSON number: -?digits[.digits][(e|E)[+-]digits]; leading zeros are accepted like Gson's lenient reader */
static Sj *number(P *p)
{
    const char *s = p->p, *q = s;
    if (*q == '-') q++;
    if (*q < '0' || *q > '9') return NULL;
    while (*q >= '0' && *q <= '9') q++;
    if (*q == '.') {
        q++;
        if (*q < '0' || *q > '9') return NULL;
        while (*q >= '0' && *q <= '9') q++;
    }
    if (*q == 'e' || *q == 'E') {
        q++;
        if (*q == '+' || *q == '-') q++;
        if (*q < '0' || *q > '9') return NULL;
        while (*q >= '0' && *q <= '9') q++;
    }
    Sj *v = node(SJ_NUM);
    if (!v) return NULL;
    v->str = malloc((size_t)(q - s) + 1);
    if (!v->str) { free(v); return NULL; }
    memcpy(v->str, s, (size_t)(q - s));
    v->str[q - s] = 0;
    v->num = strtod(v->str, NULL);
    p->p = q;
    return v;
}

static Sj *value(P *p)
{
    ws(p);
    char c = *p->p;
    if (c == '{') return container(p, SJ_OBJ);
    if (c == '[') return container(p, SJ_ARR);
    if (c == '"') {
        char *s = string(p);
        if (!s) return NULL;
        Sj *v = node(SJ_STR);
        if (!v) { free(s); return NULL; }
        v->str = s;
        return v;
    }
    if (!strncmp(p->p, "true", 4)) { p->p += 4; Sj *v = node(SJ_BOOL); if (v) v->num = 1; return v; }
    if (!strncmp(p->p, "false", 5)) { p->p += 5; return node(SJ_BOOL); }
    if (!strncmp(p->p, "null", 4)) { p->p += 4; return node(SJ_NULL); }
    if (c == '-' || (c >= '0' && c <= '9')) return number(p);
    return NULL;
}

Sj *sj_parse(const char *text)
{
    if (!text) return NULL;
    P p = { text, 0 };
    Sj *v = value(&p);
    if (!v) return NULL;
    ws(&p);
    if (*p.p) { sj_free(v); return NULL; }
    return v;
}

Sj *sj_parse_n(const char *text, size_t n)
{
    if (!text) return NULL;
    if (memchr(text, 0, n)) return NULL;   /* a NUL inside the text is not JSON */
    char *copy = malloc(n + 1);
    if (!copy) return NULL;
    memcpy(copy, text, n);
    copy[n] = 0;
    Sj *v = sj_parse(copy);
    free(copy);
    return v;
}

void sj_free(Sj *v)
{
    while (v) {
        Sj *next = v->next;
        sj_free(v->child);
        free(v->key);
        free(v->str);
        free(v);
        v = next;
    }
}

Sj *sj_get(const Sj *obj, const char *key)
{
    if (!obj || obj->type != SJ_OBJ || !key) return NULL;
    Sj *last = NULL;
    for (Sj *c = obj->child; c; c = c->next) if (c->key && !strcmp(c->key, key)) last = c;
    return last;
}

Sj *sj_at(const Sj *arr, int i)
{
    if (!arr || arr->type != SJ_ARR || i < 0) return NULL;
    Sj *c = arr->child;
    while (c && i-- > 0) c = c->next;
    return c;
}

int sj_len(const Sj *arr)
{
    int n = 0;
    if (arr && arr->type == SJ_ARR) for (Sj *c = arr->child; c; c = c->next) n++;
    return n;
}

const char *sj_str(const Sj *obj, const char *key)
{
    Sj *v = sj_get(obj, key);
    return v && v->type == SJ_STR ? v->str : "";
}

/* Whole text is an optional sign and decimal digits that fit a long long (Java's Long.parseLong) */
static int parse_ll(const char *s, long long *out)
{
    if (!s || !*s) return 0;
    const char *d = s + (*s == '-' || *s == '+');
    if (!*d) return 0;
    for (const char *q = d; *q; q++) if (*q < '0' || *q > '9') return 0;
    errno = 0;
    char *end;
    long long v = strtoll(s, &end, 10);
    if (errno == ERANGE || *end) return 0;
    *out = v;
    return 1;
}

/* A number node as a long long: exact for integral source text, else truncated toward zero like Number.longValue() */
static long long num_ll(const Sj *v)
{
    long long r;
    if (v->str && parse_ll(v->str, &r)) return r;
    double d = v->num;
    if (d != d) return 0;
    if (d >= 9223372036854775807.0) return 9223372036854775807LL;
    if (d <= -9223372036854775808.0) return (-9223372036854775807LL - 1);
    return (long long)d;
}

long long sj_num(const Sj *obj, const char *key)
{
    Sj *v = sj_get(obj, key);
    if (!v) return 0;
    if (v->type == SJ_NUM) return num_ll(v);
    return v->type == SJ_BOOL ? (long long)v->num : 0;
}

int sj_has(const Sj *obj, const char *key) { return sj_get(obj, key) != NULL; }

int sj_is_null(const Sj *obj, const char *key)
{
    Sj *v = sj_get(obj, key);
    return v && v->type == SJ_NULL;
}

int sj_bool(const Sj *obj, const char *key, int def)
{
    Sj *v = sj_get(obj, key);
    return v && v->type == SJ_BOOL ? v->num != 0 : def;
}

long long sj_ll(const Sj *obj, const char *key, long long def)
{
    Sj *v = sj_get(obj, key);
    long long r;
    if (!v) return def;
    if (v->type == SJ_NUM) return num_ll(v);
    if (v->type == SJ_STR && parse_ll(v->str, &r)) return r;
    return def;
}

double sj_dbl(const Sj *obj, const char *key, double def)
{
    Sj *v = sj_get(obj, key);
    if (!v) return def;
    if (v->type == SJ_NUM) return v->num;
    if (v->type == SJ_STR && v->str[0]) {
        char *end;
        double d = strtod(v->str, &end);
        if (!*end) return d;
    }
    return def;
}

const char *sj_str_or_null(const Sj *obj, const char *key)
{
    Sj *v = sj_get(obj, key);
    return v && v->type == SJ_STR ? v->str : NULL;
}

void sj_escape(const char *s, char *out, size_t n)
{
    size_t o = 0;
    if (!n) return;
    for (; s && *s && o + 7 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)snprintf(out + o, n - o, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    out[o] = 0;
}
