/*
 * Right-to-left text (bidi.c): Arabic letters in their joined forms and the visual order of a line
 * with Arabic or Hebrew in it. Pure functions over code points; text.c and the chat rows (chatbidi.c) call them only
 * for a text that has such characters. Main thread and tests.
 */
#ifndef SHRUG_BIDI_H
#define SHRUG_BIDI_H

#include <stdint.h>

uint32_t bidi_next(const char *s, int len, int *i);    /* next code point, U+FFFD for a broken byte */
int  bidi_rtl(uint32_t cp);                            /* a character of a right-to-left script (or its numbers) */
int  bidi_text_rtl(const char *s, int len);            /* has one */
int  bidi_mark(uint32_t cp);                           /* an Arabic or Hebrew mark set over or under its letter */
int  bidi_control(uint32_t cp);                        /* direction marks, embeddings, isolates: nothing to draw */
/* Direction by the first strong character: 0 left to right, 1 right to left, `none` without one. */
int  bidi_base(const uint32_t *cp, int n, int none);
/* Before bidi_levels: keeps the @ and # of a Latin @name or #tag with it; by the bare algorithm they end up behind it. */
void bidi_names(uint32_t *cp, int n);
/* Embedding levels of one paragraph (UAX 9 without explicit embeddings): even = left to right, odd = right to left. */
void bidi_levels(const uint32_t *cp, int n, int base, uint8_t *lvl);
/* order[v] = logical index of the v-th from the left (rule L2). */
void bidi_order(const uint8_t *lvl, int n, int *order);
uint32_t bidi_mirror(uint32_t cp);                     /* ( for ) and so on, else cp */

/* Joined Arabic: out[i] = presentation form of cp[i] (U+FB50 to U+FEFC), cp[i] itself where there is none, 0 when the
 * character went into the one before it (alef after lam, a vowel mark on a shadda). */
void bidi_shape(const uint32_t *cp, int n, uint32_t *out);
int  bidi_joins(uint32_t cp);                          /* a letter that is part of a joined script: no letter spacing */

#endif
