/*
 * One thread that gets the app's own pictures ready: icon and emoji PNGs (icons.c, emoji.c) and
 * the backdrop's gradient (backdrop.c). Decoded inside a frame they held it for 2 to 90 ms on the LG; now a frame draws
 * without them until they are there. Not a lane of jobs.h: all workers of its ui lane may wait for the network, and
 * its io lane waits for the disk at every write.
 */
#ifndef SHRUG_BGLOAD_H
#define SHRUG_BGLOAD_H

#include <SDL2/SDL.h>

typedef SDL_Surface *(*BgMake)(void *ud);            /* on the thread, touches only ud and constant data; NULL = failed */
typedef void (*BgDone)(void *ud, SDL_Surface *s);    /* main thread, between two frames; owns ud and s */

/* Queues make, in the order of the calls. done runs exactly once unless the app ends first. Main thread only. */
void bgload(BgMake make, BgDone done, void *ud);

/* A PNG below app_asset_dir() as ARGB8888, NULL and one log line when that fails. Any thread. */
SDL_Surface *bgload_png(const char *rel);

#endif
