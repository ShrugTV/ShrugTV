/*
 * The stream accent (accent.h) and the switches of the three design options (#608, #613, #615).
 *
 * Cost (docs/arch/P08.md "Design options"): the dominant colour is computed once per decoded picture on the image
 * worker (accent_dominant, 256 samples), clamped once per picture and channel here (accent_learn), so a frame only
 * compares a login and returns a cached colour. Only the 300 ms cross-fade between two channels computes one Oklab
 * lerp per drawn frame. With pref_accent_source "skin" (the default) every function returns the theme's colours
 * after one int test and no picture is looked up.
 */
#include "accent.h"
#include "app.h"
#include "img.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define FADE_MS 300
#define MAPN 64                       /* channels remembered (LRU) */

static int stream_mode, ph_art;

int accent_stream_mode(void) { return stream_mode; }
int accent_placeholder_art(void) { return ph_art; }

/* ---------------------------------------------------------------- colour maths (pure) */

static double s2l(double c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
static double l2s(double c) { return c <= 0.0031308 ? 12.92 * c : 1.055 * pow(c, 1 / 2.4) - 0.055; }

static void lab_of(Argb c, double *L, double *A, double *B)
{
    double r = s2l(ARGB_R(c) / 255.0), g = s2l(ARGB_G(c) / 255.0), b = s2l(ARGB_B(c) / 255.0);
    double l = cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m = cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s = cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    *L = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
    *A = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    *B = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
}

/* linear sRGB of an Oklab colour; 1 = inside the gamut */
static int lin_of(double L, double A, double B, double rgb[3])
{
    double l = L + 0.3963377774 * A + 0.2158037573 * B;
    double m = L - 0.1055613458 * A - 0.0638541728 * B;
    double s = L - 0.0894841775 * A - 1.2914855480 * B;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    rgb[0] = 4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    rgb[1] = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    rgb[2] = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    for (int i = 0; i < 3; i++)
        if (rgb[i] < -0.0005 || rgb[i] > 1.0005) return 0;
    return 1;
}

static Argb argb_of(const double rgb[3])
{
    Uint32 c[3];
    for (int i = 0; i < 3; i++) {
        double v = rgb[i] < 0 ? 0 : rgb[i] > 1 ? 1 : rgb[i];
        c[i] = (Uint32)(l2s(v) * 255.0 + 0.5);
    }
    return ARGB(255, c[0] << 16 | c[1] << 8 | c[2]);
}

static double lum_lin(const double rgb[3])
{
    double r = rgb[0] < 0 ? 0 : rgb[0], g = rgb[1] < 0 ? 0 : rgb[1], b = rgb[2] < 0 ? 0 : rgb[2];
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

Argb accent_oklch(double L, double C, double hue)
{
    double rgb[3];
    for (int i = 0; i < 12 && !lin_of(L, C * cos(hue), C * sin(hue), rgb); i++) C *= 0.85;
    return argb_of(rgb);
}

double accent_lightness(Argb c)
{
    double L, A, B;
    lab_of(c, &L, &A, &B);
    return L;
}

Argb accent_dominant(const Uint32 *px, int w, int h, int pitch)
{
    if (!px || w <= 0 || h <= 0 || pitch < w) return 0;
    int nx = w < 16 ? w : 16, ny = h < 16 ? h : 16, n = 0;
    float wsum[24] = { 0 }, rs[24] = { 0 }, gs[24] = { 0 }, bs[24] = { 0 };
    for (int y = 0; y < ny; y++) {
        const Uint32 *row = px + (size_t)((2 * y + 1) * h / (2 * ny)) * (size_t)pitch;
        for (int x = 0; x < nx; x++) {
            Uint32 c = row[(2 * x + 1) * w / (2 * nx)];
            if ((c >> 24) < 128) continue;              /* masked corner of an avatar or a card */
            n++;
            float r = ARGB_R(c) / 255.0f, g = ARGB_G(c) / 255.0f, b = ARGB_B(c) / 255.0f;
            float mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            float d = mx - mn, sat = mx > 0 ? d / mx : 0;
            if (sat < 0.2f || mx < 0.2f) continue;      /* grey, black, white: no hue to speak of */
            float hue = mx == r ? (g - b) / d : mx == g ? 2 + (b - r) / d : 4 + (r - g) / d;
            if (hue < 0) hue += 6;
            int k = (int)(hue * 4) % 24;                /* 15 degree buckets */
            float wt = sat * sat * mx;                  /* vivid samples count more than pale ones */
            wsum[k] += wt;
            rs[k] += r * wt;
            gs[k] += g * wt;
            bs[k] += b * wt;
        }
    }
    if (!n) return 0;
    int best = -1;
    float best_w = 0;
    for (int k = 0; k < 24; k++) {
        float s = wsum[(k + 23) % 24] + wsum[k] + wsum[(k + 1) % 24];
        if (s > best_w) { best_w = s; best = k; }
    }
    if (best < 0 || best_w < 0.03f * (float)n) return 0;   /* a few coloured pixels in a grey picture */
    float r = 0, g = 0, b = 0;
    for (int j = -1; j <= 1; j++) {
        int k = (best + 24 + j) % 24;
        r += rs[k];
        g += gs[k];
        b += bs[k];
    }
    Uint32 R = (Uint32)(r / best_w * 255 + 0.5f), G = (Uint32)(g / best_w * 255 + 0.5f),
           B = (Uint32)(b / best_w * 255 + 0.5f);
    return ARGB(255, (R > 255 ? 255 : R) << 16 | (G > 255 ? 255 : G) << 8 | (B > 255 ? 255 : B));
}

Argb accent_clamp(Argb raw)
{
    if (!raw) return 0;
    double L, A, B, rgb[3];
    lab_of(raw, &L, &A, &B);
    double C = sqrt(A * A + B * B);
    if (C < 1e-4) return 0;
    double hc = A / C, hs = B / C;
    if (C < 0.10) C = 0.10;
    if (C > 0.20) C = 0.20;
    if (L < 0.50) L = 0.50;
    if (L > 0.68) L = 0.68;
    /* white text on it keeps 3:1 (on_color then picks white): darker in steps, never below 0.40 */
    for (;;) {
        double c = C;
        for (int i = 0; i < 12 && !lin_of(L, c * hc, c * hs, rgb); i++) c *= 0.9;   /* into the gamut */
        double contrast = 1.05 / (lum_lin(rgb) + 0.05);
        if (contrast >= 3.0 || L <= 0.40) return argb_of(rgb);
        L -= 0.02;
    }
}

/* ---------------------------------------------------------------- the page's accent (state) */

static struct {
    unsigned owner;                   /* Screen.gen of the page, 0 = none */
    char login[48];
    Argb to;                          /* the stream's colour, 0 = the skin's accent */
    Argb from;                        /* what showed when the fade started */
    Uint32 t0;
    int fading;
    Uint64 frame;                     /* the frame of shown/on (computed once per frame) */
    Argb shown, on;
} cur;

/* ---------------------------------------------------------------- channels */

typedef struct {
    char login[48];
    Argb tone[2];                     /* clamped colour per kind (0 = none) */
    unsigned char known[2];
    unsigned tried[2];                /* img_version() + 1 of the last look-up that found nothing yet */
    unsigned used;
} Chan;

static Chan map[MAPN];
static unsigned use_clock;

static Chan *chan_find(const char *login, int add)
{
    Chan *old = &map[0];
    for (int i = 0; i < MAPN; i++) {
        if (map[i].login[0] && !strcmp(map[i].login, login)) {
            map[i].used = ++use_clock;
            return &map[i];
        }
        if (map[i].used < old->used) old = &map[i];
    }
    if (!add) return NULL;
    memset(old, 0, sizeof *old);
    snprintf(old->login, sizeof old->login, "%s", login);
    old->used = ++use_clock;
    return old;
}

static Argb tone_of(const char *login)
{
    Chan *c = login && *login ? chan_find(login, 0) : NULL;
    if (!c) return 0;
    return c->tone[0] ? c->tone[0] : c->tone[1];
}

void accent_learn(const char *login, const char *url, const ImgReq *rq, int kind)
{
    if (!stream_mode || !login || !*login || !url || !*url || !rq || kind < 0 || kind > 1) return;
    Chan *c = chan_find(login, 1);
    if (c->known[kind]) return;
    unsigned v = img_version() + 1;
    if (c->tried[kind] == v) return;  /* nothing arrived since the last look */
    c->tried[kind] = v;
    Argb raw;
    if (img_tone(url, rq, &raw)) {
        c->known[kind] = 1;
        c->tone[kind] = accent_clamp(raw);
        if (cur.owner && !strcmp(cur.login, login)) accent_follow(cur.owner, login);   /* the page's channel */
    }
}

Argb accent_for(const char *login, Argb fallback)
{
    if (!stream_mode) return fallback;
    Argb t = tone_of(login);
    return t ? t : fallback;
}

/* ---------------------------------------------------------------- the page's accent */

static float ease(float t) { return t <= 0 ? 0 : t >= 1 ? 1 : t * t * (3 - 2 * t); }

static Argb target(void) { return cur.to ? cur.to : T.c.accent; }

static void compute(void)
{
    Uint64 f = app_perf()->frames;
    if (cur.frame == f + 1) return;
    cur.frame = f + 1;
    Argb c = target();
    if (cur.fading) {
        Uint32 el = app_now() - cur.t0;
        if (el >= FADE_MS) cur.fading = 0;
        else {
            c = lerp_oklab(cur.from, c, ease((float)el / FADE_MS));
            app_animating();
        }
    }
    if (c != cur.shown || !cur.on) {
        cur.shown = c;
        cur.on = on_color(c);
    }
}

void accent_follow(unsigned owner, const char *login)
{
    if (!stream_mode || !owner) return;
    if (!login) login = "";
    Argb want = tone_of(login);
    int first = cur.owner != owner;
    if (!first && want == cur.to && !strcmp(login, cur.login)) return;
    Argb from = first ? T.c.accent : (compute(), cur.shown);
    cur.owner = owner;
    snprintf(cur.login, sizeof cur.login, "%s", login);
    cur.to = want;
    cur.from = from;
    cur.t0 = app_now();
    cur.fading = T.s.animations && from != target();
    cur.frame = 0;
    theme_stream_tint(want);
    app_dirty();
}

Argb accent_primary(void)
{
    if (!stream_mode || !cur.owner) return T.c.accent;
    compute();
    return cur.shown;
}

Argb accent_on_primary(void)
{
    if (!stream_mode || !cur.owner) return T.c.onAccent;
    compute();
    return cur.on;
}

static double lum_of(Argb c)
{
    double rgb[3] = { s2l(ARGB_R(c) / 255.0), s2l(ARGB_G(c) / 255.0), s2l(ARGB_B(c) / 255.0) };
    return lum_lin(rgb);
}

/* The stream's colour may replace the focus frame only where it is still easy to see and nobody chose the frame:
 * a built-in skin other than contrast, its own focus colour (no pref_theme_focus, no own skin) and at least 3:1
 * against the page's background. Checked once per (colour, theme), not per frame. */
int accent_ring_allowed(Argb c)
{
    static Argb last_c;
    static unsigned last_gen;
    static int last_ok;
    if (c == last_c && theme_gen() == last_gen && last_gen) return last_ok;
    last_c = c;
    last_gen = theme_gen();
    last_ok = 0;
    if (!c || !strcmp(T.id, "contrast")) return 0;
    const Theme *base = NULL;
    for (int i = 0; i < theme_skin_count() && !base; i++)
        if (!strcmp(theme_skin(i)->id, T.id)) base = theme_skin(i);
    if (!base || base->c.focus != T.c.focus) return 0;
    double a = lum_of(c), b = lum_of(T.c.background);
    last_ok = ((a > b ? a : b) + 0.05) / ((a < b ? a : b) + 0.05) >= 3.0;
    return last_ok;
}

Argb accent_ring(void)
{
    return stream_mode && cur.owner && cur.to && accent_ring_allowed(cur.to) ? accent_primary() : 0;
}

static void drop(void)
{
    memset(&cur, 0, sizeof cur);
    theme_stream_tint(0);
}

void accent_frame(void)
{
    if (!cur.owner) return;
    Screen *t = nav_top();
    int keep = t && (t->gen == cur.owner || (!(t->def->flags & SCR_OPAQUE) && nav_alive(cur.owner)));
    if (!keep) drop();                /* the next page starts with the skin's colours, no fade */
}

/* ---------------------------------------------------------------- switches */

static void read_prefs(void)
{
    int was = stream_mode;
    stream_mode = !strcmp(pref_str(PREF_pref_accent_source), "stream");
    ph_art = pref_bool(PREF_pref_placeholder_art);
    if (was && !stream_mode) drop();
    img_tone_hook(accent_dominant);   /* registered for good: the colour work is tiny next to the decode */
}

static void on_pref(const char *key, void *ud)
{
    (void)ud;
    if (!key || !strcmp(key, "*") || !strcmp(key, "pref_accent_source") || !strcmp(key, "pref_placeholder_art")) {
        read_prefs();
        app_dirty();
    }
}

#ifdef SHRUG_DESKTOP
#include "testdrive.h"
/* testdrive: accent_state - logs the page's accent and reports accent_stream (1 = a stream's colour shows) and
 * accent_rgb (the primary button's colour as a number) */
REGISTER_TD("accent_state", td_accent_state);
int td_accent_state(const char *td_args_)
{
    (void)td_args_;
    Argb p = accent_primary();
    td_log("accent: mode %s, owner %u, channel %s, stream colour %06X, primary %06X, ring %06X",
           stream_mode ? "stream" : "skin", cur.owner, cur.login[0] ? cur.login : "-", (unsigned)(cur.to & 0xFFFFFF),
           (unsigned)(p & 0xFFFFFF), (unsigned)(accent_ring() & 0xFFFFFF));
    td_metric("accent_stream", stream_mode && cur.owner && cur.to ? 1 : 0);
    td_metric("accent_rgb", (double)(p & 0xFFFFFF));
    return 0;
}
#endif

REGISTER_INIT(accent_init, INIT_ICONS);
int accent_init(void)
{
    static int listening;
    read_prefs();
    if (!listening) listening = prefs_listen("", on_pref, NULL);
    return 0;
}
