/* The left icon rail of home (HomeScreen.kt NavBar/NavButton), shared by every page that keeps it:
 * home, browse/category, channel, clips, statistics, search. Not on settings and not in the player.
 *
 * Look: 7 round buttons of 64 px, 20 px apart, centre x 64, centred vertically; the page's own item ("mark") in
 * accentLight with a short bar at its left, the focused one a white disc, scaled, with a soft shadow (FX_NAV; buttons
 * B); the colour-key dots only while the rail has the focus. Content of a page starts at x 160
 * (home's rows, category, channel, search) or at least at RAIL_CONTENT_X, so nothing lies under the rail at rest.
 * Keys (the page calls rail_key only while the rail has the focus): Up/Down move without wrapping, Left goes to the
 * page's mark (home: "Home"), OK acts on the press (nav_ok_on_down). Right and Back are the page's.
 * Owner: P20 (home). */
#ifndef SHRUG_SIDERAIL_H
#define SHRUG_SIDERAIL_H

#include "focus.h"
#include "keys.h"
#include "scr.h"

enum { RAIL_SEARCH, RAIL_HOME, RAIL_BROWSE, RAIL_CLIPS, RAIL_STATS, RAIL_SETTINGS, RAIL_PROFILE, RAIL_N };
#define RAIL_CONTENT_X 160.0f     /* where a page's content starts so the rail (x 32..96) covers nothing */

typedef struct {
    int on;                       /* the rail has the focus */
    int sel;                      /* focused item while on */
    int pressed;                  /* OK held on it */
} SideRail;

float rail_cy(int i);                                        /* centre y of item i */
float rail_cx(void);                                         /* centre x of every item */
/* focused: item with the focus or -1; mark: the page's own item (accent) or -1; ids fid(scope, 100, i) */
void  rail_draw(const void *scope, int focused, int pressed, int mark);
static inline void rail_draw_st(const SideRail *r, const void *scope, int mark)
{
    rail_draw(scope, r->on ? r->sel : -1, r->on && r->pressed, mark);
}
/* the focus enters the rail: on the page's mark, else on "Home" */
void  rail_focus(SideRail *r, int mark);

enum { RAIL_KEY_NONE, RAIL_KEY_RIGHT, RAIL_KEY_CLICK };
/* Up/Down/Left/OK on the rail; RAIL_KEY_RIGHT: the page moves the focus back to its content; RAIL_KEY_CLICK: r->sel
 * was clicked, the page calls rail_go (and returns at once: it may close the page). */
int   rail_key(SideRail *r, const KeyEv *k, int mark);

/* Acts on item i from the page whose own route is self (NAV_HOME, NAV_BROWSE, NAV_CATEGORY, ...).
 * The rail pages are tabs: Home closes everything above home; Search, Browse, Clips, Statistics open their page and
 * close the pages between home and it, so Back from any of them leads home. Settings and the profile (sign-out
 * confirmation, or sign-in) open on top and come back to the page. The item of the page itself does nothing.
 * May close the calling screen: the caller must not touch its state afterwards. Returns 1 when it acted. */
int   rail_go(int i, NavRoute self, int signed_in);

#endif
