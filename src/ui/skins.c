/*
 * The ten ready-made skins (ShrugTheme.kt Skins, theme.md 1.3) and own skins (CustomSkins.kt, theme.md 1.6).
 *
 * Built-ins: the table below (Compose-measured derived colours). Theme.name of a built-in is its id: the display
 * names are Android strings (S_skin_<id>), the UI translates them.
 *
 * Own skins live as JSON in pref_custom_skins, written exactly as Gson writes List<CustomSkin> (id, name, base,
 * values) so both apps and the companion read each other's lists. Parsing follows Gson + CustomSkins.parse: an entry
 * with a bad id or an empty name is dropped, an unknown base becomes shrugtv, invalid values are dropped, at most 10
 * entries; anything Gson would throw on (a non-object entry, "values" that is no object, a null id/name/base) empties
 * the whole list, as Android's catch-all does.
 */
#include "theme.h"
#include "clock.h"
#include "jw.h"
#include "prefs.h"
#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- from theme.c ---- */
typedef const char *(*ThemeReader)(const char *key, void *ud);
extern const char *const theme_override_keys[17];
void theme_resolve_with(ThemeReader rd, void *ud, Theme *out);
void theme_pick_skin(const char *id);
int  theme_kt_float(const char *s, float *out);
int  theme_kt_blank(const char *s);
int  theme_kt_ieq(const char *a, const char *b);
void theme_kt_trim(const char *s, const char **b, const char **e);
unsigned theme_kt_utf8_at(const char *s, int *n);

#define CUSTOM_MAX 10
#define CUSTOM_PREFIX "custom_"
#define FORMAT_TAG "shrugtv_theme"
#define NAME_MAX_UNITS 40
#define PREF_CUSTOM_KEY "pref_custom_skins"
#define PREF_SKIN_KEY "pref_skin"

/* ---------------------------------------------------------------- built-in skins */

/*
 * Skins.all in Android's order. shrugtv is ShrugTheme.kt L137-L155 literally. The other nine are ShrugTheme.of(...)
 * (L157-L175): base colours as written there, and the derived ones (surfaceHigh, textMedium, accentLight, accentSoft,
 * onAccent, placeholder, chatSide) as Compose computes them - measured on 2026-12-01 by running ColorKt.lerp of
 * ui-graphics 1.13.0 (the app's BOM 2026.11.01) on the JVM. lerp_oklab reproduces them within 1 per channel (7 of 54
 * differ by 1: Compose uses fastCbrt and half-float Oklab components); tests/test_skins.c checks both.
 */
#define STYLE(corner, fscale, border, glass_, dim, tscale, fstyle, bg, font)     { corner, fscale, border, glass_, dim, tscale, fstyle, bg, font, 1 }
#define DEF STYLE(1.0f, 1.08f, 2.0f, 1.0f, 1.0f, 1.0f, FOCUS_BORDER, BG_SOLID, FONT_INTER)

/* background, surface, surfaceHigh, text, textMuted, textMedium, accent, accentLight, accentSoft, onAccent, live,
 * focus, placeholder, chatSide, ink */
static const Theme SKINS[10] = {
    { "shrugtv", "shrugtv",
      { 0xFF0B0B0E, 0xFF17171C, 0xFF1F1F25, 0xFFEFEFF1, 0xFFADADB8, 0xFFDEDEE3, 0xFF9147FF, 0xFFBF94FF,
        0xFF9F7AEA, 0xFFFFFFFF, 0xFFE91916, 0xFFFFFFFF, 0xFF26262E, 0xFF0E0E10, 0xFFFFFFFF }, DEF, 0 },
    { "oled", "oled",
      { 0xFF000000, 0xFF0E0E0E, 0xFF151515, 0xFFF2F2F2, 0xFFA6A6A6, 0xFFD3D3D3, 0xFF9147FF, 0xFFB495FF,
        0xFF956DE7, 0xFFFFFFFF, 0xFFE91916, 0xFFFFFFFF, 0xFF1A1A1A, 0xFF000000, 0xFFFFFFFF },
      STYLE(1.0f, 1.08f, 2.0f, 0.5f, 1.1f, 1.0f, FOCUS_BORDER, BG_SOLID, FONT_INTER), 0 },
    { "twitch", "twitch",
      { 0xFF0E0E10, 0xFF18181B, 0xFF1F1F22, 0xFFEFEFF1, 0xFFADADB8, 0xFFD4D4DA, 0xFF9147FF, 0xFFB393FE,
        0xFF976FEC, 0xFFFFFFFF, 0xFFEB0400, 0xFFFFFFFF, 0xFF242427, 0xFF101013, 0xFFFFFFFF },
      STYLE(0.4f, 1.04f, 2.0f, 1.0f, 1.0f, 1.0f, FOCUS_BORDER, BG_SOLID, FONT_INTER), 0 },
    { "nord", "nord",
      { 0xFF2E3440, 0xFF3B4252, 0xFF414858, 0xFFECEFF4, 0xFFB8C0CE, 0xFFD7DCE5, 0xFF88C0D0, 0xFFB1D3DE,
        0xFF97C0CF, 0xFF111111, 0xFFBF616A, 0xFFECEFF4, 0xFF464D5C, 0xFF313744, 0xFFFFFFFF },
      STYLE(1.6f, 1.08f, 2.0f, 1.0f, 1.0f, 1.0f, FOCUS_BORDER, BG_GRADIENT, FONT_SANS), 0 },
    { "dracula", "dracula",
      { 0xFF21222C, 0xFF282A36, 0xFF2F313D, 0xFFF8F8F2, 0xFFB4B8D4, 0xFFDCDEE6, 0xFFFF79C6, 0xFFFFAFD8,
        0xFFEC8FCA, 0xFF111111, 0xFFFF5555, 0xFF50FA7B, 0xFF343642, 0xFF23242E, 0xFFFFFFFF },
      STYLE(1.0f, 1.08f, 2.0f, 1.0f, 1.0f, 1.0f, FOCUS_GLOW, BG_SOLID, FONT_INTER), 0 },
    { "sunset", "sunset",
      { 0xFF1A0F0C, 0xFF2A1712, 0xFF311E19, 0xFFFFF1E6, 0xFFD1B2A2, 0xFFECD7CA, 0xFFFF7A45, 0xFFFFAC89,
        0xFFF38D65, 0xFF111111, 0xFFFF3B30, 0xFFFFD1B3, 0xFF37231E, 0xFF1E110D, 0xFFFFFFFF },
      STYLE(1.6f, 1.08f, 2.0f, 1.0f, 1.0f, 1.0f, FOCUS_BORDER, BG_TINT, FONT_INTER), 0 },
    { "ocean", "ocean",
      { 0xFF08161C, 0xFF0F2630, 0xFF162D37, 0xFFE6F7FA, 0xFF9CC0C8, 0xFFC8E1E6, 0xFF1FC8B8, 0xFF87DBD2,
        0xFF5AC6BD, 0xFF111111, 0xFFFF5A5F, 0xFF7FF0E6, 0xFF1C323C, 0xFF0A1A21, 0xFFFFFFFF },
      STYLE(1.0f, 1.08f, 2.0f, 1.0f, 1.0f, 1.0f, FOCUS_GLOW, BG_GRADIENT, FONT_INTER), 0 },
    { "retro", "retro",
      { 0xFF000000, 0xFF0A140A, 0xFF0D1B0D, 0xFF33FF66, 0xFF2BC452, 0xFF30E75E, 0xFF33FF66, 0xFF33FF66,
        0xFF30ED60, 0xFF111111, 0xFFFF3333, 0xFF33FF66, 0xFF0F2110, 0xFF000000, 0xFF33FF66 },
      STYLE(0.0f, 1.03f, 2.0f, 0.6f, 1.0f, 1.0f, FOCUS_BORDER, BG_SOLID, FONT_MONO), 0 },
    { "light", "light",
      { 0xFFF2F2F5, 0xFFFFFFFF, 0xFFF4F4F4, 0xFF141418, 0xFF55555F, 0xFF2C2C33, 0xFF7B3FE4, 0xFF4E318B,
        0xFF6E4DBC, 0xFFFFFFFF, 0xFFD3120F, 0xFF141418, 0xFFECECEC, 0xFFF5F5F8, 0xFF141418 },
      STYLE(1.0f, 1.08f, 2.0f, 0.7f, 1.0f, 1.0f, FOCUS_BORDER, BG_SOLID, FONT_INTER), 1 },
    { "contrast", "contrast",
      { 0xFF000000, 0xFF101010, 0xFF171717, 0xFFFFFFFF, 0xFFE0E0E0, 0xFFF3F3F3, 0xFFFFD400, 0xFFFFE792,
        0xFFF6D973, 0xFF111111, 0xFFFF4040, 0xFFFFD400, 0xFF1D1D1D, 0xFF000000, 0xFFFFFFFF },
      STYLE(1.0f, 1.1f, 4.0f, 0.6f, 1.0f, 1.1f, FOCUS_BORDER, BG_SOLID, FONT_INTER), 0 },
};

int theme_skin_count(void) { return 10; }

const Theme *theme_skin(int i) { return i >= 0 && i < 10 ? &SKINS[i] : NULL; }

const Theme *skin_default(void) { return theme_skin(0); }

/* Skins.byId without the fallback */
const Theme *skin_by_id(const char *id)
{
    for (int i = 0; id && i < 10; i++)
        if (!strcmp(SKINS[i].id, id)) return &SKINS[i];
    return NULL;
}

/* ---------------------------------------------------------------- own skins: model */

struct CSkin {
    char id[128];
    char name[176];          /* 40 UTF-16 units, UTF-8 */
    char base[16];
    int nv;
    char key[17][32];
    char val[17][64];
};
typedef struct CSkin CSkin;

typedef struct { CSkin v[CUSTOM_MAX]; int n; } CList;

const char *cskin_id(const CSkin *s) { return s->id; }
const char *cskin_base(const CSkin *s) { return s->base; }

const char *cskin_value(const CSkin *s, const char *key)
{
    for (int i = 0; i < s->nv; i++)
        if (!strcmp(s->key[i], key)) return s->val[i];
    return NULL;
}

/* Kotlin LinkedHashMap put: an existing key keeps its place */
static void cs_put(CSkin *s, const char *key, const char *val)
{
    int i = 0;
    while (i < s->nv && strcmp(s->key[i], key)) i++;
    if (i == s->nv) {
        if (s->nv >= 17) return;
        snprintf(s->key[i], sizeof s->key[i], "%s", key);
        s->nv++;
    }
    snprintf(s->val[i], sizeof s->val[i], "%s", val);
}

static int is_override(const char *key)
{
    for (int i = 0; i < 17; i++)
        if (!strcmp(theme_override_keys[i], key)) return 1;
    return 0;
}

/* CustomSkins.valid: something ThemeSettings.resolve accepts for key ("skin" counts as nothing) */
int custom_value_valid(const char *key, const char *value)
{
    static const char *const FOCUS[] = { "BORDER", "GLOW", "SCALE" }, *const BG[] = { "SOLID", "GRADIENT", "TINT" },
                             *const FONT[] = { "INTER", "SANS", "SERIF", "MONO" };
    if (!key || !value || !is_override(key) || !strcmp(value, "skin")) return 0;
    if (strlen(value) >= 64) return 0;     /* longer than any value the port stores (kept out, not truncated) */
    float n;
    int num = theme_kt_float(value, &n);
    Argb c;
    if (!strcmp(key, "pref_theme_accent") || !strcmp(key, "pref_theme_background") ||
        !strcmp(key, "pref_theme_surface") || !strcmp(key, "pref_theme_text") ||
        !strcmp(key, "pref_theme_text_muted") || !strcmp(key, "pref_theme_live") || !strcmp(key, "pref_theme_focus"))
        return parse_hex(value, &c) == 0;
    if (!strcmp(key, "pref_theme_corners")) return num && n >= 0.0f && n <= 3.0f;
    if (!strcmp(key, "pref_theme_focus_scale")) return num && n >= 1.0f && n <= 1.2f;
    if (!strcmp(key, "pref_theme_border")) return num && n >= 0.0f && n <= 6.0f;
    if (!strcmp(key, "pref_theme_glass")) return num && n >= 0.0f && n <= 2.0f;
    if (!strcmp(key, "pref_theme_hero_dim")) return num && n >= 0.4f && n <= 1.2f;
    if (!strcmp(key, "pref_theme_text_scale")) return num && n >= 0.8f && n <= 1.4f;
    const char *const *names = NULL;
    int count = 0;
    if (!strcmp(key, "pref_theme_focus_style")) names = FOCUS, count = 3;
    else if (!strcmp(key, "pref_theme_background_style")) names = BG, count = 3;
    else if (!strcmp(key, "pref_theme_font")) names = FONT, count = 4;
    for (int i = 0; i < count; i++)
        if (theme_kt_ieq(value, names[i])) return 1;
    if (!strcmp(key, "pref_theme_animations")) return !strcmp(value, "on") || !strcmp(value, "off") || !strcmp(value, "none");
    return 0;
}

/* CustomSkins.cleanName: trim, drop chars below ' ', at most 40 UTF-16 units, empty = invalid (0). A surrogate pair
 * that would be cut in half by the 40th unit is left out whole (Kotlin's take would keep half of it). */
int custom_clean_name(const char *name, char *out, size_t n)
{
    const char *b, *e;
    size_t o = 0;
    int units = 0, len;
    if (!name || !n) return 0;
    theme_kt_trim(name, &b, &e);
    while (b < e) {
        unsigned cp = theme_kt_utf8_at(b, &len);
        if (cp >= 0x20) {
            int u = cp > 0xFFFF ? 2 : 1;
            if (units + u > NAME_MAX_UNITS) break;
            if (o + (size_t)len + 1 > n) break;
            memcpy(out + o, b, (size_t)len);
            o += (size_t)len;
            units += u;
        }
        b += len;
    }
    out[o] = 0;
    return o > 0;
}

/* ---------------------------------------------------------------- own skins: Gson reading */

/* A number's source text (Gson's LazilyParsedNumber keeps it); sj.c before P06's v1 has only the value, then the
 * shortest text that reads back to it. The buffer holds the last result. */
static const char *num_text(const Sj *v)
{
    static char buf[40];
    if (v->str) return v->str;
    snprintf(buf, sizeof buf, "%.15g", v->num);
    if (strtod(buf, NULL) != v->num) snprintf(buf, sizeof buf, "%.17g", v->num);
    return buf;
}

/* JsonElement.getAsString: strings, numbers (their source text), booleans; an array with exactly one element
 * gives that element's; null, objects and other arrays throw (-1). */
static int g_str(const Sj *v, const char **out)
{
    if (!v) return -1;
    switch (v->type) {
    case SJ_STR: *out = v->str ? v->str : ""; return 0;
    case SJ_NUM: *out = num_text(v); return 0;
    case SJ_BOOL: *out = v->num != 0 ? "true" : "false"; return 0;
    case SJ_ARR: return sj_len(v) == 1 ? g_str(sj_at(v, 0), out) : -1;
    default: return -1;
    }
}

static int g_primitive(const Sj *v) { return v && (v->type == SJ_STR || v->type == SJ_NUM || v->type == SJ_BOOL); }

/* the last member with that key (Gson; sj_get before P06's v1 returned the first) */
static const Sj *get_last(const Sj *o, const char *key)
{
    const Sj *r = NULL;
    for (const Sj *m = o ? o->child : NULL; m; m = m->next)
        if (m->key && !strcmp(m->key, key)) r = m;
    return r;
}

/* CustomSkins.fromJson: 1 = skin, 0 = dropped, -1 = Gson threw (the whole list is lost) */
static int from_json(const Sj *o, const char *id_override, CSkin *s)
{
    const char *id, *name, *base;
    memset(s, 0, sizeof *s);
    if (id_override) id = id_override;
    else {
        const Sj *v = get_last(o, "id");
        if (!v) return 0;
        if (g_str(v, &id)) return -1;
    }
    if (strncmp(id, CUSTOM_PREFIX, 7) || strlen(id) >= sizeof s->id) return 0;
    snprintf(s->id, sizeof s->id, "%s", id);
    const Sj *nv = get_last(o, "name");
    if (!nv) return 0;
    if (g_str(nv, &name)) return -1;
    if (!custom_clean_name(name, s->name, sizeof s->name)) return 0;
    const Sj *bv = get_last(o, "base");
    base = NULL;
    if (bv && g_str(bv, &base)) return -1;
    snprintf(s->base, sizeof s->base, "%s", base && skin_by_id(base) ? base : "shrugtv");
    const Sj *vals = get_last(o, "values");
    if (vals) {
        if (vals->type != SJ_OBJ) return -1;
        for (const Sj *m = vals->child; m; m = m->next) {
            int seen = 0;
            for (const Sj *p = vals->child; p != m; p = p->next)
                if (!strcmp(p->key, m->key)) { seen = 1; break; }
            if (seen) continue;
            const Sj *last = m;                        /* Gson keeps the first place and the last value */
            for (const Sj *q = m->next; q; q = q->next)
                if (!strcmp(q->key, m->key)) last = q;
            const char *val;
            if (g_primitive(last) && !g_str(last, &val) && custom_value_valid(m->key, val)) cs_put(s, m->key, val);
        }
    }
    return 1;
}

/* CustomSkins.parse */
static void parse_list(const char *json, CList *out)
{
    out->n = 0;
    if (!json || theme_kt_blank(json)) return;
    Sj *root = sj_parse(json);
    if (!root || root->type != SJ_ARR) { sj_free(root); return; }
    CList tmp;
    tmp.n = 0;
    for (const Sj *e = root->child; e; e = e->next) {
        CSkin s;
        if (e->type != SJ_OBJ) { tmp.n = 0; sj_free(root); return; }
        int r = from_json(e, NULL, &s);
        if (r < 0) { sj_free(root); return; }
        if (r > 0 && tmp.n < CUSTOM_MAX) tmp.v[tmp.n++] = s;
    }
    sj_free(root);
    *out = tmp;
}

/* parsed once per distinct text */
static char *cache_json;
static CList cache;

static const CList *list_of(const char *json)
{
    static const CList empty;
    if (!json) return &empty;
    if (cache_json && !strcmp(cache_json, json)) return &cache;
    free(cache_json);
    size_t l = strlen(json);
    cache_json = malloc(l + 1);
    if (!cache_json) return &empty;
    memcpy(cache_json, json, l + 1);
    parse_list(json, &cache);
    return &cache;
}

const CSkin *custom_lookup(const char *json, const char *id)
{
    const CList *l = list_of(json);
    for (int i = 0; id && i < l->n; i++)
        if (!strcmp(l->v[i].id, id)) return &l->v[i];
    return NULL;
}

/* ---------------------------------------------------------------- own skins: Gson writing */

static void write_skin(JsonW *w, const CSkin *s, int with_id)
{
    jw_obj(w);
    if (with_id) jw_kstr(w, "id", s->id);
    jw_kstr(w, "name", s->name);
    jw_kstr(w, "base", s->base);
    jw_key(w, "values");
    jw_obj(w);
    for (int i = 0; i < s->nv; i++) jw_kstr(w, s->key[i], s->val[i]);
    jw_end(w);
    jw_end(w);
}

/* CustomSkins.toJson; the caller frees */
static char *list_json(const CList *l)
{
    JsonW w;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < l->n; i++) write_skin(&w, &l->v[i], 1);
    jw_end(&w);
    return jw_take(&w, NULL);
}

/* ---------------------------------------------------------------- tiles (theme_custom) */

static Theme tiles[CUSTOM_MAX];
static char tile_names[CUSTOM_MAX][sizeof(((CSkin *)0)->name)];
static int n_tiles;

static const char *tile_reader(const char *key, void *ud)
{
    const CSkin *s = ud;
    return !strcmp(key, PREF_SKIN_KEY) ? s->base : cskin_value(s, key);
}

/* CustomSkins.theme(s) for each skin of the list in pref_custom_skins (theme.c calls it on every reload) */
void skins_sync(const char *custom_json)
{
    const CList *l = list_of(custom_json);
    n_tiles = 0;
    for (int i = 0; i < l->n; i++) {
        snprintf(tile_names[n_tiles], sizeof tile_names[n_tiles], "%s", l->v[i].name);
        Theme *t = &tiles[n_tiles++];
        theme_resolve_with(tile_reader, (void *)&l->v[i], t);
        snprintf(t->id, sizeof t->id, "%s", l->v[i].id);
        /* the name up to the last whole code point that fits */
        size_t k = 0, len = strlen(l->v[i].name);
        while (k < len) {
            int n;
            theme_kt_utf8_at(l->v[i].name + k, &n);
            if (k + (size_t)n >= sizeof t->name) break;
            k += (size_t)n;
        }
        memcpy(t->name, l->v[i].name, k);
        t->name[k] = 0;
    }
}

int theme_custom_count(void) { return n_tiles; }
const Theme *theme_custom(int i) { return i >= 0 && i < n_tiles ? &tiles[i] : NULL; }

/* The whole name of own skin i (Theme.name holds 47 bytes; a name of 40 UTF-16 units needs up to 160). Not in
 * theme.h v1 (cr_P08.md 1). */
const char *theme_custom_name(int i)
{
    return i >= 0 && i < n_tiles ? tile_names[i] : NULL;
}

/* ---------------------------------------------------------------- prefs side */

static const char *pref_get(const char *key)
{
    int is_bool = 0;
    const char *s = NULL;
    return prefs_raw_get(key, &is_bool, NULL, &s) && !is_bool ? s : NULL;
}

/* CustomSkins.current: base and values of what is in effect (an own skin's values with the own changes on top) */
static void current(CSkin *out)
{
    memset(out, 0, sizeof *out);
    const char *skin = pref_get(PREF_SKIN_KEY);
    const CSkin *c = skin && !strncmp(skin, CUSTOM_PREFIX, 7) ? custom_lookup(pref_get(PREF_CUSTOM_KEY), skin) : NULL;
    const Theme *b = skin_by_id(skin);
    snprintf(out->base, sizeof out->base, "%s", c ? c->base : b ? b->id : "shrugtv");
    if (c)
        for (int i = 0; i < c->nv; i++) cs_put(out, c->key[i], c->val[i]);
    for (int i = 0; i < 17; i++) {
        const char *v = pref_get(theme_override_keys[i]);
        if (v && custom_value_valid(theme_override_keys[i], v)) cs_put(out, theme_override_keys[i], v);
    }
}

static void base36(int64_t v, char *out, size_t n)
{
    char tmp[24];
    int i = 0;
    int neg = v < 0;
    uint64_t u = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
    do { tmp[i++] = "0123456789abcdefghijklmnopqrstuvwxyz"[u % 36]; u /= 36; } while (u && i < 23);
    size_t o = 0;
    if (neg && o + 1 < n) out[o++] = '-';
    while (i > 0 && o + 1 < n) out[o++] = tmp[--i];
    out[o] = 0;
}

/* CustomSkins.newId */
static void new_id(char *out, size_t n)
{
    char b[24];
    base36(wall_ms(), b, sizeof b);
    snprintf(out, n, CUSTOM_PREFIX "%s", b);
}

/* CustomSkins.store: the list, no overrides, the skin selected */
static void store(const CList *l, const char *select)
{
    char *json = list_json(l);
    prefs_batch_begin();
    prefs_raw_set_str(PREF_CUSTOM_KEY, json ? json : "[]");
    for (int i = 0; i < 17; i++) prefs_raw_remove(theme_override_keys[i]);
    prefs_raw_set_str(PREF_SKIN_KEY, select);
    prefs_batch_end();
    free(json);
    theme_reload();
}

int custom_skin_save(const char *base_id, const char *name, char *new_id_out, size_t n)
{
    CSkin s;
    char clean[sizeof s.name];
    if (new_id_out && n) new_id_out[0] = 0;
    if (!custom_clean_name(name, clean, sizeof clean)) return -1;
    CList l = *list_of(pref_get(PREF_CUSTOM_KEY));
    if (l.n >= CUSTOM_MAX) return -2;
    current(&s);
    /* the port's extension of saveCurrent: a built-in base given by the caller replaces the one in effect */
    if (base_id && *base_id && skin_by_id(base_id)) snprintf(s.base, sizeof s.base, "%s", base_id);
    new_id(s.id, sizeof s.id);
    snprintf(s.name, sizeof s.name, "%s", clean);
    l.v[l.n++] = s;
    store(&l, s.id);
    if (new_id_out && n) snprintf(new_id_out, n, "%s", s.id);
    return 0;
}

int custom_skin_delete(const char *id)
{
    CList l = *list_of(pref_get(PREF_CUSTOM_KEY));
    int at = -1;
    for (int i = 0; id && i < l.n && at < 0; i++)
        if (!strcmp(l.v[i].id, id)) at = i;
    if (at < 0) return -1;
    CSkin gone = l.v[at];
    memmove(&l.v[at], &l.v[at + 1], (size_t)(l.n - at - 1) * sizeof l.v[0]);
    l.n--;
    const char *sel = pref_get(PREF_SKIN_KEY);
    int selected = sel && !strcmp(sel, id);
    /* the old own values decide, read before anything is written (Android reads prefs, not the open editor) */
    int keep[17] = { 0 };
    for (int i = 0; selected && i < gone.nv; i++) {
        const char *v = pref_get(gone.key[i]);
        keep[i] = !(v == NULL || theme_kt_blank(v) || !strcmp(v, "skin"));
    }
    char *json = list_json(&l);
    prefs_batch_begin();
    prefs_raw_set_str(PREF_CUSTOM_KEY, json ? json : "[]");
    if (selected) {
        prefs_raw_set_str(PREF_SKIN_KEY, gone.base);
        for (int i = 0; i < gone.nv; i++)
            if (!keep[i]) prefs_raw_set_str(gone.key[i], gone.val[i]);
    }
    prefs_batch_end();
    free(json);
    theme_reload();
    return 0;
}

/* CustomSkins.export of what is in effect; the caller frees. Not in theme.h v1 (cr_P08.md 1). */
char *custom_skin_export(const char *name)
{
    CSkin s;
    current(&s);
    if (!custom_clean_name(name, s.name, sizeof s.name)) snprintf(s.name, sizeof s.name, "ShrugTV");
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kint(&w, FORMAT_TAG, 1);
    jw_kstr(&w, "name", s.name);
    jw_kstr(&w, "base", s.base);
    jw_key(&w, "values");
    jw_obj(&w);
    for (int i = 0; i < s.nv; i++) jw_kstr(&w, s.key[i], s.val[i]);
    jw_end(&w);
    jw_end(&w);
    return jw_take(&w, NULL);
}

/* Java's Integer.parseInt / Long.parseLong on ASCII text: optional sign, decimal digits, no overflow of bits.
 * 1 = parsed into *out. */
static int java_parse_int(const char *s, int bits, long long *out)
{
    const char *p = s;
    int neg = 0;
    unsigned long long v = 0, lim = bits == 32 ? 0x80000000ull : 0x8000000000000000ull;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    if (!*p) return 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + (unsigned)(*p - '0');
        if (v > lim) return 0;
    }
    if (!neg && v == lim) return 0;
    *out = neg ? (long long)(0 - v) : (long long)v;
    return 1;
}

/* Gson getAsInt of the format tag. A number keeps its source text (LazilyParsedNumber.intValue): Integer.parseInt,
 * else Long.parseLong cut to its low 32 bits, else BigDecimal.intValue (towards zero, low 32 bits; values beyond
 * 2^63 are not ported and count as "not 1"). A string goes through Integer.parseInt ("+1" and "01" are 1, " 1"
 * throws); a one-element array gives its element's; anything else throws. 1 = the tag is 1. */
static int tag_is_one(const Sj *v)
{
    long long n;
    if (!v) return 0;
    if (v->type == SJ_NUM) {
        if (v->str) {
            if (java_parse_int(v->str, 32, &n) || java_parse_int(v->str, 64, &n)) return (int)(Uint32)n == 1;
            char *end;
            double d = strtod(v->str, &end);
            if (*end || !(d > -9.2e18 && d < 9.2e18)) return 0;
            return (int)(Uint32)(long long)d == 1;
        }
        return v->num >= 1.0 && v->num < 2.0;
    }
    if (v->type == SJ_STR) return v->str && java_parse_int(v->str, 32, &n) && n == 1;
    if (v->type == SJ_ARR && sj_len(v) == 1) return tag_is_one(sj_at(v, 0));
    return 0;
}

/* CustomSkins.fromExport: 1 = a skin in out */
static int from_export(const char *text, const char *id, CSkin *out)
{
    Sj *o = text ? sj_parse(text) : NULL;
    int ok = o && o->type == SJ_OBJ && tag_is_one(get_last(o, FORMAT_TAG)) && from_json(o, id, out) > 0;
    sj_free(o);
    return ok;
}

/* CustomSkins.import: 0 = added and selected (its name in name_out), -1 no design file, -2 the list is full.
 * Not in theme.h v1 (cr_P08.md 1). */
int custom_skin_import(const char *text, char *name_out, size_t n)
{
    CSkin s;
    char id[48];
    if (name_out && n) name_out[0] = 0;
    CList l = *list_of(pref_get(PREF_CUSTOM_KEY));
    if (l.n >= CUSTOM_MAX) return -2;
    new_id(id, sizeof id);
    if (!from_export(text, id, &s)) return -1;
    l.v[l.n++] = s;
    store(&l, s.id);
    if (name_out && n) snprintf(name_out, n, "%s", s.name);
    return 0;
}

/* 1 when json is something the port accepts as an own-skin text: blank, a pref_custom_skins array Gson parses
 * without throwing, or one design file (export format 1). err gets the reason otherwise. */
int custom_skins_valid(const char *json, char *err, size_t n)
{
    if (err && n) err[0] = 0;
    if (!json || theme_kt_blank(json)) return 1;
    Sj *root = sj_parse(json);
    const char *why = NULL;
    if (!root) why = "not JSON";
    else if (root->type == SJ_OBJ) {
        CSkin s;
        if (!tag_is_one(get_last(root, FORMAT_TAG))) why = "no " FORMAT_TAG " 1";
        else if (from_json(root, "custom_0", &s) <= 0) why = "no valid design";
    } else if (root->type == SJ_ARR) {
        for (const Sj *e = root->child; e && !why; e = e->next) {
            CSkin s;
            if (e->type != SJ_OBJ || from_json(e, NULL, &s) < 0) why = "an entry Gson cannot read";
        }
    } else why = "not a JSON array or object";
    sj_free(root);
    if (why && err && n) snprintf(err, n, "%s", why);
    return !why;
}
