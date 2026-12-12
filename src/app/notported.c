/*
 * The "not ported yet" screen: nav_go() opens it for a route that no package registered yet (scr.c), so a
 * half-ported app never dead-ends silently. Back or OK closes it.
 */
#include "scr.h"
#include "gfx.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

typedef struct { int route; } NotPorted;

static void np_enter(Screen *s, const void *arg)
{
    NotPorted *st = s->st;
    st->route = arg ? *(const int *)arg : NAV_NOT_PORTED;
}

static int np_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if ((k->code == K_BACK && k->act == KA_DOWN) || (k->code == K_OK && k->act == KA_CLICK)) {
        nav_pop();
        return 1;
    }
    return 1;   /* nothing below may react while this is open */
}

static void np_draw(Screen *s)
{
    NotPorted *st = s->st;
    char msg[200];
    TRF(msg, sizeof msg, S_webos_not_ported_yet, TA_S(nav_route_name((NavRoute)st->route)));
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    TextStyle ts = text_style(16, FW_SEMIBOLD);
    TextBox box = { SCREEN_W - 2 * dp(48), 3, TXT_CENTER };
    TextMetrics m = text_measure(msg, &ts, &box);
    text_draw(msg, &ts, &box, dp(48), (SCREEN_H - m.h) / 2, T.c.textMuted);
}

const ScreenDef notported_def = {
    "notported", sizeof(NotPorted), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    np_enter, NULL, NULL, NULL, np_key, NULL, NULL, np_draw, NULL, NULL
};
REGISTER_SCREEN(notported_def);
