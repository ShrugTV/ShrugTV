/* Animated emotes on disk, used by emote_anim.c only: the finished sprite sheet in the size it is
 * drawn, with its times, so an emote seen before is neither loaded nor decoded again. emotedisk.c has the format. */
#ifndef SHRUG_EMOTEDISK_H
#define SHRUG_EMOTEDISK_H

#include <SDL2/SDL.h>

/* The sheet kept for url at height px, NULL when there is none (or a broken file, which goes). Filled as by
 * build_atlas: cell size, cells per row, frames, end time of every frame (malloc'ed). max_tex: the largest texture
 * side of this renderer. Any thread but the main one (reads up to 2 MB). */
SDL_Surface *emote_disk_get(const char *url, int px, int max_tex, int *fw, int *fh, int *cols, int *n, int **ends);
/* Keeps a copy, written on the io thread. Any thread. */
void emote_disk_put(const char *url, int px, const SDL_Surface *sheet, int fw, int fh, int cols, int n, const int *ends);
/* Removes them all, on the io thread (settings "Clear caches") */
void emote_disk_clear(void);

#endif
