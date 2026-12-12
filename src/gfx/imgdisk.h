/* Pictures on disk, used by img.c only. Any thread. */
#ifndef SHRUG_IMGDISK_H
#define SHRUG_IMGDISK_H

#include <stddef.h>

/* The picture's bytes as the server sent them (malloc'ed, caller frees), NULL when there is no copy. *fresh = 1: young
 * enough to show without asking the server; 0: only when the server does not answer. */
char *img_disk_get(const char *url, size_t *n, int *fresh);
/* Keeps a copy of the bytes; written on the io thread. Only https pictures up to 1 MB. */
void  img_disk_put(const char *url, const void *data, size_t n);

#endif
