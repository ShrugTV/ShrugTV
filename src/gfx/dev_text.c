/*
 * Text gallery (PC build only; testdrive "gallery text <page>"), P04's visual check of text.c/fonts.c/emoji.c:
 *   0  calibration: the texts of reference shot 04 (home: row title, card name and category, LIVE badge, viewer
 *      count) at their measured positions, for tools/shotcmp.py and the ink-box comparison in docs/arch/P04.md
 *   1  scripts: CJK in ja/ko/zh, emoji (ZWJ, skin tones, flags, keycaps, text-default characters), the four
 *      font families with all weights, a glyph no bundled font has
 *   2  layout: wrap, ellipsis, alignment, tracking off/on, line height, underline/strike/italic, with box outlines
 *   3  calibration: texts of reference shot 59 (settings) in their Android styles, one per row, for the ink-box
 *      width comparison (positions differ from the shot)
 *   4  symbols without U+FE0F that only the emoji atlas has: drawn as emoji without a look at the device's fonts
 *   5  Arabic and Hebrew: joined, right to left, with numbers, Latin words, emoji, marks, wrapped and cut
 * The strings are test data, not UI texts (they never reach a user).
 */
#include "app.h"
#include "gfx.h"
#include "reg.h"
#include "scr.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <string.h>

typedef struct { int page; } St;

static void label(const char *s, float x, float y)
{
    TextStyle st = text_style(7, FW_REGULAR);
    text_draw(s, &st, NULL, x, y, 0xFF8A8A99);
}

static void outline(float x, float y, float w, float h)
{
    gfx_fill(rectf(x, y, w, 1), 0xFF3A3A48);
    gfx_fill(rectf(x, y + h - 1, w, 1), 0xFF3A3A48);
    gfx_fill(rectf(x, y, 1, h), 0xFF3A3A48);
    gfx_fill(rectf(x + w - 1, y, 1, h), 0xFF3A3A48);
}

static void page_calibration(void)
{
    /* Positions: top-left of the Compose line box as derived from ref shot 04 (see docs/arch/P04.md) */
    TextStyle title = text_style(14, FW_BOLD);
    text_draw("Live von Kan\xC3\xA4len, denen du folgst", &title, NULL, 160, 534, 0xFFF2F2F5);
    TextStyle name = text_style(10, FW_BOLD), sub = text_style(8, FW_REGULAR);
    TextBox one = { 268, 1, TXT_LEFT };
    text_draw("Bonjwa", &name, &one, 216, 783, 0xFFF2F2F5);
    text_draw("Just Chatting", &sub, &one, 216, 807, 0xFF9A9AA6);
    text_draw("forsen", &name, &one, 564, 783, 0xFFF2F2F5);
    text_draw("World of Warcraft", &sub, &one, 564, 807, 0xFF9A9AA6);
    TextStyle badge = text_style(8, FW_BOLD), meta = text_style(8, FW_SEMIBOLD);
    gfx_rrect(rectf(172, 602, 66, 28), 8, 0xFFEB0400);
    text_draw("LIVE", &badge, NULL, 184, 606, 0xFFFFFFFF);
    gfx_rrect(rectf(172, 730, 66, 28), 6, 0xA6000000);
    text_draw("9.517", &meta, NULL, 182, 734, 0xFFFFFFFF);
    gfx_rrect(rectf(246, 730, 76, 28), 6, 0xA6000000);
    text_draw("6:56 h", &meta, NULL, 256, 734, 0xFFFFFFFF);
    TextStyle head = text_style(14, FW_BOLD);
    text_draw("Weiterschauen", &head, NULL, 160, 870, 0xFFF2F2F5);
}

static void page_settings(void)
{
    /* left column: the default tracking (bodyLarge, 0.5 sp); right column: the letter spacing of the tv-material
       ListItem slot the text sits in (headline titleMedium 0.15 sp, supporting bodySmall 0.4 sp) */
    static const struct { const char *s; float sp; int w; float track; } t[] = {
        { "Einstellungen", 22, FW_EXTRABOLD, 1.0f }, { "Startseite", 16, FW_BOLD, 1.0f },
        { "Konto", 13, FW_SEMIBOLD, 0.3f }, { "RealRatman \xC2\xB7 angemeldet", 10, FW_REGULAR, 0.8f },
        { "Aussehen", 13, FW_SEMIBOLD, 0.3f }, { "Startbild", 13, FW_SEMIBOLD, 0.3f },
        { "Begr\xC3\xBC\xC3\x9F" "ung auf dem Startbild", 13, FW_SEMIBOLD, 0.3f } };
    for (int i = 0; i < COUNT_OF(t); i++) {
        TextStyle st = text_style(t[i].sp, t[i].w);
        text_draw(t[i].s, &st, NULL, 100, 100 + 80 * (float)i, 0xFFF2F2F5);
        st.tracking = t[i].track;
        text_draw(t[i].s, &st, NULL, 1000, 100 + 80 * (float)i, 0xFFF2F2F5);
    }
}

static void page_scripts(void)
{
    TextStyle st = text_style(14, FW_REGULAR);
    float y = 40;
    label("CJK (zh, ja, ko) regular and bold (bold synthesised, as Android has CJK Regular only)", 60, y);
    y += 24;
    text_draw("\xE4\xB8\xAD\xE6\x96\x87\xE7\x9B\xB4\xE6\x92\xAD \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE"
              "\xE9\x85\x8D\xE4\xBF\xA1 \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4 \xEB\xB0\xA9\xEC\x86\xA1 Latin mix",
              &st, NULL, 60, y, 0xFFF2F2F5);
    TextStyle b = text_style(14, FW_BOLD);
    text_draw("\xE4\xB8\xAD\xE6\x96\x87\xE7\x9B\xB4\xE6\x92\xAD \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xED\x95\x9C"
              "\xEA\xB5\xAD\xEC\x96\xB4 Bold", &b, NULL, 900, y, 0xFFF2F2F5);
    y += 60;
    label("Emoji: single, ZWJ family, skin tones, flags, keycap, heart without/with FE0F, (c) text default", 60, y);
    y += 24;
    text_draw("Hi \xF0\x9F\x98\x80\xF0\x9F\x94\xA5 \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F"
              "\x91\xA7 \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD \xF0\x9F\x87\xA9\xF0\x9F\x87\xAA\xF0\x9F\x87\xAF\xF0\x9F\x87"
              "\xB5 1\xEF\xB8\x8F\xE2\x83\xA3 \xE2\x9D\xA4 \xE2\x9D\xA4\xEF\xB8\x8F \xC2\xA9 #1 end",
              &st, NULL, 60, y, 0xFFF2F2F5);
    TextStyle chat = text_style(14, FW_REGULAR);
    text_draw("alpha 0.4 \xF0\x9F\x98\x82", &chat, NULL, 1300, y, 0x66F2F2F5);
    /* emoji newer than the atlas (U+1FAFF is not assigned yet): an empty field, also with a skin tone, no box */
    text_draw("new [\xF0\x9F\xAB\xBF] [\xF0\x9F\xAB\xBF\xF0\x9F\x8F\xBD]", &chat, NULL, 1600, y, 0xFFF2F2F5);
    y += 60;
    static const char *fam[] = { "Inter", "Sans (Roboto)", "Serif (Noto Serif)", "Mono (Droid Sans Mono)" };
    static const int ws[] = { 300, 400, 500, 600, 700, 800, 900 };
    for (int f = 0; f < 4; f++) {
        char buf[96];
        snprintf(buf, sizeof buf, "%s, available %d", fam[f], text_family_available(f));
        label(buf, 60, y);
        y += 20;
        float x = 60;
        for (int i = 0; i < COUNT_OF(ws); i++) {
            TextStyle s = text_style(12, ws[i]);
            s.family = f;
            snprintf(buf, sizeof buf, "%d Hamburgefonstiv", ws[i]);
            TextMetrics m = text_draw(buf, &s, NULL, x, y, 0xFFF2F2F5);
            x += m.w + 24;
        }
        y += 44;
    }
    label("Cyrillic, Greek, Latin extended, a glyph no bundled font has (Devanagari: PC system font or box)", 60, y);
    y += 24;
    text_draw("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xCE\x93\xCE\xB5\xCE\xB9\xCE\xB1 \xC5\x81\xC3\xB3"
              "d\xC5\xBA \xC4\x9F\xC3\xBC\xC5\x9F \xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5"
              "\x87 \xE1\x8F\xA3", &st, NULL, 60, y, 0xFFF2F2F5);
}

static void page_symbols(void)
{
    TextStyle st = text_style(14, FW_REGULAR);
    label("Symbols without U+FE0F: smiley, check mark, skull, cloud, snowman, female sign", 60, 40);
    text_draw("hi \xE2\x98\xBA \xE2\x9C\x94 \xE2\x98\xA0 \xE2\x98\x81 \xE2\x98\x83 \xE2\x99\x80 end", &st, NULL, 60,
              64, 0xFFF2F2F5);
}

static void boxed(const char *s, const TextStyle *st, TextBox box, float x, float y, const char *what)
{
    label(what, x, y - 20);
    TextMetrics m = text_measure(s, st, &box);
    outline(x, y, box.max_w, m.h > 0 ? m.h : 20);
    text_draw(s, st, &box, x, y, 0xFFF2F2F5);
}

static void page_layout(void)
{
    static const char *lorem = "Speedrunning the whole game in one sitting with chat deciding every route - "
                               "Donaudampfschifffahrtsgesellschaftskapitaensmuetze und noch mehr Text";
    TextStyle st = text_style(12, FW_REGULAR);
    boxed(lorem, &st, (TextBox){ 360, 0, TXT_LEFT }, 60, 60, "wrap, 360 px");
    boxed(lorem, &st, (TextBox){ 360, 2, TXT_LEFT }, 480, 60, "2 lines + ellipsis");
    boxed(lorem, &st, (TextBox){ 360, 1, TXT_LEFT }, 900, 60, "1 line + ellipsis");
    boxed(lorem, &st, (TextBox){ 360, 3, TXT_CENTER }, 60, 360, "centre, 3 lines");
    boxed(lorem, &st, (TextBox){ 360, 3, TXT_RIGHT }, 480, 360, "right, 3 lines");
    boxed("line one\nline two\n\nline four", &st, (TextBox){ 360, 0, TXT_LEFT }, 900, 360, "hard breaks");
    TextStyle no = st;
    no.tracking = 0;
    label("tracking 0.5 sp (default) / 0", 1320, 40);
    text_draw("Tracking WAVE AV To", &st, NULL, 1320, 60, 0xFFF2F2F5);
    text_draw("Tracking WAVE AV To", &no, NULL, 1320, 100, 0xFFF2F2F5);
    TextStyle lh = st;
    lh.line_h = 48;
    boxed("line height 48 px, the extra space split by ascent/descent", &lh, (TextBox){ 360, 0, TXT_LEFT }, 1320,
          180, "line_h 48");
    TextStyle d = st;
    d.underline = 1;
    text_draw("underlined text", &d, NULL, 1320, 360, 0xFFF2F2F5);
    d.underline = 0;
    d.strike = 1;
    text_draw("struck text", &d, NULL, 1320, 400, 0xFFF2F2F5);
    d.strike = 0;
    d.italic = 1;
    text_draw("synthetic italic", &d, NULL, 1320, 440, 0xFFF2F2F5);
    static const float sizes[] = { 6, 8, 10, 12, 14, 18, 24, 32, 56, 74 };
    float x = 60;
    label("sizes 6 .. 74 sp, Bold", 60, 640);
    for (int i = 0; i < COUNT_OF(sizes); i++) {
        TextStyle s = text_style(sizes[i], FW_BOLD);
        char buf[16];
        snprintf(buf, sizeof buf, "%gAg", (double)sizes[i]);
        TextMetrics m = text_draw(buf, &s, NULL, x, 660, 0xFFF2F2F5);
        outline(x, 660, m.w, m.h);
        x += m.w + 24;
    }
}

static void page_rtl(void)
{
    static const char *const t[] = {
        "مرحبا بالجميع، كيف حالكم اليوم؟",
        "שלום לכולם, מה שלומכם היום?",
        "البث يبدأ الساعة 20:30 مع World of Warcraft (الموسم 3)!",
        "hello مرحبا 😀 لا بأس 123 שלום (test)",
        "السَّلَامُ عَلَيْكُمْ سلام دنیا، گپ و چای  اردو میں ہے",
        "שָׁלוֹם עֲלֵיכֶם" };
    static const float sp[] = { 10, 14, 24 };
    float y = 30;
    for (int k = 0; k < COUNT_OF(sp); k++) {
        TextStyle st = text_style(sp[k], k == 1 ? FW_BOLD : FW_REGULAR);
        for (int i = 0; i < COUNT_OF(t); i++, y += text_line_height(&st) + 6) text_draw(t[i], &st, NULL, 60, y, 0xFFF2F2F5);
        y += 16;
    }
    TextStyle st = text_style(12, FW_REGULAR);
    boxed(t[2], &st, (TextBox){ 300, 0, TXT_LEFT }, 1100, 60, "wrap, 300 px");
    boxed(t[2], &st, (TextBox){ 300, 1, TXT_LEFT }, 1100, 240, "1 line + ellipsis");
    boxed(t[1], &st, (TextBox){ 300, 0, TXT_RIGHT }, 1480, 60, "right");
    boxed(t[3], &st, (TextBox){ 300, 1, TXT_CENTER }, 1480, 240, "centre, ellipsis");
}

static void enter(Screen *s, const void *arg) { ((St *)s->st)->page = arg ? *(const int *)arg : 0; }
static int key(Screen *s, const KeyEv *k) { (void)s; (void)k; return 0; }
static void draw(Screen *s)
{
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xFF0B0B0F);
    switch (((St *)s->st)->page) {
    case 1: page_scripts(); break;
    case 2: page_layout(); break;
    case 3: page_settings(); break;
    case 4: page_symbols(); break;
    case 5: page_rtl(); break;
    default: page_calibration(); break;
    }
}

static const ScreenDef gallery_text_def = { "gallery_text", sizeof(St), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
                                            enter, NULL, NULL, NULL, key, NULL, NULL, draw, NULL, NULL };

void gallery_text(int page)
{
    page = page < 0 ? 0 : page % 6;
    Screen *top = nav_top();
    if (top && top->def == &gallery_text_def) ((St *)top->st)->page = page;
    else nav_push(&gallery_text_def, &page);
    app_dirty();
}
REGISTER_GALLERY("text", gallery_text);
