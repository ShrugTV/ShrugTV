/* CONTRACT v1 - owner: P00b, implemented by P24 (clips). Destination: src/contracts/clipsfeed.h.
 * The clips feed engine (browse.md 4.1, browse-9): followed channels (browse-v1) -> up to 100 channels, favourites
 * first, 6 parallel per-channel clip requests, period, seen filter, ranking; also the home rows "Top clips" and
 * "Surprise hits" (home-33) and the companion's clips list. Worker threads only. */
#ifndef SHRUG_CLIPSFEED_H
#define SHRUG_CLIPSFEED_H

#include "model.h"

int clipsfeed_home_rows(ItemList *top, ItemList *surprise);       /* home-33 */

#endif
