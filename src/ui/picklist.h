/* The one list to pick from (docs/arch/P12.md): the choice dialog, the player's menus (quality,
 * speed, More) and the menus of the clips page draw it, through dialog.c and menu.c. A panel with a title, one row per
 * entry, the check at the end of the chosen one, the focused row filled like every focus (buttons B). It is at most
 * 80 % of the screen high; a longer list scrolls with the focus and fades out where it goes on. */
#ifndef SHRUG_PICKLIST_H
#define SHRUG_PICKLIST_H

#include "types.h"
#include "focus.h"
#include "icons.h"
#include "scroll.h"

typedef struct {
    const char *title;                   /* NULL = none */
    const char *const *labels;           /* n; read while drawing, not copied */
    const IconId *icons;                 /* NULL = no entry has one; IC_NONE per entry */
    const unsigned char *disabled;       /* NULL = none */
    int n;
    int selected;                        /* the checked entry, -1 none */
    int focus;
    int video;                           /* 1 = over the video: the video theme and a dark panel */
    int edge;                            /* 1 = the panel shows an edge: nothing dims the page behind it */
    const void *scope;                   /* the entries' ids: fid(scope, 1, i) */
    float w, max_h;                      /* px; max_h 0 or above the limit = 80 % of the screen */
} PickList;

/* the scroll position, kept by the owner; zeroed = the next draw starts at the focus. It follows PickList.focus by
 * itself, so a key handler only has to set the focus. at: when it opened, for menu.c (0 = with its next draw) */
typedef struct { Scroller sc; int followed; Uint32 at; } PickState;

float picklist_w(const PickList *p, float min_w, float max_w);   /* the width its longest label needs, within these */
float picklist_h(const PickList *p);
void  picklist_draw(const PickList *p, PickState *st, float x, float y);

/* One entry, also for a page that shows a few choices without the panel (the tour): r at least 36 dp high. Reports
 * its pointer hit and lights in mouse mode. */
void  pick_row(FocusId id, const char *label, IconId icon, int selected, int disabled, Rectf r, int focused, int video);

/* The height of a row in px: full where the n rows fit into room, less where that shows them all (never below min),
 * full again for a list that scrolls anyway. */
float picklist_row(int n, float room, float full, float min);

#endif
