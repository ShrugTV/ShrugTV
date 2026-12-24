/* The process heap on the TV and on Android: malloc's settings, what it holds, and handing the
 * pages it does not use back to the system. The PC build only logs the calls. */
#ifndef SHRUG_HEAP_H
#define SHRUG_HEAP_H

#include "types.h"

/* app_run, before any thread and large block: looks malloc's functions up and sets it up on the TV (heap.c) */
void heap_setup(void);
/* malloc's own numbers in kB: in use, free inside its arenas, blocks with pages of their own. -1 = not known here.
 * Any thread. */
int  heap_kb(long *used, long *freed, long *mapped);
/* Main thread: the io thread hands the free pages back and logs RSS before and after. In front it first waits until no
 * frame was drawn for a second (a minute at most), because malloc is locked meanwhile. why: a string literal. */
void heap_trim(const char *why);
/* Main thread, once a minute with the numbers tvdiag.c just read: a trim when the arenas hold much that is free. */
void heap_look(long free_kb, long rss_kb);
/* pure (tests/test_membudget.c): rss_after_kb and since_ms are those of the last trim (0 = none yet) */
int  heap_trim_due(long free_kb, long rss_kb, long rss_after_kb, Uint32 since_ms);

#endif
