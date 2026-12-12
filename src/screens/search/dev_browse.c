/*
 * PC-build only (dev_*.c): testdrive words of the browse pages (P23).
 *   browse_go category <game_id> "<name>" [box_art_url] [viewers]   opens the category page through NAV_CATEGORY
 *   browse_go channel <user_id> <login> "<name>" [avatar_url] ["description"]   through NAV_CHANNEL
 *   browse_go search                                                 through NAV_SEARCH
 *   browse_check                                                     pure helpers (URL encoding, clips window, names)
 */
#include "app.h"
#include "clock.h"
#include "model.h"
#include "reg.h"
#include "scr.h"
#include "testdrive.h"
#include "tw_browse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

REGISTER_TD("browse_go", td_browse_go);
int td_browse_go(const char *args)
{
    char *av[7], buf[1200];
    int n = td_args(args, av, 7, buf, sizeof buf);
    if (n < 1) { td_fail("browse_go: usage browse_go category|channel|search ..."); return 1; }
    Item it;
    memset(&it, 0, sizeof it);
    it.offset_s = -1;
    it.progress_pct = -1;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &it;
    a.start_ms = -1;
    if (!strcmp(av[0], "search")) { nav_go(NAV_SEARCH, &a); return 0; }
    if (!strcmp(av[0], "category") && n >= 3) {
        it.kind = IT_GAME;
        snprintf(it.id, sizeof it.id, "%s", av[1]);
        snprintf(it.game_id, sizeof it.game_id, "%s", av[1]);
        snprintf(it.name, sizeof it.name, "%s", av[2]);
        snprintf(it.game, sizeof it.game, "%s", av[2]);
        if (n > 3) snprintf(it.box_art, sizeof it.box_art, "%s", av[3]);
        if (n > 4) it.viewers = atoll(av[4]);
        a.row = ROW_TOP_CATEGORIES;
        nav_go(NAV_CATEGORY, &a);
        return 0;
    }
    if (!strcmp(av[0], "channel") && n >= 4) {
        it.kind = IT_CHANNEL;
        it.row = ROW_FOLLOWED_CHANNELS;
        snprintf(it.id, sizeof it.id, "%s", av[1]);
        snprintf(it.user_id, sizeof it.user_id, "%s", av[1]);
        snprintf(it.login, sizeof it.login, "%s", av[2]);
        snprintf(it.name, sizeof it.name, "%s", av[3]);
        if (n > 4) { snprintf(it.avatar, sizeof it.avatar, "%s", av[4]); snprintf(it.thumb, sizeof it.thumb, "%s", av[4]); }
        if (n > 5) snprintf(it.title, sizeof it.title, "%s", av[5]);
        a.row = it.row;
        nav_go(NAV_CHANNEL, &a);
        return 0;
    }
    td_fail("browse_go: unknown or incomplete \"%s\"", args ? args : "");
    return 1;
}

REGISTER_TD("browse_check", td_browse_check);
int td_browse_check(const char *args)
{
    (void)args;
    int bad = 0;
    char out[64], since[32];
    twb_url_encode("gta 5 \xC3\xA4&x=1*_.-~", out, sizeof out);
    if (strcmp(out, "gta+5+%C3%A4%26x%3D1*_.-%7E")) { td_fail("browse_check: url_encode \"%s\"", out); bad++; }
    twb_started_at(parse_rfc3339_ms("2026-12-01T12:00:41Z"), since);
    if (strcmp(since, "2026-11-24T12:00:00Z")) { td_fail("browse_check: started_at \"%s\"", since); bad++; }
    if (strcmp(twb_language_name("de"), "Deutsch") || strcmp(twb_language_name("xx"), "")) {
        td_fail("browse_check: language names");
        bad++;
    }
    return bad;
}
