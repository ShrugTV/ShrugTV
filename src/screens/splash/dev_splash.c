/*
 * PC-build only (dev_*.c): the host screen of tests/drive/P19/splash.td, which counts the keys that pass through the splash (home-v3).
 */
#include "gfx.h"
#include "keys.h"
#include "reg.h"
#include "scr.h"
#include "testdrive.h"
#include "theme.h"

#include <stdlib.h>

/* A plain host screen under the splash that counts the keys it gets (home-v3: keys pass through the splash). */
typedef struct { int keys; } Host;
static int host_keys;
static int host_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if (k->code == K_BACK && k->act == KA_DOWN) { nav_pop(); return 1; }
    if (k->act == KA_DOWN) host_keys++;
    return 1;
}
static void host_draw(Screen *s)
{
    (void)s;
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), T.c.surface);
}
const ScreenDef splash_host_def = {
    "splash_host", sizeof(Host), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    NULL, NULL, NULL, NULL, host_key, NULL, NULL, host_draw, NULL, NULL
};
REGISTER_SCREEN(splash_host_def);

/* splash_keys <n>: the host got n key-downs */
REGISTER_TD("splash_keys", td_splash_keys);
int td_splash_keys(const char *args)
{
    int want = args ? atoi(args) : 0;
    if (host_keys != want) { td_fail("splash_keys: %d, expected %d", host_keys, want); return 1; }
    return 0;
}
