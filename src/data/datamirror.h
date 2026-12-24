/* A second copy of the app's data: the settings and stores fall back to it
 * when their own file is missing or damaged. Outside the app's folder where the platform allows it, so an uninstall
 * does not take settings, favourites, resume points, statistics and the sign-in with it. See datamirror.c. */
#ifndef SHRUG_DATAMIRROR_H
#define SHRUG_DATAMIRROR_H

/* At start, before prefs_load and before any other thread writes: from now on every write of a listed file in data_dir
 * is repeated in the mirror, and fs_read_copy finds the copy. mirror_dir NULL = the platform's (LG
 * /media/developer/shrugtv-data/, installed Windows app %LOCALAPPDATA%\ShrugTV\backup\, Android and the portable
 * Windows app <data>/copy/, PC test build none). 1 = there is a mirror. */
int  datamirror_init(const char *data_dir, const char *mirror_dir);
/* Brings missing and outdated copies up to date; the io thread does it once after the start. Returns how many. */
int  datamirror_sync(void);
/* For tests: forget the dirs and the fs hooks. */
void datamirror_reset(void);

#endif
