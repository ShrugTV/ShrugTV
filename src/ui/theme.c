/*
 * Theme in effect (theme.h; theme.md 1, settings.md 8): the colour maths of ShrugTheme.kt, the resolver of
 * ThemeSettings.kt (skin + 17 pref_theme_* overrides in the binding order), the one-time migration of the old accent
 * list, the video theme of TvHomeTheme.kt (VideoTheme) and the live update on preference changes.
 * The skin table and the own skins (CustomSkins.kt) are in skins.c.
 *
 * Preferences are read like Android's SharedPreferences.getString(key, null): the stored text or nothing, so a key
 * that holds the default "skin" and a missing key mean the same, and keys outside the generated schema
 * (pref_custom_skins, the legacy accent keys) work too.
 */
#include "theme.h"
#include "app.h"
#include "events.h"
#include "prefs.h"
#include "reg.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- shared with skins.c (no package-private header: the file list of P08 has none) ---- */
typedef const char *(*ThemeReader)(const char *key, void *ud);
typedef struct CSkin CSkin;
const Theme *skin_by_id(const char *id);                        /* NULL when not a built-in id */
const Theme *skin_default(void);                                /* shrugtv */
const CSkin *custom_lookup(const char *json, const char *id);   /* own skin with that id in the JSON, or NULL */
const char  *cskin_id(const CSkin *s);
const char  *cskin_base(const CSkin *s);
const char  *cskin_value(const CSkin *s, const char *key);      /* NULL when the skin has no value for key */
void skins_sync(const char *custom_json);                       /* theme_custom() list from pref_custom_skins */

const char *const theme_override_keys[17] = {
    "pref_theme_accent", "pref_theme_background", "pref_theme_surface", "pref_theme_text", "pref_theme_text_muted",
    "pref_theme_live", "pref_theme_focus", "pref_theme_corners", "pref_theme_focus_style", "pref_theme_focus_scale",
    "pref_theme_border", "pref_theme_glass", "pref_theme_hero_dim", "pref_theme_background_style", "pref_theme_font",
    "pref_theme_text_scale", "pref_theme_animations"
};

#define PREF_SKIN_KEY "pref_skin"
#define PREF_CUSTOM_KEY "pref_custom_skins"
#define FROM_SKIN "skin"

Theme T;
Theme TV;

static unsigned gen = 1, shape_gen = 1, font_gen = 1;

/* ---------------------------------------------------------------- Kotlin text rules */

/* Kotlin Char.isWhitespace on one code point (Character.isWhitespace || isSpaceChar). */
static int theme_kt_ws(unsigned cp)
{
    return (cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x20) || cp == 0x85 || cp == 0xA0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
           cp == 0x3000;
}

/* One UTF-8 code point at s (n bytes); malformed bytes count as one unit that is not whitespace. */
unsigned theme_kt_utf8_at(const char *s, int *n)
{
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) { *n = 1; return u[0]; }
    if ((u[0] & 0xE0) == 0xC0 && (u[1] & 0xC0) == 0x80) { *n = 2; return (u[0] & 0x1Fu) << 6 | (u[1] & 0x3F); }
    if ((u[0] & 0xF0) == 0xE0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *n = 3;
        return (u[0] & 0x0Fu) << 12 | (u[1] & 0x3Fu) << 6 | (u[2] & 0x3F);
    }
    if ((u[0] & 0xF8) == 0xF0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *n = 4;
        return (u[0] & 0x07u) << 18 | (u[1] & 0x3Fu) << 12 | (u[2] & 0x3Fu) << 6 | (u[3] & 0x3F);
    }
    *n = 1;
    return 0xFFFD;
}

/* Kotlin trim(): [*b, *e) without leading/trailing whitespace. */
void theme_kt_trim(const char *s, const char **b, const char **e)
{
    const char *p = s, *end = s + strlen(s), *last = s;
    int n;
    while (*p && theme_kt_ws(theme_kt_utf8_at(p, &n))) p += n;
    *b = p;
    last = p;
    while (p < end) {
        unsigned cp = theme_kt_utf8_at(p, &n);
        p += n;
        if (!theme_kt_ws(cp)) last = p;
    }
    *e = last;
}

int theme_kt_blank(const char *s)
{
    const char *b, *e;
    if (!s) return 1;
    theme_kt_trim(s, &b, &e);
    return b == e;
}

/* ASCII case-insensitive equality (enum names are ASCII; Kotlin's equals(ignoreCase) on other letters is not ported) */
int theme_kt_ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
    }
    return !*a && !*b;
}

/*
 * Kotlin String.toFloatOrNull: Java's float syntax with leading/trailing chars <= ' ', optional sign, decimal or hex
 * ("0x1p3") form, optional exponent and an optional f/F/d/D suffix, "NaN" and "Infinity"; '.' only (no locale).
 */
int theme_kt_float(const char *s, float *out)
{
    if (!s) return 0;
    while (*s && (unsigned char)*s <= ' ') s++;
    size_t n = strlen(s);
    while (n && (unsigned char)s[n - 1] <= ' ') n--;
    if (!n || n > 120) return 0;
    char buf[128];
    memcpy(buf, s, n);
    buf[n] = 0;
    const char *p = buf;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    if (!strcmp(p, "NaN")) { *out = NAN; return 1; }
    if (!strcmp(p, "Infinity")) { *out = neg ? -INFINITY : INFINITY; return 1; }
    char *q = (char *)p + strlen(p);
    if (q > p && strchr("fFdD", q[-1])) *--q = 0;
    /* the forms Java accepts; anything else (inf, nan, a lone '.', hex without p exponent) fails */
    const char *c = p;
    if (c[0] == '0' && (c[1] == 'x' || c[1] == 'X')) {
        c += 2;
        int digits = 0;
        while (strchr("0123456789abcdefABCDEF", *c) && *c) { c++; digits++; }
        if (*c == '.') { c++; while (*c && strchr("0123456789abcdefABCDEF", *c)) { c++; digits++; } }
        if (!digits || (*c != 'p' && *c != 'P')) return 0;
        c++;
        if (*c == '+' || *c == '-') c++;
        if (*c < '0' || *c > '9') return 0;
        while (*c >= '0' && *c <= '9') c++;
    } else {
        int digits = 0;
        while (*c >= '0' && *c <= '9') { c++; digits++; }
        if (*c == '.') { c++; while (*c >= '0' && *c <= '9') { c++; digits++; } }
        if (!digits) return 0;
        if (*c == 'e' || *c == 'E') {
            c++;
            if (*c == '+' || *c == '-') c++;
            if (*c < '0' || *c > '9') return 0;
            while (*c >= '0' && *c <= '9') c++;
        }
    }
    if (*c) return 0;
    char *end;
    float v = strtof(p, &end);
    if (end == p) return 0;
    *out = neg ? -v : v;
    return 1;
}

/* ---------------------------------------------------------------- colour maths (theme.md 1.1) */

static double s2l(double c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
static double l2s(double c) { return c <= 0.0031308 ? 12.92 * c : 1.055 * pow(c, 1 / 2.4) - 0.055; }

static void to_lab(Argb c, double *L, double *A, double *B)
{
    double r = s2l(ARGB_R(c) / 255.0), g = s2l(ARGB_G(c) / 255.0), b = s2l(ARGB_B(c) / 255.0);
    double l = cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m = cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s = cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    *L = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
    *A = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    *B = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
}

static Uint32 chan(double v)
{
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return (Uint32)(l2s(v) * 255.0 + 0.5);    /* Compose toArgb: (v * 255 + 0.5).toInt() */
}

/* Compose's lerp(start, stop, f): interpolation in Oklab (ColorKt.lerp, ui-graphics 1.13.0). */
Argb lerp_oklab(Argb a, Argb b, float f)
{
    double L1, A1, B1, L2, A2, B2;
    to_lab(a, &L1, &A1, &B1);
    to_lab(b, &L2, &A2, &B2);
    double L = L1 + (L2 - L1) * f, A = A1 + (A2 - A1) * f, B = B1 + (B2 - B1) * f;
    double l = L + 0.3963377774 * A + 0.2158037573 * B;
    double m = L - 0.1055613458 * A - 0.0638541728 * B;
    double s = L - 0.0894841775 * A - 1.2914855480 * B;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    double r = 4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    double g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    double bb = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    double al = ARGB_A(a) / 255.0 + (ARGB_A(b) / 255.0 - ARGB_A(a) / 255.0) * f;
    Uint32 alpha = (Uint32)((al < 0 ? 0 : al > 1 ? 1 : al) * 255.0 + 0.5);
    return ARGB(alpha, chan(r) << 16 | chan(g) << 8 | chan(bb));
}

static double lum(Argb c)
{
    return 0.2126 * s2l(ARGB_R(c) / 255.0) + 0.7152 * s2l(ARGB_G(c) / 255.0) + 0.0722 * s2l(ARGB_B(c) / 255.0);
}

static double contrast(double a, double b) { return ((a > b ? a : b) + 0.05) / ((a < b ? a : b) + 0.05); }

float theme_contrast(Argb a, Argb b) { return (float)contrast(lum(a), lum(b)); }

Argb on_color(Argb fill)
{
    double l = lum(fill);
    return contrast(lum(0xFFFFFFFF), l) >= contrast(lum(0xFF111111), l) ? 0xFFFFFFFF : 0xFF111111;
}

/* ShrugTheme.parseHex: trim, drop one leading '#', 6 or 8 characters, Long.toLongOrNull(16) (a sign is allowed and
 * the low 32 bits count, like Color(Long)). 0 = ok. Unicode digits other than ASCII are not accepted (Java would). */
int parse_hex(const char *s, Argb *out)
{
    const char *b, *e;
    if (!s) return -1;
    theme_kt_trim(s, &b, &e);
    if (b < e && *b == '#') b++;
    size_t n = (size_t)(e - b);
    if (n != 6 && n != 8) return -1;
    const char *p = b;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    if (p == e) return -1;
    long long v = 0;
    for (; p < e; p++) {
        char c = *p;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    if (neg) v = -v;
    Uint32 low = (Uint32)((unsigned long long)v & 0xFFFFFFFFull);
    *out = n == 6 ? (0xFF000000u | low) : low;
    return 0;
}

void to_hex(Argb c, char out[10]) { snprintf(out, 10, "#%06X", (unsigned)(c & 0xFFFFFF)); }

Uint8 glass_a(float a)
{
    float v = a * T.s.glass;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return (Uint8)(v * 255.0f + 0.5f);
}

Argb glass(float a) { return ARGB(glass_a(a), T.c.ink); }
float rad(float radius_dp) { return radius_dp * 2.0f * T.s.cornerScale; }
int sp_px(float sp) { return (int)lroundf(sp * 2.0f * T.s.textScale); }

/* TvHomeTheme.luminanceIsLight: on the gamma-encoded components, not linear */
/* Oklab -> sRGB of lerp_oklab's tail (kept apart so lerp_oklab stays the measured Compose copy) */
static Argb from_lab(double L, double A, double B, Uint32 alpha)
{
    double l = L + 0.3963377774 * A + 0.2158037573 * B;
    double m = L - 0.1055613458 * A - 0.0638541728 * B;
    double s = L - 0.0894841775 * A - 1.2914855480 * B;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    double r = 4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    double g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    double bb = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    return ARGB(alpha, chan(r) << 16 | chan(g) << 8 | chan(bb));
}

/* ---------------------------------------------------------------- tinted greys */

#define TINT_K 0.04                   /* the share of the accent's a/b a grey takes; its lightness stays */
#define PREF_TINT_KEY "pref_tint_neutrals"

static ThemeColors resolved;          /* T.c as resolved and tinted to the skin's accent (what EV_THEME compares) */
static ThemeColors untinted;          /* the same before any tint */
static Argb stream_hue;               /* the stream accent the surfaces follow (theme_stream_tint), 0 = none */
static int tint_on;

/* n with TINT_K of toward's Oklab a/b, same L and alpha */
Argb theme_tint_one(Argb n, Argb toward)
{
    double L, A, B, L2, A2, B2;
    to_lab(n, &L, &A, &B);
    to_lab(toward, &L2, &A2, &B2);
    return from_lab(L, A + (A2 - A) * TINT_K, B + (B2 - B) * TINT_K, ARGB_A(n));
}

/* the greys of c from src towards toward: background (with chatSide) only when bg, then surfaces and muted text */
static void tint_colors(ThemeColors *c, const ThemeColors *src, Argb toward, int bg)
{
    if (bg) {
        c->background = theme_tint_one(src->background, toward);
        c->chatSide = theme_tint_one(src->chatSide, toward);
    }
    c->surface = theme_tint_one(src->surface, toward);
    c->surfaceHigh = theme_tint_one(src->surfaceHigh, toward);
    c->placeholder = theme_tint_one(src->placeholder, toward);
    c->textMuted = theme_tint_one(src->textMuted, toward);
    c->textMedium = theme_tint_one(src->textMedium, toward);
}

static int is_light(Argb bg)
{
    return 0.2126f * (ARGB_R(bg) / 255.0f) + 0.7152f * (ARGB_G(bg) / 255.0f) + 0.0722f * (ARGB_B(bg) / 255.0f) > 0.5f;
}

/* ---------------------------------------------------------------- the with* helpers of ShrugTheme.kt */

static void with_accent(Theme *t, Argb c)
{
    t->c.accent = c;
    t->c.accentLight = lerp_oklab(c, t->c.text, 0.4f);
    t->c.accentSoft = lerp_oklab(c, t->c.textMuted, 0.3f);
    t->c.onAccent = on_color(c);
}

static void with_background(Theme *t, Argb c)
{
    t->c.background = c;
    t->c.chatSide = lerp_oklab(c, t->c.surface, 0.25f);
}

static void with_surface(Theme *t, Argb c)
{
    t->c.surface = c;
    t->c.surfaceHigh = lerp_oklab(c, t->c.text, 0.04f);
    t->c.placeholder = lerp_oklab(c, t->c.text, 0.07f);
}

static void with_text(Theme *t, Argb c)
{
    t->c.text = c;
    t->c.textMedium = lerp_oklab(t->c.textMuted, c, 0.6f);
}

static void with_text_muted(Theme *t, Argb c)
{
    t->c.textMuted = c;
    t->c.textMedium = lerp_oklab(c, t->c.text, 0.6f);
}

/* ---------------------------------------------------------------- resolve (ThemeSettings.resolve) */

/* own(key): the reader's value unless blank or "skin" */
static const char *own(ThemeReader rd, void *ud, const char *key)
{
    const char *v = rd(key, ud);
    return v && !theme_kt_blank(v) && strcmp(v, FROM_SKIN) ? v : NULL;
}

static int color_of(ThemeReader rd, void *ud, const char *key, Argb *c)
{
    const char *v = own(rd, ud, key);
    return v && parse_hex(v, c) == 0;
}

static float number(ThemeReader rd, void *ud, const char *key, float lo, float hi, float skin)
{
    float f;
    const char *v = own(rd, ud, key);
    return v && theme_kt_float(v, &f) && f >= lo && f <= hi ? f : skin;
}

static int enum_of(ThemeReader rd, void *ud, const char *key, const char *const *names, int n, int skin)
{
    const char *v = own(rd, ud, key);
    for (int i = 0; v && i < n; i++)
        if (theme_kt_ieq(v, names[i])) return i;
    return skin;
}

static const char *const FOCUS_NAMES[] = { "BORDER", "GLOW", "SCALE" };
static const char *const BG_NAMES[] = { "SOLID", "GRADIENT", "TINT" };
static const char *const FONT_NAMES[] = { "INTER", "SANS", "SERIF", "MONO" };

static int system_still;          /* theme_system_still */

static void resolve_plain(ThemeReader rd, void *ud, Theme *out)
{
    const Theme *base = skin_by_id(rd(PREF_SKIN_KEY, ud));
    Theme t = *(base ? base : skin_default());
    Argb c;
    if (color_of(rd, ud, "pref_theme_background", &c)) with_background(&t, c);
    if (color_of(rd, ud, "pref_theme_surface", &c)) with_surface(&t, c);
    if (color_of(rd, ud, "pref_theme_text", &c)) with_text(&t, c);
    if (color_of(rd, ud, "pref_theme_text_muted", &c)) with_text_muted(&t, c);
    if (color_of(rd, ud, "pref_theme_accent", &c)) with_accent(&t, c);
    if (color_of(rd, ud, "pref_theme_live", &c)) t.c.live = c;
    if (color_of(rd, ud, "pref_theme_focus", &c)) t.c.focus = c;

    ThemeStyle s = t.s;
    t.s.cornerScale = number(rd, ud, "pref_theme_corners", 0.0f, 3.0f, s.cornerScale);
    t.s.focusStyle = (FocusStyle)enum_of(rd, ud, "pref_theme_focus_style", FOCUS_NAMES, 3, s.focusStyle);
    t.s.focusScale = number(rd, ud, "pref_theme_focus_scale", 1.0f, 1.2f, s.focusScale);
    t.s.borderWidth = number(rd, ud, "pref_theme_border", 0.0f, 6.0f, s.borderWidth);
    t.s.glass = number(rd, ud, "pref_theme_glass", 0.0f, 2.0f, s.glass);
    t.s.heroDim = number(rd, ud, "pref_theme_hero_dim", 0.4f, 1.2f, s.heroDim);
    t.s.background = (BackgroundStyle)enum_of(rd, ud, "pref_theme_background_style", BG_NAMES, 3, s.background);
    t.s.font = (FontChoice)enum_of(rd, ud, "pref_theme_font", FONT_NAMES, 4, s.font);
    t.s.textScale = number(rd, ud, "pref_theme_text_scale", 0.8f, 1.4f, s.textScale);
    /* on, off ("Reduced": no cross-fades), none ("Off": nothing moves) */
    const char *an = own(rd, ud, "pref_theme_animations");
    t.s.still = an ? !strcmp(an, "none") : s.still || system_still;
    t.s.animations = t.s.still || (an && !strcmp(an, "off")) ? 0 : an && !strcmp(an, "on") ? 1 : s.animations;
    t.light = is_light(t.c.background);
    t.on_live = on_color(t.c.live);
    *out = t;
}

typedef struct { ThemeReader rd; void *ud; const CSkin *cs; } Layered;

/* resolve's reader for an own skin: pref_skin is its base; an own value wins over the skin's stored value */
static const char *layered(const char *key, void *ud)
{
    const Layered *l = ud;
    if (!strcmp(key, PREF_SKIN_KEY)) return cskin_base(l->cs);
    const char *v = own(l->rd, l->ud, key);
    return v ? v : cskin_value(l->cs, key);
}

/* Skin plus overrides from any reader; an own skin layers its values below the reader's (resolve, L78-L91). */
void theme_resolve_with(ThemeReader rd, void *ud, Theme *out)
{
    const char *skin = rd(PREF_SKIN_KEY, ud);
    const CSkin *cs = skin && !strncmp(skin, "custom_", 7) ? custom_lookup(rd(PREF_CUSTOM_KEY, ud), skin) : NULL;
    if (cs) {
        Layered l = { rd, ud, cs };
        resolve_plain(layered, &l, out);
        snprintf(out->id, sizeof out->id, "%s", cskin_id(cs));
        return;
    }
    resolve_plain(rd, ud, out);
}

/* ---- readers ---- */

static const char *pref_reader(const char *key, void *ud)
{
    (void)ud;
    int is_bool = 0;
    const char *s = NULL;
    if (!prefs_raw_get(key, &is_bool, NULL, &s) || is_bool) return NULL;
    return s;
}

typedef struct { const char *skin; const char *const *kv; int n; } KvReader;

static const char *kv_reader(const char *key, void *ud)
{
    const KvReader *k = ud;
    if (!strcmp(key, PREF_SKIN_KEY)) return k->skin;
    if (!strcmp(key, PREF_CUSTOM_KEY)) return pref_reader(key, NULL);
    for (int i = k->n - 1; i >= 0; i--)
        if (k->kv[2 * i] && !strcmp(k->kv[2 * i], key)) return k->kv[2 * i + 1];
    return NULL;
}

int theme_resolve(const char *skin_id, const char *const *override_kv, int n_pairs, Theme *out)
{
    KvReader k = { skin_id, override_kv, override_kv ? n_pairs : 0 };
    if (!out) return -1;
    theme_resolve_with(kv_reader, &k, out);
    return 0;
}

/* ---------------------------------------------------------------- the theme in effect */

/* VideoTheme: on a light skin the player keeps the default skin's dark colours with this theme's accent, id and
 * style (TvHomeTheme.kt L159-L172) */
static void video_theme(const Theme *t, Theme *out)
{
    if (!t->light) { *out = *t; return; }
    Theme v = *skin_default();
    with_accent(&v, t->c.accent);
    memcpy(v.id, t->id, sizeof v.id);
    memcpy(v.name, t->name, sizeof v.name);
    v.s = t->s;
    v.light = 0;
    v.on_live = on_color(v.c.live);
    *out = v;
}

static int same_style(const ThemeStyle *a, const ThemeStyle *b)
{
    return a->cornerScale == b->cornerScale && a->focusScale == b->focusScale && a->borderWidth == b->borderWidth &&
           a->glass == b->glass && a->heroDim == b->heroDim && a->textScale == b->textScale &&
           a->focusStyle == b->focusStyle && a->background == b->background && a->font == b->font &&
           a->animations == b->animations && a->still == b->still;
}

/* The stream's surfaces over the resolved colours (theme_stream_tint); 1 = T.c changed */
static int apply_stream_tint(void)
{
    ThemeColors c = resolved;
    if (tint_on && stream_hue) tint_colors(&c, &untinted, stream_hue, 0);
    if (!memcmp(&c, &T.c, sizeof c)) return 0;
    T.c = c;
    video_theme(&T, &TV);
    return 1;
}

void theme_reload(void)
{
    Theme t;
    skins_sync(pref_reader(PREF_CUSTOM_KEY, NULL));
    theme_resolve_with(pref_reader, NULL, &t);
    /* the default counts too (on since): the raw store alone left a fresh install untinted */
    int is_bool = 0, b = 0;
    tint_on = prefs_raw_get(PREF_TINT_KEY, &is_bool, &b, NULL) ? is_bool && b : 1;   /* settings.xml default true */
    untinted = t.c;
    if (tint_on) tint_colors(&t.c, &untinted, t.c.accent, 1);
    int changed = memcmp(&t.c, &resolved, sizeof t.c) || !same_style(&t.s, &T.s) || strcmp(t.id, T.id) ||
                  strcmp(t.name, T.name);
    if (t.s.cornerScale != T.s.cornerScale || t.s.borderWidth != T.s.borderWidth) shape_gen++;
    if (t.s.font != T.s.font || t.s.textScale != T.s.textScale) font_gen++;
    resolved = t.c;
    T = t;
    T.page_top = t.c.surface;
    video_theme(&T, &TV);
    apply_stream_tint();
    if (changed) {
        gen++;
        app_emit(EV_THEME, 0, NULL, NULL);
        app_dirty();
    }
}

/*: with pref_tint_neutrals the surfaces and the muted text follow the stream accent c (0 = back to
 * the skin's accent); the background keeps the skin's tint, its gradients are baked per colour (backdrop.c, shade.c).
 * Once per change of c, not per frame: bumps theme_gen (cached layers redraw) without EV_THEME. */
void theme_stream_tint(Argb c)
{
    if (c == stream_hue) return;
    stream_hue = c;
    if (apply_stream_tint()) {
        gen++;
        app_dirty();
    }
}

unsigned theme_gen(void) { return gen; }
unsigned theme_shape_gen(void) { return shape_gen; }
unsigned theme_font_gen(void) { return font_gen; }

int theme_override_count(void)
{
    int n = 0;
    for (int i = 0; i < 17; i++) {
        const char *v = pref_reader(theme_override_keys[i], NULL);
        if (v && !theme_kt_blank(v) && strcmp(v, FROM_SKIN)) n++;
    }
    return n;
}

void theme_reset_overrides(void)
{
    prefs_batch_begin();
    for (int i = 0; i < 17; i++) prefs_raw_remove(theme_override_keys[i]);
    prefs_batch_end();
    theme_reload();
}

/* ThemeSettings.pickSkin: a new skin starts clean (all overrides removed); an unknown id becomes shrugtv.
 * Not in theme.h v1 (cr_P08.md 1). */
void theme_pick_skin(const char *id)
{
    const Theme *b = skin_by_id(id);
    prefs_batch_begin();
    for (int i = 0; i < 17; i++) prefs_raw_remove(theme_override_keys[i]);
    prefs_raw_set_str(PREF_SKIN_KEY, id && !strncmp(id, "custom_", 7) ? id : (b ? b : skin_default())->id);
    prefs_batch_end();
    theme_reload();
}

/* ThemeSettings.migratedAccent: the override for an old accent index (0..6 without 2), NULL otherwise */
const char *theme_migrated_accent(const char *old_index, int has_new_value)
{
    static const char *const OLD[7] = { "#DB002C", "#005FDB", NULL, "#0BDB00", "#B3005F", "#DB5800", "#FECF01" };
    if (has_new_value || !old_index || !*old_index) return NULL;
    /* Kotlin toIntOrNull: optional sign, decimal digits only */
    const char *p = old_index;
    int neg = 0;
    long long v = 0;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    if (!*p) return NULL;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return NULL;
        v = v * 10 + (*p - '0');
        if (v > 1000) return NULL;
    }
    if (neg) v = -v;
    return v >= 0 && v < 7 ? OLD[v] : NULL;
}

/* ThemeSettings.migrate (L146-L159): once, when an old key exists */
static void migrate(void)
{
    const char *old = NULL;
    int is_bool = 0, has_old = prefs_raw_get("prefs_accent_color", &is_bool, NULL, &old);
    int has_theme = prefs_raw_get("prefs_theme_color", NULL, NULL, NULL);
    if (!has_old && !has_theme) return;
    char keep[32] = "";
    if (has_old && !is_bool && old) snprintf(keep, sizeof keep, "%s", old);
    const char *hex = theme_migrated_accent(keep, prefs_raw_get("pref_theme_accent", NULL, NULL, NULL));
    prefs_batch_begin();
    if (hex) prefs_raw_set_str("pref_theme_accent", hex);
    prefs_raw_remove("prefs_accent_color");
    prefs_raw_remove("prefs_theme_color");
    prefs_batch_end();
}

static int listening;

void theme_system_still(int on)
{
    if (on == system_still) return;
    system_still = on;
    if (listening) theme_reload();
}

static void on_pref(const char *key, void *ud)
{
    (void)ud;
    if (!key || !strcmp(key, "*") || !strcmp(key, PREF_SKIN_KEY) || !strcmp(key, PREF_CUSTOM_KEY) ||
        !strncmp(key, "pref_theme_", 11) || !strcmp(key, PREF_TINT_KEY))
        theme_reload();
}

int theme_init(void)
{
    T = *skin_default();
    TV = T;
    resolved = untinted = T.c;
    migrate();
    theme_reload();
    if (!listening) listening = prefs_listen("", on_pref, NULL);
    return 0;
}
REGISTER_INIT(theme_init, INIT_THEME);
