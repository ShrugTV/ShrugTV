/* Category page (P23): what other screens may ask of it. */
#ifndef SHRUG_CATEGORY_H
#define SHRUG_CATEGORY_H

#include "model.h"

/* The focus rests on a category card (home's top categories, a category hit of the search, the browse grid): after
 * 400 ms, page 1 of the list that card opens loads in the background, so that opening it draws its cards at once
 *. Anything else (not an IT_GAME, NULL) = the focus left: a waiting dwell is dropped. A call for
 * another category replaces the waiting one. Main thread; answers stay 2 min, a cached list costs nothing. */
void category_prefetch(const Item *game);
/* The same without the dwell, for a way in that is already a decision (the context menu). Main thread. */
void category_prefetch_now(const Item *game);
/* The rail's "Browse" item has the focus (on = 1) or lost it (0): page 1 of its first tab, after the same dwell. */
void category_prefetch_browse(int on);

#endif
