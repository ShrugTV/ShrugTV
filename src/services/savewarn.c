/*
 * A save that fails is told once. On a full or read-only disk every save used to fail with a line
 * in the log only, and the settings, favourites and tokens of that run were gone at the next start.
 *
 * fsutil.c reports each failed fs_write_atomic (caches go through fs_write_cache and stay silent). The first one of a
 * run for a file of the data folder shows a hint, after the splash when it comes at the start; a failed second copy
 * (datamirror.c) is only logged there, the data itself is saved then. The settings and stores keep what they could not
 * write and try again after a minute and at the end (prefs.c, store.c).
 *
 * The write probe of a start is <data dir>/running of crashwatch.c, written through fs_write_atomic 1.5 s after it: a
 * folder that takes nothing is reported before anything was changed.
 */
#include "app.h"
#include "fsutil.h"
#include "reg.h"
#include "strings_ids.h"
#include "toast.h"
#include "tr.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { HINT_DELAY_MS = 2500, HINT_MS = 7000 };

static atomic_flag told = ATOMIC_FLAG_INIT;

static void show(void *ud) { (void)ud; toast_hint(tr(S_webos_save_failed), HINT_MS); }
static void show_soon(void *ud) { app_timer(HINT_DELAY_MS, show, ud); }

/* on the writing thread */
static void on_fail(const char *path, int err)
{
    const char *dir = app_data_dir();
    size_t n = strlen(dir);
    if (strncmp(path, dir, n) != 0 || !strncmp(path + n, "copy", 4)) return;   /* the second copy */
    fprintf(stderr, "save: %s could not be written: %s\n", path + n, strerror(err));
    if (!atomic_flag_test_and_set(&told)) app_post(show_soon, NULL);
}

REGISTER_INIT(savewarn_init, INIT_STORE - 1);
int savewarn_init(void)
{
    fs_set_fail(on_fail);
    return 0;
}

#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#include <stdlib.h>

extern long long fs__room;

/* disk_room <n>: no file longer than n bytes fits on the disk any more, -1 = the real disk */
REGISTER_TD("disk_room", td_disk_room);
int td_disk_room(const char *args) { fs__room = atoll(args); return 0; }
#endif
