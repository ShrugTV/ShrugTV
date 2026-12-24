/* CONTRACT v1 - owner: P00b (kernel). Destination: src/app/keyhints.h.
 * The key legend of the pages: a small strip at the top right of home, the category pages,
 * browse and the channel page while a card has the focus: "OK watch / open", "OK hold: menu" and the colour keys of
 * the pages (colorkeys.c). It fades in 1 s after the page came up or a fast scroll ended and fades out while the
 * arrows repeat. After the context menu was opened KEYHINTS_MAX_OPENS times by a long OK on such a page it stays off
 * for good (counter in priv/hints.json, no setting). Main thread only. */
#ifndef SHRUG_KEYHINTS_H
#define SHRUG_KEYHINTS_H

#include "types.h"
#include "keys.h"

#define KEYHINTS_MAX_OPENS 5
#define KEYHINTS_BOTTOM 66.0f        /* the legend's lower edge: what a page shows at the top right starts below it */

void keyhints_key(const KeyEv *k);   /* colorkeys.c, for every key before anything consumes it */
int  keyhints_tick(Uint32 now);      /* app.c loop; 1 = needs a redraw */
void keyhints_draw(void);            /* app.c draw_frame, after nav_draw (needs the focused card of this frame) */

/* The channel switcher's note that a long OK on a card starts multiview (pl_switcher.c): until
 * it was started from there KEYHINTS_MAX_MULTI times (the same priv/hints.json). */
#define KEYHINTS_MAX_MULTI 2
int  keyhints_multi_wanted(void);
void keyhints_multi_used(void);

/* pure, for the unit test: the legend wants to show (page open since ready_at, a card focused, not done) */
int  keyhints_wanted(int opens, int page, int card, int mini, Uint32 now, Uint32 ready_at);
int  keyhints_parse_opens(const char *json);   /* priv/hints.json -> the counter, 0 for anything unreadable */
int  keyhints_parse_multi(const char *json);   /* the same for the starts of multiview */

#ifdef SHRUG_DESKTOP
int  keyhints_dbg(char *out, size_t n);        /* "shown <0|1> opens <n> alpha <0..1>" for testdrive */
void keyhints_dbg_reset(int opens);            /* testdrive: set the counter (not saved) */
#endif

#endif
