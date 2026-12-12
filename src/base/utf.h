/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/utf.h.
 * UTF-8 / UTF-16 helpers with the semantics of Kotlin/Java strings (lengths, indices, hashCode) and of ICU regex
 * (Unicode \w, \b, case folding), so validation limits, emote ranges, chapter colours and chat filters match Android. */
#ifndef SHRUG_UTF_H
#define SHRUG_UTF_H

#include <stddef.h>
#include <stdint.h>

/* Next code point of *s and advance; -1 at the terminating NUL; U+FFFD for an invalid byte (consumes one byte). */
int  utf8_next(const char **s);
/* Writes cp as UTF-8 (1..4 bytes), returns the byte count. */
int  utf8_encode(uint32_t cp, char out[4]);
int  utf8_valid(const char *s, size_t n);
/* Kotlin String.length of the first `bytes` bytes (-1 = up to NUL): code points above U+FFFF count 2. */
int  utf16_len(const char *utf8, int bytes);
/* Byte offset of UTF-16 index u16 (clamped to the string end). */
int  utf8_offset_of_utf16(const char *utf8, int u16);
/* UTF-16 index of a byte offset (companion chat mirror: inclusive emote ranges, companion.md 5.1). */
int  utf16_index_of_utf8(const char *utf8, int byte_off);
/* Cuts s in place so that utf16_len(s) <= max_u16, never inside a surrogate pair. Returns the new byte length. */
int  utf8_truncate_u16(char *s, int max_u16);
/* java.lang.String.hashCode() over the UTF-16 units (chapter colours, chat fallback name colours). */
int32_t java_string_hash(const char *utf8);

/* ICU semantics */
int  uni_is_word(uint32_t cp);          /* \w with UREGEX_UWORD off: letters, marks, digits, connector punctuation */
uint32_t uni_casefold(uint32_t cp);     /* simple case folding (Unicode CaseFolding.txt C+S), table generated */
int  utf8_casefold(const char *in, char *out, size_t n);   /* whole string; returns bytes written */
/* First match of needle in hay with word boundaries on both sides (\bneedle\b), optional case folding.
 * Returns the byte offset in hay or -1. Used by emote matching (chat.md, chat-7/chat-v6) and highlight words. */
int  utf8_find_word(const char *hay, const char *needle, int casefold);
int  uni_is_cjk(uint32_t cp);           /* Han, Kana, Hangul, CJK punctuation: selects the CJK font lazily */
int  uni_is_emoji(uint32_t cp);         /* Emoji_Presentation or pictographic start of an emoji sequence */

/* v1 append (P06, cr_P06.md 1) */
int  uni_is_alnum(uint32_t cp);                     /* \p{L} or \p{N} */
/* First match of (?<![\p{L}\p{N}_])needle(?![\p{L}\p{N}_]) with Pattern.quote(needle); casefold = ICU
 * CASE_INSENSITIVE (full folding). ChatPrefs.wordsRegex (blocked words) and ChatHighlights.mentions. */
int  utf8_find_whole(const char *hay, const char *needle, int casefold);
int  utf8_word_boundary(const char *s, int byte_pos);                 /* ICU \b at a code point start */
int  utf8_literal_fold(const char *s, int byte_pos, const char *needle);   /* (?i)literal at s[pos]: end or -1 */

#endif
