/* The companion's settings API (P14): GET/POST /api/settings and POST /api/settings/action, ported 1:1 from
 * CompanionServer.settings and SettingsApi.kt (companion.md 4.2-4.4, data.md 2, login_misc.md 9).
 *
 * - The tree walks settings_model.c's nodes with advanced = on (SettingsApi.visiblePages), the developer page only in
 *   developer mode, the "Rows" groups in home order, texts per ?lang= (12 languages, else the app language), raw stored
 *   values (never normalised: a value Android would reject is exported and rejected again on import, data.md 2.1).
 * - Writing follows SettingsApi.apply: at most 400 values, per key skipped (backup) -> tv_only -> unknown/invalid ->
 *   secret mask -> stored; booleans as booleans, everything else as text (pref_chat_reply_chars "78"), one flush
 *   ("commit": the answer means on disk).
 * - Bodies are read like Android: Java's UTF-8 decoding (malformed bytes become U+FFFD) and Gson 2.15's
 *   JsonParser.parseString (lenient while parsing, nothing but whitespace after the value, nesting limit 255, the last
 *   of duplicate keys wins at the place of the first). Decision (c) of 2026-12-01: Android exports always import.
 *   The cases are measured against the Android app (tests/fixtures/P14/gson_cases.txt).
 * - Lengths are UTF-16 units (Kotlin String.length): text 500, design import 20 000 (design_api.c).
 * Threads: the handlers run on the httpd thread; everything that reads the theme or writes prefs runs on the main
 * thread through app_call_sync. */
#include "settings_model.h"
#include "settings_tree_gen.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "tr.h"
#include "theme.h"
#include "app.h"
#include "reg.h"
#include "jw.h"
#include "sj.h"
#include "httpd.h"
#include "toast.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const SetNode gen_set_nodes[];

/* settings_model.c (package-internal) */
int  sm_vis_compute(int advanced, int developer, unsigned char *vis);
int  sm_pending(const char *key);
int  sm_row_place(const char *saved, const char *id);
void sm_row_move_up(const char *saved, const char *id, char *out, size_t n);
int  sm_children_in(int page, const unsigned char *vis, const char *row_order, int *out, int max);
const char *sm_skin_name_in(Lang l, const char *id);
const char *sm_hashed_user_id(char out[16]);

/* this file, also used by design_api.c and the tests */
Sj  *sapi_gson_parse(const char *text, size_t n);
char *sapi_java_utf8(const char *in, size_t n, size_t *out_n);
long sapi_utf16_len(const char *utf8);
int  sapi_gson_str(const Sj *v, const char **out);
int  sapi_is_primitive(const Sj *v);
int  sapi_allowed(void);
int  sapi_same_origin(const char *host, const char *origin);
int  sapi_read_body(const HttpReq *r, int *status, const char **err, Sj **body);
int  sapi_handle(const HttpReq *r, JsonW *out);
int  sapi_tree(const char *lang, JsonW *w);
void sapi_apply(const Sj *values, int backup, JsonW *w);
void sapi_action(const char *lang, const char *key, JsonW *w);
Lang sapi_lang(const char *code);

#define MAX_TEXT 500
#define MAX_VALUES 400
#define MAX_BODY 64000
#define MASK "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"   /* MqttSettings.MASK */
#define MOVE_PREFIX "pref_row_move_"

/* ================================================================ Java/Gson reading */

static unsigned utf8_next(const unsigned char **pp, const unsigned char *e)
{
    const unsigned char *p = *pp;
    unsigned c = *p++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (c >= 0xC0) c &= 0x3F >> extra;
    while (extra-- && p < e) c = (c << 6) | (*p++ & 0x3F);
    *pp = p;
    return c;
}

/* A request body as CompanionServer.readBody gives it to Gson: new String(bytes, UTF_8), every malformed subsequence
 * (Unicode "maximal subpart") becomes U+FFFD; one byte order mark at the very start is dropped (measured: a body
 * starting with EF BB BF parses on Android, a second one or one after a space does not). A U+0000 is kept as C0 80
 * so the text stays a C string (Gson and Kotlin see the character; validation rejects it). */
char *sapi_java_utf8(const char *in, size_t n, size_t *out_n)
{
    const unsigned char *p = (const unsigned char *)in, *e = p + n;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) p += 3;
    char *out = malloc(n * 3 + 1), *o = out;
    if (!out) return NULL;
    while (p < e) {
        unsigned c = *p;
        int need = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (c == 0) { *o++ = (char)0xC0; *o++ = (char)0x80; p++; continue; }
        if (c < 0x80) { *o++ = (char)c; p++; continue; }
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c >= 0xE0 && c <= 0xEF) { need = 2; if (c == 0xE0) lo = 0xA0; if (c == 0xED) hi = 0x9F; }
        else if (c >= 0xF0 && c <= 0xF4) { need = 3; if (c == 0xF0) lo = 0x90; if (c == 0xF4) hi = 0x8F; }
        int got = 1;
        if (need) {
            if (p + 1 < e && p[1] >= lo && p[1] <= hi) {
                got = 2;
                while (got <= need && p + got < e && p[got] >= 0x80 && p[got] <= 0xBF) got++;
            }
        }
        if (need && got == need + 1) { memcpy(o, p, (size_t)got); o += got; }
        else { *o++ = (char)0xEF; *o++ = (char)0xBF; *o++ = (char)0xBD; }
        p += got;
    }
    *o = 0;
    if (out_n) *out_n = (size_t)(o - out);
    return out;
}

/* Kotlin String.length of a UTF-8 text */
long sapi_utf16_len(const char *s)
{
    long n = 0;
    const unsigned char *p = (const unsigned char *)s, *e = p + strlen(s);
    while (p < e) n += utf8_next(&p, e) > 0xFFFF ? 2 : 1;
    return n;
}

typedef struct { const char *p, *e; int depth, err; } Gp;

#define GSON_NESTING 255   /* JsonReader nesting limit: 255 open arrays/objects (measured: 255 ok, 256 fail) */

static int g_literal(int c)          /* JsonReader.isLiteral */
{
    switch (c) {
    case '/': case '\\': case ';': case '#': case '=': case '{': case '}': case '[': case ']': case ':': case ',':
    case ' ': case '\t': case '\f': case '\r': case '\n':
        return 0;
    default:
        return 1;
    }
}

static void g_eol(Gp *g)
{
    while (g->p < g->e) {
        char c = *g->p++;
        if (c == '\n' || c == '\r') break;
    }
}

/* JsonReader.nextNonWhitespace (lenient): the next character, consumed; -1 at the end */
static int g_ws(Gp *g)
{
    while (g->p < g->e) {
        int c = (unsigned char)*g->p++;
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        if (c == '/' && g->p < g->e && *g->p == '*') {
            const char *z = g->p + 1;
            while (z + 1 < g->e && !(z[0] == '*' && z[1] == '/')) z++;
            if (z + 1 >= g->e) { g->err = 1; return -1; }    /* Unterminated comment */
            g->p = z + 2;
            continue;
        }
        if (c == '/' && g->p < g->e && *g->p == '/') { g->p++; g_eol(g); continue; }
        if (c == '#') { g_eol(g); continue; }
        return c;
    }
    return -1;
}

static Sj *g_new(int type)
{
    Sj *v = calloc(1, sizeof *v);
    if (v) v->type = type;
    return v;
}

static int hexv(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void put_cp(char **o, unsigned cp)
{
    unsigned char *q = (unsigned char *)*o;
    if (cp == 0) { *q++ = 0xC0; *q++ = 0x80; }
    else if (cp < 0x80) *q++ = (unsigned char)cp;
    else if (cp < 0x800) { *q++ = (unsigned char)(0xC0 | cp >> 6); *q++ = (unsigned char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        *q++ = (unsigned char)(0xE0 | cp >> 12); *q++ = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        *q++ = (unsigned char)(0x80 | (cp & 0x3F));
    } else {
        *q++ = (unsigned char)(0xF0 | cp >> 18); *q++ = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        *q++ = (unsigned char)(0x80 | ((cp >> 6) & 0x3F)); *q++ = (unsigned char)(0x80 | (cp & 0x3F));
    }
    *o = (char *)q;
}

/* a quoted string after its opening quote q: JsonReader.nextQuotedValue + readEscapeCharacter. Escapes build UTF-16
 * units; a pair becomes one code point, a lone surrogate U+FFFD (a Java string could hold it, a C string cannot). */
static char *g_quoted(Gp *g, char q)
{
    char *out = malloc((size_t)(g->e - g->p) * 3 + 4), *o = out;
    unsigned pending = 0;                /* a high surrogate waiting for its low half */
    if (!out) { g->err = 1; return NULL; }
    for (;;) {
        if (g->p >= g->e) { g->err = 1; free(out); return NULL; }   /* Unterminated string */
        char c = *g->p++;
        unsigned unit;
        if (c == q) break;
        if (c != '\\') {
            if (pending) { put_cp(&o, 0xFFFD); pending = 0; }
            *o++ = c;
            continue;
        }
        if (g->p >= g->e) { g->err = 1; free(out); return NULL; }
        c = *g->p++;
        switch (c) {
        case 'u': {
            if (g->e - g->p < 4) { g->err = 1; free(out); return NULL; }
            unit = 0;
            for (int k = 0; k < 4; k++) {
                int h = hexv((unsigned char)g->p[k]);
                if (h < 0) { g->err = 1; free(out); return NULL; }
                unit = unit << 4 | (unsigned)h;
            }
            g->p += 4;
            break;
        }
        case 't': unit = '\t'; break;
        case 'b': unit = '\b'; break;
        case 'n': unit = '\n'; break;
        case 'r': unit = '\r'; break;
        case 'f': unit = '\f'; break;
        case '\n': case '\'': case '"': case '\\': case '/': unit = (unsigned char)c; break;
        default: g->err = 1; free(out); return NULL;                 /* Invalid escape sequence */
        }
        if (pending) {
            if (unit >= 0xDC00 && unit <= 0xDFFF) {
                put_cp(&o, 0x10000 + ((pending - 0xD800) << 10) + (unit - 0xDC00));
                pending = 0;
                continue;
            }
            put_cp(&o, 0xFFFD);
            pending = 0;
        }
        if (unit >= 0xD800 && unit <= 0xDBFF) pending = unit;
        else if (unit >= 0xDC00 && unit <= 0xDFFF) put_cp(&o, 0xFFFD);
        else put_cp(&o, unit);
    }
    if (pending) put_cp(&o, 0xFFFD);
    *o = 0;
    return out;
}

static char *g_unquoted(Gp *g)          /* JsonReader.nextUnquotedValue */
{
    const char *b = g->p;
    while (g->p < g->e && g_literal((unsigned char)*g->p)) g->p++;
    size_t n = (size_t)(g->p - b);
    char *s = malloc(n + 1);
    if (!s) { g->err = 1; return NULL; }
    memcpy(s, b, n);
    s[n] = 0;
    return s;
}

/* JsonReader.peekKeyword: true/false/null in any letter case, not followed by a literal character */
static int g_keyword(Gp *g, const char *kw)
{
    size_t n = strlen(kw);
    if ((size_t)(g->e - g->p) < n) return 0;
    for (size_t k = 0; k < n; k++) {
        char c = g->p[k];
        if (c != kw[k] && c != kw[k] - 32) return 0;
    }
    if (g->p + n < g->e && g_literal((unsigned char)g->p[n])) return 0;
    g->p += n;
    return 1;
}

/* JsonReader.peekNumber: the length of a JSON number at p (Gson's rules), 0 if the text is not one */
static size_t g_number(const Gp *g)
{
    enum { NONE, SIGN, DIGIT, DECIMAL, FRAC, EXP_E, EXP_SIGN, EXP_DIGIT } last = NONE;
    int zero = 0;
    const char *p = g->p;
    for (; p < g->e; p++) {
        char c = *p;
        if (c == '-') { if (last == NONE) last = SIGN; else if (last == EXP_E) last = EXP_SIGN; else return 0; }
        else if (c == '+') { if (last == EXP_E) last = EXP_SIGN; else return 0; }
        else if (c == 'e' || c == 'E') { if (last == DIGIT || last == FRAC) last = EXP_E; else return 0; }
        else if (c == '.') { if (last == DIGIT) last = DECIMAL; else return 0; }
        else if (c >= '0' && c <= '9') {
            if (last == NONE || last == SIGN) { last = DIGIT; zero = c == '0'; }
            else if (last == DIGIT) { if (zero) return 0; }          /* a leading 0 (could be octal) */
            else if (last == DECIMAL) last = FRAC;
            else if (last == EXP_E || last == EXP_SIGN) last = EXP_DIGIT;
        } else {
            if (!g_literal((unsigned char)c)) break;
            return 0;
        }
    }
    return last == DIGIT || last == FRAC || last == EXP_DIGIT ? (size_t)(p - g->p) : 0;
}

static Sj *g_value(Gp *g, int c);

static void g_put(Sj *obj, Sj **tail, Sj *m)
{
    for (Sj *x = obj->child; x; x = x->next)                 /* LinkedTreeMap.put: new value, old place */
        if (!strcmp(x->key, m->key)) {
            Sj keep = *x;
            sj_free(keep.child);
            free(keep.str);
            x->type = m->type; x->str = m->str; x->num = m->num; x->child = m->child;
            m->str = NULL; m->child = NULL; m->next = NULL;
            sj_free(m);
            return;
        }
    if (*tail) (*tail)->next = m; else obj->child = m;
    *tail = m;
}

static Sj *g_object(Gp *g)
{
    Sj *o = g_new(SJ_OBJ), *tail = NULL;
    if (!o || ++g->depth > GSON_NESTING) { g->err = 1; sj_free(o); return NULL; }
    for (int first = 1;; first = 0) {
        int c = g_ws(g);
        if (!first) {
            if (c == '}') break;
            if (c != ',' && c != ';') { g->err = 1; break; }
            c = g_ws(g);
        }
        char *name;
        if (c == '"' || c == '\'') name = g_quoted(g, (char)c);
        else if (c == '}' && first) break;
        else if (c >= 0 && c != '}' && g_literal(c)) { g->p--; name = g_unquoted(g); }
        else { g->err = 1; break; }
        if (!name) break;
        c = g_ws(g);
        if (c == '=') { if (g->p < g->e && *g->p == '>') g->p++; }
        else if (c != ':') { g->err = 1; free(name); break; }
        Sj *v = g_value(g, g_ws(g));
        if (!v) { free(name); break; }
        v->key = name;
        g_put(o, &tail, v);
    }
    g->depth--;
    if (g->err) { sj_free(o); return NULL; }
    return o;
}

static Sj *g_array(Gp *g)
{
    Sj *a = g_new(SJ_ARR), *tail = NULL;
    if (!a || ++g->depth > GSON_NESTING) { g->err = 1; sj_free(a); return NULL; }
    for (int first = 1;; first = 0) {
        int c = g_ws(g);
        if (!first) {
            if (c == ']') break;
            if (c != ',' && c != ';') { g->err = 1; break; }
            c = g_ws(g);
        }
        Sj *v;
        if (c == ']' && first) break;
        if (c == ']' || c == ',' || c == ';') { g->p--; v = g_new(SJ_NULL); }   /* lenient: an empty value is null */
        else v = g_value(g, c);
        if (!v) { g->err = 1; break; }
        if (tail) tail->next = v; else a->child = v;
        tail = v;
    }
    g->depth--;
    if (g->err) { sj_free(a); return NULL; }
    return a;
}

/* one value whose first character c was already read */
static Sj *g_value(Gp *g, int c)
{
    Sj *v;
    if (g->err || c < 0) { g->err = 1; return NULL; }
    if (c == '{') return g_object(g);
    if (c == '[') return g_array(g);
    if (c == '"' || c == '\'') {
        char *s = g_quoted(g, (char)c);
        if (!s || !(v = g_new(SJ_STR))) { free(s); g->err = 1; return NULL; }
        v->str = s;
        return v;
    }
    g->p--;
    int t = g_keyword(g, "true") ? 1 : g_keyword(g, "false") ? 0 : -1;
    if (t >= 0) {
        if (!(v = g_new(SJ_BOOL))) { g->err = 1; return NULL; }
        v->num = t;
        return v;
    }
    if (g_keyword(g, "null")) return g_new(SJ_NULL);
    size_t n = g_number(g);
    if (n) {
        if (!(v = g_new(SJ_NUM)) || !(v->str = malloc(n + 1))) { sj_free(v); g->err = 1; return NULL; }
        memcpy(v->str, g->p, n);
        v->str[n] = 0;
        v->num = strtod(v->str, NULL);
        g->p += n;
        return v;
    }
    if (!g_literal(c)) { g->err = 1; return NULL; }       /* Expected value */
    char *s = g_unquoted(g);
    if (!s || !(v = g_new(SJ_STR))) { free(s); g->err = 1; return NULL; }
    v->str = s;
    return v;
}

/* JsonParser.parseString: NULL = JsonSyntaxException; an empty text or "null" gives an SJ_NULL */
Sj *sapi_gson_parse(const char *text, size_t n)
{
    Gp g = { text, text + n, 0, 0 };
    int c = g_ws(&g);
    if (g.err) return NULL;
    if (c < 0) return g_new(SJ_NULL);                     /* empty document: JsonNull */
    g.p--;
    if (g.e - g.p >= 5 && !memcmp(g.p, ")]}'\n", 5)) g.p += 5;   /* the non-execute prefix */
    Sj *v = g_value(&g, g_ws(&g));
    if (!v || g.err) { sj_free(v); return NULL; }
    if (v->type != SJ_NULL)                              /* strict again: only whitespace may follow */
        for (; g.p < g.e; g.p++)
            if (*g.p != ' ' && *g.p != '\n' && *g.p != '\r' && *g.p != '\t') { sj_free(v); return NULL; }
    return v;
}

int sapi_is_primitive(const Sj *v) { return v && (v->type == SJ_STR || v->type == SJ_NUM || v->type == SJ_BOOL); }

/* JsonPrimitive.getAsString; -1 for anything else */
int sapi_gson_str(const Sj *v, const char **out)
{
    if (!sapi_is_primitive(v)) return -1;
    *out = v->type == SJ_BOOL ? (v->num != 0 ? "true" : "false") : v->str ? v->str : "";
    return 0;
}

/* JsonPrimitive.getAsBoolean: a boolean, else Boolean.parseBoolean(getAsString()) */
static int g_as_bool(const Sj *v)
{
    const char *s;
    if (v->type == SJ_BOOL) return v->num != 0;
    if (sapi_gson_str(v, &s)) return 0;
    return strlen(s) == 4 && (s[0] | 32) == 't' && (s[1] | 32) == 'r' && (s[2] | 32) == 'u' && (s[3] | 32) == 'e';
}

/* ================================================================ rules of SettingsApi */

static int starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

/* SettingsApi.inBackup, plus the device rows (pref_win_): a setting of this one device, like the
 * Windows interface size, is not carried to another device by a backup (gen_prefs.py: PF_NOBACKUP) */
static int in_backup(const char *k)
{
    return !starts(k, "pref_mqtt_") && !starts(k, "pref_companion_") && !starts(k, "pref_win_") &&
           strcmp(k, "pref_mqtt_password");
}

/* SettingsApi.guarded, plus the two proxy keys: they decide which server gets the playlist request with its token
 * */
static int guarded(const char *k)
{
    static const char *const KEYS[] = { "pref_update_install", "pref_mqtt_url", "pref_mqtt_user", "pref_mqtt_password",
                                        "pref_mqtt_commands",
                                      };
    if (starts(k, "pref_companion_")) return 1;
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        if (!strcmp(k, KEYS[i])) return 1;
    return 0;
}

static int is_secret(const char *k) { return !strcmp(k, "pref_mqtt_password"); }   /* SettingsModel.SECRET_KEYS */
static int paired(void) { return pref_bool(PREF_pref_companion_require_pin); }
int sapi_allowed(void) { return pref_bool(PREF_pref_companion_settings); }

/* SharedPreferences.safeBoolean / safeString of SettingsApi */
static int safe_bool(const char *k, int def)
{
    int is_bool = 0, b = 0;
    const char *s = NULL;
    if (!prefs_raw_get(k, &is_bool, &b, &s)) return def;
    if (is_bool) return b;
    return s && !strcmp(s, "true") ? 1 : s && !strcmp(s, "false") ? 0 : def;    /* toBooleanStrictOrNull */
}

static const char *safe_str(const char *k, const char *def)
{
    int is_bool = 0, b = 0;
    const char *s = NULL;
    if (!prefs_raw_get(k, &is_bool, &b, &s)) return def;
    if (is_bool) return b ? "true" : "false";
    return s ? s : def;
}

static const char *def_of(const SetNode *n)
{
    const PrefDef *d = n->pref >= 0 ? pref_def(n->pref) : NULL;
    return d ? d->def : "";
}

/* Kotlin's trim(): Char.isWhitespace = Character.isWhitespace || isSpaceChar (TAB..CR, FS..US, every Zs, Zl, Zp).
 * The byte length of such a character at the start (back = 0) or at the end (back = 1) of [b, e), 0 if none. */
static size_t kt_ws(const char *b, const char *e, int back)
{
    const unsigned char *p = (const unsigned char *)b, *z = (const unsigned char *)e;
    if (p >= z) return 0;
    if (back) {
        p = z - 1;
        while (p > (const unsigned char *)b && (*p & 0xC0) == 0x80 && z - p < 4) p--;
    }
    unsigned c = *p;
    if (c >= 0x80 && c < 0xC0) return 0;                          /* a stray continuation byte */
    size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    if ((size_t)(z - p) < n || (back && p + n != z)) return 0;
    if (n == 2) c = (c & 0x1F) << 6 | (p[1] & 0x3F);
    else if (n == 3) c = (c & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F);
    else if (n == 4) return 0;
    int ws = c == ' ' || (c >= '\t' && c <= '\r') || (c >= 0x1C && c <= 0x1F) || c == 0xA0 || c == 0x1680 ||
             (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
    return ws ? n : 0;
}

static int kt_to_int(const char *s, int trim, long long *out)   /* String.toIntOrNull (after trim() when asked) */
{
    const char *b = s, *e = s + strlen(s);
    size_t w;
    if (trim) {
        while ((w = kt_ws(b, e, 0)) != 0) b += w;
        while ((w = kt_ws(b, e, 1)) != 0) e -= w;
    }
    int neg = 0;
    long long v = 0;
    if (b < e && (*b == '-' || *b == '+')) neg = *b++ == '-';
    if (b >= e) return 0;
    for (; b < e; b++) {
        if (*b < '0' || *b > '9') return 0;
        v = v * 10 + (*b - '0');
        if (v > 2147483648LL) return 0;
    }
    if (!neg && v > 2147483647LL) return 0;
    *out = neg ? -v : v;
    return 1;
}

static int custom_known(const char *id)
{
    for (int i = 0; i < theme_custom_count(); i++)
        if (theme_custom(i) && !strcmp(theme_custom(i)->id, id)) return 1;
    return 0;
}

static int builtin_skin(const char *id)
{
    for (int i = 0; i < theme_skin_count(); i++)
        if (theme_skin(i) && !strcmp(theme_skin(i)->id, id)) return 1;
    return 0;
}

/* SettingsApi.validate: 1 = store; *str is the text to store (booleans: *b) */
static int validate(const SetNode *e, const Sj *v, int *is_bool, int *b, char *str, size_t n)
{
    *is_bool = 0;
    if (!sapi_is_primitive(v)) return 0;
    const char *s = v->type == SJ_STR ? v->str : NULL;
    switch (e->kind) {
    case SN_SWITCH:
        if (v->type != SJ_BOOL) return 0;
        *is_bool = 1, *b = v->num != 0;
        return 1;
    case SN_LIST:
        if (!s) return 0;
        for (int k = 0; e->values_arr >= 0 && k < tr_arr_len(e->values_arr); k++)
            if (!strcmp(tr_arr(e->values_arr, k), s)) { snprintf(str, n, "%s", s); return 1; }
        return 0;
    case SN_TEXT: {
        if (!s || sapi_utf16_len(s) > MAX_TEXT) return 0;
        const unsigned char *p = (const unsigned char *)s, *z = p + strlen(s);
        while (p < z)
            if (utf8_next(&p, z) < ' ') return 0;
        snprintf(str, n, "%s", s);
        return 1;
    }
    case SN_NUMBER: {
        long long x;
        if (v->type == SJ_NUM) {
            double d = strtod(v->str ? v->str : "", NULL);                 /* asDouble */
            if (d != floor(d)) return 0;                                    /* NaN fails too */
            x = d >= 2147483647.0 ? 2147483647LL : d <= -2147483648.0 ? -2147483648LL : (long long)d;   /* toInt */
        } else if (!s || !kt_to_int(s, 1, &x)) return 0;
        if (x < e->min || x > e->max) return 0;
        snprintf(str, n, "%lld", x);
        return 1;
    }
    case SN_COLOR: {
        Argb c;
        if (!s || (strcmp(s, "skin") && parse_hex(s, &c) != 0)) return 0;
        snprintf(str, n, "%s", s);
        return 1;
    }
    case SN_SKINS:
        if (!s || !(builtin_skin(s) || custom_known(s))) return 0;
        snprintf(str, n, "%s", s);
        return 1;
    default:
        return 0;
    }
}

/* ================================================================ the tree (SettingsApi.tree / node) */

typedef struct { Lang l; const unsigned char *vis; const char *rows; } TreeCtx;

static int blank(const char *s)
{
    for (; s && *s; s++)
        if (!(*s == ' ' || (*s >= '\t' && *s <= '\r') || (*s >= 0x1C && *s <= 0x1F))) return 0;
    return 1;
}

static int is_row_move(const char *k) { return starts(k, MOVE_PREFIX); }

/* the connection to Home Assistant (settings_model.c); NULL (no bridge, the unit tests) answers "off" */
extern const char *(*sm_mqtt_status)(Lang l, char *buf, size_t n);

static const char *info_of(Lang l, const char *k, char *buf, size_t n)
{
    if (!strcmp(k, "pref_version_name")) return app_version();
#ifdef SHRUG_VERSION_CODE
    if (!strcmp(k, "pref_version_code")) { snprintf(buf, n, "%d", SHRUG_VERSION_CODE); return buf; }
#endif
    if (!strcmp(k, "pref_user_id")) { char h[16]; snprintf(buf, n, "%s", sm_hashed_user_id(h)); return buf; }
#ifdef SHRUG_WINDOWS
    if (!strcmp(k, "pref_buildType")) return "release";       /* the shipped Windows app */
#else
    if (!strcmp(k, "pref_buildType")) return app_is_tv() ? "release" : "debug";
#endif
    if (!strcmp(k, "pref_mqtt_status")) return sm_mqtt_status ? sm_mqtt_status(l, buf, n) : "off";
    return NULL;
}

static Argb color_of(const char *key)    /* DesignSettings.colorOf on the theme in effect */
{
    if (!strcmp(key, "pref_theme_background")) return T.c.background;
    if (!strcmp(key, "pref_theme_surface")) return T.c.surface;
    if (!strcmp(key, "pref_theme_text")) return T.c.text;
    if (!strcmp(key, "pref_theme_text_muted")) return T.c.textMuted;
    if (!strcmp(key, "pref_theme_live")) return T.c.live;
    if (!strcmp(key, "pref_theme_focus")) return T.c.focus;
    return T.c.accent;
}

static void skin_tile(JsonW *w, const Theme *t, const char *name, int own)
{
    char hex[10];
    jw_arr(w);
    jw_str(w, t->id);
    jw_str(w, name);
    to_hex(t->c.background, hex); jw_str(w, hex);
    to_hex(t->c.surface, hex); jw_str(w, hex);
    to_hex(t->c.accent, hex); jw_str(w, hex);
    to_hex(t->c.text, hex); jw_str(w, hex);
    jw_bool(w, own);
    jw_end(w);
}

static void node(JsonW *w, int i, const TreeCtx *c)
{
    const SetNode *e = sm_node(i);
    const SetX *x = &gen_set_x[i];
    const char *k = e->key;                            /* "" for a row without one */
    jw_obj(w);
    if (*k) jw_kstr(w, "key", k);
    if (*k && guarded(k) && !paired()) jw_kbool(w, "tv_only", 1);
    jw_kstr(w, "title", e->title >= 0 ? tr_in(c->l, e->title) : "");
    if (e->kind != SN_CATEGORY && x->xml != SX_PREVIEW) {
        const char *t = x->summary_pct ? "%s" : e->summary >= 0 ? tr_in(c->l, e->summary) : NULL;
        if (t && !blank(t) && !strstr(t, "%s")) jw_kstr(w, "text", t);
        if (e->dependency) jw_kstr(w, "dep", e->dependency);
    }
    switch (x->xml) {
    case SX_PAGE: {
        int kids[128], n = sm_children_in(i, c->vis, c->rows, kids, 128), moves[128], m = 0;
        for (int j = 0; j < n; j++)                       /* SettingsApi.inRowOrder: "Move up" buttons by place */
            if (is_row_move(gen_set_nodes[kids[j]].key)) moves[m++] = kids[j];
        if (m >= 2) {
            for (int a = 1; a < m; a++) {
                int v = moves[a], pv = sm_row_place(c->rows, gen_set_nodes[v].key + strlen(MOVE_PREFIX)), b = a - 1;
                while (b >= 0 && sm_row_place(c->rows, gen_set_nodes[moves[b]].key + strlen(MOVE_PREFIX)) > pv)
                    moves[b + 1] = moves[b], b--;
                moves[b + 1] = v;
            }
            for (int j = 0, q = 0; j < n; j++)
                if (is_row_move(gen_set_nodes[kids[j]].key)) kids[j] = moves[q++];
        }
        jw_kstr(w, "type", "page");
        jw_key(w, "children");
        jw_arr(w);
        for (int j = 0; j < n; j++) node(w, kids[j], c);
        jw_end(w);
        break;
    }
    case SX_CATEGORY: {
        const char *panel = NULL;
        int seen = 0;
        for (int ch = e->first_child; ch >= 0; ch = gen_set_nodes[ch].next_sibling)
            if (c->vis[ch]) {
                if (!strcmp(gen_set_nodes[ch].key, "pref_mqtt_enabled")) seen |= 1;
                if (!strcmp(gen_set_nodes[ch].key, "pref_companion_enabled")) seen |= 2;
                if (!strcmp(gen_set_nodes[ch].key, "pref_theme_reset")) seen |= 4;
            }
        panel = seen & 4 ? "design" : seen & 2 ? "devices" : seen & 1 ? "mqtt" : NULL;   /* later ones overwrite */
        jw_kstr(w, "type", "category");
        if (panel) jw_kstr(w, "panel", panel);
        jw_key(w, "children");
        jw_arr(w);
        for (int ch = e->first_child; ch >= 0; ch = gen_set_nodes[ch].next_sibling)
            if (c->vis[ch]) node(w, ch, c);
        jw_end(w);
        break;
    }
    case SX_TOGGLE:
        if (!in_backup(k)) jw_kbool(w, "noBackup", 1);
        jw_kstr(w, "type", "toggle");
        jw_kbool(w, "value", safe_bool(k, !strcmp(def_of(e), "true")));
        break;
    case SX_LIST: {
        if (!in_backup(k)) jw_kbool(w, "noBackup", 1);
        jw_kstr(w, "type", "list");
        jw_kstr(w, "value", safe_str(k, def_of(e)));
        jw_key(w, "options");
        jw_arr(w);
        int nv = e->values_arr >= 0 ? tr_arr_len(e->values_arr) : 0, nn = e->entries_arr >= 0 ? tr_arr_len(e->entries_arr) : 0;
        for (int j = 0; j < nv; j++) {
            const char *v = tr_arr_in(c->l, e->values_arr, j);
            jw_arr(w);
            jw_str(w, v);
            jw_str(w, j < nn ? tr_arr_in(c->l, e->entries_arr, j) : v);
            jw_end(w);
        }
        jw_end(w);
        break;
    }
    case SX_TEXT:
        if (!in_backup(k)) jw_kbool(w, "noBackup", 1);
        jw_kstr(w, "type", "text");
        if (is_secret(k)) {
            jw_kbool(w, "secret", 1);
            jw_kbool(w, "isSet", *safe_str(k, "") != 0);
        } else jw_kstr(w, "value", safe_str(k, def_of(e)));
        break;
    case SX_NUMBER: {
        if (!in_backup(k)) jw_kbool(w, "noBackup", 1);
        jw_kstr(w, "type", "number");
        long long std = 0, v;
        if (!kt_to_int(def_of(e), 0, &std)) std = e->min;
        std = std < e->min ? e->min : std > e->max ? e->max : std;
        char sbuf[24];
        snprintf(sbuf, sizeof sbuf, "%lld", std);
        if (!kt_to_int(safe_str(k, sbuf), 0, &v)) v = std;
        jw_kint(w, "value", v < e->min ? e->min : v > e->max ? e->max : v);
        jw_kint(w, "min", e->min);
        jw_kint(w, "max", e->max);
        jw_kint(w, "step", e->step);
        break;
    }
    case SX_COLOR: {
        char hex[10];
        jw_kstr(w, "type", "color");
        jw_kstr(w, "value", safe_str(k, def_of(e)));
        to_hex(color_of(k), hex);
        jw_kstr(w, "effective", hex);
        break;
    }
    case SX_SKIN:
        jw_kstr(w, "type", "skin");
        jw_kstr(w, "value", safe_str(k, "shrugtv"));
        jw_key(w, "options");
        jw_arr(w);
        for (int j = 0; j < theme_skin_count(); j++)
            skin_tile(w, theme_skin(j), sm_skin_name_in(c->l, theme_skin(j)->id), 0);
        for (int j = 0; j < theme_custom_count(); j++)
            skin_tile(w, theme_custom(j), theme_custom_name(j), 1);
        jw_end(w);
        jw_kint(w, "max", 10);                            /* CustomSkins.MAX */
        break;
    case SX_PREVIEW:
        jw_kstr(w, "type", "preview");
        break;
    case SX_ACTION: case SX_GUIDE: {
        char buf[300];                                 /* pref_mqtt_status with the broker's address */
        jw_kstr(w, "type", !*k && !x->selectable ? "tip" : "action");
        if (*k && x->browser) jw_kbool(w, "run", 1);
        if (*k && is_row_move(k)) jw_kint(w, "place", sm_row_place(c->rows, k + strlen(MOVE_PREFIX)));
        const char *info = *k ? info_of(c->l, k, buf, sizeof buf) : NULL;
        if (info) jw_kstr(w, "info", info);
        break;
    }
    }
    jw_end(w);
}

/* the language of ?lang= when the app has texts for it (SettingsApi.LANGUAGES), else the app language */
Lang sapi_lang(const char *code)
{
    for (int l = 0; code && l < LANG__N; l++)
        if (!strcmp(code, tr_lang_code((Lang)l))) return (Lang)l;
    return tr_lang();
}

/* SettingsApi.tree; main thread */
int sapi_tree(const char *lang, JsonW *w)
{
    int n = sm_count();
    unsigned char *vis = calloc((size_t)(n > 0 ? n : 1), 1);
    if (!vis) return -1;
    sm_vis_compute(1, pref_bool(PREF_pref_developer_mode), vis);
    TreeCtx c = { sapi_lang(lang), vis, pref_str(PREF_pref_row_order) };
    jw_obj(w);
    jw_kstr(w, "version", app_version());
    jw_key(w, "pages");
    jw_arr(w);
    for (int i = 0; i < n; i++) if (sm_node(i)->kind == SN_LINK) vis[i] = 0;    /* the info pages are the TV's */
    int pages[64], np = sm_children_in(sm_root(), vis, c.rows, pages, 64);
    for (int j = 0; j < np; j++)
        if (sm_node(pages[j])->kind == SN_SCREEN) node(w, pages[j], &c);
    jw_end(w);
    jw_key(w, "standards");                               /* every switch of the model (this edition), stored value */
    jw_obj(w);
    for (int i = 0; i < n; i++) {
        const SetNode *e = sm_node(i);
        /* a switch of another device's page is not there (pref_win_zap_warm outside the Windows app) */
        if (e->key && starts(e->key, "pref_win_") && sm_device() != SD_WINDOWS) continue;
        if (e->kind == SN_SWITCH && !(e->flags & SNF_EDITION))
            jw_kbool(w, e->key, safe_bool(e->key, !strcmp(def_of(e), "true")));
    }
    jw_end(w);
    jw_end(w);
    free(vis);
    return 0;
}

/* ================================================================ writing (SettingsApi.apply) */

static int editable_kind(int kind)
{
    return kind == SN_SWITCH || kind == SN_LIST || kind == SN_TEXT || kind == SN_NUMBER || kind == SN_COLOR ||
           kind == SN_SKINS;
}

/* main thread: values is a Gson object, backup = fromBackup */
void sapi_apply(const Sj *values, int backup, JsonW *w)
{
    int n = sm_count(), stored = 0, is_pair = paired(), count = 0;
    unsigned char *vis = calloc((size_t)(n > 0 ? n : 1), 1);
    JsonW rej, skip, tvo;
    jw_init(&rej, 0); jw_init(&skip, 0); jw_init(&tvo, 0);
    jw_arr(&rej); jw_arr(&skip); jw_arr(&tvo);
    int n_rej = 0, n_tvo = 0;
    if (vis) sm_vis_compute(1, pref_bool(PREF_pref_developer_mode), vis);
    prefs_batch_begin();
    for (const Sj *m = values ? values->child : NULL; m && count < MAX_VALUES; m = m->next, count++) {
        const char *k = m->key ? m->key : "";
        if (backup && !in_backup(k)) { jw_str(&skip, k); continue; }
        if (!is_pair && guarded(k)) { jw_str(&rej, k); jw_str(&tvo, k); n_rej++; n_tvo++; continue; }
        int i = sm_find(k), is_bool = 0, b = 0;
        char str[2048];
        const SetNode *e = i >= 0 ? sm_node(i) : NULL;
        if (!e || !vis || (!vis[i] && !(backup && sm_pending(k))) || !editable_kind(e->kind) || !validate(e, m, &is_bool, &b, str, sizeof str)) {
            jw_str(&rej, k);
            n_rej++;
            continue;
        }
        if (is_secret(k) && !is_bool && !strcmp(str, MASK)) continue;      /* "unchanged" */
        if (is_bool) prefs_raw_set_bool(k, b);
        else prefs_raw_set_str(k, str);
        stored++;
    }
    prefs_batch_end();
    prefs_flush();                                        /* commit(): "stored" means on disk */
    jw_end(&rej); jw_end(&skip); jw_end(&tvo);
    jw_obj(w);
    jw_kbool(w, "ok", n_rej == 0);
    jw_kint(w, "stored", stored);
    jw_key(w, "rejected"); jw_raw(w, jw_cstr(&rej));
    jw_key(w, "skipped"); jw_raw(w, jw_cstr(&skip));
    if (n_tvo > 0) {
        jw_kstr(w, "error", "tv only");
        jw_key(w, "tv_only"); jw_raw(w, jw_cstr(&tvo));
    }
    jw_end(w);
    jw_free(&rej); jw_free(&skip); jw_free(&tvo);
    free(vis);
}

/* ================================================================ actions (SettingsApi.action) */

typedef struct { char key[128]; int hint; } ActionRun;

/* SettingsActions.execute on the main thread; hint = 0 for "pref_clear_caches", for which SettingsApi.action calls
 * SettingsActions.clearCaches directly: the TV shows no "Caches cleared" then (only OK on the TV does) */
static void run_action(void *ud)
{
    ActionRun *a = ud;
    char msg[256] = "";
    for (int i = 0; i < reg_n_actions; i++)
        if (!strcmp(reg_actions[i].key, a->key)) {
            if (reg_actions[i].fn(a->key, msg, sizeof msg) && msg[0] && a->hint) toast_hint(msg, 2000);
            break;
        }
    free(a);
}

static void post_action(const char *key, int hint)
{
    ActionRun *a = calloc(1, sizeof *a);
    if (!a) return;
    snprintf(a->key, sizeof a->key, "%s", key);
    a->hint = hint;
    app_post(run_action, a);
}

void sapi_action(const char *lang, const char *key, JsonW *w)
{
    int browser = 0, i = sm_find(key);
    if (i >= 0 && gen_set_x[i].browser) browser = 1;
    if (is_row_move(key)) browser = 1;
    jw_obj(w);
    if (!browser) {
        jw_kbool(w, "ok", 0);
        jw_kstr(w, "error", "tv_only");
    } else if (is_row_move(key)) {
        char order[512];
        sm_row_move_up(pref_str(PREF_pref_row_order), key + strlen(MOVE_PREFIX), order, sizeof order);
        pref_set_str(PREF_pref_row_order, order);
        prefs_flush();
        jw_kbool(w, "ok", 1);
    } else if (!strcmp(key, "pref_row_order_reset")) {
        pref_remove(PREF_pref_row_order);
        prefs_flush();
        jw_kbool(w, "ok", 1);
    } else if (!strcmp(key, "pref_clear_caches")) {
        post_action(key, 0);
        jw_kbool(w, "ok", 1);
    } else if (!strcmp(key, "pref_mqtt_status")) {
        jw_kbool(w, "ok", 1);
        char st[300];
        jw_kstr(w, "message", info_of(sapi_lang(lang), key, st, sizeof st));
        post_action(key, 0);                              /* tries again at once while the connection is down */
    } else if (!strcmp(key, "pref_theme_reset")) {
        theme_reset_overrides();
        jw_kbool(w, "ok", 1);
    } else if (!app_foreground()) {
        jw_kbool(w, "ok", 0);
        jw_kstr(w, "error", "no_screen");
    } else {
        post_action(key, 1);
        jw_kbool(w, "ok", 1);
    }
    jw_end(w);
}

/* ================================================================ HTTP (CompanionServer.settings) */

/* CompanionServer.isPrivateAddress: prefixes only, as Android checks them */
static int private_address(const char *ip)
{
    char l[256];
    if (!ip || !*ip) return 0;
    if (!strncmp(ip, "::ffff:", 7)) ip += 7;                         /* removePrefix (case-sensitive) */
    if (!strncmp(ip, "10.", 3) || !strncmp(ip, "192.168.", 8) || !strncmp(ip, "127.", 4) || !strncmp(ip, "169.254.", 8))
        return 1;
    if (!strncmp(ip, "172.", 4)) {                                   /* split(".")[1].toIntOrNull() in 16..31 */
        const char *s = ip + 4, *z = strchr(s, '.');
        size_t n = z ? (size_t)(z - s) : strlen(s);
        char part[16];
        long long v;
        if (n >= sizeof part) return 0;
        memcpy(part, s, n);
        part[n] = 0;
        return kt_to_int(part, 0, &v) && v >= 16 && v <= 31;
    }
    snprintf(l, sizeof l, "%s", ip);
    for (char *p = l; *p; p++) *p = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    return !strcmp(l, "::1") || !strncmp(l, "fe80:", 5) || !strncmp(l, "fc", 2) || !strncmp(l, "fd", 2);
}

/* IPV4_HOST = \d{1,3}(\.\d{1,3}){3}, matching the whole name */
static int ipv4_host(const char *s)
{
    for (int part = 0; part < 4; part++) {
        int d = 0;
        if (part && *s++ != '.') return 0;
        while (*s >= '0' && *s <= '9' && d < 4) s++, d++;
        if (d < 1 || d > 3) return 0;
    }
    return !*s;
}

/* CompanionServer.isAllowedHost: "[v6]..." -> v6, else the text before the last ':'; localhost or a private literal */
static int allowed_host(const char *host)
{
    char h[256], l[256];
    if (!host || strlen(host) >= sizeof h) return 0;
    const char *b = host;
    while (*b == ' ' || (*b >= '\t' && *b <= '\r') || (*b >= 0x1C && *b <= 0x1F)) b++;
    if (!*b) return 0;                                                /* isNullOrBlank */
    if (host[0] == '[') {
        const char *z = strchr(host, ']');
        size_t n = z ? (size_t)(z - host - 1) : strlen(host) - 1;    /* substringBefore("]").removePrefix("[") */
        memcpy(h, host + 1, n);
        h[n] = 0;
    } else {
        const char *z = strrchr(host, ':');                          /* substringBeforeLast(":", host) */
        size_t n = z ? (size_t)(z - host) : strlen(host);
        memcpy(h, host, n);
        h[n] = 0;
    }
    snprintf(l, sizeof l, "%s", h);
    for (char *p = l; *p; p++) *p = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    if (!strcmp(l, "localhost")) return 1;
    return (ipv4_host(h) || strchr(h, ':')) && private_address(h);
}

/* CompanionServer.sameOrigin: an allowed Host, and Origin absent or exactly http://<Host> */
int sapi_same_origin(const char *host, const char *origin)
{
    char want[200];
    if (!allowed_host(host)) return 0;
    if (!origin) return 1;
    snprintf(want, sizeof want, "http://%s", host);
    return !strcmp(origin, want);
}

/* the checks shared by the POST routes (CompanionServer.settings after the method): origin, size, JSON object.
 * 0 = *body holds the parsed object; else status and err are the answer. */
int sapi_read_body(const HttpReq *r, int *status, const char **err, Sj **body)
{
    *body = NULL;
    if (!sapi_same_origin(r->host, r->origin)) { *status = 403; *err = "origin"; return -1; }
    if (r->body_len > MAX_BODY) { *status = 400; *err = "too large"; return -1; }
    size_t n = 0;
    char *text = sapi_java_utf8(r->body ? r->body : "", r->body ? r->body_len : 0, &n);
    Sj *v = text ? sapi_gson_parse(text, n) : NULL;
    free(text);
    if (!v || v->type != SJ_OBJ) { sj_free(v); *status = 400; *err = "bad json"; return -1; }
    *body = v;
    return 0;
}

typedef struct { const HttpReq *r; JsonW *out; int status; const Sj *values; int backup; char key[256];
                 char lang[16]; int kind; } Call;

static void on_main(void *ud)
{
    Call *c = ud;
    if (c->kind == 0) sapi_tree(c->lang[0] ? c->lang : NULL, c->out);
    else if (c->kind == 1) sapi_apply(c->values, c->backup, c->out);
    else sapi_action(c->lang, c->key, c->out);
}

static int err_json(JsonW *w, int status, const char *e)
{
    jw_obj(w);
    jw_kstr(w, "error", e);
    jw_end(w);
    return status;
}

/* the whole route for /api/settings and /api/settings/action; returns the HTTP status, out holds the JSON */
int sapi_handle(const HttpReq *r, JsonW *out)
{
    Call c;
    memset(&c, 0, sizeof c);
    c.r = r;
    c.out = out;
    int settings = !strcmp(r->path, "/api/settings");
    if (!sapi_allowed()) return err_json(out, 403, "disabled");
    char lang[16];
    if (http_query(r, "lang", lang, sizeof lang)) snprintf(c.lang, sizeof c.lang, "%s", lang);
    if (!strcmp(r->method, "GET") && settings) {
        c.kind = 0;
    } else {
        if (strcmp(r->method, "POST")) return err_json(out, 405, "method");
        int status = 0;
        const char *err = NULL;
        Sj *body = NULL;
        if (sapi_read_body(r, &status, &err, &body)) return err_json(out, status, err);
        if (settings) {
            Sj *v = sj_get(body, "values");
            if (!v || v->type != SJ_OBJ) { sj_free(body); return err_json(out, 400, "no values"); }
            Sj *b = sj_get(body, "backup");
            c.kind = 1;
            c.values = v;
            c.backup = sapi_is_primitive(b) && g_as_bool(b);
        } else {
            Sj *k = sj_get(body, "key");
            const char *ks = "";
            if (sapi_is_primitive(k)) sapi_gson_str(k, &ks);
            snprintf(c.key, sizeof c.key, "%s", ks);
            c.kind = 2;
        }
        int rc = app_is_main_thread() ? (on_main(&c), 0) : app_call_sync(on_main, &c, 10000);
        sj_free(body);
        if (rc) { jw_free(out); jw_init(out, 0); return err_json(out, 503, "timeout"); }
        return 200;
    }
    int rc = app_is_main_thread() ? (on_main(&c), 0) : app_call_sync(on_main, &c, 10000);
    if (rc) { jw_free(out); jw_init(out, 0); return err_json(out, 503, "timeout"); }
    return 200;
}

static int settings_route(const struct HttpReq *req, struct HttpResp *resp)
{
    JsonW w;
    jw_init(&w, 0);
    int status = sapi_handle(req, &w);
    http_json(resp, status, &w);
    return HTTP_DONE;
}

/* Every method, no flags: httpd.c's /api/ gate is Android's authorised() (PIN off = open); HTTP_AUTH would ask for a
 * real pairing even with the PIN off (only /api/log does, cr_P15.md 2), and Android answers "disabled" before
 * "method" (CompanionServer.settings), which a GET/POST-only registration could not. */
REGISTER_HTTP("*", "/api/settings", api_settings, 0);
REGISTER_HTTP("*", "/api/settings/action", api_settings_action, 0);
int api_settings(const struct HttpReq *req_, struct HttpResp *resp_) { return settings_route(req_, resp_); }
int api_settings_action(const struct HttpReq *req_, struct HttpResp *resp_) { return settings_route(req_, resp_); }
