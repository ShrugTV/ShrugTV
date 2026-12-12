/* Channel page (P23): what other screens may ask of it. */
#ifndef SHRUG_CHANNEL_H
#define SHRUG_CHANNEL_H

#include "model.h"

/* The focus rests on a way into ch's channel page (hero "Go to channel", a channel hit, the player's channel
 * button): after 400 ms on it, the page's first page of every row and the live check load in the
 * background, so that opening it shows it at once. NULL = the focus left; a call for another
 * channel replaces the waiting one. Main thread; answers stay fresh 2 min, a fresh channel costs nothing. */
void channel_prefetch(const Item *ch);
/* The same without the dwell, for a way in that is already a decision (the context menu, whose "Channel profile" is
 * one press away). A dwell still waiting is replaced. Main thread. */
void channel_prefetch_now(const Item *ch);

#endif
