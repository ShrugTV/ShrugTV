/* CONTRACT v1 - owner: P00b, implemented by P09. Destination: src/data/filter.h.
 * Content filters of the context menu (home.md 3.6, home-23): hidden channels, hidden categories, reruns;
 * case-insensitive, applied to every stream/category list (home, browse, switcher, notifications, start resume).
 * channel = Item.name (display name), category = Item.game (a category item: game, else name); filter_hides_channel
 * and filter_hides_category answer list membership (the context menu switch) whether or not 'Use filters' is on;
 * filter_hides_item and filter_apply hide nothing while pref_filtering_use_filtering is off. */
#ifndef SHRUG_FILTER_H
#define SHRUG_FILTER_H

#include "model.h"

int  filter_hides_item(const Item *it);                   /* stream: channel, category, rerun; category: category */
int  filter_hides_channel(const char *display_name);
int  filter_hides_category(const char *name);
int  filter_apply(ItemList *l);                           /* removes hidden items, returns the count removed */
void filter_add_channel(const char *display_name);        /* context menu "Hide channel" */
void filter_add_category(const char *name);
void filter_remove_channel(const char *display_name);
void filter_remove_category(const char *name);
unsigned filter_version(void);
/* v1 append: EV_PREFS's key concerns the filter ("*" = many keys at once): a page with cards on
 * it applies the filter again, so a card hidden in its menu leaves at once */
int  filter_pref(const char *key);

#endif
