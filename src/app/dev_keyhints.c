/*
 * PC-only testdrive words of the key legend (keyhints.c):
 *   keyhints_is <shown | hidden>      the target of the last drawn frame (the fade may still run)
 *   keyhints_opens_is <n>             the counter of context menus opened by a long OK on a page
 *   keyhints_set <n>                  sets the counter for the run (not saved), e.g. 5 = legend gone for good
 */
#ifdef SHRUG_DESKTOP
#include "keyhints.h"

#include "reg.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int field(const char *dbg, const char *key)
{
    const char *p = strstr(dbg, key);
    return p ? atoi(p + strlen(key) + 1) : -1;
}

REGISTER_TD("keyhints_is", td_keyhints_is);
int td_keyhints_is(const char *args)
{
    char d[96];
    keyhints_dbg(d, sizeof d);
    int want = !strncmp(args, "shown", 5) ? 1 : !strncmp(args, "hidden", 6) ? 0 : -1;
    if (want < 0) { td_fail("keyhints_is <shown | hidden>"); return 0; }
    if (field(d, "shown") == want) { td_log("keyhints: %s", d); return 0; }
    td_fail("keyhints: %s, expected %s", d, args);
    return 0;
}

REGISTER_TD("keyhints_opens_is", td_keyhints_opens_is);
int td_keyhints_opens_is(const char *args)
{
    char d[96];
    keyhints_dbg(d, sizeof d);
    if (field(d, "opens") == atoi(args)) { td_log("keyhints: %s", d); return 0; }
    td_fail("keyhints: %s, expected opens %s", d, args);
    return 0;
}

REGISTER_TD("keyhints_set", td_keyhints_set);
int td_keyhints_set(const char *args)
{
    keyhints_dbg_reset(atoi(args));
    return 0;
}
#endif
