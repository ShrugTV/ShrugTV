/* CONTRACT v1 - owner: P00b, implemented by P05. Destination: src/gfx/icons.h.
 * Icons converted from the Android vector drawables at build time (tools/gen_icons.py, committed PNGs in
 * assets/icons/<name>_<px>.png, white on transparent). The ids are generated: build/<out>/gen/icons_ids.h holds
 * `enum { IC_<drawable_name>, ..., IC__N }` and is included only by .c files that name icons. */
#ifndef SHRUG_ICONS_H
#define SHRUG_ICONS_H

#include "types.h"

typedef int IconId;
#define IC_NONE (-1)

/* Draws the icon into a size_px square at (x, y), tinted (white PNG x tint). Coloured icons ignore the tint. */
void         icon_draw(IconId id, float x, float y, float size_px, Argb tint);
SDL_Texture *icon_tex(IconId id, int size_px, int *w, int *h);   /* nearest pre-rendered size, cached */
IconId       icon_by_name(const char *drawable_name);   /* settings tree icon attributes; IC_NONE when unknown */
const char  *icon_name(IconId id);

#endif
