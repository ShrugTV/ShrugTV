/* Copy of the app's data outside its folder, so an uninstall does not take settings, favourites, resume points,
 * statistics and the sign-in with it. LG only; see datamirror.c. */
#ifndef SHRUG_DATAMIRROR_H
#define SHRUG_DATAMIRROR_H

/* At start, before prefs_load and before any other thread writes: restores the mirror into data_dir when data_dir has
 * no prefs.json but the mirror has one, then mirrors every later write of the listed files. mirror_dir NULL = the
 * platform's (LG: /media/developer/shrugtv-data/, elsewhere none, so nothing happens). Returns the number of files
 * restored. */
int  datamirror_init(const char *data_dir, const char *mirror_dir);
/* For tests: forget the dirs and the fs hook. */
void datamirror_reset(void);

#endif
