/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/fsutil.h.
 * Files in the data directory. Writes are atomic (tmp + fsync + rename) so a power cut never leaves half a file. */
#ifndef SHRUG_FSUTIL_H
#define SHRUG_FSUTIL_H

#include <stddef.h>

int   fs_write_atomic(const char *path, const void *data, size_t n);   /* 0 = ok */
char *fs_read_all(const char *path, size_t *n);    /* malloc'ed, NUL-terminated; NULL when missing; caller frees */
int   fs_exists(const char *path);
int   fs_remove(const char *path);                  /* 0 = removed or not there */
int   fs_mkdirs(const char *dir);                   /* mkdir -p */
/* Called after every successful fs_write_atomic (data, n) and fs_remove (data NULL, removed 1), on the writing thread;
 * one hook, set once at start before other threads write (src/data/datamirror.c). NULL = none. */
typedef void (*FsHook)(const char *path, const void *data, size_t n, int removed);
void  fs_set_hook(FsHook hook);
/* Joins dir (with or without trailing '/') and name into out; returns out. */
char *fs_join(char *out, size_t n, const char *dir, const char *name);

/* v1 append */
/* For caches: tmp + rename like fs_write_atomic, but without the fsyncs, the hook and the report of a failure. After a
 * power cut the file may be empty or cut short: only for what is checked when it is read and can be fetched again. */
int   fs_write_cache(const char *path, const void *data, size_t n);
int   fs_rename(const char *from, const char *to);  /* replaces an existing file; 0 = ok */
/* Called for every fs_write_atomic that failed (full disk, read-only folder), on the writing thread, err = errno; one
 * callback, set at start (src/services/savewarn.c tells the user). NULL = none. */
typedef void (*FsFail)(const char *path, int err);
void  fs_set_fail(FsFail fn);
/* The second copy of a data file (src/data/datamirror.c), malloc'ed like fs_read_all; NULL when there is none. For a
 * reader whose own file is missing or does not parse, before it starts empty. */
typedef char *(*FsCopy)(const char *path, size_t *n);
void  fs_set_copy(FsCopy fn);
char *fs_read_copy(const char *path, size_t *n);

#endif
