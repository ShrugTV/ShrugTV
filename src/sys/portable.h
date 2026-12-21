/* Portable mode of the Windows app: the pure path and name rules, so a unit test covers them.
 * winapp.c decides whether portable.txt lies beside shrugtv.exe and checks the folder; this file only computes. */
#ifndef SHRUG_PORTABLE_H
#define SHRUG_PORTABLE_H

#include <stddef.h>

#define PORTABLE_MARKER "portable.txt"

/* exe: the full path of shrugtv.exe ('\\' or '/'). out: "<exe folder>\\data\\". 0, or -1 without a folder or room. */
int portable_data_dir(const char *exe, char *out, size_t n);
/* out: "<exe folder>\\portable.txt". 0 or -1 as above. */
int portable_marker(const char *exe, char *out, size_t n);
/* data: a data folder ending in a separator. out: "<data>cache\\". 0 or -1 without room. */
int portable_cache_dir(const char *data, char *out, size_t n);
/* The single-instance names (mutex, window class) of a data folder. NULL (the installed app's folder): the names of
 * 3.5.0, "Local\\ShrugTV.app" and "ShrugTV", so an older installed version still finds a newer one. A portable folder:
 * both with a hash of the folder (case and separators ignored) appended, so a portable copy and the installed app
 * never hand a launch to each other and two portable copies in different folders neither. */
void portable_instance_names(const char *data, char *mutex, size_t mn, char *cls, size_t cn);

#endif
