/*
 * Foreground and background (P31; login_misc.md 6.1, 9.2, 16.5, login_misc-29; Android MainApp.kt
 * ProcessLifecycleOwner observers: LiveNotificationTicker.onStart/onStop, Companion.onStart/onStop).
 *
 * EV_FOREGROUND (app.c: SDL window shown/hidden and SDL_APP_* events; how webOS reports suspend and relaunch is a TV
 * check, P37):
 *   - in front: the live ticker runs (notify_start: first poll at once, at the process start after EV_HOME_READY;
 *     it keeps its known set across the background);
 *     the companion server's 120 s linger is cancelled and the server starts again if "Phone companion" is on and it
 *     had stopped;
 *   - hidden: the ticker stops; the companion server keeps running for 120 s (a phone can still switch channels or
 *     wake the picture) and is stopped then (Companion.LINGER_MS), which ends its sessions (pairing.c).
 * The player pauses and resumes itself (P26 listens to EV_FOREGROUND), statistics write their session (P25), the
 * player restore record is written by startres.c. MQTT's own linger comes with P33 (wave 4).
 */
#include "livecard.h"

#include "app.h"
#include "events.h"
#include "httpd.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"

#include <stdlib.h>

#define COMPANION_PORT 8765           /* Companion.PORT */

static struct {
    AppTimer linger;
    int fg;
} lf = { 0, 1 };

static void linger_over(void *ud)
{
    (void)ud;
    lf.linger = 0;
    if (lf.fg) return;
    if (httpd_running()) {
        LOGI("Companion", "background for 120 s: stopping the server");
        httpd_stop();
    }
}

void lifecycle_foreground(int on)
{
    lf.fg = on ? 1 : 0;
    if (lf.linger) app_timer_cancel(lf.linger);
    lf.linger = 0;
    if (on) {
        notify_start();
        if (pref_bool(PREF_pref_companion_enabled) && !httpd_running()) httpd_start(COMPANION_PORT);
    } else {
        notify_stop();
        lf.linger = app_timer(COMPANION_LINGER_MS, linger_over, NULL);
    }
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if ((a ? 1 : 0) != lf.fg) lifecycle_foreground(a);
}

/* After the companion's init (INIT_SERVICES + 50): the ticker starts with the process when it is in front. */
REGISTER_INIT(lifecycle_init, INIT_SERVICES + 62);
int lifecycle_init(void)
{
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    lf.fg = app_foreground() ? 1 : 0;
    if (lf.fg) notify_start();
    return 0;
}

#ifdef SHRUG_DESKTOP
int lifecycle__linger_armed(void) { return lf.linger != 0; }
#endif
