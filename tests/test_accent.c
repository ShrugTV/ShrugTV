/* LINK: theme.c skins.c */
/*
 * Unit test of src/ui/accent.c and the tint of src/ui/theme.c (P08): the dominant colour of
 * a picture from 16 x 16 samples (vivid hue wins, grey and dark pictures have none, masked corners do not count), the
 * clamp (chroma, lightness, 3:1 for white text), the per-channel memory, the page's accent with its cross-fade and its
 * end when the page leaves, the tinted greys (same lightness, only with the switch, the background keeps the skin's
 * tint while surfaces follow the stream) and what the colour work costs per picture. Kernel, prefs, pictures and the
 * screen stack are faked.
 */
#define FAKE_PREFS
#define FAKE_JW
#include "fixtures/P08/fakes.h"
#include "accent.h"
#include "img.h"
#include "prefs_ids.h"
#include "scr.h"
#include "theme.h"

#include <math.h>
#include <time.h>

int accent_init(void);

/* ---- fakes: typed prefs over the raw store, pictures, screen stack, frames ---- */
const char *pref_str(PrefId id)
{
    const char *v = id == PREF_pref_accent_source ? fp_get("pref_accent_source") : NULL;
    return v ? v : "skin";
}
int pref_bool(PrefId id)
{
    const char *v = id == PREF_pref_placeholder_art ? fp_get("pref_placeholder_art") : NULL;
    return v && !strcmp(v, "true");
}
static PerfStats perf;
const PerfStats *app_perf(void) { return &perf; }
static unsigned img_ver = 1;
static Argb fake_tone;
static int fake_tone_ready, tone_lookups;
static Argb (*hook)(const Uint32 *, int, int, int);
unsigned img_version(void) { return img_ver; }
void img_tone_hook(Argb (*fn)(const Uint32 *, int, int, int)) { hook = fn; }
int img_tone(const char *url, const ImgReq *rq, Argb *out)
{
    (void)url; (void)rq;
    tone_lookups++;
    if (!fake_tone_ready) return 0;
    *out = fake_tone;
    return 1;
}
static const ScreenDef opaque = { "page", 0, SCR_OPAQUE }, overlay = { "menu", 0, SCR_OVERLAY };
static Screen top = { &opaque, NULL, 7, 0, 0 };
static unsigned alive_gen = 7;
Screen *nav_top(void) { return &top; }
int nav_alive(unsigned gen) { return gen == alive_gen; }

static Uint32 *picture(int w, int h, Uint32 fill)
{
    Uint32 *p = malloc(sizeof(Uint32) * (size_t)w * (size_t)h);
    for (int i = 0; i < w * h; i++) p[i] = fill;
    return p;
}

void td_log(const char *fmt, ...) { (void)fmt; }
void td_metric(const char *n, double v) { (void)n; (void)v; }

static double lab_l(Argb c) { return accent_lightness(c); }

static double contrast_white(Argb c)
{
    double v[3] = { ARGB_R(c) / 255.0, ARGB_G(c) / 255.0, ARGB_B(c) / 255.0 };
    for (int i = 0; i < 3; i++) v[i] = v[i] <= 0.04045 ? v[i] / 12.92 : pow((v[i] + 0.055) / 1.055, 2.4);
    return 1.05 / (0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2] + 0.05);
}

static void test_dominant(void)
{
    /* grey and black: no colour */
    Uint32 *g = picture(64, 36, 0xFF808080);
    CHECK(accent_dominant(g, 64, 36, 64) == 0);
    Uint32 *k = picture(64, 36, 0xFF050505);
    CHECK(accent_dominant(k, 64, 36, 64) == 0);
    /* mostly grey with a red quarter: red wins */
    for (int y = 0; y < 36; y++)
        for (int x = 0; x < 32; x++) if (y < 18) g[y * 64 + x] = 0xFFD02020;
    Argb d = accent_dominant(g, 64, 36, 64);
    CHECK(d && ARGB_R(d) > 180 && ARGB_G(d) < 60 && ARGB_B(d) < 60);
    /* a pale blue majority loses against a vivid green minority */
    for (int i = 0; i < 64 * 36; i++) g[i] = i % 64 < 40 ? 0xFFB4BED2 : 0xFF10D040;
    d = accent_dominant(g, 64, 36, 64);
    CHECK(d && ARGB_G(d) > ARGB_R(d) && ARGB_G(d) > ARGB_B(d));
    /* transparent pixels (an avatar's corners) do not count; a picture of only those has none */
    Uint32 *t = picture(40, 40, 0x00FF0000);
    CHECK(accent_dominant(t, 40, 40, 40) == 0);
    for (int y = 10; y < 30; y++) for (int x = 10; x < 30; x++) t[y * 40 + x] = 0xFF2040E0;
    d = accent_dominant(t, 40, 40, 40);
    CHECK(d && ARGB_B(d) > 200 && ARGB_R(d) < 80);
    /* pitch larger than the width, pictures smaller than 16 x 16 */
    Uint32 *pp = picture(10, 4, 0xFFE0A000);
    d = accent_dominant(pp, 8, 4, 10);
    CHECK(d && ARGB_R(d) > 200 && ARGB_B(d) < 40);
    CHECK(accent_dominant(NULL, 8, 4, 10) == 0 && accent_dominant(pp, 0, 4, 10) == 0);
    free(g); free(k); free(t); free(pp);
}

static void test_clamp(void)
{
    CHECK(accent_clamp(0) == 0);
    CHECK(accent_clamp(0xFF808080) == 0);           /* no hue */
    static const Argb raw[] = { 0xFFFFFF00, 0xFF00FFFF, 0xFF200008, 0xFFFF0000, 0xFF101060, 0xFFC0FFC0, 0xFF9147FF };
    for (size_t i = 0; i < sizeof raw / sizeof raw[0]; i++) {
        Argb c = accent_clamp(raw[i]);
        CHECK(c != 0 && ARGB_A(c) == 255);
        CHECK(contrast_white(c) >= 2.95);           /* white text on the button */
        CHECK(lab_l(c) >= 0.39 && lab_l(c) <= 0.69);
        /* the button's text (on_color) reads on it: white, or #111 on the lighter ones */
        CHECK(on_color(c) == 0xFFFFFFFF ? contrast_white(c) >= 4.3 : contrast_white(c) < 4.5);
    }
    /* the hue stays: a yellow stays warm, a cyan stays cold */
    Argb y = accent_clamp(0xFFFFFF00), cy = accent_clamp(0xFF00FFFF);
    CHECK(ARGB_R(y) > ARGB_B(y) && ARGB_B(cy) > ARGB_R(cy));
}

static void test_page_accent(void)
{
    fp_clear();
    theme_init();
    accent_init();
    /* skin mode (default): the theme's colours, no picture looked up */
    tone_lookups = 0;
    fake_tone = 0xFFD02020;
    fake_tone_ready = 1;
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    accent_learn("alice", "http://x/a.png", &rq, 0);
    accent_follow(7, "alice");
    CHECK(tone_lookups == 0);
    CHECK(accent_primary() == T.c.accent && accent_on_primary() == T.c.onAccent && accent_ring() == 0);
    CHECK(accent_for("alice", 0x12345678) == 0x12345678);
    CHECK(hook == accent_dominant);

    /* stream mode: learnt once per channel, the page follows it with a 300 ms fade */
    prefs_raw_set_str("pref_accent_source", "stream");
    CHECK(accent_stream_mode());
    accent_learn("alice", "http://x/a.png", &rq, 0);
    accent_learn("alice", "http://x/a.png", &rq, 0);
    CHECK(tone_lookups == 1);
    Argb want = accent_clamp(0xFFD02020);
    CHECK(accent_for("alice", 0) == want);
    fake_now = 5000;
    perf.frames = 10;
    accent_follow(7, "alice");
    CHECK(accent_primary() == T.c.accent);         /* the fade starts at the skin's colour */
    fake_now = 5150;
    perf.frames = 11;
    Argb mid = accent_primary();
    CHECK(mid != T.c.accent && mid != want);
    fake_now = 5300;
    perf.frames = 12;
    CHECK(accent_primary() == want && accent_ring() == want && accent_on_primary() == on_color(want));
    /* a picture not decoded yet: looked up again only after another picture arrived */
    fake_tone_ready = 0;
    tone_lookups = 0;
    accent_learn("bob", "http://x/b.png", &rq, 0);
    accent_learn("bob", "http://x/b.png", &rq, 0);
    CHECK(tone_lookups == 1);
    img_ver++;
    accent_learn("bob", "http://x/b.png", &rq, 0);
    CHECK(tone_lookups == 2);
    /* a grey avatar: the stream picture's colour is the fallback */
    fake_tone_ready = 1;
    fake_tone = 0;
    img_ver++;
    accent_learn("bob", "http://x/b.png", &rq, 0);
    fake_tone = 0xFF2040E0;
    accent_learn("bob", "http://x/b_thumb.png", &rq, 1);
    CHECK(accent_for("bob", 0) == accent_clamp(0xFF2040E0));
    /* a channel without any colour: the skin's accent, no ring */
    accent_follow(7, "carol");
    perf.frames = 13;
    fake_now = 6000;
    CHECK(accent_primary() == T.c.accent && accent_ring() == 0);
    /* under an overlay the page keeps it; once another opaque page is on top it ends at once */
    accent_follow(7, "alice");
    fake_now = 7000;
    perf.frames = 14;
    top.def = &overlay;
    top.gen = 8;
    accent_frame();
    CHECK(accent_ring() == want);
    top.def = &opaque;
    accent_frame();
    perf.frames = 15;
    CHECK(accent_primary() == T.c.accent && accent_ring() == 0);
    /* back to skin mode: everything the theme's */
    top.gen = 7;
    accent_follow(7, "alice");
    prefs_raw_set_str("pref_accent_source", "skin");
    CHECK(!accent_stream_mode() && accent_primary() == T.c.accent && accent_ring() == 0);
}

static void test_tint(void)
{
    fp_clear();
    prefs_raw_set_bool("pref_tint_neutrals", 0);   /* on by default since: start from off */
    theme_init();
    Theme plain = T;
    /* off: the skin exactly (Standard screenshots stay pixel-identical) */
    CHECK(T.c.background == 0xFF0B0B0E && T.c.surface == 0xFF17171C && T.c.textMuted == 0xFFADADB8);
    unsigned g0 = theme_gen();
    theme_stream_tint(0xFFD02020);              /* without the switch: nothing */
    CHECK(T.c.surface == 0xFF17171C && theme_gen() == g0);
    theme_stream_tint(0);
    /* on: the greys lean towards the accent's hue, lightness kept within rounding */
    prefs_raw_set_bool("pref_tint_neutrals", 1);
    CHECK(T.c.background != plain.c.background && T.c.surface != plain.c.surface);
    CHECK(T.c.textMuted != plain.c.textMuted && T.c.text == plain.c.text && T.c.accent == plain.c.accent);
    CHECK(fabs(lab_l(T.c.background) - lab_l(plain.c.background)) < 0.01);
    CHECK(fabs(lab_l(T.c.textMuted) - lab_l(plain.c.textMuted)) < 0.01);
    CHECK(ARGB_B(T.c.background) > ARGB_G(T.c.background));   /* towards #9147FF: more blue than green */
    printf("tint: background %06X -> %06X, surface %06X -> %06X, textMuted %06X -> %06X\n",
           (unsigned)(plain.c.background & 0xFFFFFF), (unsigned)(T.c.background & 0xFFFFFF),
           (unsigned)(plain.c.surface & 0xFFFFFF), (unsigned)(T.c.surface & 0xFFFFFF),
           (unsigned)(plain.c.textMuted & 0xFFFFFF), (unsigned)(T.c.textMuted & 0xFFFFFF));
    /* a stream accent: surfaces follow it, the background keeps the skin's tint; once per change */
    Argb bg = T.c.background, sf = T.c.surface;
    unsigned g1 = theme_gen();
    theme_stream_tint(0xFF20C040);
    CHECK(T.c.background == bg && ARGB_G(T.c.surface) >= ARGB_G(sf) && ARGB_B(T.c.surface) < ARGB_B(sf));
    CHECK(theme_gen() == g1 + 1);
    theme_stream_tint(0xFF20C040);
    CHECK(theme_gen() == g1 + 1);
    theme_stream_tint(0);
    CHECK(T.c.surface == sf);
    /* a theme reload keeps the stream's surfaces */
    theme_stream_tint(0xFF20C040);
    Argb green_sf = T.c.surface;
    theme_reload();
    CHECK(T.c.surface == green_sf);
    theme_stream_tint(0);
    prefs_raw_set_bool("pref_tint_neutrals", 0);
    CHECK(!memcmp(&T.c, &plain.c, sizeof T.c));
}

/* full-saturation sRGB hue h (degrees) */
static Argb hue_rgb(int h)
{
    float x = (float)(h % 60) / 60.0f;
    Uint32 up = (Uint32)(x * 255 + 0.5f), dn = 255 - up;
    switch (h / 60 % 6) {
    case 0: return ARGB(255, 0xFF0000 | up << 8);
    case 1: return ARGB(255, dn << 16 | 0xFF00);
    case 2: return ARGB(255, 0xFF00 | up);
    case 3: return ARGB(255, dn << 8 | 0xFF);
    case 4: return ARGB(255, up << 16 | 0xFF);
    default: return ARGB(255, 0xFF0000 | dn);
    }
}

static int allowed_hues(void)
{
    int ok = 0;
    for (int h = 0; h < 360; h += 5) ok += accent_ring_allowed(accent_clamp(hue_rgb(h)));
    return ok;
}

static void test_ring(void)
{
    /* the stream's frame only where it is easy to see and nobody chose the frame (Gegenpruefung #608) */
    fp_clear();
    theme_init();
    Argb red = accent_clamp(0xFFD02020);
    int all = allowed_hues();
    CHECK(all == 72);                                                    /* shrugtv: every clamped hue >= 3:1 */
    prefs_raw_set_str("pref_skin", "light");
    CHECK(!strcmp(T.id, "light"));
    int light = allowed_hues();
    CHECK(light < 72);                                                   /* yellows/greens fall below 3:1 on #F2F2F5 */
    printf("ring: %d of 72 hues on shrugtv, %d on light\n", all, light);
    prefs_raw_set_str("pref_skin", "contrast");
    CHECK(!strcmp(T.id, "contrast") && allowed_hues() == 0);            /* contrast keeps its yellow frame */
    prefs_raw_set_str("pref_skin", "shrugtv");
    CHECK(accent_ring_allowed(red));
    prefs_raw_set_str("pref_theme_focus", "#FF8800");                    /* an own focus colour wins */
    CHECK(!accent_ring_allowed(red));
    prefs_raw_set_str("pref_theme_focus", "");
    CHECK(accent_ring_allowed(red) && !accent_ring_allowed(0));
}

static void test_cost(void)
{
    /* what one picture costs on the image worker: the 320 x 180 card and the 1920 x 680 hero */
    Uint32 *p = picture(1920, 680, 0xFF406080);
    for (int i = 0; i < 1920 * 680; i += 7) p[i] = 0xFFC03050;
    int n = 20000;
    clock_t c0 = clock();
    volatile Argb sink = 0;
    for (int i = 0; i < n; i++) sink ^= accent_dominant(p, 320, 180, 1920);
    double us_card = (double)(clock() - c0) / CLOCKS_PER_SEC * 1e6 / n;
    c0 = clock();
    for (int i = 0; i < n; i++) sink ^= accent_dominant(p, 1920, 680, 1920);
    double us_hero = (double)(clock() - c0) / CLOCKS_PER_SEC * 1e6 / n;
    c0 = clock();
    for (int i = 0; i < n; i++) sink ^= accent_clamp(0xFF000000u | (Uint32)(i * 2654435761u >> 8));
    double us_clamp = (double)(clock() - c0) / CLOCKS_PER_SEC * 1e6 / n;
    (void)sink;
    printf("cost: dominant %.2f us (card), %.2f us (hero), clamp %.2f us per picture\n", us_card, us_hero, us_clamp);
    CHECK(us_card < 200 && us_hero < 200 && us_clamp < 200);
    free(p);
}

int main(void)
{
    test_dominant();
    test_clamp();
    test_page_accent();
    test_tint();
    test_ring();
    test_cost();
    if (failures) printf("test_accent: %d failure(s)\n", failures);
    else printf("test_accent: ok\n");
    return failures != 0;
}
