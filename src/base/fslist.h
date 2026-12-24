/* Folder listing and file times for the caches on disk. Paths are UTF-8; on Windows they go
 * through the wide calls like in fsutil.c, because stat, opendir and utime do not find a folder under a user name
 * outside the ANSI code page. Any thread. */
#ifndef SHRUG_FSLIST_H
#define SHRUG_FSLIST_H

typedef struct { long long size, mtime; } FsInfo;       /* bytes; seconds since 1970 of the last change */

int fs_info(const char *path, FsInfo *out);             /* 0 = a plain file */
int fs_set_mtime(const char *path, long long mtime);    /* 0 = ok */
/* each() for every plain file but the hidden ones (".*"); name is only valid during the call. -1 = no such folder */
int fs_list(const char *dir, void (*each)(const char *name, const FsInfo *fi, void *ud), void *ud);

#endif
