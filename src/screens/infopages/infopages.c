/*
 * The info pages of the settings (P29; settings.md 9; Android ui/tv/settings/InfoPages.kt, Changelog.kt, Licences.kt):
 * About, Changes, Privacy, Licences, Imprint, shown in the settings' right column like a group (the imprint in both
 * editions since).
 *  - About: one text card (not focusable): the webOS paragraph (webos_info_about_public, the Android one names Android TV),
 *    info_about_2, the footer with the version; below it the focusable card "Tour", OK shows the tour again
 *    (src/screens/tour).
 *  - Changes: assets/changelog.md (tools/gen_changelog.py from the changelog) parsed like Changelog.read, one
 *    focusable card per version with section badges and bullets with **bold** and `code` (Changelog.parts).
 *  - Privacy / Licences: an intro card (not focusable), then focusable section cards. The licences are this port's own
 *    components, not the Android list.
 * The changelog text is English in every language (as in the Android app).
 */
#include "settings_int.h"

#include "app.h"
#include "fsutil.h"
#include "gfx.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const IDS[INFO_IMPRINT + 1] = { "about", "changes", "privacy", "licences", "imprint" };

const char *ip_title(int page)
{
    static const StrId T_[INFO_IMPRINT + 1] = { S_info_title_about, S_info_title_changes, S_info_title_privacy,
                                                S_info_title_licences, S_info_title_imprint };
    return page >= 0 && page < INFO__N ? tr(T_[page]) : "";
}

const char *ip_id(int page) { return page >= 0 && page < INFO__N ? IDS[page] : ""; }

int ip_by_id(const char *id)
{
    for (int i = 0; id && i < INFO__N; i++) if (!strcmp(id, IDS[i])) return i;
    return -1;
}

/* ---------------------------------------------------------------- the changelog (Changelog.kt) */

typedef struct { char *title; int first_bullet, n_bullets; } ClSection;
typedef struct { char *number, *date; int first_section, n_sections; } ClVersion;

static ClVersion *versions;
static ClSection *sections;
static char **bullets;
static int n_versions, n_sections, n_bullets, cap_v, cap_s, cap_b, cl_loaded;

static char *dupn(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (!d) abort();
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static void *grow(void *p, int *cap, int need, size_t sz)
{
    if (need <= *cap) return p;
    int c = *cap ? *cap * 2 : 16;
    while (c < need) c *= 2;
    void *q = realloc(p, (size_t)c * sz);
    if (!q) abort();
    *cap = c;
    return q;
}

static void cl_free(void)
{
    for (int i = 0; i < n_versions; i++) { free(versions[i].number); free(versions[i].date); }
    for (int i = 0; i < n_sections; i++) free(sections[i].title);
    for (int i = 0; i < n_bullets; i++) free(bullets[i]);
    n_versions = n_sections = n_bullets = 0;
}

static int is_digits(const char *s, int *len)
{
    int n = 0;
    while (s[n] >= '0' && s[n] <= '9') n++;
    *len = n;
    return n > 0;
}

/* ^(\d+\.\d+\.\d+)\s*(?:[–-]\s*(.+))?$ on the trimmed text after "## " */
static int version_header(const char *t, char **num, char **date)
{
    const char *p = t;
    int l;
    for (int k = 0; k < 3; k++) {
        if (!is_digits(p, &l)) return 0;
        p += l;
        if (k < 2) { if (*p != '.') return 0; p++; }
    }
    size_t nl = (size_t)(p - t);
    while (*p == ' ' || *p == '\t') p++;
    const char *d = NULL;
    if (*p) {
        if (!strncmp(p, "\xE2\x80\x93", 3)) p += 3;
        else if (*p == '-') p++;
        else return 0;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) return 0;                                 /* (.+) needs one character */
        d = p;
    }
    *num = dupn(t, nl);
    *date = d && *d ? dupn(d, strlen(d)) : NULL;
    return 1;
}

static char *trim_dup(const char *s, size_t n)
{
    while (n && isspace((unsigned char)*s)) s++, n--;
    while (n && isspace((unsigned char)s[n - 1])) n--;
    return dupn(s, n);
}

/* Changelog.read: versions with their kept sections ("Internal" and empty ones dropped) */
static void cl_parse(const char *text)
{
    cl_free();
    char *number = NULL, *date = NULL, *section = NULL, *bullet = NULL;
    int v_first_s = 0, s_first_b = 0;
#define CLOSE_BULLET() do { if (bullet) { bullets = grow(bullets, &cap_b, n_bullets + 1, sizeof *bullets); \
        bullets[n_bullets++] = bullet; bullet = NULL; } } while (0)
#define CLOSE_SECTION() do { CLOSE_BULLET(); \
        if (section && strcmp(section, "Internal") && n_bullets > s_first_b) { \
            sections = grow(sections, &cap_s, n_sections + 1, sizeof *sections); \
            sections[n_sections].title = section; sections[n_sections].first_bullet = s_first_b; \
            sections[n_sections].n_bullets = n_bullets - s_first_b; n_sections++; section = NULL; \
        } else { for (int q_ = s_first_b; q_ < n_bullets; q_++) free(bullets[q_]); n_bullets = s_first_b; \
            free(section); section = NULL; } \
        s_first_b = n_bullets; } while (0)
#define CLOSE_VERSION() do { CLOSE_SECTION(); \
        if (number && n_sections > v_first_s) { versions = grow(versions, &cap_v, n_versions + 1, sizeof *versions); \
            versions[n_versions].number = number; versions[n_versions].date = date; \
            versions[n_versions].first_section = v_first_s; versions[n_versions].n_sections = n_sections - v_first_s; \
            n_versions++; number = date = NULL; \
        } else { for (int q_ = v_first_s; q_ < n_sections; q_++) free(sections[q_].title); \
            n_sections = v_first_s; free(number); free(date); number = date = NULL; } \
        v_first_s = n_sections; s_first_b = n_bullets; } while (0)
    const char *p = text ? text : "";
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len && p[len - 1] == '\r') len--;
        char *z = dupn(p, len);
        if (!strncmp(z, "## ", 3)) {
            CLOSE_VERSION();
            char *t = trim_dup(z + 3, strlen(z + 3));
            if (!version_header(t, &number, &date)) number = date = NULL;
            free(t);
        } else if (!strncmp(z, "### ", 4)) {
            CLOSE_SECTION();
            section = trim_dup(z + 4, strlen(z + 4));
        } else if (!strncmp(z, "- ", 2)) {
            CLOSE_BULLET();
            if (number && section) bullet = trim_dup(z + 2, strlen(z + 2));
        } else if (!strncmp(z, "  ", 2) && bullet) {
            char *t = trim_dup(z, strlen(z));
            size_t a = strlen(bullet), b = strlen(t);
            char *j = malloc(a + b + 2);
            if (!j) abort();
            memcpy(j, bullet, a);
            j[a] = ' ';
            memcpy(j + a + 1, t, b + 1);
            free(bullet);
            free(t);
            bullet = j;
        } else {
            CLOSE_BULLET();
        }
        free(z);
        if (!e) break;
        p = e + 1;
    }
    CLOSE_VERSION();
    free(section);
#undef CLOSE_BULLET
#undef CLOSE_SECTION
#undef CLOSE_VERSION
}

static void cl_load(void)
{
    if (cl_loaded) return;
    cl_loaded = 1;
    char path[1024];
    fs_join(path, sizeof path, app_asset_dir(), "changelog.md");
    size_t n = 0;
    char *t = fs_read_all(path, &n);
    cl_parse(t ? t : "");
    free(t);
}

/* the parsed changelog for the "What's new" card: versions newest first, the bullets of a version's "New" section */
int ip_cl_count(void)
{
    cl_load();
    return n_versions;
}

const char *ip_cl_version(int v)
{
    cl_load();
    return v >= 0 && v < n_versions ? versions[v].number : "";
}

int ip_cl_new(int v, const char **out, int max)
{
    cl_load();
    if (v < 0 || v >= n_versions) return 0;
    int n = 0;
    for (int s = versions[v].first_section; s < versions[v].first_section + versions[v].n_sections; s++) {
        if (strcmp(sections[s].title, "New")) continue;
        for (int b = sections[s].first_bullet; b < sections[s].first_bullet + sections[s].n_bullets && n < max; b++)
            out[n++] = bullets[b];
    }
    return n;
}

#ifdef SHRUG_DESKTOP
/* testdrive (dev_settings.c): parse a text and describe the result */
int ip_changelog_describe(const char *text, char *out, size_t n)
{
    cl_parse(text);
    cl_loaded = 1;
    size_t o = 0;
    out[0] = 0;
    for (int v = 0; v < n_versions && o + 1 < n; v++) {
        o += (size_t)snprintf(out + o, n - o, "%s[%s]", versions[v].number, versions[v].date ? versions[v].date : "");
        for (int s = versions[v].first_section; s < versions[v].first_section + versions[v].n_sections; s++) {
            o += (size_t)snprintf(out + o, o < n ? n - o : 0, " %s:", sections[s].title);
            for (int b = sections[s].first_bullet; b < sections[s].first_bullet + sections[s].n_bullets; b++)
                o += (size_t)snprintf(out + o, o < n ? n - o : 0, "{%s}", bullets[b]);
        }
        o += (size_t)snprintf(out + o, o < n ? n - o : 0, ";");
    }
    cl_loaded = 0;                                         /* the page reads the asset again */
    return n_versions;
}
#endif

/* Changelog.parts: `code`, **bold** and *emphasis* (a setting's or page's name: brighter, no italic face on the TV,
 *); an opening mark without a closing one (or an empty pair) stays text, and a single * only
 * opens before a non-space and closes after one, so "5 * 3" stays as it is */
typedef struct { const char *s; int len; int kind; } Part;   /* kind 0 normal, 1 bold, 2 code, 3 emphasis */

static const char *emph_end(const char *t)          /* the closing single * of *...* at t (after the opening one) */
{
    if (!*t || *t == ' ' || *t == '*') return NULL;
    for (const char *e = t + 1; (e = strchr(e, '*')) != NULL; e++) {
        if (e[1] == '*') { e++; continue; }              /* part of a ** pair */
        if (e[-1] != ' ') return e;
    }
    return NULL;
}

static int parts(const char *t, Part *out, int max)
{
    int n = 0, i = 0, len = (int)strlen(t), ns = -1;
    while (i < len && n < max - 1) {
        const char *mark = NULL;
        int kind = 0, ml = 0;
        if (!strncmp(t + i, "**", 2)) { mark = "**"; kind = 1; ml = 2; }
        else if (t[i] == '`') { mark = "`"; kind = 2; ml = 1; }
        else if (t[i] == '*') { mark = "*"; kind = 3; ml = 1; }
        const char *end = kind == 3 ? emph_end(t + i + 1) : mark ? strstr(t + i + ml, mark) : NULL;
        if (mark && end && end - t > i + ml) {
            if (ns >= 0) { out[n].s = t + ns; out[n].len = i - ns; out[n].kind = 0; n++; ns = -1; }
            out[n].s = t + i + ml; out[n].len = (int)(end - t) - i - ml; out[n].kind = kind; n++;
            i = (int)(end - t) + ml;
        } else {
            if (ns < 0) ns = i;
            i++;
        }
    }
    if (ns >= 0 && n < max) { out[n].s = t + ns; out[n].len = len - ns; out[n].kind = 0; n++; }
    return n;
}

/* ---------------------------------------------------------------- rich text: words with their style, wrapped */

static TextStyle part_style(int kind, float sp)
{
    TextStyle s = st_font(sp, kind == 1 ? FW_BOLD : FW_REGULAR, 0.5f);
    if (kind == 2) s.family = FONT_MONO;
    return s;
}

/* lays out (and draws) the bullet text in sp with lines line_sp apart; returns the height (the first line's extra
 * trimmed). The Changes page uses 12 / 17 sp, the "What's new" card (src/screens/tour) larger ones. */
float ip_rich(const char *text, float sp, float line_sp, float max_w, float x, float y, int draw)
{
    Part p[64];
    int n = parts(text, p, 64);
    float lh = line_sp * 2.0f * T.s.textScale, cx = 0, line = 0;
    TextStyle base = part_style(0, sp);
    float nat = text_line_height(&base);
    char word[512];
    for (int i = 0; i < n; i++) {
        TextStyle st = part_style(p[i].kind, sp);
        Argb c = p[i].kind == 1 || p[i].kind == 3 ? T.c.text : p[i].kind == 2 ? T.c.accentLight : T.c.textMedium;
        int k = 0;
        while (k < p[i].len) {
            int sp = 0;
            while (k < p[i].len && p[i].s[k] == ' ') k++, sp++;
            int a = k;
            while (k < p[i].len && p[i].s[k] != ' ') k++;
            if (sp) cx += sp * text_space_width(&st);
            if (k == a) continue;
            int wl = k - a < (int)sizeof word - 1 ? k - a : (int)sizeof word - 1;
            memcpy(word, p[i].s + a, (size_t)wl);
            word[wl] = 0;
            float w = text_measure(word, &st, NULL).w;
            if (cx > 0 && cx + w > max_w) { line++; cx = 0; }
            if (draw) {
                float ly = y + line * lh - (lh - nat) / 2 + (lh - text_line_height(&st)) / 2;
                text_draw(word, &st, NULL, x + cx, ly, c);
            }
            cx += w;
        }
    }
    return line * lh + nat;
}

static float rich(const char *text, float max_w, float x, float y, int draw)
{
    return ip_rich(text, 12, 17, max_w, x, y, draw);
}

/* ---------------------------------------------------------------- cards */

typedef struct { const char *h, *t; char buf[512]; } Sect;

static const struct { const char *name, *licence, *note; } LICENCES[] = {
    { "SDL2, SDL2_ttf, SDL2_image", "zlib License", NULL },
    { "FreeType", "FreeType License (FTL)", "Used through SDL2_ttf; on the TV the system's copy." },
    { "libcurl", "curl License (MIT/X derivative)", "On the TV the system's copy." },
    { "OpenSSL", "OpenSSL License and SSLeay License", "On the TV the system's copy." },
    { "FFmpeg (libavformat, libavcodec, libavutil)", "GNU LGPL 2.1 or later", "The TV's own libraries, used by the "
      "HLS bridge to remux MPEG-TS into fragmented MP4." },
    { "AndroidX Media3 (ExoPlayer)", "Apache License 2.0", "Android TV only: the video player." },
    { "Guava", "Apache License 2.0", "Android TV only, used by Media3." },
    { "Mbed TLS", "Apache License 2.0 or GNU GPL 2.0 or later", "Android TV only: TLS for libcurl." },
    { "zlib", "zlib License", NULL },
    { "Inter typeface", "SIL Open Font License 1.1", NULL },
    { "Roboto, Droid Sans Mono", "Apache License 2.0", NULL },
    { "Noto Serif", "SIL Open Font License 1.1", NULL },
    { "Noto Color Emoji", "SIL Open Font License 1.1", NULL },
    { "Noto Sans CJK", "SIL Open Font License 1.1", NULL },
    { "Material icons", "Apache License 2.0", NULL },
    { "Lucide icons", "ISC License", NULL },
    { "Unicode Character Database", "Unicode License v3", NULL },
};

static int privacy_sections(Sect *s)
{
    static const StrId P[][2] = {
        { S_info_privacy_h_controller, S_info_privacy_controller }, { S_info_privacy_h_device, S_info_privacy_device },
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
        { S_webos_info_privacy_h_mirror, S_webos_info_privacy_mirror },   /* src/data/datamirror.c, */
#endif
        { S_info_privacy_h_twitch, S_info_privacy_twitch }, { S_info_privacy_h_emotes, S_info_privacy_emotes },
        { S_info_privacy_h_optional, S_info_privacy_optional },
        { S_info_privacy_h_rights, S_info_privacy_rights },
    };
    for (int i = 0; i < COUNT_OF(P); i++) { s[i].h = tr(P[i][0]); s[i].t = tr(P[i][1]); }
    return COUNT_OF(P);
}

static int licence_sections(Sect *s)
{
    for (int i = 0; i < COUNT_OF(LICENCES); i++) {
        s[i].h = LICENCES[i].name;
        if (LICENCES[i].note) snprintf(s[i].buf, sizeof s[i].buf, "%s\n%s", LICENCES[i].licence, LICENCES[i].note);
        else snprintf(s[i].buf, sizeof s[i].buf, "%s", LICENCES[i].licence);
        s[i].t = s[i].buf;
    }
    return COUNT_OF(LICENCES);
}

static int imprint_sections(Sect *s)
{
    static const StrId P[][2] = {
        { S_info_imprint_h_provider, S_imprint_provider }, { S_info_imprint_h_contact, S_imprint_contact },
        { S_info_imprint_h_note, S_info_imprint_note },
    };
    for (int i = 0; i < COUNT_OF(P); i++) { s[i].h = tr(P[i][0]); s[i].t = tr(P[i][1]); }
    return COUNT_OF(P);
}

/* the section cards of a page and its intro card (NULL: none); 0 = the page has no section cards */
static int page_sections(int page, Sect *s, const char **intro)
{
    *intro = page == INFO_PRIVACY ? tr(S_info_privacy_intro) : page == INFO_LICENCES ? tr(S_info_licences_intro) : NULL;
    return page == INFO_PRIVACY ? privacy_sections(s) : page == INFO_LICENCES ? licence_sections(s)
         : page == INFO_IMPRINT ? imprint_sections(s) : 0;
}

static TextStyle ts_par(void) { return st_font(13, FW_REGULAR, 0.5f); }
static TextStyle ts_foot(void) { return st_font(11, FW_REGULAR, 0.5f); }
static TextStyle ts_sh(void) { return st_font(14, FW_BOLD, 0.5f); }
static TextStyle ts_st(void) { return st_font(12, FW_REGULAR, 0.5f); }

/* TextCard: widthIn(max 760 dp), Surface r(12), padding 20 dp, gaps 10 dp */
static float text_card(const char *const *pars, int n, const char *footer, float x, float y, float w, int draw)
{
    float cw = w < dp(760) ? w : dp(760);
    TextStyle a = ts_par(), f = ts_foot();
    float h = dp(20);
    for (int i = 0; i < n; i++) h += (i ? dp(10) : 0) + st_block(pars[i], &a, 19, cw - dp(40), 0, 0, 0, 0, 0);
    if (footer) h += dp(10) + dp(6) + text_line_height(&f);
    h += dp(20);
    if (!draw) return h;
    gfx_rrect(rectf(x, y, cw, h), rad(12), T.c.surface);
    float ty = y + dp(20);
    for (int i = 0; i < n; i++) {
        if (i) ty += dp(10);
        ty += st_block(pars[i], &a, 19, cw - dp(40), 0, x + dp(20), ty, T.c.textMedium, 1);
    }
    if (footer) text_draw(footer, &f, NULL, x + dp(20), ty + dp(10) + dp(6), T.c.textMuted);
    return h;
}

/* the frame of SectionCard / VersionCard: Surface, focused SurfaceHigh + a 2 dp focus border (always 2 dp) */
static void card_frame(Rectf r, int focused)
{
    gfx_rrect(r, rad(12), focused ? T.c.surfaceHigh : T.c.surface);
    if (focused) gfx_rrect_stroke(r, rad(12), dp(2), T.c.focus);
}

static float section_card(const char *h, const char *t, float x, float y, float w, int focused, int draw)
{
    float cw = w < dp(900) ? w : dp(900);
    TextStyle a = ts_sh(), b = ts_st();
    float ch = dp(14) + text_line_height(&a) + dp(6) + st_block(t, &b, 17, cw - dp(40), 0, 0, 0, 0, 0) + dp(14);
    if (!draw) return ch;
    card_frame(rectf(x, y, cw, ch), focused);
    float ty = y + dp(14);
    text_draw(h, &a, NULL, x + dp(20), ty, T.c.text);
    st_block(t, &b, 17, cw - dp(40), 0, x + dp(20), ty + text_line_height(&a) + dp(6), T.c.textMedium, 1);
    return ch;
}

static int upper_utf8(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < n;) {
        uint32_t cp;
        int l = *p < 0x80 ? 1 : (*p >> 5) == 6 ? 2 : (*p >> 4) == 14 ? 3 : 4;
        if (l == 1) cp = *p;
        else if (l == 2) cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        else if (l == 3) cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        else cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) |
                  (p[3] & 0x3F);
        if (cp >= 'a' && cp <= 'z') cp -= 32;
        else if ((cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)) cp -= 32;
        else if (cp >= 0x100 && cp <= 0x17F && (cp & 1) && cp != 0x131 && cp != 0x138 && cp != 0x149) cp -= 1;
        else if (cp >= 0x430 && cp <= 0x44F) cp -= 32;
        else if (cp >= 0x450 && cp <= 0x45F) cp -= 80;
        if (cp < 0x80) out[o++] = (char)cp;
        else if (cp < 0x800) { out[o++] = (char)(0xC0 | (cp >> 6)); out[o++] = (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out[o++] = (char)(0xE0 | (cp >> 12)); out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        } else {
            out[o++] = (char)(0xF0 | (cp >> 18)); out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[o++] = (char)(0x80 | (cp & 0x3F));
        }
        p += l;
    }
    out[o] = 0;
    return (int)o;
}

static float badge(const char *title, float x, float y, int draw)
{
    Argb c = !strcmp(title, "New") ? T.c.accent : !strcmp(title, "Fixed") ? 0xFF00A86Bu
           : !strcmp(title, "Changed") ? 0xFF3A3A44u : 0xFF2A2A31u;
    const char *label = !strcmp(title, "New") ? tr(S_info_badge_new) : !strcmp(title, "Changed") ? tr(S_info_badge_changed)
                      : !strcmp(title, "Fixed") ? tr(S_info_badge_fixed) : !strcmp(title, "Removed") ? tr(S_info_badge_removed)
                      : title;
    char up[128];
    upper_utf8(label, up, sizeof up);
    TextStyle s = st_font(9, FW_BOLD, 0.5f);
    float h = text_line_height(&s) + 2 * dp(3);
    if (draw) {
        float w = text_measure(up, &s, NULL).w + 2 * dp(8);
        gfx_rrect(rectf(x, y, w, h), rad(6), c);
        text_draw(up, &s, NULL, x + dp(8), y + dp(3), 0xFFFFFFFFu);
    }
    return h;
}

static float version_card(int v, float x, float y, float w, int focused, int draw)
{
    float cw = w < dp(900) ? w : dp(900);
    const ClVersion *ver = &versions[v];
    TextStyle num = st_font(17, FW_EXTRABOLD, 0.5f), dat = st_font(11, FW_REGULAR, 0.5f), dot = st_font(12, FW_REGULAR, 0.5f);
    float head = text_line_height(&num);
    float tw = cw - dp(40);
    float bullet_x = ceilf(text_measure("\xE2\x80\xA2", &dot, NULL).w) + dp(8);
    float h = dp(14) + head;
    for (int s = ver->first_section; s < ver->first_section + ver->n_sections; s++) {
        h += dp(8) + badge(sections[s].title, 0, 0, 0);
        for (int b = sections[s].first_bullet; b < sections[s].first_bullet + sections[s].n_bullets; b++)
            h += dp(4) + rich(bullets[b], tw - bullet_x, 0, 0, 0);
    }
    h += dp(14);
    if (!draw) return h;
    card_frame(rectf(x, y, cw, h), focused);
    float tx = x + dp(20), ty = y + dp(14);
    text_draw(ver->number, &num, NULL, tx, ty, T.c.text);
    if (ver->date) {
        float nw = text_measure(ver->number, &num, NULL).w;
        /* Row(verticalAlignment = Bottom): the date's box (with 2 dp bottom padding) ends with the number's */
        text_draw(ver->date, &dat, NULL, tx + nw + dp(10), ty + head - dp(2) - text_line_height(&dat), T.c.textMuted);
    }
    ty += head;
    for (int s = ver->first_section; s < ver->first_section + ver->n_sections; s++) {
        ty += dp(8);
        ty += badge(sections[s].title, tx, ty, 1);
        for (int b = sections[s].first_bullet; b < sections[s].first_bullet + sections[s].n_bullets; b++) {
            ty += dp(4);
            text_draw("\xE2\x80\xA2", &dot, NULL, tx, ty, T.c.textMuted);
            ty += rich(bullets[b], tw - bullet_x, tx + bullet_x, ty, 1);
        }
    }
    return h;
}

/* ---------------------------------------------------------------- layout and drawing */

static void about_texts(const char *pars[2], char *footer, size_t n)
{
    pars[0] = tr(S_webos_info_about_public);           /* the same in both editions */
    pars[1] = tr(S_info_about_2);
    TRF(footer, n, S_info_about_footer, TA_S(app_version()));
}

int ip_layout(int page, float w, float *ys, float *hs, int max, int *focusable_from, float *content_h)
{
    int n = 0;
    float y = 0;
    *focusable_from = 0;
    switch (page) {
    case INFO_ABOUT: {
        const char *pars[2];
        char foot[160];
        about_texts(pars, foot, sizeof foot);
        ys[0] = 0;
        hs[0] = text_card(pars, 2, foot, 0, 0, w, 0);
        /* the one focusable card: OK shows the tour again (settings_screen.c) */
        ys[1] = hs[0] + dp(10);
        hs[1] = section_card(tr(S_webos_tour_again_title), tr(S_webos_tour_again_text), 0, 0, w, 0, 0);
        n = 2;
        *focusable_from = 1;
        y = ys[1] + hs[1];
        break;
    }
    case INFO_CHANGES:
        cl_load();
        if (!n_versions) {
            const char *e[1] = { tr(S_info_changes_empty) };
            ys[0] = 0; hs[0] = text_card(e, 1, NULL, 0, 0, w, 0);
            n = 1; *focusable_from = 1; y = hs[0];
            break;
        }
        for (int v = 0; v < n_versions && n < max; v++) {
            ys[n] = y; hs[n] = version_card(v, 0, 0, w, 0, 0);
            y += hs[n++] + dp(10);
        }
        y += dp(48) - dp(10);
        break;
    default: {
        static Sect s[24];
        const char *intro;
        int m = page_sections(page, s, &intro);
        if (intro) {
            ys[0] = 0; hs[0] = text_card(&intro, 1, NULL, 0, 0, w, 0);
            y = hs[0] + dp(10);
            n = 1;
            *focusable_from = 1;
        }
        for (int i = 0; i < m && n < max; i++) {
            ys[n] = y; hs[n] = section_card(s[i].h, s[i].t, 0, 0, w, 0, 0);
            y += hs[n++] + dp(10);
        }
        y += dp(48) - dp(10);
        break;
    }
    }
    *content_h = y;
    return n;
}

void ip_draw(int page, float x, float y, float w, float view_h, float scroll, int focus)
{
    float ys[64], hs[64], content;
    int first, n = ip_layout(page, w, ys, hs, 64, &first, &content);
    gfx_push_clip(rectf(x - dp(8), y, w + dp(16), view_h));
    static Sect s[24];
    const char *intro;
    page_sections(page, s, &intro);
    for (int i = 0; i < n; i++) {
        float cy = y + ys[i] - scroll;
        if (cy > y + view_h || cy + hs[i] < y) continue;
        int focused = i == focus;
        switch (page) {
        case INFO_ABOUT: {
            const char *pars[2];
            char foot[160];
            about_texts(pars, foot, sizeof foot);
            if (i == 0) text_card(pars, 2, foot, x, cy, w, 1);
            else section_card(tr(S_webos_tour_again_title), tr(S_webos_tour_again_text), x, cy, w, focused, 1);
            break;
        }
        case INFO_CHANGES:
            if (!n_versions) { const char *e[1] = { tr(S_info_changes_empty) }; text_card(e, 1, NULL, x, cy, w, 1); }
            else version_card(i, x, cy, w, focused, 1);
            break;
        default:
            if (intro && i == 0) text_card(&intro, 1, NULL, x, cy, w, 1);
            else section_card(s[i - (intro != NULL)].h, s[i - (intro != NULL)].t, x, cy, w, focused, 1);
            break;
        }
    }
    gfx_pop_clip();
}
