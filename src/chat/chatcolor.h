/* Chat name colours (P17): ChatColors.kt and NameColorMode 1:1 (chat.md 1.7). Colours are 0xRRGGBB (opaque). Pure,
 * any thread; the float math copies the Kotlin Float steps (truncating HSL->RGB), so the colours are identical. */
#ifndef SHRUG_CHATCOLOR_H
#define SHRUG_CHATCOLOR_H

#define CHAT_MIN_CONTRAST 4.5f

/* pref_chat_name_colors */
enum { CHAT_NAMES_RAW, CHAT_NAMES_READABLE, CHAT_NAMES_ACCENT };
int chat_name_mode(const char *value);              /* unknown -> READABLE */

/* ChatColors.parse: trimmed, optional '#', exactly 6 hex digits, not black and not white. 1 = *rgb set. */
int chat_parse_color(const char *hex, unsigned *rgb);
/* ChatColors.fallback: FALLBACK[floorMod(hashCode(lowercase(name)), 15)] */
unsigned chat_fallback_color(const char *display_name);

float chat_luminance(unsigned rgb);                 /* WCAG, 0.03928 threshold */
float chat_contrast(unsigned a, unsigned b);        /* 1 .. 21 */
/* HSL lightness raised to at least 0.62 (ChatColors.readable) */
unsigned chat_readable(unsigned rgb);
/* ChatColors.readableOn: lightness moved as little as needed (14 bisection steps) until the contrast reaches min */
unsigned chat_readable_on(unsigned rgb, unsigned background, float min_contrast);

/* ChatMessageRenderer.getUserColor: base = parse(color_tag) else fallback(display_name); then by mode: raw = base,
 * readable = readableOn(base, surface), accent = readableOn(accent, surface). surface/accent: the skin's
 * (theme colours surface and accent, read once per chat). */
unsigned chat_name_color(int mode, const char *color_tag, const char *display_name, unsigned surface, unsigned accent);

#endif
