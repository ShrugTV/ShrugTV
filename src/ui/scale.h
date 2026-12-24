/* The one scale of text sizes, corner radii and distances (docs/arch/P08.md).
 * Text steps for text_style(), four radii for rad() (the fifth is the pill: half the height), distances in steps of
 * 4 dp. Before it the pages used 25 sizes and 14 radii, each picked where it was drawn. New code takes a step; a page
 * that is touched moves over. tests/test_scale.c counts the plain numbers that are left in text_style() and rad(): the
 * count may only fall.
 * Nothing is smaller than 10 sp = 20 px of 1080; running text (a description, a hint) starts at 11 sp. A card is
 * 12 / 10 sp (the author's choice). Numbers drawn as a picture (the outlined places of the clips
 * stage) are no text step: they keep a named constant where they are drawn. */
#ifndef SHRUG_SCALE_H
#define SHRUG_SCALE_H

/* text, sp */
#define FS_HEADLINE 26            /* a page's title, a hero's title */
#define FS_TITLE    20            /* a card's or dialog's title, a big figure */
#define FS_SECTION  14            /* the title of a row, a place in a list */
#define FS_TEXT     12            /* a card's title, a button, the count beside a page title */
#define FS_NOTE     11            /* a description, a hint, the caption of a figure */
#define FS_SUB      10            /* the second line of a card or a list row */
#define FS_LABEL    10            /* bold: a badge or pill on a picture, a kicker, a key cap */

/* corner radii, dp, for rad() */
#define RAD_XS 4                  /* a badge, a small thumbnail */
#define RAD_S  8                  /* a row, a field */
#define RAD_M  12                 /* a card */
#define RAD_L  20                 /* a panel, a big picture */

/* distances: SPACE(1) = 4 dp = 8 px */
#define SPACE(n) dp(4 * (n))

#endif
