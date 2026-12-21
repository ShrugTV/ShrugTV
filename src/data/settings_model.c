/* The settings tree of settings_model.h (P14): the nodes tools/gen_settings.py generates from settings.xml, with the
 * rules of the Android settings screen ported 1:1:
 *   SettingsModel.visible     edition, developer page, "Advanced" group, ADVANCED_KEYS, empty containers (6.1)
 *   SettingsModel.inRowOrder  the groups of the "Rows" page in home order (6.2), HomeRowOrder.order/place/moveUp
 *   PageChanges               changed values, "● n", "Reset this page" (6.4)
 *   SettingsActivity.extra    runtime descriptions of action rows (6.6)
 * The companion's /api/settings (settings_api.c) walks the same nodes with advanced = on (SettingsApi.visiblePages).
 * Threads: sm_count/sm_node/sm_find/sm_vis_compute/sm_row_* are pure and safe anywhere; the rest reads prefs and the
 * theme for the TV screen and belongs to the main thread. */
#include "settings_model.h"
#include "settings_tree_gen.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "icons_ids.h"
#include "tr.h"
#include "theme.h"
#include "app.h"
#include "reg.h"
#include "crypto.h"
#include "account.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef SHRUG_ANDROID
#include <sys/system_properties.h>
#endif

extern const SetNode gen_set_nodes[];
extern const int gen_set_n;

/* package-internal (settings_api.c, design_api.c, tests) */
int  sm_vis_compute(int advanced, int developer, unsigned char *vis);
int  sm_row_count(void);
const char *sm_row_id(int i);
int  sm_row_place(const char *saved, const char *id);
void sm_row_move_up(const char *saved, const char *id, char *out, size_t n);
const char *sm_row_of(int i);
int  sm_children_in(int page, const unsigned char *vis, const char *row_order, int *out, int max);
const char *sm_skin_name_in(Lang l, const char *id);
int  sm_extra(int i, char *out, size_t n);
const char *sm_hashed_user_id(char out[16]);

static SetNode *nodes;            /* gen_set_nodes with the icon ids resolved, the device page's title set */
static int *dep_node;             /* node index of each node's dependency switch, -1 none */
static int ready;
static int device = -1;            /* SD_*: set once on the main thread (sm_ready); sm_set_device for tests */
static int build_device(void);
static void device_apply(void);

/* HomeRowOrder.DEFAULT */
static const char *const ROWS[] = {
    "followed_live", "live_history", "continue_watching", "followed_channels", "clips", "clips_surprise",
    "followed_categories", "past_broadcasts", "top_categories", "top_streams", "language_streams",
};
#define N_ROWS ((int)(sizeof ROWS / sizeof ROWS[0]))
#define MOVE_PREFIX "pref_row_move_"

static void sm_ready(void)
{
    if (ready) return;
    nodes = malloc(sizeof *nodes * (size_t)(gen_set_n > 0 ? gen_set_n : 1));
    dep_node = malloc(sizeof *dep_node * (size_t)(gen_set_n > 0 ? gen_set_n : 1));
    if (!nodes || !dep_node) abort();
    memcpy(nodes, gen_set_nodes, sizeof *nodes * (size_t)gen_set_n);
    for (int i = 0; i < gen_set_n; i++) {
        nodes[i].icon = -1;
        if (gen_set_x[i].icon)
            for (int k = 0; k < IC__N; k++)
                if (!strcmp(gen_icon_names[k], gen_set_x[i].icon)) { nodes[i].icon = k; break; }
        dep_node[i] = nodes[i].dependency ? -2 : -1;
    }
    ready = 1;
    for (int i = 0; i < gen_set_n; i++)
        if (dep_node[i] == -2) dep_node[i] = sm_find(nodes[i].dependency);
    if (device < 0) device = build_device();
    device_apply();
}

int sm_settings_init(void);
REGISTER_INIT(sm_settings_init, INIT_SETTINGS);
int sm_settings_init(void) { sm_ready(); return 0; }

int sm_count(void) { return gen_set_n; }
const SetNode *sm_node(int i) { sm_ready(); return i >= 0 && i < gen_set_n ? &nodes[i] : NULL; }
int sm_root(void) { return 0; }

int sm_find(const char *key)
{
    if (!key || !*key) return -1;
    for (int i = 0; i < gen_set_n; i++)
        if (!strcmp(gen_set_nodes[i].key, key)) return i;
    return -1;
}

int sm_edition_homelab(void) { return PREFS_EDITION_HOMELAB; }

/* ---------------------------------------------------------------- HomeRowOrder */

int sm_row_count(void) { return N_ROWS; }
const char *sm_row_id(int i) { return i >= 0 && i < N_ROWS ? ROWS[i] : NULL; }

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

/* HomeRowOrder.order: the saved ids (split at ',', trimmed, known only, first occurrence) then the missing ones */
static int row_order(const char *saved, int *idx)
{
    int n = 0;
    char tok[64];
    for (const char *p = saved ? saved : ""; ; ) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        const char *b = p, *z = p + len;
        size_t w;
        while ((w = kt_ws(b, z, 0)) != 0) b += w;               /* it.trim() */
        while ((w = kt_ws(b, z, 1)) != 0) z -= w;
        if ((size_t)(z - b) < sizeof tok) {
            memcpy(tok, b, (size_t)(z - b));
            tok[z - b] = 0;
            for (int k = 0; k < N_ROWS; k++)
                if (!strcmp(tok, ROWS[k])) {
                    int seen = 0;
                    for (int j = 0; j < n; j++) seen |= idx[j] == k;
                    if (!seen) idx[n++] = k;
                    break;
                }
        }
        if (!e) break;
        p = e + 1;
    }
    for (int k = 0; k < N_ROWS; k++) {
        int seen = 0;
        for (int j = 0; j < n; j++) seen |= idx[j] == k;
        if (!seen) idx[n++] = k;
    }
    return n;
}

/* HomeRowOrder.place: 1-based, 0 for an unknown id (indexOf -1 + 1) */
int sm_row_place(const char *saved, const char *id)
{
    int idx[N_ROWS], n = row_order(saved, idx);
    for (int j = 0; j < n; j++)
        if (id && !strcmp(ROWS[idx[j]], id)) return j + 1;
    return 0;
}

/* HomeRowOrder.moveUp: the new value of pref_row_order (all 11 ids); the first one goes to the end */
void sm_row_move_up(const char *saved, const char *id, char *out, size_t n)
{
    int idx[N_ROWS], c = row_order(saved, idx), at = -1;
    for (int j = 0; j < c; j++)
        if (id && !strcmp(ROWS[idx[j]], id)) at = j;
    if (at >= 0) {
        int v = idx[at];
        memmove(idx + at, idx + at + 1, sizeof *idx * (size_t)(c - at - 1));
        int to = at == 0 ? c - 1 : at - 1;
        memmove(idx + to + 1, idx + to, sizeof *idx * (size_t)(c - 1 - to));
        idx[to] = v;
    }
    size_t o = 0;
    if (n) out[0] = 0;
    for (int j = 0; j < c && n; j++)
        o += (size_t)snprintf(out + o, o < n ? n - o : 0, "%s%s", j ? "," : "", ROWS[idx[j]]);
}

/* SettingsModel.rowOf: the row id of a "Rows" group (its "Move up" entry), NULL for anything else */
const char *sm_row_of(int i)
{
    if (i < 0 || i >= gen_set_n || gen_set_nodes[i].kind != SN_CATEGORY) return NULL;
    for (int c = gen_set_nodes[i].first_child; c >= 0; c = gen_set_nodes[c].next_sibling)
        if (!strncmp(gen_set_nodes[c].key, MOVE_PREFIX, sizeof MOVE_PREFIX - 1))
            return gen_set_nodes[c].key + sizeof MOVE_PREFIX - 1;
    return NULL;
}

/* ---------------------------------------------------------------- visibility (SettingsModel.visible) */

static int is_guide(int i) { return gen_set_x[i].xml == SX_GUIDE; }
static int is_preview(int i) { return gen_set_x[i].xml == SX_PREVIEW; }

/* Rows whose feature the port does not have yet: never shown, on the TV or in the browser; an
 * import still stores them. Take a key out when its package lands: P37 frame rate. The quality of the
 * preview stays out: Android stores it and reads it nowhere. */
int sm_pending(const char *key)
{
    static const char *const KEYS[] = { "pref_stream_preview_quality", "pref_match_frame_rate" };
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        if (!strcmp(key, KEYS[i])) return 1;
    return 0;
}

/* ---------------------------------------------------------------- the device page */

/* The device this build runs on. "This device" (pref_device_screen) holds the rows only one device has; it carries the
 * device's name as its title and is shown only where at least one of its rows is (keep: empty pages go). Rows of a
 * device are recognised by their key prefix: pref_win_ = the Windows app ("Interface size"). The
 * LG, Android TV and Fire TV have no row of their own yet, so the page is hidden there; a new device row gets its
 * prefix in device_of_key and its place on that page in settings.xml. The PC test build counts as no device. */
static int build_device(void)
{
#if defined(SHRUG_WINDOWS)
    return SD_WINDOWS;
#elif defined(SHRUG_ANDROID)
    char man[PROP_VALUE_MAX] = "";
    __system_property_get("ro.product.manufacturer", man);           /* Build.MANUFACTURER */
    return !strcmp(man, "Amazon") ? SD_FIRE_TV : SD_ANDROID_TV;
#elif defined(SHRUG_DESKTOP)
    return SD_PC;
#else
    return SD_WEBOS;
#endif
}

static int device_of_key(const char *key)
{
    return key && !strncmp(key, "pref_win_", 9) ? SD_WINDOWS : -1;
}

/* a row of another device: never shown, on the TV or in the browser. pref_request_draw_over_permission asks for
 * Android's overlay permission, which no build of the port needs (it draws its own toasts, also on Android TV and Fire
 * TV): its action could only ever answer "already granted", so the row belongs to no device (settings-20,
 *). An import still stores it. */
static int platform_hidden(const char *key)
{
    if (key && !strcmp(key, "pref_request_draw_over_permission")) return 1;
    int d = device_of_key(key);
    return d >= 0 && d != device;
}

static int device_title(int d)
{
    switch (d) {
    case SD_WINDOWS: return S_settings_device_windows;
    case SD_WEBOS: return S_settings_device_webos;
    case SD_FIRE_TV: return S_settings_device_firetv;
    case SD_ANDROID_TV: return S_settings_device_androidtv;
    default: return S_settings_device_title;
    }
}

static void device_apply(void)
{
    int i = sm_find("pref_device_screen");
    if (i >= 0) nodes[i].title = device_title(device);
}

int sm_device(void) { sm_ready(); return device; }

/* tests and the testdrive word "device": another device's view of the tree (visibility and the page title) */
void sm_set_device(int d)
{
    sm_ready();
    device = d;
    device_apply();
}

static int keep(int i, int adv, int dev, unsigned char *vis)
{
    const SetNode *n = &gen_set_nodes[i];
    int k;
    if (n->flags & SNF_EDITION) k = 0;                      /* hiddenPages / hiddenKeys: never loaded */
    else if (sm_pending(n->key) || platform_hidden(n->key)) k = 0;
    else if (n->kind == SN_SCREEN || n->kind == SN_CATEGORY) {
        int page = n->kind == SN_SCREEN, any = 0;
        if (page && !strcmp(n->key, "pref_developer") && !dev) k = 0;
        else if (page && !strcmp(n->key, "pref_advanced") && !(adv || dev)) k = 0;
        else if ((n->flags & SNF_ADVANCED) && !adv) k = 0;
        else {
            for (int c = n->first_child; c >= 0; c = gen_set_nodes[c].next_sibling)
                if (keep(c, adv, dev, vis) && !is_guide(c) && !(page && is_preview(c))) any = 1;
            k = any;
        }
    } else k = !((n->flags & SNF_ADVANCED) && !adv);
    vis[i] = (unsigned char)k;
    return k;
}

/* vis[i] = node i is shown with these switches (SettingsModel.visible + the ancestors); returns the count */
int sm_vis_compute(int advanced, int developer, unsigned char *vis)
{
    if (gen_set_n <= 0) return 0;
    memset(vis, 0, (size_t)gen_set_n);
    for (int c = gen_set_nodes[0].first_child; c >= 0; c = gen_set_nodes[c].next_sibling)
        if (gen_set_nodes[c].kind == SN_SCREEN) keep(c, advanced, developer, vis);   /* filterIsInstance<Page> */
    vis[0] = 1;
    int count = 1;
    for (int i = 1; i < gen_set_n; i++) {              /* XML order: a parent always comes first */
        int p = gen_set_nodes[i].parent;
        if (p < 0 || !vis[p]) vis[i] = 0;
        count += vis[i];
    }
    return count;
}

/* TV: advanced = "Show advanced settings", developer mode; recomputed when a preference changes */
static unsigned char *tv_vis;
static unsigned tv_prefs_ver = ~0u, structure_ver = 1;
static int tv_device = -2;
static char tv_rows[256];

static const unsigned char *tv(void)
{
    sm_ready();
    if (!tv_vis) {
        tv_vis = calloc((size_t)(gen_set_n > 0 ? gen_set_n : 1), 1);
        if (!tv_vis) abort();
    }
    if (tv_prefs_ver != prefs_version() || tv_device != device) {
        static unsigned char *next;
        if (!next && !(next = calloc((size_t)(gen_set_n > 0 ? gen_set_n : 1), 1))) abort();
        sm_vis_compute(pref_bool(PREF_pref_show_advanced), pref_bool(PREF_pref_developer_mode), next);
        const char *rows = pref_str(PREF_pref_row_order);
        int changed = memcmp(next, tv_vis, (size_t)gen_set_n) || strncmp(rows, tv_rows, sizeof tv_rows - 1);
        if (changed && tv_prefs_ver != ~0u) structure_ver++;
        memcpy(tv_vis, next, (size_t)gen_set_n);
        snprintf(tv_rows, sizeof tv_rows, "%s", rows);
        tv_prefs_ver = prefs_version();
        tv_device = device;
    }
    return tv_vis;
}

int sm_visible(int i) { return i >= 0 && i < gen_set_n && tv()[i]; }
unsigned sm_version(void) { tv(); return structure_ver; }

int sm_enabled(int i)
{
    sm_ready();
    if (i < 0 || i >= gen_set_n) return 0;
    int d = dep_node[i];
    if (d < 0) return 1;                               /* no dependency (or one outside the tree) */
    return nodes[d].pref >= 0 ? pref_bool(nodes[d].pref) : 1;
}

/* Visible children of page in display order; groups of the "Rows" page sorted by row_order (inRowOrder). */
int sm_children_in(int page, const unsigned char *vis, const char *row_order_value, int *out, int max)
{
    if (page < 0 || page >= gen_set_n) return 0;
    int n = 0;
    for (int c = gen_set_nodes[page].first_child; c >= 0 && n < max; c = gen_set_nodes[c].next_sibling)
        if (vis[c]) out[n++] = c;
    if (gen_set_nodes[page].kind != SN_SCREEN) return n;
    int slot[64], grp[64], g = 0;
    for (int j = 0; j < n && g < 64; j++)
        if (sm_row_of(out[j])) slot[g] = j, grp[g++] = out[j];
    if (g < 2) return n;
    for (int a = 1; a < g; a++) {                      /* stable insertion sort by place (sortedBy) */
        int v = grp[a], pv = sm_row_place(row_order_value, sm_row_of(v)), b = a - 1;
        while (b >= 0 && sm_row_place(row_order_value, sm_row_of(grp[b])) > pv) { grp[b + 1] = grp[b]; b--; }
        grp[b + 1] = v;
    }
    for (int a = 0; a < g; a++) out[slot[a]] = grp[a];
    return n;
}

int sm_children(int page, int *out, int max)
{
    return sm_children_in(page, tv(), pref_str(PREF_pref_row_order), out, max);
}

/* ---------------------------------------------------------------- changes (PageChanges) */

static int number_parse(const char *s, int min, int max, int def)   /* NumberInput.parse: toIntOrNull, coerceIn */
{
    long long v = 0;
    int neg = 0, digits = 0;
    const char *p = s ? s : "";
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    for (; *p >= '0' && *p <= '9'; p++, digits++) {
        v = v * 10 + (*p - '0');
        if (v > 2147483648LL) { digits = 0; break; }
    }
    int ok = digits && !*p && (neg ? v <= 2147483648LL : v <= 2147483647LL);
    long long r = ok ? (neg ? -v : v) : def;
    return (int)(r < min ? min : r > max ? max : r);
}

int sm_changed(int i)
{
    const SetNode *n = sm_node(i);
    if (!n || n->pref < 0 || !*n->key) return 0;
    const PrefDef *d = pref_def(n->pref);
    if (!d || (d->flags & PF_KEEP)) return 0;
    switch (n->kind) {
    case SN_SWITCH: return pref_bool(n->pref) != !strcmp(d->def, "true");
    case SN_LIST: case SN_TEXT: case SN_COLOR: return strcmp(pref_str(n->pref), d->def) != 0;
    case SN_NUMBER: {
        int def = number_parse(d->def, n->min, n->max, n->min);
        return number_parse(pref_str(n->pref), n->min, n->max, def) != def;
    }
    case SN_SKINS: return strcmp(pref_str(n->pref), "shrugtv") != 0;
    default: return 0;
    }
}

static int count_changed(int page, int deep, const unsigned char *vis)
{
    int c = 0;
    for (int k = gen_set_nodes[page].first_child; k >= 0; k = gen_set_nodes[k].next_sibling) {
        if (!vis[k]) continue;
        if (gen_set_nodes[k].kind == SN_CATEGORY) c += count_changed(k, deep, vis);
        else if (gen_set_nodes[k].kind == SN_SCREEN) c += deep ? count_changed(k, 1, vis) : 0;
        else c += sm_changed(k);
    }
    return c;
}

int sm_changed_count(int page)
{
    return page >= 0 && page < gen_set_n ? count_changed(page, 1, tv()) : 0;
}

static void reset_leaves(int page, const unsigned char *vis)
{
    for (int k = gen_set_nodes[page].first_child; k >= 0; k = gen_set_nodes[k].next_sibling) {
        if (!vis[k]) continue;
        if (gen_set_nodes[k].kind == SN_CATEGORY) reset_leaves(k, vis);
        else if (gen_set_nodes[k].kind != SN_SCREEN && sm_changed(k)) pref_remove(gen_set_nodes[k].pref);
    }
}

/* PageChanges.changedKeys + SettingsActivity.reset: this page's own leaves (categories looked into, sub-pages not) */
void sm_reset_page(int page)
{
    if (page < 0 || page >= gen_set_n) return;
    const unsigned char *vis = tv();
    prefs_batch_begin();
    reset_leaves(page, vis);
    prefs_batch_end();
}

/* ---------------------------------------------------------------- labels */

/* DesignSettings.skinName in language l; own skins by their name */
const char *sm_skin_name_in(Lang l, const char *id)
{
    static const struct { const char *id; StrId s; } NAMES[] = {
        { "oled", S_skin_oled }, { "twitch", S_skin_twitch }, { "nord", S_skin_nord }, { "dracula", S_skin_dracula },
        { "sunset", S_skin_sunset }, { "ocean", S_skin_ocean }, { "retro", S_skin_retro }, { "light", S_skin_light },
        { "contrast", S_skin_contrast },
    };
    for (size_t k = 0; id && k < sizeof NAMES / sizeof NAMES[0]; k++)
        if (!strcmp(id, NAMES[k].id)) return tr_in(l, NAMES[k].s);
    return tr_in(l, id && !strncmp(id, "custom_", 7) ? S_skin_custom : S_skin_shrugtv);
}

void sm_value_label(int i, char *out, size_t n)
{
    const SetNode *s = sm_node(i);
    if (!n) return;
    out[0] = 0;
    if (!s || s->pref < 0) return;
    const char *v = pref_str(s->pref);
    switch (s->kind) {
    case SN_LIST: {
        int len = s->values_arr >= 0 ? tr_arr_len(s->values_arr) : 0;
        for (int k = 0; k < len; k++)
            if (!strcmp(tr_arr(s->values_arr, k), v)) {
                if (s->entries_arr >= 0 && k < tr_arr_len(s->entries_arr)) v = tr_arr(s->entries_arr, k);
                break;
            }
        snprintf(out, n, "%s", v);
        break;
    }
    case SN_TEXT: {
        const PrefDef *d = pref_def(s->pref);
        snprintf(out, n, "%s", !*v ? "\xE2\x80\x93" : d && (d->flags & PF_SECRET) ? "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"
                 "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2" : v);
        break;
    }
    case SN_NUMBER: {
        const PrefDef *d = pref_def(s->pref);
        int def = number_parse(d ? d->def : "", s->min, s->max, s->min);
        snprintf(out, n, "%d", number_parse(v, s->min, s->max, def));
        break;
    }
    case SN_COLOR: {
        Argb c;
        if (strcmp(v, "skin") && parse_hex(v, &c) == 0) {
            size_t o = (size_t)snprintf(out, n, "\xE2\x97\x8F ");       /* "● " + own.uppercase() */
            for (const char *p = v; *p && o + 1 < n; p++)
                out[o++] = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
            if (o < n) out[o] = 0;
        } else snprintf(out, n, "%s", tr(S_theme_from_skin));
        break;
    }
    case SN_SKINS: {
        for (int k = 0; k < theme_custom_count(); k++)
            if (theme_custom(k) && !strcmp(theme_custom(k)->id, v)) { snprintf(out, n, "%s", theme_custom_name(k)); return; }
        snprintf(out, n, "%s", sm_skin_name_in(tr_lang(), v));
        break;
    }
    default:
        break;
    }
}

/* UserSession.applyHashedUserId: the first 14 hex digits of SHA-256(login), "" while signed out */
const char *sm_hashed_user_id(char out[16])
{
    Account a;
    unsigned char d[32];
    char hex[65];
    out[0] = 0;
    acc_copy(&a);
    if (!a.signed_in || !a.login[0]) return out;
    sha256(a.login, strlen(a.login), d);
    hex_lower(d, sizeof d, hex);
    memcpy(out, hex, 14);
    out[14] = 0;
    return out;
}

/* SettingsActivity.extra: 1 when the row has a runtime description (written to out, UI language) */
int sm_extra(int i, char *out, size_t n)
{
    const char *k = i >= 0 && i < gen_set_n ? gen_set_nodes[i].key : "";
    char buf[16];
    if (!strncmp(k, MOVE_PREFIX, sizeof MOVE_PREFIX - 1)) {
        TRF(out, n, S_settings_row_place, TA_D(sm_row_place(pref_str(PREF_pref_row_order), k + sizeof MOVE_PREFIX - 1)));
        return 1;
    }
    if (!strcmp(k, "pref_version_name")) { snprintf(out, n, "%s", app_version()); return 1; }
#ifdef SHRUG_VERSION_CODE
    if (!strcmp(k, "pref_version_code")) { snprintf(out, n, "%d", SHRUG_VERSION_CODE); return 1; }
#endif
    if (!strcmp(k, "pref_user_id")) { snprintf(out, n, "%s", sm_hashed_user_id(buf)); return 1; }
#ifdef SHRUG_WINDOWS
    if (!strcmp(k, "pref_buildType")) { snprintf(out, n, "release"); return 1; }   /* the shipped app (#540) */
#else
    if (!strcmp(k, "pref_buildType")) { snprintf(out, n, "%s", app_is_tv() ? "release" : "debug"); return 1; }
#endif
    if (!strcmp(k, "pref_theme_reset")) {
        int c = theme_override_count();
        if (c == 0) snprintf(out, n, "%s", tr(S_theme_reset_none));
        else TRP(out, n, P_theme_reset_count, c, TA_D(c));
        return 1;
    }
    return 0;
}

void sm_summary(int i, char *out, size_t n)
{
    const SetNode *s = sm_node(i);
    if (!n) return;
    out[0] = 0;
    if (!s) return;
    if (s->kind == SN_ACTION && sm_extra(i, out, n)) return;
    const char *t = s->summary >= 0 ? tr(s->summary) : "";
    if (!strstr(t, "%s")) snprintf(out, n, "%s", t);
}
