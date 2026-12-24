/* Package-local header of P20 (home screen): home at rest. On the LG and the PC test build; Android
 * TV, Fire TV and Windows have a screen saver of their own.
 *
 * Nobody pressed a key for pref_player_rest_after minutes ("never" switches it off): the page darkens like the page
 * under a resting mini player (pl_mini.c: 55 % black, 600 ms) and the muted preview ends. A minute later still pictures
 * of the live channels the viewer follows take the whole screen, a new one every 30 s, the name in changing corners.
 * No video, no decoder. Between two pictures nothing is drawn. Any key brings the page back, OK starts the channel
 * shown. */
#ifndef SHRUG_HOME_REST_H
#define SHRUG_HOME_REST_H

#include "app.h"
#include "keys.h"
#include "model.h"

#if defined(SHRUG_ANDROID) || defined(SHRUG_WINDOWS)
#define HOME_RESTS 0
#else
#define HOME_RESTS 1
#endif

enum { HR_AWAKE, HR_DARK, HR_PICTURES };
enum { HRK_HOME, HRK_USED, HRK_OPEN };         /* home_rest_key: home's own, used up, start home_rest_item() */

typedef struct {
    int stage;
    Uint32 from;                  /* home came to the front: the time without a key counts from here at the earliest */
    Uint32 at;                    /* app_now() when this stage began */
    AppTimer timer;               /* the next thing to do (one at a time; nothing is drawn for it) */
    int none;                     /* pictures: nobody is live, the page only gets darker */
    Item cur, prev, next;
    int has_cur, has_prev, has_next;
    Uint32 cur_at, next_at;       /* cur came on screen; next was asked for */
    int place;                    /* the corner of cur's name */
    int failed;                   /* pictures in a row that did not come */
    int swallow;                  /* the press that woke the page: used up until its release */
    int ok;                       /* OK is down over a picture */
} HomeRest;

/* From home's enter, resume and return to the front. */
void home_rest_from_here(HomeRest *r);
/* From home's tick. can: home is on top, in front and alone; live: the followed live channels. 1 = redraw. */
int  home_rest_tick(HomeRest *r, Uint32 now, int can, const ItemList *live, unsigned group);
void home_rest_end(HomeRest *r);               /* awake at once (home leaves the front); cancels the timer */
int  home_rest_key(HomeRest *r, const KeyEv *k);
const Item *home_rest_item(const HomeRest *r); /* the channel shown, NULL = none */
/* From home's draw: 1 = a picture covers the whole page, which is not drawn; then the part over it */
int  home_rest_covers(const HomeRest *r, Uint32 now);
void home_rest_draw(const HomeRest *r, Uint32 now, unsigned group);

#endif
