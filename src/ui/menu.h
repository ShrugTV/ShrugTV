/* CONTRACT v1 - owner: P00b, implemented by P12. Destination: src/ui/menu.h.
 * An in-place choice menu (the player's quality, speed and More menus, the menus of the clips page): entries, focus and
 * keys; the look is the app's one list (picklist.h). Drawn by the owning screen; not a screen itself. */
#ifndef SHRUG_MENU_H
#define SHRUG_MENU_H

#include "types.h"
#include "keys.h"
#include "icons.h"
#include "picklist.h"

#define MENU_MAX 64

typedef struct {
    const char *title;            /* NULL = no header */
    const char *labels[MENU_MAX];  /* not copied: must outlive the Menu (tr() results and screen state do) */
    IconId icons[MENU_MAX];       /* IC_NONE per entry when unused */
    unsigned char disabled[MENU_MAX];
    int n;
    int selected;                 /* checked entry, -1 none */
    int focus;
    float w_dp;                   /* menu width in dp, 0 = what the longest entry needs (240 to 420 dp) */
    int glass;                    /* 1 = over the video (the video theme), 0 = on a page (the design's colours) */
    PickState scroll;             /* v1 append; replaced nav */
} Menu;

void  menu_init(Menu *m, const char *title, int selected);
int   menu_add(Menu *m, const char *label, IconId icon);   /* index */
float menu_draw(Menu *m, float x, float y, float max_h);   /* returns the height; max_h 0 = 80 % of the screen */
/* px, to place the menu before it is drawn */
float menu_width(const Menu *m);
float menu_height(const Menu *m, float max_h);
enum { MENU_NONE, MENU_MOVED, MENU_PICKED, MENU_BACK };
int   menu_key(Menu *m, const KeyEv *k);

#endif
