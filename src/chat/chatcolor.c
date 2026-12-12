/*
 * Chat name colours (chatcolor.h, P17): ChatColors.kt transcribed. Kotlin does this in Float (IEEE single); the C
 * code keeps every step in float in the same order, takes pow in double and casts back like Math.pow(...).toFloat(),
 * and truncates in the HSL->RGB step, so the 14-step bisection lands on the same colour. Contraction into fused
 * multiply-adds is switched off: the ARM compiler may fuse a*b+c, which the JVM never does.
 */
#include "chatcolor.h"
#include "utf.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

static const unsigned FALLBACK[15] = {
    0xFF7F50, 0x9ACD32, 0xFF6347, 0x3CB371, 0xDAA520, 0xD2691E, 0x5F9EA0, 0x1E90FF, 0xFF69B4, 0x9F7AEA,
    0x00FF7F, 0x40C4FF, 0xFFB74D, 0xAED581, 0xF06292,
};

int chat_name_mode(const char *v)
{
    if (v && !strcmp(v, "raw")) return CHAT_NAMES_RAW;
    if (v && !strcmp(v, "accent")) return CHAT_NAMES_ACCENT;
    return CHAT_NAMES_READABLE;
}

int chat_parse_color(const char *hex, unsigned *rgb)
{
    if (!hex) return 0;
    while (*hex && (unsigned char)*hex <= ' ') hex++;      /* Kotlin trim(): code units <= ' ' at both ends */
    size_t n = strlen(hex);
    while (n && (unsigned char)hex[n - 1] <= ' ') n--;
    if (n && hex[0] == '#') { hex++; n--; }
    if (n != 6) return 0;
    /* toIntOrNull(16): an optional sign, then hex digits */
    int neg = hex[0] == '-', i = hex[0] == '-' || hex[0] == '+';
    if (i == 6) return 0;
    long v = 0;
    for (; i < 6; i++) {
        char c = hex[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v * 16 + d;
    }
    if (neg) v = -v;
    if (v == 0x000000 || v == 0xFFFFFF) return 0;
    *rgb = (unsigned)((uint32_t)(int32_t)v & 0xFFFFFFu);      /* (0xFF shl 24) or rgb: a negative value keeps its low bits */
    return 1;
}

unsigned chat_fallback_color(const char *name)
{
    /* lowercase(Locale.ROOT): simple Unicode folding, like filter.c; they differ only for a few letters (P17.md) */
    const char *s = name ? name : "";
    size_t cap = strlen(s) * 3 + 4;
    char stack[256], *low = cap <= sizeof stack ? stack : malloc(cap);
    if (!low) return FALLBACK[0];
    utf8_casefold(s, low, cap);
    int32_t h = java_string_hash(low);
    if (low != stack) free(low);
    int m = (int)(h % 15);
    if (m < 0) m += 15;                    /* Math.floorMod */
    return FALLBACK[m];
}

static float lin(int c)
{
    float v = (float)c / 255.0f;
    return v <= 0.03928f ? v / 12.92f : (float)pow((double)((v + 0.055f) / 1.055f), 2.4);
}

float chat_luminance(unsigned rgb)
{
    return 0.2126f * lin((rgb >> 16) & 0xFF) + 0.7152f * lin((rgb >> 8) & 0xFF) + 0.0722f * lin(rgb & 0xFF);
}

float chat_contrast(unsigned a, unsigned b)
{
    float la = chat_luminance(a) + 0.05f, lb = chat_luminance(b) + 0.05f;
    return (la > lb ? la : lb) / (la < lb ? la : lb);
}

/* Kotlin Float.mod: the remainder takes the sign of the divisor */
static float fmod_floor(float a, float b)
{
    float r = fmodf(a, b);
    if (r != 0.0f && ((r < 0.0f) != (b < 0.0f))) r += b;
    return r;
}

static unsigned ch(float v, float m)
{
    int x = (int)((v + m) * 255.0f);       /* toInt() truncates (towards zero) */
    return (unsigned)(x < 0 ? 0 : x > 255 ? 255 : x);
}

static unsigned hsl(float h, float s, float l)
{
    float c = (1.0f - fabsf(2.0f * l - 1.0f)) * s;
    float x = c * (1.0f - fabsf(fmod_floor(h / 60.0f, 2.0f) - 1.0f));
    float m = l - c / 2.0f;
    float r, g, b;
    if (h < 60.0f) { r = c; g = x; b = 0.0f; }
    else if (h < 120.0f) { r = x; g = c; b = 0.0f; }
    else if (h < 180.0f) { r = 0.0f; g = c; b = x; }
    else if (h < 240.0f) { r = 0.0f; g = x; b = c; }
    else if (h < 300.0f) { r = x; g = 0.0f; b = c; }
    else { r = c; g = 0.0f; b = x; }
    return ch(r, m) << 16 | ch(g, m) << 8 | ch(b, m);
}

/* hue, saturation and lightness of rgb as ChatColors computes them */
static void to_hsl(unsigned rgb, float *h, float *s, float *l)
{
    float r = (float)((rgb >> 16) & 0xFF) / 255.0f, g = (float)((rgb >> 8) & 0xFF) / 255.0f, b = (float)(rgb & 0xFF) / 255.0f;
    float max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    float min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    *l = (max + min) / 2.0f;
    float d = max - min;
    *s = d == 0.0f ? 0.0f : d / (1.0f - fabsf(2.0f * *l - 1.0f));
    if (d == 0.0f) *h = 0.0f;
    else if (max == r) *h = 60.0f * fmod_floor((g - b) / d, 6.0f);
    else if (max == g) *h = 60.0f * (((b - r) / d) + 2.0f);
    else *h = 60.0f * (((r - g) / d) + 4.0f);
}

unsigned chat_readable(unsigned rgb)
{
    float h, s, l;
    to_hsl(rgb, &h, &s, &l);
    if (l >= 0.62f) return rgb;
    return hsl(h, s, 0.62f);
}

unsigned chat_readable_on(unsigned rgb, unsigned bg, float min_contrast)
{
    if (chat_contrast(rgb, bg) >= min_contrast) return rgb;
    float h, s, l;
    to_hsl(rgb, &h, &s, &l);
    int lighten = chat_luminance(bg) < 0.5f;
    float good = lighten ? 1.0f : 0.0f, bad = l;
    for (int i = 0; i < 14; i++) {
        float mid = (good + bad) / 2.0f;
        if (chat_contrast(hsl(h, s, mid), bg) >= min_contrast) good = mid;
        else bad = mid;
    }
    return hsl(h, s, good);
}

unsigned chat_name_color(int mode, const char *color_tag, const char *display_name, unsigned surface, unsigned accent)
{
    unsigned base;
    if (!chat_parse_color(color_tag, &base)) base = chat_fallback_color(display_name ? display_name : "");
    switch (mode) {
    case CHAT_NAMES_RAW: return base;
    case CHAT_NAMES_ACCENT: return chat_readable_on(accent, surface, CHAT_MIN_CONTRAST);
    default: return chat_readable_on(base, surface, CHAT_MIN_CONTRAST);
    }
}
