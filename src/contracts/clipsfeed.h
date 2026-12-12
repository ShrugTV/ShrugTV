/* CONTRACT v1 - owner: P00b, implemented by P24 (clips). Destination: src/contracts/clipsfeed.h.
 * The clips feed engine (browse.md 4.1, browse-9): followed channels (browse-v1) -> up to 100 channels, favourites
 * first, 6 parallel per-channel clip requests, period, seen filter, ranking; also the home rows "Top clips" and
 * "Surprise hits" (home-33) and the companion's clips list. Worker threads only. */
#ifndef SHRUG_CLIPSFEED_H
#define SHRUG_CLIPSFEED_H

#include "model.h"

typedef enum { CF_FOLLOWED, CF_FAVORITES, CF_TOP, CF_CATEGORY, CF_CHANNEL } ClipsSource;

typedef struct {
    ClipsSource source;
    int period_days;              /* 1, 7, 30, 0 = all time */
    char id[24];                  /* game id or broadcaster id for CF_CATEGORY / CF_CHANNEL */
    int max;                      /* result cap */
    int hide_seen;                /* pref_clips_seen = hide */
} ClipsQuery;

int clipsfeed_fetch(const ClipsQuery *q, ItemList *out);          /* 0 = ok; honours jobs_cancelled() */
int clipsfeed_home_rows(ItemList *top, ItemList *surprise);       /* home-33 */

#endif
