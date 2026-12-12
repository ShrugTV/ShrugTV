/*
 * PC-build only (dev_*.c): the host screen of tests/drive/P19/login.td, which records the result the sign-in page closed with.
 */
#include "gfx.h"
#include "keys.h"
#include "reg.h"
#include "scr.h"
#include "testdrive.h"
#include "theme.h"

#include <stdlib.h>

/* login_result: the code the page closed with, as seen by a host screen pushed with "open login_host" */
static int host_result = -99;
static void host_draw(Screen *s)
{
    (void)s;
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), T.c.surface);
}
static int host_key(Screen *s, const KeyEv *k) { (void)s; (void)k; return 1; }
static void host_result_fn(Screen *s, int code, const void *data) { (void)s; (void)data; host_result = code; }
const ScreenDef login_host_def = {
    "login_host", sizeof(int), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    NULL, NULL, NULL, NULL, host_key, NULL, NULL, host_draw, NULL, host_result_fn
};
REGISTER_SCREEN(login_host_def);

REGISTER_TD("login_result", td_login_result);
int td_login_result(const char *args)
{
    int want = args ? atoi(args) : 0;
    if (host_result != want) { td_fail("login_result: %d, expected %d", host_result, want); return 1; }
    return 0;
}
