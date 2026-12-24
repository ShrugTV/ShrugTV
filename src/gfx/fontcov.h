/* fontcov.h - which characters a font file has, read straight from its cmap table.
 * SDL_ttf opens every font with one FreeType library, which belongs to the main thread. This reads the table itself, so
 * any thread may look through font files: fonts.c searches the device's fonts with it in the background. */
#ifndef SHRUG_FONTCOV_H
#define SHRUG_FONTCOV_H

#include <stddef.h>
#include <stdint.h>

typedef struct FontCov FontCov;           /* a set of characters of planes 0 to 3: 2 KB + 32 bytes per 256 in use */

/* The characters of a font file: .ttf, .otf, or the first font of a .ttc (the one TTF_OpenFont opens). NULL when it is
 * not readable, has no Unicode table, or is a font of colour pictures (those come from emoji.c). */
FontCov *fontcov_read(const char *path);
/* The same from the cmap table itself. The table is the one SDL_ttf takes: 3/10, else the first Unicode one. */
FontCov *fontcov_parse(const uint8_t *cmap, size_t len);
FontCov *fontcov_new(void);                                    /* empty; NULL = no memory */
void     fontcov_free(FontCov *c);
int      fontcov_has(const FontCov *c, uint32_t cp);           /* 0 for NULL */
void     fontcov_add(FontCov *to, const FontCov *c);
int      fontcov_take_out(FontCov *c, const FontCov *known);   /* removes what known has; characters left */

#endif
