/* The check before SDL_image sees a file from the network. Any thread. */
#ifndef SHRUG_IMGCHECK_H
#define SHRUG_IMGCHECK_H

#include <stddef.h>

/* 1 = SDL_image may decode it: a PNG, JPEG or GIF of at most 4096 px a side and one 4K picture (4096 x 2160) in all,
 * a GIF without codes that send the library's reader in a circle. anim = 1: for IMG_LoadAnimation_RW, all frames are
 * checked and must fit into 64 MB decoded; 0: for IMG_Load_RW, which reads the first one only. */
int imgcheck_ok(const void *data, size_t len, int anim);

#endif
