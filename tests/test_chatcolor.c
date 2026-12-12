/* LINK: utf.c unicode_tables.c */
/*
 * Unit test of src/chat/chatcolor.c (P17): ChatColors.kt. The expected colours were computed from the Kotlin, transcribed
 * line by line to Java (same Float operations) and run on the JBR 25 of Android Studio, 2026-12-01 (P17.md). The rest
 * are the assertions of the Android tests NameColorsTest and ChatHighlightsTest.
 */
#include "chatcolor.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const struct { const char *name; unsigned color; } FALLBACKS[] = {
    { "Alice", 0xFF7F50 },
    { "alice", 0xFF7F50 },
    { "Some_One", 0x3CB371 },
    { "xQc", 0xFF6347 },
    { "M\xc3" "\xaf" "chael", 0xFF69B4 },
    { "\xe4" "\xb8" "\xad" "\xe6" "\x96" "\x87" "\xe5" "\x90" "\x8d", 0x5F9EA0 },
    { "", 0xFF7F50 },
    { "ZZZ", 0x5F9EA0 },
    { "Nightbot", 0x9ACD32 },
    { "\xc3" "\x89" "mile", 0x40C4FF },
};

/* colour, background, readableOn(colour, background, 4.5), readable(colour), (int)(contrast * 1000) */
static const unsigned COLORS[][5] = {
    { 0x0000FF, 0x17171C, 0x6E6EFF, 0x3D3DFF, 2078 },
    { 0x0000FF, 0x18181B, 0x6E6EFF, 0x3D3DFF, 2061 },
    { 0x0000FF, 0xF2F2F5, 0x0000FF, 0x3D3DFF, 7690 },
    { 0x0000FF, 0x0E0E10, 0x6666FF, 0x3D3DFF, 2244 },
    { 0x0000FF, 0xFFFFFF, 0x0000FF, 0x3D3DFF, 8592 },
    { 0x8B0000, 0x17171C, 0xFF0909, 0xFF3D3D, 1784 },
    { 0x8B0000, 0x18181B, 0xFF1111, 0xFF3D3D, 1769 },
    { 0x8B0000, 0xF2F2F5, 0x8B0000, 0xFF3D3D, 8959 },
    { 0x8B0000, 0x0E0E10, 0xF60000, 0xFF3D3D, 1926 },
    { 0x8B0000, 0xFFFFFF, 0x8B0000, 0xFF3D3D, 10010 },
    { 0x000080, 0x17171C, 0x6E6EFF, 0x3D3DFF, 1115 },
    { 0x000080, 0x18181B, 0x6E6EFF, 0x3D3DFF, 1106 },
    { 0x000080, 0xF2F2F5, 0x000080, 0x3D3DFF, 14328 },
    { 0x000080, 0x0E0E10, 0x6666FF, 0x3D3DFF, 1204 },
    { 0x000080, 0xFFFFFF, 0x000080, 0x3D3DFF, 16009 },
    { 0x2E0854, 0x17171C, 0xA55AEF, 0x9E4EEE, 1087 },
    { 0x2E0854, 0x18181B, 0xA55BEF, 0x9E4EEE, 1078 },
    { 0x2E0854, 0xF2F2F5, 0x2E0854, 0x9E4EEE, 14695 },
    { 0x2E0854, 0x0E0E10, 0xA051EE, 0x9E4EEE, 1174 },
    { 0x2E0854, 0xFFFFFF, 0x2E0854, 0x9E4EEE, 16420 },
    { 0xFFC0CB, 0x17171C, 0xFFC0CB, 0xFFC0CB, 11613 },
    { 0xFFC0CB, 0x18181B, 0xFFC0CB, 0xFFC0CB, 11519 },
    { 0xFFC0CB, 0xF2F2F5, 0xDF0027, 0xFFC0CB, 1376 },
    { 0xFFC0CB, 0x0E0E10, 0xFFC0CB, 0xFFC0CB, 12538 },
    { 0xFFC0CB, 0xFFFFFF, 0xED0029, 0xFFC0CB, 1537 },
    { 0x1E90FF, 0x17171C, 0x1E90FF, 0x3D9FFF, 5518 },
    { 0x1E90FF, 0x18181B, 0x1E90FF, 0x3D9FFF, 5474 },
    { 0x1E90FF, 0xF2F2F5, 0x006DD7, 0x3D9FFF, 2896 },
    { 0x1E90FF, 0x0E0E10, 0x1E90FF, 0x3D9FFF, 5958 },
    { 0x1E90FF, 0xFFFFFF, 0x0074E6, 0x3D9FFF, 3236 },
    { 0xFF0000, 0x17171C, 0xFF0909, 0xFF3D3D, 4466 },
    { 0xFF0000, 0x18181B, 0xFF1111, 0xFF3D3D, 4430 },
    { 0xFF0000, 0xF2F2F5, 0xE00000, 0xFF3D3D, 3578 },
    { 0xFF0000, 0x0E0E10, 0xFF0000, 0xFF3D3D, 4822 },
    { 0xFF0000, 0xFFFFFF, 0xEE0000, 0xFF3D3D, 3998 },
    { 0x008000, 0x17171C, 0x009500, 0x3DFF3D, 3476 },
    { 0x008000, 0x18181B, 0x009600, 0x3DFF3D, 3448 },
    { 0x008000, 0xF2F2F5, 0x008000, 0x3DFF3D, 4597 },
    { 0x008000, 0x0E0E10, 0x008F00, 0x3DFF3D, 3753 },
    { 0x008000, 0xFFFFFF, 0x008000, 0x3DFF3D, 5137 },
    { 0x9147FF, 0x17171C, 0x9C5AFF, 0x9147FF, 3869 },
    { 0x9147FF, 0x18181B, 0x9C5BFF, 0x9147FF, 3837 },
    { 0x9147FF, 0xF2F2F5, 0x8A3CFF, 0x9147FF, 4131 },
    { 0x9147FF, 0x0E0E10, 0x9651FF, 0x9147FF, 4177 },
    { 0x9147FF, 0xFFFFFF, 0x9147FF, 0x9147FF, 4616 },
    { 0x5C16C5, 0x17171C, 0x9962ED, 0x8E50EB, 2020 },
    { 0x5C16C5, 0x18181B, 0x9A62ED, 0x8E50EB, 2004 },
    { 0x5C16C5, 0xF2F2F5, 0x5C16C5, 0x8E50EB, 7910 },
    { 0x5C16C5, 0x0E0E10, 0x945AEC, 0x8E50EB, 2181 },
    { 0x5C16C5, 0xFFFFFF, 0x5C16C5, 0x8E50EB, 8838 },
    { 0x777777, 0x17171C, 0x808080, 0x9E9E9E, 3988 },
    { 0x777777, 0x18181B, 0x818181, 0x9E9E9E, 3956 },
    { 0x777777, 0xF2F2F5, 0x6E6E6E, 0x9E9E9E, 4007 },
    { 0x777777, 0x0E0E10, 0x7B7B7B, 0x9E9E9E, 4306 },
    { 0x777777, 0xFFFFFF, 0x767676, 0x9E9E9E, 4478 },
    { 0xFFFF00, 0x17171C, 0xFFFF00, 0xFFFF3D, 16632 },
    { 0xFFFF00, 0x18181B, 0xFFFF00, 0xFFFF3D, 16498 },
    { 0xFFFF00, 0xF2F2F5, 0x727200, 0xFFFF3D, 1040 },
    { 0xFFFF00, 0x0E0E10, 0xFFFF00, 0xFFFF3D, 17958 },
    { 0xFFFF00, 0xFFFFFF, 0x7A7A00, 0xFFFF3D, 1073 },
    { 0x00FFFF, 0x17171C, 0x00FFFF, 0x3DFFFF, 14244 },
    { 0x00FFFF, 0x18181B, 0x00FFFF, 0x3DFFFF, 14129 },
    { 0x00FFFF, 0xF2F2F5, 0x007C7C, 0x3DFFFF, 1122 },
    { 0x00FFFF, 0x0E0E10, 0x00FFFF, 0x3DFFFF, 15379 },
    { 0x00FFFF, 0xFFFFFF, 0x008484, 0x3DFFFF, 1253 },
    { 0x123456, 0x17171C, 0x3183D4, 0x5E9EDD, 1404 },
    { 0x123456, 0x18181B, 0x3383D4, 0x5E9EDD, 1393 },
    { 0x123456, 0xF2F2F5, 0x123456, 0x5E9EDD, 11381 },
    { 0x123456, 0x0E0E10, 0x2B7DCE, 0x5E9EDD, 1516 },
    { 0x123456, 0xFFFFFF, 0x123456, 0x5E9EDD, 12717 },
};

int main(void)
{
    for (size_t i = 0; i < sizeof FALLBACKS / sizeof FALLBACKS[0]; i++) {
        unsigned got = chat_fallback_color(FALLBACKS[i].name);
        if (got != FALLBACKS[i].color) printf("fallback %zu: %06X, Kotlin %06X\n", i, got, FALLBACKS[i].color);
        CHECK(got == FALLBACKS[i].color);
    }
    int differ = 0;
    for (size_t i = 0; i < sizeof COLORS / sizeof COLORS[0]; i++) {
        const unsigned *c = COLORS[i];
        unsigned on = chat_readable_on(c[0], c[1], 4.5f), r = chat_readable(c[0]);
        int con = (int)(chat_contrast(c[0], c[1]) * 1000.0f);
        if (on != c[2] || r != c[3] || con != (int)c[4]) {
            printf("colour %06X on %06X: %06X %06X %d, Kotlin %06X %06X %d\n", c[0], c[1], on, r, con, c[2], c[3], c[4]);
            differ++;
        }
    }
    CHECK(differ == 0);

    /* NameColorsTest */
    unsigned dark = 0x18181B, light = 0xF2F2F5;
    unsigned starts[] = { 0x0000FF, 0x8B0000, 0x000080, 0x2E0854 };
    for (int i = 0; i < 4; i++) {
        CHECK(chat_contrast(starts[i], dark) < 4.5f);
        CHECK(chat_contrast(chat_readable_on(starts[i], dark, 4.5f), dark) >= 4.5f);
    }
    CHECK(chat_readable_on(0xFFC0CB, dark, 4.5f) == 0xFFC0CB);
    unsigned out = chat_readable_on(0x0000FF, dark, 4.5f);
    CHECK((out & 0xFF) > ((out >> 16) & 0xFF) && (out & 0xFF) > ((out >> 8) & 0xFF));
    CHECK(chat_contrast(out, dark) < 7.0f);
    CHECK(chat_contrast(0xFFFF00, light) < 4.5f);
    CHECK(chat_contrast(chat_readable_on(0xFFFF00, light, 4.5f), light) >= 4.5f);
    CHECK(fabsf(chat_contrast(0x000000, 0xFFFFFF) - 21.0f) < 0.01f);
    CHECK(chat_name_mode(NULL) == CHAT_NAMES_READABLE);
    CHECK(chat_name_mode("nonsense") == CHAT_NAMES_READABLE);
    CHECK(chat_name_mode("raw") == CHAT_NAMES_RAW);
    CHECK(chat_name_mode("accent") == CHAT_NAMES_ACCENT);

    /* ChatHighlightsTest: parsing and a stable fallback */
    unsigned v = 0;
    CHECK(chat_parse_color("#1E90FF", &v) && v == 0x1E90FF);
    CHECK(!chat_parse_color("#000000", &v));
    CHECK(!chat_parse_color("#FFFFFF", &v));
    CHECK(!chat_parse_color("", &v));
    CHECK(!chat_parse_color("#12", &v));
    CHECK(!chat_parse_color("#1E90FF80", &v));          /* 8 digits -> fallback */
    CHECK(!chat_parse_color("#abc", &v));
    CHECK(chat_parse_color(" 1e90ff ", &v) && v == 0x1E90FF);   /* trim, '#' optional, lower case */
    CHECK(chat_parse_color("#+12345", &v) && v == 0x012345);    /* toIntOrNull(16) takes a sign */
    CHECK(!chat_parse_color(NULL, &v));
    CHECK(chat_fallback_color("Alice") == chat_fallback_color("alice"));

    /* getUserColor: tag, else fallback; modes */
    unsigned surface = 0x17171C, accent = 0x9147FF;
    CHECK(chat_name_color(CHAT_NAMES_RAW, "#0000FF", "x", surface, accent) == 0x0000FF);
    CHECK(chat_name_color(CHAT_NAMES_READABLE, "#0000FF", "x", surface, accent) == chat_readable_on(0x0000FF, surface, 4.5f));
    CHECK(chat_name_color(CHAT_NAMES_RAW, "", "Alice", surface, accent) == chat_fallback_color("Alice"));
    CHECK(chat_name_color(CHAT_NAMES_RAW, "#000000", "Alice", surface, accent) == chat_fallback_color("Alice"));
    CHECK(chat_name_color(CHAT_NAMES_ACCENT, "#FF0000", "x", surface, accent) == chat_readable_on(accent, surface, 4.5f));

    printf("test_chatcolor: %d checks, %d failed (%d fallback and %d colour cases from the Kotlin)\n", checks, failures,
           (int)(sizeof FALLBACKS / sizeof FALLBACKS[0]), (int)(sizeof COLORS / sizeof COLORS[0]));
    return failures != 0;
}
