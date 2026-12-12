/*
 * UI strings of the 12 languages (P01; contract src/i18n/tr.h, spec docs/parity/uncovered.md U1, notes docs/arch/P01.md).
 * The tables come from tools/gen_strings.py (strings_tables.h, locale_tables.h in the gen dir).
 *
 * Lookup as Android's resources: the language's text, else English (values/). Plurals: the CLDR category of the count
 * in the UI language (Android 11's ICU 66 rules, see plural_cat), the language's own form, its "other" when that
 * category is missing, English when the language has no such plural at all.
 * tr_format is java.util.Formatter with the UI locale for the conversions the resources and the code use:
 * %[n$][flags][width][.prec](s S d x X f c b n %) - positional and ordinary indexes as in Java, ',' groups by three
 * with the locale's grouping sign (no minimum grouping: that is NumberFormat, fmt_int_nf), %f rounds HALF_UP on the
 * shortest decimal form of the double (Java's FormattedFloatingDecimal) and uses the locale's decimal sign.
 * Language change (pref_app_language, from the settings, the companion or an import): EV_LANG, then the UI restarts on
 * home like AppLanguage.apply() - only while the app is in front (SettingsApi: KeyInjector.foreground?.let).
 */
#include "tr.h"
#include "app.h"
#include "events.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "strings_tables.h"
#include "locale_tables.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* es/fr/it/pt "many" (n % 1 000 000 == 0) came with CLDR 38 (fr) and CLDR 42 (es, it, pt). Android 11 (Fire OS 8)
 * ships ICU 66 / CLDR 36, so the Fire TV shows the "other" text for 1 000 000 [assumption from the CLDR release history,
 * not measured on the device; uncovered.md U1.4]. 1 = follow current CLDR instead. */
#ifndef TR_PLURAL_MANY_MILLION
#define TR_PLURAL_MANY_MILLION 0
#endif

static Lang cur = LANG_EN;
static int restarts;            /* UI restarts after a language change (testdrive "i18n restarts") */
static const char *const CODES[LANG__N] = { "en", "de", "es", "fr", "pt", "it", "pl", "tr", "ru", "ja", "ko", "zh" };

/* ---- language ---- */

void tr_set_lang(Lang l)
{
    if (l < 0 || l >= LANG__N || l == cur) return;
    cur = l;
    app_emit(EV_LANG, (int)l, NULL, NULL);
}

Lang tr_lang(void) { return cur; }
const char *tr_lang_code(Lang l) { return l >= 0 && l < LANG__N ? CODES[l] : "en"; }

/* Primary subtag of a BCP 47 tag or a POSIX locale ("de", "de-DE", "pt_BR", "zh-Hans-CN", "de_DE.UTF-8"); case does
 * not matter. Android picks values-<lang> by the language alone, so zh-TW also gets the zh texts. Unknown -> English. */
Lang tr_lang_from_code(const char *code)
{
    if (!code) return LANG_EN;
    char p[4];
    int n = 0;
    while (n < 3 && ((code[n] >= 'a' && code[n] <= 'z') || (code[n] >= 'A' && code[n] <= 'Z'))) {
        p[n] = (char)(code[n] | 0x20);
        n++;
    }
    p[n] = 0;
    if (n != 2 || (code[2] && code[2] != '-' && code[2] != '_' && code[2] != '.' && code[2] != '@')) return LANG_EN;
    for (int i = 0; i < LANG__N; i++)
        if (!strcmp(p, CODES[i])) return (Lang)i;
    return LANG_EN;
}

/* pref_app_language: "system" (default) follows the device, else a code of the list (AppLanguage.chosenTag). */
static Lang lang_from_pref(void)
{
    const char *v = pref_str(PREF_pref_app_language);
    return !v || !*v || !strcmp(v, "system") ? tr_system_lang() : tr_lang_from_code(v);
}

static void restart_ui(void *ud)
{
    (void)ud;
    app_restart_ui();
}

/* Android restarts on every stored change of the key (SettingsActivity, SettingsApi.languageChanged), also when the
 * resolved language stays the same ("system" -> the device's language). */
static void on_pref(const char *key, void *ud)
{
    (void)key; (void)ud;
    tr_set_lang(lang_from_pref());
    if (!app_foreground()) return;
    restarts++;
    app_post(restart_ui, NULL);
}

int tr_init(void)
{
    cur = lang_from_pref();
    prefs_listen("pref_app_language", on_pref, NULL);
    return 0;
}
REGISTER_INIT(tr_init, INIT_TR);

/* ---- lookup ---- */

const char *tr_in(Lang l, StrId id)
{
    if (id < 0 || id >= gen_str_n) return "";
    if (l > LANG_EN && l < LANG__N && gen_str_text[l] && gen_str_text[l][id]) return gen_str_text[l][id];
    const char *en = gen_str_text[LANG_EN] ? gen_str_text[LANG_EN][id] : NULL;
    return en ? en : gen_str_names[id];
}

const char *tr(StrId id) { return tr_in(cur, id); }

const char *tr_arr_in(Lang l, ArrId id, int i)
{
    if (id < 0 || id >= gen_arr_n || i < 0) return "";
    const GenArr *a = l > LANG_EN && l < LANG__N && gen_arr_text[l] ? &gen_arr_text[l][id] : NULL;
    if (!a || !a->items) a = gen_arr_text[LANG_EN] ? &gen_arr_text[LANG_EN][id] : NULL;
    if (!a || !a->items || i >= a->n) return "";
    return a->items[i] ? a->items[i] : "";
}

const char *tr_arr(ArrId id, int i) { return tr_arr_in(cur, id, i); }

int tr_arr_len(ArrId id)
{
    if (id < 0 || id >= gen_arr_n || !gen_arr_text[LANG_EN]) return 0;
    return gen_arr_text[LANG_EN][id].n;
}

int tr_count(void) { return gen_str_n; }
const char *tr_name(StrId id) { return id >= 0 && id < gen_str_n ? gen_str_names[id] : ""; }

/* ---- plurals ---- */

int plural_cat(Lang l, long long n)
{
    unsigned long long a = n < 0 ? 0ULL - (unsigned long long)n : (unsigned long long)n;
    unsigned m10 = (unsigned)(a % 10), m100 = (unsigned)(a % 100);
    switch (l) {
    case LANG_JA: case LANG_KO: case LANG_ZH:
        return PL_OTHER;
    case LANG_FR: case LANG_PT:
        if (a == 0 || a == 1) return PL_ONE;
        return TR_PLURAL_MANY_MILLION && a % 1000000 == 0 ? PL_MANY : PL_OTHER;
    case LANG_ES: case LANG_IT:
        if (a == 1) return PL_ONE;
        return TR_PLURAL_MANY_MILLION && a != 0 && a % 1000000 == 0 ? PL_MANY : PL_OTHER;
    case LANG_RU:
        if (m10 == 1 && m100 != 11) return PL_ONE;
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return PL_FEW;
        return PL_MANY;
    case LANG_PL:
        if (a == 1) return PL_ONE;
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return PL_FEW;
        return PL_MANY;
    default:            /* en de tr */
        return a == 1 ? PL_ONE : PL_OTHER;
    }
}

static int has_forms(const GenPlural *p)
{
    for (int q = 0; q < 6; q++)
        if (p->forms[q]) return 1;
    return 0;
}

const char *tr_plural_in(Lang l, PlurId id, long long n)
{
    if (id < 0 || id >= gen_plur_n) return "";
    int c = plural_cat(l, n);
    const GenPlural *p = l >= 0 && l < LANG__N && gen_plur_text[l] ? &gen_plur_text[l][id] : NULL;
    if (!p || !has_forms(p)) p = gen_plur_text[LANG_EN] ? &gen_plur_text[LANG_EN][id] : NULL;
    if (!p) return gen_plur_names[id];
    if (p->forms[c]) return p->forms[c];
    return p->forms[PL_OTHER] ? p->forms[PL_OTHER] : gen_plur_names[id];
}

const char *tr_plural(PlurId id, long long n) { return tr_plural_in(cur, id, n); }

/* ---- java.util.Formatter ---- */

typedef struct { char *out; size_t n, o; } Buf;

static void put_n(Buf *b, const char *s, size_t len)
{
    for (size_t i = 0; i < len && b->o + 1 < b->n; i++) b->out[b->o++] = s[i];
}

static void put(Buf *b, const char *s) { put_n(b, s, strlen(s)); }

static size_t utf8_chars(const char *s, size_t len)
{
    size_t c = 0;
    for (size_t i = 0; i < len; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) c++;
    return c;
}

/* Bytes of the first `chars` characters of s. */
static size_t utf8_prefix(const char *s, size_t len, size_t chars)
{
    size_t i = 0, c = 0;
    while (i < len) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            if (c == chars) break;
            c++;
        }
        i++;
    }
    return i;
}

/* Shortest decimal digits that read back as v (v > 0, finite): v = 0.d1d2.. x 10^(*exp10 + 1), i.e. d1.d2.. x 10^exp10.
 * Java's FloatingDecimal gives the same digits apart from rare last-digit cases [assumption, P06 measured 198 of 200 000
 * for Double.toString on JDK 8]; for %.1f and %s that is irrelevant. */
static int shortest_digits(double v, char *dig, int *exp10)
{
    char buf[40];
    for (int p = 1; p <= 17; p++) {
        snprintf(buf, sizeof buf, "%.*e", p - 1, v);
        if (strtod(buf, NULL) == v || p == 17) break;
    }
    int k = 0;
    const char *s = buf;
    for (; *s && *s != 'e' && *s != 'E'; s++)
        if (*s >= '0' && *s <= '9') dig[k++] = *s;
    *exp10 = *s ? atoi(s + 1) : 0;
    while (k > 1 && dig[k - 1] == '0') k--;
    dig[k] = 0;
    return k;
}

/* Integer part (as text digits) grouped by three with sep. */
static void group_digits(const char *d, size_t len, const char *sep, Buf *b)
{
    for (size_t i = 0; i < len; i++) {
        if (i && sep && (len - i) % 3 == 0) put(b, sep);
        put_n(b, d + i, 1);
    }
}

/* %[,].<prec>f of Java: HALF_UP on the shortest digits; sign kept for -0.0 and for values that round to zero. */
static void java_fixed(double v, int prec, const char *dec, const char *group, Buf *b)
{
    if (isnan(v)) { put(b, "NaN"); return; }
    if (isinf(v)) { put(b, v < 0 ? "-Infinity" : "Infinity"); return; }
    if (prec > 340) prec = 340;
    if (signbit(v)) put(b, "-");
    v = fabs(v);
    /* digits[0..nd) with the decimal point after `point` digits (point may be <= 0 or > nd) */
    char digits[400];                     /* any thread (companion): no static scratch */
    int nd = 0, point = 1;
    if (v == 0) {
        digits[nd++] = '0';
    } else {
        char sd[24];
        int e;
        int k = shortest_digits(v, sd, &e);
        memcpy(digits, sd, (size_t)k);
        nd = k;
        point = e + 1;
    }
    int keep = point + prec;              /* digits that stay */
    if (keep < 0) {
        nd = 0;
        point = 0;
    } else if (keep < nd) {
        int up = digits[keep] >= '5';
        nd = keep;
        for (int i = nd - 1; up && i >= 0; i--) {
            if (digits[i] == '9') digits[i] = '0';
            else { digits[i]++; up = 0; }
        }
        if (up) {                         /* 9.96 -> 10.0 */
            memmove(digits + 1, digits, (size_t)nd);
            digits[0] = '1';
            nd++;
            point++;
        }
    }
    /* integer part */
    char ip[400];
    int ni = 0;
    for (int i = 0; i < point && ni < (int)sizeof ip - 1; i++) ip[ni++] = i < nd ? digits[i] : '0';
    if (!ni) ip[ni++] = '0';
    group_digits(ip, (size_t)ni, group, b);
    if (prec > 0) {
        put(b, dec);
        for (int i = 0; i < prec; i++) {
            int idx = point + i;
            char c = idx >= 0 && idx < nd ? digits[idx] : '0';
            put_n(b, &c, 1);
        }
    }
}

/* Double.toString: 1.0, 0.001, 1234567.0, 1.0E7, 1.0E-4, NaN, Infinity. */
static void java_double_str(double v, Buf *b)
{
    if (isnan(v)) { put(b, "NaN"); return; }
    if (isinf(v)) { put(b, v < 0 ? "-Infinity" : "Infinity"); return; }
    if (signbit(v)) put(b, "-");
    v = fabs(v);
    if (v == 0) { put(b, "0.0"); return; }
    char d[24];
    int e, k = shortest_digits(v, d, &e);
    if (v >= 1e-3 && v < 1e7) {
        if (e >= 0) {
            for (int i = 0; i <= e; i++) put_n(b, i < k ? &d[i] : "0", 1);
            put(b, ".");
            if (k > e + 1) put_n(b, d + e + 1, (size_t)(k - e - 1));
            else put(b, "0");
        } else {
            put(b, "0.");
            for (int i = 0; i < -e - 1; i++) put(b, "0");
            put_n(b, d, (size_t)k);
        }
    } else {
        char eb[16];
        put_n(b, d, 1);
        put(b, ".");
        if (k > 1) put_n(b, d + 1, (size_t)(k - 1));
        else put(b, "0");
        snprintf(eb, sizeof eb, "E%d", e);
        put(b, eb);
    }
}

static void utf8_cp(unsigned cp, Buf *b)
{
    char s[4];
    size_t n;
    if (cp < 0x80) { s[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { s[0] = (char)(0xC0 | cp >> 6); s[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) {
        s[0] = (char)(0xE0 | cp >> 12); s[1] = (char)(0x80 | (cp >> 6 & 0x3F)); s[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        s[0] = (char)(0xF0 | cp >> 18); s[1] = (char)(0x80 | (cp >> 12 & 0x3F));
        s[2] = (char)(0x80 | (cp >> 6 & 0x3F)); s[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    put_n(b, s, n);
}

static long long arg_ll(const TrArg *a)
{
    if (a->k == 'd') return a->d;
    if (a->k == 'f') return (long long)a->f;
    return a->s ? atoll(a->s) : 0;
}

static double arg_dbl(const TrArg *a)
{
    if (a->k == 'f') return a->f;
    if (a->k == 'd') return (double)a->d;
    return a->s ? atof(a->s) : 0.0;
}

static int tr_lang_ok(Lang l) { return l >= 0 && l < LANG__N; }

int tr_format_in(Lang l, char *out, size_t n, const char *tmpl, const TrArg *a, int na)
{
    if (!out || !n) return 0;
    if (!tr_lang_ok(l)) l = LANG_EN;
    const GenLocale *loc = &gen_locale[l];
    Buf b = { out, n, 0 };
    int ordinary = 0, last = -1;
    char tmp[512];
    for (const char *p = tmpl ? tmpl : ""; *p;) {
        if (*p != '%') {
            const char *q = strchr(p, '%');
            size_t len = q ? (size_t)(q - p) : strlen(p);
            put_n(&b, p, len);
            p += len;
            continue;
        }
        const char *start = p++;
        int idx = -2;                     /* -2 ordinary, -1 none (%% %n) */
        const char *q = p;
        int num = 0, digits = 0;
        while (*q >= '0' && *q <= '9') { num = num * 10 + (*q++ - '0'); digits++; }
        if (digits && *q == '$') { idx = num - 1; p = q + 1; }
        else if (*p == '<') { idx = last; p++; }
        int f_left = 0, f_plus = 0, f_space = 0, f_zero = 0, f_group = 0, f_paren = 0, f_alt = 0;
        for (;; p++) {
            if (*p == '-') f_left = 1;
            else if (*p == '+') f_plus = 1;
            else if (*p == ' ') f_space = 1;
            else if (*p == '0') f_zero = 1;
            else if (*p == ',') f_group = 1;
            else if (*p == '(') f_paren = 1;
            else if (*p == '#') f_alt = 1;
            else break;
        }
        (void)f_alt;
        int width = 0, prec = -1;
        while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');
        if (*p == '.') { prec = 0; for (p++; *p >= '0' && *p <= '9'; p++) prec = prec * 10 + (*p - '0'); }
        char conv = *p;
        if (!conv) { put(&b, start); break; }        /* a lone '%' at the end: kept */
        p++;
        if (conv == 't' || conv == 'T') { if (*p) p++; continue; }   /* dates: not used by the app */
        if (conv == '%') { put(&b, "%"); continue; }
        if (conv == 'n') { put(&b, "\n"); continue; }
        if (idx == -2) idx = ordinary++;
        last = idx;
        const TrArg *arg = idx >= 0 && idx < na ? &a[idx] : NULL;
        Buf t = { tmp, sizeof tmp, 0 };
        int numeric = 0, neg = 0;
        if (!arg) {
            /* Java throws MissingFormatArgumentException; the port writes nothing */
        } else if (conv == 'd') {
            long long v = arg_ll(arg);
            unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v;
            char d[24];
            snprintf(d, sizeof d, "%llu", u);
            neg = v < 0;
            numeric = 1;
            group_digits(d, strlen(d), f_group ? loc->group : NULL, &t);
        } else if (conv == 'x' || conv == 'X') {
            long long v = arg_ll(arg);
            unsigned long long u = v >= -2147483648LL && v <= 2147483647LL ? (unsigned long long)(unsigned)(int)v
                                                                          : (unsigned long long)v;
            snprintf(tmp, sizeof tmp, conv == 'x' ? "%llx" : "%llX", u);
            t.o = strlen(tmp);
        } else if (conv == 'f' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G') {
            double v = arg_dbl(arg);
            if (conv == 'f' && (isnan(v) || isinf(v))) {
                put(&t, isnan(v) ? "NaN" : v < 0 ? "-Infinity" : "Infinity");
            } else if (conv == 'f') {
                neg = signbit(v) != 0;
                numeric = 1;
                java_fixed(fabs(v), prec < 0 ? 6 : prec, loc->dec, f_group ? loc->group : NULL, &t);
            } else {                      /* not used by the app; C's form with the locale decimal sign */
                char fmt[8] = { '%', '.', '*', conv, 0 };
                snprintf(tmp, sizeof tmp, fmt, prec < 0 ? 6 : prec, v);
                t.o = strlen(tmp);
                char *dot = strchr(tmp, '.');
                if (dot && strcmp(loc->dec, ".")) {
                    char rest[512];
                    snprintf(rest, sizeof rest, "%s%s", loc->dec, dot + 1);
                    *dot = 0;
                    t.o = (size_t)(dot - tmp);
                    put(&t, rest);
                }
            }
        } else if (conv == 'c' || conv == 'C') {
            if (arg->k == 's') put(&t, arg->s ? arg->s : "null");
            else utf8_cp((unsigned)arg_ll(arg), &t);
        } else if (conv == 'b' || conv == 'B') {
            int v = arg->k == 's' ? arg->s != NULL : 1;     /* Java: null -> false, any other object -> true */
            put(&t, v ? "true" : "false");
        } else {                          /* s S and unknown conversions */
            if (arg->k == 's') put(&t, arg->s ? arg->s : "null");
            else if (arg->k == 'd') { char d[24]; snprintf(d, sizeof d, "%lld", arg->d); put(&t, d); }
            else java_double_str(arg->f, &t);
            if (prec >= 0) t.o = utf8_prefix(tmp, t.o, (size_t)prec);
            if (conv == 'S')
                for (size_t i = 0; i < t.o; i++)
                    if (tmp[i] >= 'a' && tmp[i] <= 'z') tmp[i] = (char)(tmp[i] - 32);
        }
        tmp[t.o < sizeof tmp ? t.o : sizeof tmp - 1] = 0;
        const char *sign = "";
        if (numeric) {
            if (neg) sign = f_paren ? "(" : "-";
            else if (f_plus) sign = "+";
            else if (f_space) sign = " ";
        }
        size_t body = utf8_chars(tmp, t.o) + strlen(sign) + (numeric && neg && f_paren ? 1 : 0);
        size_t pad = width > 0 && (size_t)width > body ? (size_t)width - body : 0;
        if (pad && !f_left && !(f_zero && numeric)) for (size_t i = 0; i < pad; i++) put(&b, " ");
        put(&b, sign);
        if (pad && f_zero && numeric && !f_left) for (size_t i = 0; i < pad; i++) put(&b, "0");
        put_n(&b, tmp, t.o);
        if (numeric && neg && f_paren) put(&b, ")");
        if (pad && f_left) for (size_t i = 0; i < pad; i++) put(&b, " ");
    }
    /* never end inside a UTF-8 sequence after a cut */
    if (b.o + 1 >= b.n) {
        size_t o = b.o;
        while (o > 0 && ((unsigned char)out[o - 1] & 0xC0) == 0x80) o--;
        if (o > 0 && ((unsigned char)out[o - 1] & 0xC0) == 0xC0) {
            unsigned char lead = (unsigned char)out[o - 1];
            size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            if (b.o - (o - 1) < need) b.o = o - 1;
        }
    }
    out[b.o] = 0;
    return (int)b.o;
}

int tr_format(char *out, size_t n, const char *tmpl, const TrArg *a, int na)
{
    return tr_format_in(cur, out, n, tmpl, a, na);
}

/* ---- testdrive (PC build) ---- */
#ifdef SHRUG_DESKTOP
/* "i18n lang <code>"                the UI language is <code>
 * "i18n restarts <n>"               the UI restarted n times after a language change since start
 * "i18n tr <name> <text>"           tr(<name>) is <text>
 * "i18n trf <name> <arg> <text>"    tr(<name>) formatted with %1$s = <arg> is <text>
 * "i18n plural <name> <n> <text>"   tr_plural(<name>, n) formatted with n (%d, or the %,d text for %s) is <text>
 * <text> is the rest of the line, quotes optional, \uXXXX escapes decoded: build.py reads the program's output in the
 * console code page, so scripts and messages stay ASCII. */
int td_i18n(const char *args);
REGISTER_TD("i18n", td_i18n);

static const char *td_word(const char *s, char *w, size_t n)
{
    while (*s == ' ') s++;
    size_t i = 0;
    while (*s && *s != ' ') { if (i + 1 < n) w[i++] = *s; s++; }
    w[i] = 0;
    while (*s == ' ') s++;
    return s;
}

static void td_text(const char *s, char *out, size_t n)
{
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') { s++; len -= 2; }
    Buf b = { out, n, 0 };
    for (size_t i = 0; i < len; i++) {
        unsigned cp = 0;
        if (s[i] == '\\' && i + 5 < len + 1 && s[i + 1] == 'u' && sscanf(s + i + 2, "%4x", &cp) == 1) {
            utf8_cp(cp, &b);
            i += 5;
        } else {
            put_n(&b, s + i, 1);
        }
    }
    out[b.o] = 0;
}

static const char *td_ascii(const char *s, char *out, size_t n)
{
    size_t o = 0;
    for (; *s && o + 7 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x80) out[o++] = (char)c;
        else o += (size_t)snprintf(out + o, n - o, "\\x%02X", c);
    }
    out[o] = 0;
    return out;
}

static int td_find(const char *const *names, int count, const char *name)
{
    for (int i = 0; i < count; i++)
        if (!strcmp(names[i], name)) return i;
    return -1;
}

int td_i18n(const char *args)
{
    char w[64], name[128], arg[128], want[512], got[512], a1[1024], a2[1024];
    const char *rest = td_word(args, w, sizeof w);
    if (!strcmp(w, "lang")) {
        td_word(rest, name, sizeof name);
        if (strcmp(tr_lang_code(cur), name)) {
            fprintf(stderr, "i18n lang: is %s, expected %s\n", tr_lang_code(cur), name);
            return 1;
        }
        return 0;
    }
    if (!strcmp(w, "restarts")) {
        int want_n = atoi(rest);
        if (restarts != want_n) { fprintf(stderr, "i18n restarts: %d, expected %d\n", restarts, want_n); return 1; }
        return 0;
    }
    int is_tr = !strcmp(w, "tr"), is_trf = !strcmp(w, "trf"), is_pl = !strcmp(w, "plural");
    if (!is_tr && !is_trf && !is_pl) {
        fprintf(stderr, "i18n: unknown sub-command %s\n", w);
        return 2;
    }
    rest = td_word(rest, name, sizeof name);
    if (is_trf || is_pl) rest = td_word(rest, arg, sizeof arg);
    td_text(rest, want, sizeof want);
    int id = is_pl ? td_find(gen_plur_names, gen_plur_n, name) : td_find(gen_str_names, gen_str_n, name);
    if (id < 0) { fprintf(stderr, "i18n %s: no resource %s\n", w, name); return 2; }
    if (is_tr) {
        snprintf(got, sizeof got, "%s", tr(id));
    } else if (is_trf) {
        TrArg a = TA_S(arg);
        tr_format(got, sizeof got, tr(id), &a, 1);
    } else {
        long long count = atoll(arg);
        char grouped[48];
        TrArg g = TA_D(count);
        tr_format(grouped, sizeof grouped, "%,d", &g, 1);
        const char *t = tr_plural(id, count);
        TrArg a = strstr(t, "$s") || strstr(t, "%s") ? TA_S(grouped) : TA_D(count);
        tr_format(got, sizeof got, t, &a, 1);
    }
    if (strcmp(got, want)) {
        fprintf(stderr, "i18n %s %s: \"%s\", expected \"%s\"\n", w, name, td_ascii(got, a1, sizeof a1),
                td_ascii(want, a2, sizeof a2));
        return 1;
    }
    return 0;
}
#endif
