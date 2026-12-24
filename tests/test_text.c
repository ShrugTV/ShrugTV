/* NEEDS-CONTRACT: text.h app.h gfx.h theme.h */
/* LINK: bidi.c */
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

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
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
static SDL_Texture *last_tex;
void gfx_tex(SDL_Texture *t, const SDL_Rect *src, Rectf dst, Argb tint)
{
    (void)src;
    tex_draws++;
    last_tex = t;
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
/* the frame's budget (gfx.h): how many new things it still allows, -1 = no budget (outside a frame) */
static int grants = -1, refused;
int gfx_defer(void)
{
    if (grants < 0) return 0;
    if (grants) { grants--; return 0; }
    refused++;
    return 1;
}

/* ---- fake font backend ---- */
struct TxFace { int id; };
static TxFace latin = { 0 }, cjk = { 1 }, device = { 2 };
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
/* the device's fonts are read by a job (gen 0: not yet): then U+0E20 is in one of them, U+0E21 and U+1FAFF in none */
static unsigned gen;
unsigned fonts_gen(void) { return gen; }
static int searches;                       /* characters that asked for the device's fonts */
TxFace *fonts_face_for(const TxFont *f, uint32_t cp, int *slot)
{
    cur_px = f->px;
    if (cp >= 0x3000 && cp < 0xA000) { *slot = 2; return &cjk; }
    if (cp == 0x0E20 || cp == 0x0E21 || cp == 0x2764 || cp == 0x263A || cp == 0x1FAFF) {
        searches++;
        *slot = !gen ? TX_PENDING : cp == 0x0E20 ? 5 : TX_NO_GLYPH;
        return *slot == 5 ? &device : &latin;
    }
    *slot = 0;
    return &latin;
}
int fonts_app_has(const TxFont *f, uint32_t cp) { (void)f; return cp == 0xA9; }
float fonts_advance(TxFace *face, uint32_t cp)
{
    float px = (float)cur_px;
    if (face == &cjk) return px;
    if (face == &device) return px * 0.7f;
    if (cp == ' ') return px * 0.25f;
    if (cp == 'W') return px * 0.8f;
    if (cp == 0x2026) return px * 0.75f;
    return px * 0.5f;
}
/* ink of a letter: the middle 6 of 10 px, of a mark 2 px at the pen */
void fonts_ink(TxFace *face, uint32_t cp, float *x0, float *x1)
{
    int mark = (cp >= 0x64B && cp <= 0x65F) || cp == 0xFC60 || (cp >= 0x5B0 && cp <= 0x5C2);
    (void)face;
    *x0 = mark ? 0 : 2;
    *x1 = mark ? 2 : 8;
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
static struct { TxGlyph g[64]; int n; } sheets[512];     /* what each "texture" shows */
static int n_sheets;
static float compose_scale;
static int missing_glyphs;               /* bitmaps the next text needs that are not cached */
int fonts_prepare(const TxLayout *L, float scale)
{
    (void)L; (void)scale;
    for (; missing_glyphs; missing_glyphs--)
        if (gfx_defer()) return 0;
    return 1;
}
SDL_Texture *fonts_compose(const TxLayout *L, float scale, int *ox, int *oy, int *tw, int *th, size_t *bytes)
{
    composes++;
    compose_scale = scale;
    n_composed = L->n < 256 ? L->n : 256;
    memcpy(composed, L->g, (size_t)n_composed * sizeof *composed);
    *ox = 0;
    *oy = 0;
    *tw = (int)lroundf(L->w * scale);
    *th = (int)lroundf(L->h * scale);
    *bytes = 100;
    SDL_Texture *t = (SDL_Texture *)&sheets[n_sheets];
    sheets[n_sheets].n = n_composed;
    memcpy(sheets[n_sheets].g, composed, sizeof *composed * (size_t)(n_composed < 64 ? n_composed : 64));
    n_sheets = (n_sheets + 1) % COUNT_OF(sheets);
    return t;
}
void fonts_trim_to(size_t budget) { (void)budget; }
void fonts_clear(void) {}

/* ---- fake emoji: U+1F600 is emoji 0, '#' + U+20E3 emoji 1, U+00A9 emoji 2, U+2764 and U+263A emoji 3 (text default) */
static int emoji_draws;
int emoji_match(const char *s, int len, int *nbytes, int *text_default)
{
    *text_default = 0;
    if (len >= 4 && !memcmp(s, "\xF0\x9F\x98\x80", 4)) { *nbytes = 4; return 0; }
    if (len >= 4 && !memcmp(s, "#\xE2\x83\xA3", 4)) { *nbytes = 4; return 1; }
    if (len >= 2 && !memcmp(s, "\xC2\xA9", 2)) { *nbytes = 2; *text_default = 1; return 2; }
    if (len >= 3 && (!memcmp(s, "\xE2\x9D\xA4", 3) || !memcmp(s, "\xE2\x98\xBA", 3))) {
        *nbytes = 3;
        *text_default = 1;
        return 3;
    }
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

static TextMetrics M(const char *s, float sp, float max_w, int max_lines)
{
    TextStyle st = text_style(sp, FW_REGULAR);
    TextBox b = { max_w, max_lines, TXT_LEFT };
    return text_measure(s, &st, &b);
}

/* An entry of another box width is taken only when it shows the same lines: every width with a
 * cache of its own, then all of them in a mixed order from one cache. Returns how often the shared cache composed. */
static int widths_share(const char *s, int max_lines, TextAlign al)
{
    enum { N = 400 };
    static struct { TextMetrics m; TxGlyph g[64]; int n; float x; } ref[N];
    TextStyle st = text_style(10, FW_REGULAR);
    TextBox b = { 0, max_lines, al };
    int bad = 0, drawn = 1;
    for (int i = 0; i < N && drawn; i++) {
        b.max_w = i ? (float)i * 0.75f : 0;
        text_cache_clear();
        ref[i].m = text_draw(s, &st, &b, 0, 0, 0xFFFFFFFF);
        ref[i].n = n_composed;
        ref[i].x = last_dst.x;
        memcpy(ref[i].g, composed, sizeof *composed * (size_t)n_composed);
        drawn = n_composed <= 64;
    }
    text_cache_clear();
    composes = 0;
    for (int k = 0; k < 2 * N; k++) {
        int i = k * 151 % N;
        b.max_w = i ? (float)i * 0.75f : 0;
        TextMetrics q = text_measure(s, &st, &b), m = text_draw(s, &st, &b, 0, 0, 0xFFFFFFFF);
        int sheet = (int)(((char *)last_tex - (char *)sheets) / (int)sizeof sheets[0]);
        if (memcmp(&q, &m, sizeof m) || memcmp(&m, &ref[i].m, sizeof m) || last_dst.x != ref[i].x ||
            sheets[sheet].n != ref[i].n || memcmp(sheets[sheet].g, ref[i].g, sizeof *composed * (size_t)ref[i].n)) bad++;
    }
    if (bad || !drawn) { printf("  widths of '%s', %d lines, align %d: %d differ\n", s, max_lines, (int)al, bad); fails++; }
    int n = composes;
    text_cache_clear();
    return n;
}

static void test_widths(void)
{
    static const char *const texts[] = {
        "abc", "aaa bbb ccc", "aaaaaaaaaa", "aa bbbbbbbbbbbb cc", "a  b   c    d ", "aaaa-bbbb cc-dd", "AVAVAV AV AVAV",
        "one\ntwo three\n\nfour", "W W W WW WWW\n", " lead", "\xE4\xB8\xAD\xE4\xB8\xAD\xE3\x80\x82\xE4\xB8\xAD",
        "x\xF0\x9F\x98\x80y \xF0\x9F\x98\x80\xF0\x9F\x98\x80 z", "g\xE2\x80\x8Bh cc",
        "\xD7\x90\xD7\x91 cc \xD7\x92\xD7\x93\xD7\x94, 12 \xD7\x95!", "a \xD9\x84\xD8\xA7\xD9\x84\xD8\xA8 \xD8\xA8\n\xD7\x90 b" };
    for (int t = 0; t < COUNT_OF(texts); t++)
        for (int lines = 0; lines < 4; lines++)
            for (int al = TXT_LEFT; al <= TXT_RIGHT; al++) widths_share(texts[t], lines, (TextAlign)al);
    /* 400 widths, but only as many textures as there are different lines */
    CHECK(widths_share("abc", 1, TXT_LEFT) == 3);              /* whole, "a..." and "..." */
    CHECK(widths_share("aaa bbb", 0, TXT_LEFT) == 4);          /* whole, by words, by two characters, by one */
}

/* What a drawn text shows from the left: glyphs by x, Hebrew letters as capitals */
static const char *seen(int line)
{
    static char out[80];
    int n = 0;
    float last = -1e9f;
    for (;;) {
        int b = -1;
        for (int i = 0; i < n_composed; i++)
            if (composed[i].line == line && composed[i].x > last && (b < 0 || composed[i].x < composed[b].x)) b = i;
        if (b < 0 || n == 79) break;
        last = composed[b].x;
        uint32_t c = composed[b].cp;
        out[n++] = !composed[b].face ? '*' : c >= 0x5D0 && c <= 0x5EA ? (char)('A' + c - 0x5D0) : c == 0x2026 ? '~' :
                   c < 0x80 ? (char)c : '?';
    }
    out[n] = 0;
    return out;
}
#define ABC "\xD7\x90\xD7\x91\xD7\x92"
#define DEF "\xD7\x93\xD7\x94\xD7\x95"

/* Arabic and Hebrew */
static void test_rtl(void)
{
    TextStyle st = text_style(10, FW_REGULAR);           /* px 20: glyph 10, space 5, tracking 1 */
    TextMetrics m = text_draw(ABC " " DEF "!", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(m.w, 7 * 11 + 6) && !strcmp(seen(0), "!FEDCBA") && NEAR(composed[0].x, m.w - 11 + 0.5f));
    text_draw("hi " ABC " 12 " DEF " (" ABC ")", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(!strcmp(seen(0), "hi(CBA)FED12CBA"));
    text_draw(ABC " @me #1 #go", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(!strcmp(seen(0), "@me#1#goCBA"));
    text_draw(ABC " \xF0\x9F\x98\x80 ok", &st, NULL, 0, 0, 0xFFFFFFFF);     /* an emoji in the line */
    CHECK(!strcmp(seen(0), "ok*CBA"));
    /* the direction of the caller: punctuation at the other end, brackets alone mirrored; an own cache entry each */
    st.dir = TDIR_LTR;
    text_draw(ABC "!", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(!strcmp(seen(0), "CBA!"));
    st.dir = TDIR_RTL;
    text_draw(ABC "!", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(!strcmp(seen(0), "!CBA"));
    text_draw("(!", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(!strcmp(seen(0), "!)"));
    st.dir = TDIR_AUTO;
    /* lines are broken in reading order, then ordered; spaces at the break hang, every line starts at the left */
    TextBox b = { 75, 0, TXT_LEFT };
    m = text_draw(ABC " " DEF " " ABC, &st, &b, 0, 0, 0xFFFFFFFF);
    CHECK(m.lines == 2 && NEAR(m.w, 72) && !strcmp(seen(0), "FEDCBA") && !strcmp(seen(1), "CBA"));
    /* the ellipsis where the text goes on: on the left */
    b.max_lines = 1;
    m = text_draw(ABC " " DEF " " ABC, &st, &b, 0, 0, 0xFFFFFFFF);
    CHECK(m.truncated && NEAR(m.w, 66) && !strcmp(seen(0), "~DCBA"));
    m = text_draw("hi " ABC DEF, &st, &b, 0, 0, 0xFFFFFFFF);
    CHECK(m.truncated && !strcmp(seen(0), "hiBA~"));
    /* Arabic: joined forms without letter spacing, lam + alef one glyph, a mark over the middle of its letter */
    m = text_draw("\xD8\xA8\xD8\xA8\xD8\xA8", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(m.w, 30) && n_composed == 3 && composed[0].cp == 0xFE91 && composed[1].cp == 0xFE92 &&
          composed[2].cp == 0xFE90 && NEAR(composed[0].x, 20) && NEAR(composed[2].x, 0));
    m = text_draw("\xD9\x84\xD8\xA7", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(m.w, 10) && n_composed == 1 && composed[0].cp == 0xFEFB);
    m = text_draw("\xD8\xA8\xD9\x8E\xD8\xA8", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(m.w, 20) && n_composed == 3 && composed[1].cp == 0x64E && NEAR(composed[1].x, 10 + 5 - 1));
    CHECK(NEAR(text_measure("a\xE2\x80\x8F" "b", &st, NULL).w, 22));           /* direction marks take no room */
    /* the caret goes to the left; without such letters it is where the text before it ends */
    CHECK(NEAR(text_caret_x("abc", 2, &st), 22) && NEAR(text_caret_x("", 0, &st), 0));
    CHECK(NEAR(text_caret_x(ABC, 0, &st), 33) && NEAR(text_caret_x(ABC, 2, &st), 22) && NEAR(text_caret_x(ABC, 6, &st), 0));
    CHECK(NEAR(text_caret_x("ab" ABC, 2, &st), 22) && NEAR(text_caret_x("ab" ABC, 4, &st), 44));
    text_cache_clear();
}

int main(void)
{
    test_widths();
    test_rtl();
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
    /* text-default emoji: text when an app font has the glyph, else the emoji; a plain heart or smiley never makes the
     * device's fonts be searched */
    CHECK(NEAR(text_measure("\xC2\xA9", &st, NULL).w, 11));
    CHECK(NEAR(text_measure("\xE2\x9D\xA4", &st, NULL).w, 26));
    CHECK(NEAR(text_measure("\xE2\x98\xBA", &st, NULL).w, 26) && searches == 0);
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
    /* the frame's budget: the third new text gives its metrics and is not drawn; text_trim
     * composes it after the frame, the next frame draws it. A text that is there is drawn without asking. */
    perf.text_renders = perf.text_cache_hits = 0;
    draws0 = tex_draws;
    grants = 2;
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("budget two", &st, NULL, 0, 0, 0xFFFFFFFF);
    TextMetrics bm = text_draw("budget three", &st, NULL, 0, 0, 0xFFFFFFFF);
    TextMetrics bw = text_measure("budget three", &st, NULL);
    CHECK(perf.text_renders == 2 && tex_draws == draws0 + 2 && refused == 1);
    CHECK(NEAR(bm.w, bw.w) && bm.w > 0);
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(tex_draws == draws0 + 3 && refused == 1);
    grants = -1;
    text_trim();
    CHECK(perf.text_renders == 3);
    grants = 0;
    text_draw("budget three", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 3 && tex_draws == draws0 + 4 && refused == 1);
    /* its letters one by one: three of five in this frame, the rest and the texture in the next */
    missing_glyphs = 5;
    grants = 3;
    text_draw("budget letters", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(missing_glyphs == 2 && perf.text_renders == 3 && tex_draws == draws0 + 4 && refused == 2);
    grants = 10;
    text_draw("budget letters", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(missing_glyphs == 0 && perf.text_renders == 4 && tex_draws == draws0 + 5 && refused == 2);
    /* another window scale without time left: the old texture stays on screen, scaled, until the new one is there */
    int gone = destroys;
    px_scale = 1.5f;
    grants = 0;
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(tex_draws == draws0 + 6 && perf.text_renders == 4 && destroys == gone && refused == 3);
    grants = 1;
    missing_glyphs = 1;
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(tex_draws == draws0 + 7 && perf.text_renders == 4 && destroys == gone && refused == 4);
    grants = 10;
    text_draw("budget one", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(tex_draws == draws0 + 8 && perf.text_renders == 5 && destroys == gone + 1 && refused == 4);
    px_scale = 1;
    grants = -1;
    missing_glyphs = 0;

    /* a character whose font is still searched: an empty field, no box; once the fonts are read
     * the text is laid out again (its width changes) and drawn with it, one that no font has gets the box; texts
     * without such a character stay as they are */
    text_cache_clear();
    text_draw("plain", &st, NULL, 0, 0, 0xFFFFFFFF);
    TextMetrics p1 = text_draw("a\xE0\xB8\xA0" "b", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(p1.w, 11 + 11 + 11) && n_composed == 2 && composed[1].cp == 'b');
    text_draw("\xE0\xB8\xA1", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(n_composed == 0);
    TextMetrics e0 = text_draw("a\xF0\x9F\xAB\xBF\xF0\x9F\x8F\xBD" "b", &st, NULL, 0, 0, 0xFFFFFFFF);
    perf.text_renders = 0;
    text_draw("a\xE0\xB8\xA0" "b", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 0 && text_gen() == 0);
    gen++;
    TextMetrics p2 = text_measure("a\xE0\xB8\xA0" "b", &st, NULL);
    CHECK(NEAR(p2.w, 11 + 15 + 11) && perf.text_renders == 0 && text_gen() == 1);
    text_draw("a\xE0\xB8\xA0" "b", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 1 && n_composed == 3 && composed[1].face == &device);
    text_draw("\xE0\xB8\xA1", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 2 && n_composed == 1 && composed[0].face == &latin);
    text_draw("plain", &st, NULL, 0, 0, 0xFFFFFFFF);
    text_draw("\xE0\xB8\xA1", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(perf.text_renders == 2);
    /* an emoji no font has: an empty field instead of the box, its skin tone goes with it, what
     * follows is drawn; nothing moves when the search is over */
    TextMetrics e1 = text_draw("a\xF0\x9F\xAB\xBF" "b", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(e1.w, 11 + 11 + 11) && n_composed == 2 && composed[0].cp == 'a' && composed[1].cp == 'b');
    TextMetrics e2 = text_draw("a\xF0\x9F\xAB\xBF\xF0\x9F\x8F\xBD" "b", &st, NULL, 0, 0, 0xFFFFFFFF);
    CHECK(NEAR(e2.w, e1.w) && NEAR(e2.w, e0.w) && n_composed == 2 && composed[1].cp == 'b');
    emoji_draws = 0;
    e1 = text_draw("\xF0\x9F\xAB\xBF\xF0\x9F\x98\x80", &st, NULL, 0, 0, 0xFFFFFFFF);
    e2 = text_measure("\xF0\x9F\x98\x80", &st, NULL);
    CHECK(NEAR(e1.w, 11 + e2.w) && emoji_draws == 1);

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
