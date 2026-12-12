/* CONTRACT v1 - owner: P00b, implemented by P12. Destination: src/ui/menu.h.
 * An in-place choice menu (player quality/speed menu, clips ChoiceMenu popup, context menu body): a list with the
 * stored value checked, focus memory and pivot scrolling. Drawn by the owning screen; not a screen itself. */
#ifndef SHRUG_MENU_H
#define SHRUG_MENU_H

#include "types.h"
#include "keys.h"
#include "scroll.h"
#include "icons.h"

#define MENU_MAX 64

typedef struct {
    const char *title;            /* NULL = no header */
    const char *labels[MENU_MAX];  /* not copied: must outlive the Menu (tr() results and screen state do) */
    IconId icons[MENU_MAX];       /* IC_NONE per entry when unused */
    unsigned char disabled[MENU_MAX];
    int n;
    int selected;                 /* checked entry, -1 none */
    int focus;
    float w_dp;                   /* menu width in dp, 0 = the look's Android width (glass: 260 dp, with icons
                                     280 dp; popup: 230 dp) */
    int glass;                    /* 1 = player panel look (quality without icons, More with icons); 0 = the clips
                                     ChoiceMenu popup. The context menu's list is drawn by its screen (w_list_row) */
    ListNav nav;
} Menu;

void  menu_init(Menu *m, const char *title, int selected);
int   menu_add(Menu *m, const char *label, IconId icon);   /* index */
float menu_draw(Menu *m, float x, float y, float max_h);   /* returns the height; scroll position in nav.vert */
enum { MENU_NONE, MENU_MOVED, MENU_PICKED, MENU_BACK };
int   menu_key(Menu *m, const KeyEv *k);

#endif
