/*
 * Fakes for the unit tests of P08 (theme, skins, anim, focus, scroll): the kernel, prefs, clock, JSON writer and gfx
 * functions those files call, so a test links only the module under test (+ sj.c) and no SDL.
 * Include once per test after defining what it needs:
 *   FAKE_THEME  - a plain Theme T / TV (tests that do not link theme.c)
 *   FAKE_PREFS  - an in-memory SharedPreferences-like store with listeners and batches
 *   FAKE_JW     - the jw.h writer (compact, the header's escaping rules)
 *   FAKE_GFX    - gfx.h primitives that record the last stroke/glow
 */
#ifndef P08_FAKES_H
#define P08_FAKES_H

#define SDL_MAIN_HANDLED
#include "types.h"
#include "app.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s line %d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* ---- kernel ---- */
static Uint32 fake_now = 1000;
static int fake_animating, fake_emits, fake_last_ev, fake_dirty;
Uint32 app_now(void) { return fake_now; }
void app_animating(void) { fake_animating++; }
void app_dirty(void) { fake_dirty++; }
void app_dirty_at(Uint32 when_ms) { (void)when_ms; fake_dirty++; }
static int fake_mouse_mode;      /* keys_mouse_mode() for focus.c */
int keys_mouse_mode(void) { return fake_mouse_mode; }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    (void)a;
    fake_emits++;
    fake_last_ev = ev;
    if (free_fn) free_fn(data);
}
int64_t wall_ms(void) { return 1764590400000LL; }   /* 2025-12-01T12:00:00Z -> base36 "min3kao0" */

#ifdef FAKE_THEME
#include "theme.h"
Theme T, TV;
#endif

#ifdef FAKE_PREFS
#include "prefs.h"
#define FP_MAX 64
static struct { char key[64]; char *val; int is_bool; } fp[FP_MAX];
static int fp_n, fp_batch, fp_batch_dirty, fp_notifies;
static struct { char prefix[64]; PrefListener fn; void *ud; } fp_l[8];
static int fp_nl;

static void fp_notify(const char *key)
{
    fp_notifies++;
    if (fp_batch) { fp_batch_dirty = 1; return; }
    for (int i = 0; i < fp_nl; i++)
        if (!strncmp(key, fp_l[i].prefix, strlen(fp_l[i].prefix))) fp_l[i].fn(key, fp_l[i].ud);
}

static int fp_find(const char *k)
{
    for (int i = 0; i < fp_n; i++)
        if (!strcmp(fp[i].key, k)) return i;
    return -1;
}

int prefs_raw_get(const char *key, int *is_bool, int *b, const char **s)
{
    int i = fp_find(key);
    if (i < 0) return 0;
    if (is_bool) *is_bool = fp[i].is_bool;
    if (b) *b = !strcmp(fp[i].val, "true");
    if (s) *s = fp[i].val;
    return 1;
}

static void fp_set(const char *key, const char *v, int is_bool)
{
    int i = fp_find(key);
    if (i < 0) { i = fp_n++; snprintf(fp[i].key, sizeof fp[i].key, "%s", key); fp[i].val = NULL; }
    free(fp[i].val);
    fp[i].val = malloc(strlen(v) + 1);
    strcpy(fp[i].val, v);
    fp[i].is_bool = is_bool;
    fp_notify(key);
}

void prefs_raw_set_str(const char *key, const char *v) { fp_set(key, v ? v : "", 0); }
void prefs_raw_set_bool(const char *key, int v) { fp_set(key, v ? "true" : "false", 1); }

void prefs_raw_remove(const char *key)
{
    int i = fp_find(key);
    if (i < 0) return;
    free(fp[i].val);
    fp[i] = fp[--fp_n];
    fp_notify(key);
}

void prefs_batch_begin(void) { fp_batch++; }
void prefs_batch_end(void)
{
    if (fp_batch > 0 && --fp_batch == 0 && fp_batch_dirty) { fp_batch_dirty = 0; fp_notify("*"); }
}

int prefs_listen(const char *prefix, PrefListener fn, void *ud)
{
    snprintf(fp_l[fp_nl].prefix, sizeof fp_l[fp_nl].prefix, "%s", prefix ? prefix : "");
    fp_l[fp_nl].fn = fn;
    fp_l[fp_nl].ud = ud;
    return ++fp_nl;
}

static const char *fp_get(const char *k)
{
    int i = fp_find(k);
    return i < 0 ? NULL : fp[i].val;
}

static void fp_clear(void)
{
    while (fp_n) { free(fp[fp_n - 1].val); fp_n--; }
    /* the colour tests compare against the plain skin: the tint, on by default since, starts off
     * (stored without a notification, as if it had been there) */
    snprintf(fp[0].key, sizeof fp[0].key, "%s", "pref_tint_neutrals");
    fp[0].val = malloc(6);
    strcpy(fp[0].val, "false");
    fp[0].is_bool = 1;
    fp_n = 1;
}
#endif

#ifdef FAKE_JW
#include "jw.h"
static void jw_add(JsonW *w, const char *s, size_t n)
{
    if (w->len + n + 1 > w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 256;
        while (cap < w->len + n + 1) cap *= 2;
        w->buf = realloc(w->buf, cap);
        w->cap = cap;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = 0;
}
static void jw_sep(JsonW *w)
{
    if (w->depth > 0 && !w->first[w->depth]) jw_add(w, ",", 1);
    if (w->depth > 0) w->first[w->depth] = 0;
}
void jw_init(JsonW *w, int pretty) { memset(w, 0, sizeof *w); w->pretty = pretty; jw_add(w, "", 0); }
static int jw_after_key;
static char jw_close[64];
void jw_obj(JsonW *w) { if (!jw_after_key) jw_sep(w); jw_after_key = 0; jw_add(w, "{", 1); w->first[++w->depth] = 1; jw_close[w->depth] = '}'; }
void jw_arr(JsonW *w) { if (!jw_after_key) jw_sep(w); jw_after_key = 0; jw_add(w, "[", 1); w->first[++w->depth] = 1; jw_close[w->depth] = ']'; }
void jw_end(JsonW *w) { jw_add(w, &jw_close[w->depth], 1); w->depth--; }
static void jw_quoted(JsonW *w, const char *s)
{
    jw_add(w, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char b[8];
        if (*p == '"') jw_add(w, "\\\"", 2);
        else if (*p == '\\') jw_add(w, "\\\\", 2);
        else if (*p == '\n') jw_add(w, "\\n", 2);
        else if (*p == '\t') jw_add(w, "\\t", 2);
        else if (*p == '\b') jw_add(w, "\\b", 2);
        else if (*p == '\f') jw_add(w, "\\f", 2);
        else if (*p == '\r') jw_add(w, "\\r", 2);
        else if (*p < 0x20) { snprintf(b, sizeof b, "\\u%04x", *p); jw_add(w, b, 6); }
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
            jw_add(w, p[2] == 0xA8 ? "\\u2028" : "\\u2029", 6);
            p += 2;
        } else jw_add(w, (const char *)p, 1);
    }
    jw_add(w, "\"", 1);
}
void jw_key(JsonW *w, const char *k) { jw_sep(w); jw_quoted(w, k); jw_add(w, ":", 1); jw_after_key = 1; }
void jw_str(JsonW *w, const char *s)
{
    if (!jw_after_key) jw_sep(w);
    jw_after_key = 0;
    if (s) jw_quoted(w, s); else jw_add(w, "null", 4);
}
void jw_kstr(JsonW *w, const char *k, const char *v) { jw_key(w, k); jw_str(w, v); }
void jw_kint(JsonW *w, const char *k, long long v)
{
    char b[32];
    jw_key(w, k);
    jw_after_key = 0;
    snprintf(b, sizeof b, "%lld", v);
    jw_add(w, b, strlen(b));
}
char *jw_take(JsonW *w, size_t *len)
{
    char *b = w->buf;
    if (len) *len = w->len;
    memset(w, 0, sizeof *w);
    return b;
}
#endif

#ifdef FAKE_GFX
#include "gfx.h"
static Rectf g_stroke_r, g_glow_r;
static float g_stroke_rad, g_stroke_w, g_glow_blur, g_circle_r;
static Argb g_stroke_c, g_glow_c;
static int g_strokes, g_glows, g_circles;
void gfx_rrect_stroke(Rectf r, float radius_px, float width_px, Argb c)
{
    g_stroke_r = r; g_stroke_rad = radius_px; g_stroke_w = width_px; g_stroke_c = c; g_strokes++;
}
void gfx_glow(Rectf r, float radius_px, float blur_px, Argb c)
{
    (void)radius_px;
    g_glow_r = r; g_glow_blur = blur_px; g_glow_c = c; g_glows++;
}
void gfx_circle_stroke(float cx, float cy, float r, float width_px, Argb c)
{
    (void)cx; (void)cy; (void)width_px; (void)c;
    g_circle_r = r; g_circles++;
}
Rectf gfx_frame_rect(Rectf r) { return r; }   /* no transform, no clip */
int gfx_clip_depth(void) { return 0; }
unsigned gfx_clip_serial(int level) { (void)level; return 0; }
unsigned gfx_clip_pushes(void) { return 0; }
#endif

static inline int near_u8(Argb a, Argb b, int tol)
{
    for (int s = 0; s < 32; s += 8) {
        int d = (int)((a >> s) & 255) - (int)((b >> s) & 255);
        if (d > tol || d < -tol) return 0;
    }
    return 1;
}

static inline int near_f(float a, float b, float eps) { return a - b <= eps && b - a <= eps; }

#endif
