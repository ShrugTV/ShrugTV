/* The left icon rail (siderail.h): home's NavBar, drawn by every page that keeps it. */
#include "siderail.h"

#include "app.h"
#include "category.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "reg.h"
#include "strings_ids.h"
#include "tr.h"
#include "theme.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stddef.h>

static const int RAIL_ICON[RAIL_N] = { IC_home_search, IC_home_start, IC_home_grid, IC_home_clips, IC_home_stats,
                                       IC_home_settings, IC_home_profile };
/* the tooltips in mouse mode */
static const int RAIL_TIP[RAIL_N] = { S_home_nav_search, S_home_nav_home, S_browse_title, S_home_nav_clips, S_home_nav_stats,
                                      S_home_nav_settings, S_home_nav_profile };

float rail_cx(void) { return dp(16) + dp(16); }
float rail_cy(int i) { return SCREEN_H / 2.0f - (RAIL_N * dp(32) + (RAIL_N - 1) * dp(10)) / 2 + dp(16) + i * dp(42); }

#ifdef SHRUG_DESKTOP
static int dbg_focused = -1, dbg_mark = -1;   /* testdrive "rail_is": what the last frame drew */
#endif

void rail_draw(const void *scope, int focused_i, int pressed, int mark)
{
#ifdef SHRUG_DESKTOP
    dbg_focused = focused_i;
    dbg_mark = mark;
#endif
    float cx = rail_cx();
    int rail_on = focused_i >= 0;
    for (int i = 0; i < RAIL_N; i++) {
        float cy = rail_cy(i);
        int focused = focused_i == i, active = i == mark;
        FocusId id = fid(scope, 100, i);
        FocusLook f = focus_fx(id, FX_NAV, focused, focused && pressed && keys_ok_down());
        Rectf box = rectf(cx - dp(16), cy - dp(16), dp(32), dp(32));
        focus_hit_rect(id, box, focused);              /* pointer hits (#476) */
        focus_hit_tip(id, tr(RAIL_TIP[i]));
        focused = focus_lit(id, focused);
        /* buttons B: the focused item a white disc with a soft shadow; the page's own item
         * accentLight with a short bar at the left edge instead of an accent disc (that read as a second focus) */
        if (active && !focused) gfx_rrect(rectf(cx - dp(23), cy - dp(8), dp(3), dp(16)), dp(1.5f), T.c.accentLight);
        gfx_push_scale(cx, cy, f.scale);
        if (focused) {
            focus_glow(box, dp(16), &f);
            gfx_circle(cx, cy, dp(16), T.c.ink);
        }
        Argb tint = focused ? T.c.background : active ? T.c.accentLight : T.c.textMuted;
        icon_draw(RAIL_ICON[i], cx - dp(8), cy - dp(8), dp(16), tint);
        /* the colour key that opens it: yellow search, blue settings; only while the rail has
         * the focus, at rest the dots read as "unread" marks (H6) */
        Argb key = !rail_on ? 0 : i == RAIL_SEARCH ? 0xFFF5C518u : i == RAIL_SETTINGS ? 0xFF3D8BFFu : 0;
        if (key) {
            gfx_circle(cx + dp(11), cy - dp(11), 9, T.c.background);
            gfx_circle(cx + dp(11), cy - dp(11), 6, key);
        }
        gfx_pop_scale();
    }
}

void rail_focus(SideRail *r, int mark)
{
    r->on = 1;
    r->sel = mark >= 0 && mark < RAIL_N ? mark : RAIL_HOME;
    r->pressed = 0;
    category_prefetch_browse(r->sel == RAIL_BROWSE && mark != RAIL_BROWSE);
    app_dirty();
}

/* "Browse" focused on another page's rail: its first tab loads on a dwell */
static void rail_dwell(const SideRail *r, int mark) { category_prefetch_browse(r->sel == RAIL_BROWSE && mark != RAIL_BROWSE); }

int rail_key(SideRail *r, const KeyEv *k, int mark)
{
    if (k->act == KA_DOWN || k->act == KA_REPEAT) {
        switch (k->code) {
        case K_UP: if (r->sel > 0) { r->sel--; app_dirty(); } rail_dwell(r, mark); return RAIL_KEY_NONE;
        case K_DOWN: if (r->sel < RAIL_N - 1) { r->sel++; app_dirty(); } rail_dwell(r, mark); return RAIL_KEY_NONE;
        case K_LEFT: {
            int home = mark >= 0 && mark < RAIL_N ? mark : RAIL_HOME;
            if (r->sel != home) { r->sel = home; app_dirty(); }
            rail_dwell(r, mark);
            return RAIL_KEY_NONE;
        }
        case K_RIGHT: r->pressed = 0; category_prefetch_browse(0); return RAIL_KEY_RIGHT;
        default: break;
        }
    }
    if (k->code == K_OK || k->code == K_ENTER) {
        /* the rail has no long press: it acts on the press (nav_ok_on_down) */
        if (k->act == KA_DOWN) { r->pressed = 1; app_dirty(); nav_ok_on_down(); }
        else if (k->act == KA_UP || k->act == KA_LONG) { if (r->pressed) app_dirty(); r->pressed = 0; }
        else if (k->act == KA_CLICK) { r->pressed = 0; return RAIL_KEY_CLICK; }
    }
    return RAIL_KEY_NONE;
}

int rail_go(int i, NavRoute self, int signed_in)
{
    static const NavRoute R[RAIL_N] = { NAV_SEARCH, NAV_HOME, NAV_BROWSE, NAV_CLIPS, NAV_STATS, NAV_SETTINGS,
                                        NAV_SIGNOUT };
    if (i < 0 || i >= RAIL_N || R[i] == self) return 0;
    if (i == RAIL_PROFILE) {              /* sign-out confirmation, or the sign-in page */
        nav_go(signed_in ? NAV_SIGNOUT : NAV_LOGIN, NULL);
        return 1;
    }
    if (i == RAIL_SETTINGS || self == NAV_HOME) {
        nav_go(R[i], NULL);
        return 1;
    }
    /* a tab: back down to home first (the page that called closes here), then the new page above it */
    const ScreenDef *hd = reg_screen_by_name("home");
    Screen *home = hd ? nav_find(hd) : NULL;
    if (home)
        while (nav_top() && nav_top() != home) nav_pop();
    if (i != RAIL_HOME || !home) nav_go(R[i], NULL);
    return 1;
}

#ifdef SHRUG_DESKTOP
#include <stdio.h>
#include <string.h>
/* testdrive: rail_is <focused> [<mark>] - the last drawn rail: the focused item (0..6, or "none") and the marked one */
REGISTER_TD("rail_is", td_rail_is);
int td_rail_is(const char *args)
{
    char *av[2], buf[64], got[16], gm[16];
    int n = td_args(args, av, 2, buf, sizeof buf);
    if (n < 1) { td_fail("rail_is: usage rail_is <focused|none> [<mark|none>]"); return 1; }
    snprintf(got, sizeof got, dbg_focused < 0 ? "none" : "%d", dbg_focused);
    snprintf(gm, sizeof gm, dbg_mark < 0 ? "none" : "%d", dbg_mark);
    if (strcmp(got, av[0]) || (n > 1 && strcmp(gm, av[1]))) {
        td_fail("rail_is: focused %s mark %s, expected %s", got, gm, args);
        return 1;
    }
    return 0;
}
#endif
