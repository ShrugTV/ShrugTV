/*
 * In-place choice menu (menu.h): the entries and the keys; picklist.c draws it. Until it had two looks
 * of its own (the player's panels with rows of 33 and 36 dp, the clips popup made of chips).
 * Keys: Up/Down move without wrap (consumed at the ends), Left/Right consumed, OK picks (click = key up), Back (key
 * down) leaves. A longer list scrolls with the focus (picklist.c). It comes in like the dialogs (rise.h) from the first
 * draw after menu_init on; an owner that builds its entries anew while the menu is open keeps Menu.scroll.
 * The context menu's entries with their switches are drawn by its screen (P22).
 */
#include "menu.h"
#include "app.h"
#include "gfx.h"
#include "rise.h"
#include "theme.h"

#include <string.h>

void menu_init(Menu *m, const char *title, int selected)
{
    memset(m, 0, sizeof *m);
    m->title = title;
    m->selected = selected;
    m->focus = selected >= 0 ? selected : 0;
    for (int i = 0; i < MENU_MAX; i++) m->icons[i] = IC_NONE;
}

int menu_add(Menu *m, const char *label, IconId icon)
{
    if (m->n >= MENU_MAX) return -1;
    m->labels[m->n] = label;
    m->icons[m->n] = icon;
    m->disabled[m->n] = 0;
    return m->n++;
}

static int has_icons(const Menu *m)
{
    for (int i = 0; i < m->n; i++) if (m->icons[i] != IC_NONE) return 1;
    return 0;
}

static PickList list_of(const Menu *m, float max_h)
{
    PickList p;
    memset(&p, 0, sizeof p);
    p.title = m->title;
    p.labels = m->labels;
    p.icons = has_icons(m) ? m->icons : NULL;
    p.disabled = m->disabled;
    p.n = m->n;
    p.selected = m->selected;
    p.focus = m->focus < m->n ? m->focus : m->n > 0 ? m->n - 1 : 0;   /* selected beyond the list: the last entry */
    p.video = m->glass;
    p.edge = 1;
    p.scope = m;
    p.max_h = max_h;
    p.w = m->w_dp > 0 ? dp(m->w_dp) : picklist_w(&p, dp(240), dp(420));
    return p;
}

float menu_width(const Menu *m) { return list_of(m, 0).w; }

float menu_height(const Menu *m, float max_h)
{
    PickList p = list_of(m, max_h);
    return picklist_h(&p);
}

float menu_draw(Menu *m, float x, float y, float max_h)
{
    PickList p = list_of(m, max_h);
    m->focus = p.focus;
    if (!m->scroll.at) m->scroll.at = app_now() ? app_now() : 1;
    rise_begin(m->scroll.at);
    gfx_tag("menu");
    picklist_draw(&p, &m->scroll, x, y);
    gfx_tag(NULL);
    rise_end();
    return picklist_h(&p);
}

int menu_key(Menu *m, const KeyEv *k)
{
    if (k->code == K_BACK) return k->act == KA_DOWN ? MENU_BACK : MENU_NONE;
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act != KA_CLICK) return MENU_NONE;
        if (m->focus >= 0 && m->focus < m->n && !m->disabled[m->focus]) { m->selected = m->focus; return MENU_PICKED; }
        return MENU_NONE;
    }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return MENU_NONE;
    if (k->code != K_UP && k->code != K_DOWN) return MENU_NONE;
    if (m->focus >= m->n) m->focus = m->n > 0 ? m->n - 1 : 0;
    int nf = m->focus + (k->code == K_DOWN ? 1 : -1);
    if (nf < 0 || nf >= m->n) return MENU_NONE;
    m->focus = nf;
    return MENU_MOVED;
}
