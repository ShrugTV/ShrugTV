/* CONTRACT v1 - owner: P00b, implemented by P08. Destination: src/ui/scroll.h.
 * TV bring-into-view scrolling and focus movement in rows, grids and lists (home.md 5.2, settings.md 2.2):
 * the focused item's start sits at `pivot` (0.3) of the viewport, clamped to the content; animated by a spring (with
 * "Animations: Off" the list jumps, anim.h).
 * Rows keep the right edge: Right at the last item does nothing (home-12). */
#ifndef SHRUG_SCROLL_H
#define SHRUG_SCROLL_H

#include "types.h"
#include "anim.h"
#include "keys.h"

#define PIVOT_DEFAULT 0.3f
#define SCROLL_MAX_ROWS 64

float scroll_pivot_target(float item_pos, float item_size, float viewport, float content, float pivot);

typedef struct { Spring s; float content, viewport; } Scroller;
void  scroller_focus(Scroller *sc, float item_pos, float item_size, float pivot);
void  scroller_snap(Scroller *sc, float offset);
float scroller_offset(Scroller *sc);                 /* animated; while drawing it also tells focus.c (the wheel) */
/* v1 append: the desktop wheel scrolls by d px without a focus move; 0 = nothing to scroll */
int   scroller_wheel(Scroller *sc, float d);

typedef enum { NAVR_NONE = 0, NAVR_MOVED, NAVR_EDGE_UP, NAVR_EDGE_DOWN, NAVR_EDGE_LEFT, NAVR_EDGE_RIGHT } NavResult;

/* Home / channel page: rows of cards with per-row column memory. */
typedef struct {
    int n_rows, row;
    int col[SCROLL_MAX_ROWS];
    Scroller vert;
    Scroller horiz[SCROLL_MAX_ROWS];
} RowsNav;
NavResult rowsnav_key(RowsNav *n, const KeyEv *k, int (*row_len)(int row, void *ud), void *ud);

/* Category / clips FINE: a grid with a fixed column count. */
typedef struct { int n, cols, idx; Scroller vert; } GridNav;
NavResult gridnav_key(GridNav *n, const KeyEv *k);

/* Settings / menus: a list where some rows are skipped (headers, info rows). */
typedef struct { int n, idx; Scroller vert; int (*skippable)(int i, void *ud); void *ud; } ListNav;
NavResult listnav_key(ListNav *n, const KeyEv *k);

#endif
