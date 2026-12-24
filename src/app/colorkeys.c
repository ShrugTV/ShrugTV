/* The colour keys of the remote on the pages (the author's choice of 2026-12-15), the same on every
 * page: yellow opens the search, on the settings theirs,
 * blue the settings, red toggles the favourite of the focused card. The player keeps its
 * own (yellow sound only, blue chat; pl_mini.c: green mini player); the mini player takes red and green first. Over the
 * tour and the "What's new" card (src/screens/tour) they do nothing: the page below is not the one in front.
 * The key back to the channel before (0, on the keyboard Tab; pl_last.c) opens it from a page. */

#include "player.h"
#include "app.h"
#include "cards.h"
#include "keyhints.h"
#include "keys.h"
#include "model.h"
#include "scr.h"
#include "store.h"
#include "strings_ids.h"
#include "toast.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

static int top_is(const char *name)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, name);
}

int colorkey(const KeyEv *k)
{
    keyhints_key(k);                      /* sees every key the mini player leaves: fast scrolls, long OK (#606) */
    Screen *t = nav_top();
    if (last_channel_key(k) && nav_depth() > 0 && t->def && !(t->def->flags & SCR_MODAL) && !keys_text_focus() &&
        !top_is("player") && !top_is("login") && !top_is("splash")) {
        if (k->act == KA_DOWN) last_channel_open();
        return 1;
    }
    if (k->code != K_RED && k->code != K_YELLOW && k->code != K_BLUE) return 0;
    if (top_is("player") || nav_depth() == 0) return 0;   /* pages opened over the player take them too */
    if (top_is("login") || top_is("splash")) return 0;
    if (top_is("tour") || top_is("whatsnew")) return 1;   /* the tour and the news card over home: no page action */
    if (k->act != KA_DOWN) return 1;
    switch (k->code) {
    case K_YELLOW:
        if (top_is("settings")) { NavArg a = { .key = "search" }; nav_go(NAV_SETTINGS_PAGE, &a); }
        else if (!top_is("search") && !top_is("settings_search")) nav_go(NAV_SEARCH, NULL);
        return 1;
    case K_BLUE:
        if (!top_is("settings") && !top_is("settings_search")) nav_go(NAV_SETTINGS, NULL);
        return 1;
    case K_RED: {
        Item it;
        if (!card_focused_item(&it) || !it.user_id[0] || it.kind == IT_GAME || it.kind == IT_CLIP) return 1;
        int on = !fav_has(it.user_id);
        fav_set(it.user_id, on);          /* emits EV_STORE ST_FAVORITES: the rows follow */
        fprintf(stderr, "colorkey: favourite %s %s\n", it.login, on ? "on" : "off");
        toast_clear();                    /* a quick second press shows its own answer, not the first one's */
        toast_hint(tr(on ? S_colorkey_favorite_added : S_colorkey_favorite_removed), 2000);
        app_dirty();
        return 1;
    }
    default:
        return 1;
    }
}
