/* NEEDS-CONTRACT: text.h app.h gfx.h theme.h */
/*
 * Unit test of the text layout and cache (src/gfx/text.c, P04) with a fake measure: the font backend (fonts.c), the
 * emoji atlas (emoji.c) and the gfx/app calls text.c makes are faked below, so wrapping, ellipsis, tracking,
 * kerning, alignment, emoji clusters, line breaking rules and the colour-free cache key are checked exactly.
 * Fake font at px = 2 * sp: every glyph 0.5 em, space 0.25 em, 'W' 0.8 em, U+2026 0.75 em, CJK 1 em (from a
 * fallback face, slot 2), kerning A-V -0.1 em; ascent round(0.96875 em), descent round(0.2421875 em) like Inter.
 * python tools/build.py test --only test_text
 */
#define SDL_MAIN_HANDLED
#define TEXT_PRIVATE_ONLY          /* the private backend interface of text.c; text.c itself is linked */
#include "text.c"
#undef TEXT_PRIVATE_ONLY
#include "app.h"
#include "gfx.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#undef NEAR                        /* windows.h */
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 0.01f)

/* ---- fakes: app, gfx, theme ---- */
static PerfStats perf;
PerfStats *app_perf_mut(void) { return &perf; }
const PerfStats *app_perf(void) { return &perf; }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { (void)file; (void)line; }
static unsigned font_gen = 1;
unsigned theme_font_gen(void) { return font_gen; }
static int tex_draws;
static Rectf last_dst;
static Argb last_tint;
void gfx_tex(SDL_Texture *t, const SDL_Rect *src, Rectf dst, Argb tint)
{
    (void)t; (void)src;
    tex_draws++;
    last_dst = dst;
    last_tint = tint;
}
/* the window scale (Windows app): textures composed at it are drawn with gfx_tex_px */
static float px_scale = 1;
static int tex_px_draws;
float gfx_px_scale(void) { return px_scale; }
void gfx_tex_px(SDL_Texture *t, Rectf dst, Argb tint)
{
    (void)t;
    tex_draws++;
    tex_px_draws++;
    last_dst = dst;
    last_tint = tint;
}
static int destroys;
void gfx_destroy_texture(SDL_Texture *t, size_t bytes) { (void)t; (void)bytes; destroys++; }
void gfx_drawlog_note(const char *kind, Rectf r, Argb c, const char *text) { (void)kind; (void)r; (void)c; (void)text; }
static int warming;
int gfx_warming(void) { return warming; }
int gfx_deferring(void) { return 0; }
/* a cached layer being drawn (render target set): the frame budget does not apply there */
static int in_layer;
SDL_Renderer *gfx_renderer(void) { return (SDL_Renderer *)&in_layer; }
SDL_Texture *SDLCALL SDL_GetRenderTarget(SDL_Renderer *r) { (void)r; return in_layer ? (SDL_Texture *)&in_layer : NULL; }
static int dirties;
void app_dirty(void) { dirties++; }

/* ---- fake font backend ---- */
struct TxFace { int id; };
static TxFace latin = { 0 }, cjk = { 1 };
int fonts_init(void) { return 0; }
void fonts_resolve(const TextStyle *st, TxFont *out)
{
    memset(out, 0, sizeof *out);
    out->px = st->px > 0 ? st->px : (int)lroundf(st->sp * 2);
    out->weight = st->weight;
    out->primary = &latin;
    out->tracking = st->tracking >= 0 ? st->tracking : 1.0f;
    out->ascent = roundf(out->px * 0.96875f);
    out->descent = roundf(out->px * 0.2421875f);
    out->line_h = st->line_h > 0 ? st->line_h : out->ascent + out->descent;
    out->ul_th = out->st_th = 1;
}
static int cur_px = 20;
TxFace *fonts_face_for(const TxFont *f, uint32_t cp, int *slot)
{
    cur_px = f->px;
    if (cp >= 0x3000 && cp < 0xA000) { *slot = 2; return &cjk; }
    if (cp == 0x2764) { *slot = TX_NO_GLYPH; return &latin; }
    *slot = 0;
    return &latin;
}
int fonts_slot_bundled(int slot) { return slot >= 0; }
float fonts_advance(TxFace *face, uint32_t cp)
{
    float px = (float)cur_px;
    if (face == &cjk) return px;
    if (cp == ' ') return px * 0.25f;
    if (cp == 'W') return px * 0.8f;
    if (cp == 0x2026) return px * 0.75f;
    return px * 0.5f;
}
float fonts_kern(TxFace *face, uint32_t a, uint32_t b)
{
    return face == &latin && a == 'A' && b == 'V' ? -0.1f * (float)cur_px : 0;
}
int fonts_has_glyph(uint32_t cp) { return cp < 0x2000; }
static int order_key;
int fonts_order_key(void) { return order_key; }
int fonts_family_available(int family) { return family == FONT_INTER; }
static TxGlyph composed[256];
static int n_composed, composes;
static float compose_scale;
static unsigned long long compose_us;    /* a slow device: each compose takes this long */
static unsigned long long test_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (unsigned long long)(c.QuadPart * 1000000.0 / (double)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ULL + (unsigned long long)ts.tv_nsec / 1000ULL;
#endif
}
SDL_Texture *fonts_compose(const TxLayout *L, float scale, int *ox, int *oy, int *tw, int *th, size_t *bytes)
{
    composes++;
    compose_scale = scale;
    if (compose_us) {
        unsigned long long t0 = test_us();
        while (test_us() - t0 < compose_us) {}
    }
    n_composed = L->n < 256 ? L->n : 256;
    memcpy(composed, L->g, (size_t)n_composed * sizeof *composed);
    *ox = 0;
    *oy = 0;
    *tw = (int)lroundf(L->w * scale);
    *th = (int)lroundf(L->h * scale);
    *bytes = 100;
    return (SDL_Texture *)&latin;
}
void fonts_trim_to(size_t budget) { (void)budget; }
void fonts_clear(void) {}

/* ---- fake emoji: U+1F600 is emoji 0, '#' + U+20E3 emoji 1, U+00A9 emoji 2 (text default) ---- */
static int emoji_draws;
int emoji_match(const char *s, int len, int *nbytes, int *text_default)
{
    *text_default = 0;
    if (len >= 4 && !memcmp(s, "\xF0\x9F\x98\x80", 4)) { *nbytes = 4; return 0; }
    if (len >= 4 && !memcmp(s, "#\xE2\x83\xA3", 4)) { *nbytes = 4; return 1; }
    if (len >= 2 && !memcmp(s, "\xC2\xA9", 2)) { *nbytes = 2; *text_default = 1; return 2; }
    if (len >= 3 && !memcmp(s, "\xE2\x9D\xA4", 3)) { *nbytes = 3; *text_default = 1; return 3; }
    return -1;
}
void emoji_metrics(int id, float px, float *adv, float *w, float *h, float *bx, float *by)
{
    (void)id;
    *adv = px * 1.25f;
    *w = px * 1.25f;
    *h = px * 1.17f;
    *bx = 0;
    *by = px * 0.93f;
}
void emoji_draw(int id, Rectf dst, Uint8 alpha) { (void)id; (void)dst; (void)alpha; emoji_draws++; }
void emoji_trim(void) {}
int emoji_count(void) { return 4; }

static TextMetrics M(const char *s, float sp, float max_w, int max_lines)
{
    TextStyle st = text_style(sp, FW_REGULAR);
    TextBox b = { max_w, max_lines, TXT_LEFT };
    return text_measure(s, &st, &b);
}

int main(void)
{
    TextStyle st = text_style(10, FW_REGULAR);           /* px 20: glyph 10, space 5, tracking 1 */
    /* single line: advances + tracking per glyph; natural line height */
    TextMetrics m = text_measure("abc", &st, NULL);
    CHECK(NEAR(m.w, 33) && m.lines == 1 && !m.truncated);
    CHECK(NEAR(m.h, 24) && NEAR(m.ascent, 19) && NEAR(m.baseline, 19));
    CHECK(text_px(&st) == 20 && NEAR(text_line_height(&st), 24) && NEAR(text_space_width(&st), 6));
    /* kerning between glyphs of one face */
    CHECK(NEAR(text_measure("AV", &st, NULL).w, 20));
    /* tracking off */
    TextStyle t0 = st;
    t0.tracking = 0;
    CHECK(NEAR(text_measure("abc", &t0, NULL).w, 30));
    /* trailing spaces hang outside the width */
    CHECK(NEAR(text_measure("abc   ", &st, NULL).w, 33));
    /* greedy wrap at spaces */
    m = M("aaa bbb ccc", 10, 75, 0);
    CHECK(m.lines == 2 && NEAR(m.w, 72) && NEAR(m.h, 48) && !m.truncated);
    /* ellipsis on the last allowed line: rest of the text cut to fit with U+2026, spaces before it kept */
    m = M("aaa bbb ccc", 10, 75, 1);
    CHECK(m.lines == 1 && m.truncated && NEAR(m.w, 66));
    TextBox one = { 75, 1, TXT_LEFT };
    text_draw("aaa bbb ccc", &st, &one, 0, 0, 0xFFFFFFFF);
    CHECK(n_composed == 5 && composed[4].cp == 0x2026 && NEAR(composed[4].x, 50.5f) && NEAR(composed[0].x, 0.5f));
    /* two lines + ellipsis */
    m = M("aaa bbb ccc ddd eee", 10, 75, 2);
    CHECK(m.lines == 2 && m.truncated);
    /* a word longer than the line is broken by characters */
    m = M("aaaaaaaaaa", 10, 50, 0);
    CHECK(m.lines == 3 && NEAR(m.w, 44));
    /* hard breaks; with maxLines 1 the first line gets the ellipsis */
    CHECK(M("a\nb", 10, 0, 0).lines == 2);
    m = M("a\nb", 10, 0, 1);
    CHECK(m.lines == 1 && m.truncated && NEAR(m.w, 27));
    CHECK(M("a\n", 10, 100, 0).lines == 2);
    /* CJK: breaks between ideographs, no line starts with closing punctuation (kinsoku) */
    m = M("\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD", 10, 50, 0);
    CHECK(m.lines == 2 && NEAR(m.w, 42));
    m = M("\xE4\xB8\xAD\xE4\xB8\xAD\xE3\x80\x82", 10, 45, 0);
    CHECK(m.lines == 2 && NEAR(m.w, 42));
    /* hyphen: a break after it inside a word */
    m = M("aaaa-bbbb", 10, 60, 0);
    CHECK(m.lines == 2 && NEAR(m.w, 55));
    /* alignment: the block inside the box, each line inside the block */
    TextBox c = { 100, 1, TXT_CENTER };
    text_draw("ab", &st, &c, 10, 5, 0xFFFFFFFF);
    CHECK(NEAR(last_dst.x, 10 + (100 - 22) / 2.0f) && NEAR(last_dst.y, 5));
    TextBox r = { 75, 0, TXT_RIGHT };
    text_draw("aaa bbb c", &st, &r, 0, 0, 0xFFFFFFFF);
    CHECK(n_composed == 7 && NEAR(composed[6].x, 72 - 11 + 0.5f));
    /* emoji: a cluster with its own advance, drawn untinted after the text texture */
    m = text_measure("x\xF0\x9F\x98\x80y", &st, NULL);
    CHECK(NEAR(m.w, 11 + 26 + 11));
    emoji_draws = 0;
    text_draw("x\xF0\x9F\x98\x80y", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(emoji_draws == 1);
    CHECK(NEAR(text_measure("#\xE2\x83\xA3", &st, NULL).w, 26));
    /* text-default emoji: text when a text font has the glyph, emoji when none has it */
    CHECK(NEAR(text_measure("\xC2\xA9", &st, NULL).w, 11));
    CHECK(NEAR(text_measure("\xE2\x9D\xA4", &st, NULL).w, 26));
    /* zero-width characters take no room */
    CHECK(NEAR(text_measure("a\xE2\x80\x8B" "b", &st, NULL).w, 22));
    /* the cache: one texture per string+style+box; colour never re-renders; theme_font_gen does */
    perf.text_renders = perf.text_cache_hits = 0;
    text_draw("cache me", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("cache me", &st, NULL, 0, 0, 0x80FF0000);
    CHECK(perf.text_renders == 1 && perf.text_cache_hits == 1 && last_tint == 0x80FF0000);
    text_measure("measured only", &st, NULL);
    CHECK(perf.text_renders == 1);
    font_gen++;
    text_draw("cache me", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 2);
    /* a language change (another CJK order) composes again, so CJK takes the new language's glyph forms */
    order_key = 1;
    text_draw("cache me", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 3);
    order_key = 0;
    int entries;
    size_t bytes;
    text_cache_stats(&entries, &bytes);
    CHECK(entries > 0 && bytes > 0);
    /* 1000 frames of the same screen compose nothing */
    perf.text_renders = 0;
    for (int f = 0; f < 1000; f++)
        for (int i = 0; i < 20; i++) {
            char buf[32];
            snprintf(buf, sizeof buf, "card %d", i);
            text_draw(buf, &st, NULL, 0, 0, 0xFFFFFFFF);
        }
    CHECK(perf.text_renders == 20);
    text_cache_clear();
    text_cache_stats(&entries, &bytes);
    CHECK(entries == 0 && bytes == 0);
    /* rich text for the chat layout */
    TextRun runs[8];
    int n = text_runs("ab\xE4\xB8\xAD" "c\xF0\x9F\x98\x80", -1, &st, runs, 8);
    CHECK(n == 4 && runs[0].len == 2 && runs[0].font_slot == 0 && NEAR(runs[0].w, 22) && runs[1].font_slot == 2 &&
          runs[2].len == 1 && runs[3].font_slot == -1 && NEAR(runs[3].w, 26));
    CHECK(text_fit("aaa bbb ccc", -1, &st, 75, 1) == 7);
    CHECK(text_fit("aaa bbb ccc", -1, &st, 75, 0) == 8);
    CHECK(text_fit("aaaa", -1, &st, 5, 1) == 0);
    /* explicit line height: extra space split by ascent/descent */
    TextStyle lh = st;
    lh.line_h = 48;
    m = text_measure("a", &lh, NULL);
    CHECK(NEAR(m.h, 48) && NEAR(m.baseline, 19 + 24 * 19.0f / 24.0f));
    /* warm pass: metrics at once, nothing drawn or composed; text_trim composes it, the next
     * draw is a cache hit */
    perf.text_renders = perf.text_cache_hits = 0;
    int draws0 = tex_draws;
    warming = 1;
    TextMetrics wm = text_draw("warm abc", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("warm abc", &st, NULL, 0, 0, 0xFFFFFFFF);          /* queued once */
    warming = 0;
    CHECK(wm.w > 0 && perf.text_renders == 0 && tex_draws == draws0);
    text_trim();
    CHECK(perf.text_renders == 1);
    text_draw("warm abc", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 1 && perf.text_cache_hits == 1 && tex_draws == draws0 + 1);
    text_trim();
    CHECK(perf.text_renders == 1);
    /* frame budget: 5 ms per compose, so the third new text of a frame is past the 8 ms: it
     * gives its metrics, is not drawn, the frame asks for another; text_trim composes it, the next frame draws it */
    compose_us = 5000;
    perf.text_renders = perf.text_cache_hits = 0;
    draws0 = tex_draws;
    int dirty0 = dirties;
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("budget two", &st, NULL, 0, 0, 0xFFFFFFFF);
    TextMetrics bm = text_draw("budget three", &st, NULL, 0, 0, 0xFFFFFFFF);
    TextMetrics bw = text_measure("budget three", &st, NULL);
    CHECK(perf.text_renders == 2 && tex_draws == draws0 + 2);
    CHECK(NEAR(bm.w, bw.w) && bm.w > 0);
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);         /* composed already: drawn past the budget */
    CHECK(tex_draws == draws0 + 3 && dirties == dirty0);
    text_trim();
    CHECK(perf.text_renders == 3 && dirties == dirty0 + 1);
    text_draw("budget three", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 3 && tex_draws == draws0 + 4);
    text_trim();
    CHECK(dirties == dirty0 + 1);                                  /* nothing left out: no extra frame */
    in_layer = 1;                                                  /* a cached layer is drawn once: nothing left out */
    text_draw("layer one", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("layer two", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("layer three", &st, NULL, 0, 0, 0xFFFFFFFF);
    in_layer = 0;
    CHECK(perf.text_renders == 6 && tex_draws == draws0 + 7);
    text_trim();
    CHECK(dirties == dirty0 + 1);
    compose_us = 0;

    /* window scale: composed at the scale, drawn at the layout size; a new scale composes again,
     * the metrics stay */
    text_cache_clear();
    TextMetrics m1 = text_draw("scaled", &st, NULL, 100, 50, 0xFFFFFFFF);
    int c0 = composes, px0 = tex_px_draws;
    CHECK(compose_scale == 1.0f && NEAR(last_dst.w, m1.w));
    px_scale = 1.5f;
    int d0 = destroys;
    TextMetrics m2 = text_draw("scaled", &st, NULL, 100, 50, 0xFFFFFFFF);
    CHECK(composes == c0 + 1 && compose_scale == 1.5f && destroys == d0 + 1 && tex_px_draws == px0 + 1);
    CHECK(NEAR(m2.w, m1.w) && NEAR(m2.h, m1.h) && fabsf(last_dst.w - m1.w) < 0.5f && NEAR(last_dst.x, 100));
    text_draw("scaled", &st, NULL, 100, 50, 0xFFFFFFFF);
    CHECK(composes == c0 + 1);                                     /* steady: a cache hit */
    px_scale = 1;
    text_draw("scaled", &st, NULL, 100, 50, 0xFFFFFFFF);
    CHECK(composes == c0 + 2 && compose_scale == 1.0f && tex_px_draws == px0 + 2);

    if (fails) { printf("test_text: %d failure(s)\n", fails); return 1; }
    printf("test_text: ok\n");
    return 0;
}
