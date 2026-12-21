/* CONTRACT v1 - owner: P00b. Destination: src/app/events.h.
 * Event ids of the app bus (app_emit / app_listen). Append-only: new ids go before EV_USER. */
#ifndef SHRUG_EVENTS_H
#define SHRUG_EVENTS_H

enum {
    EV_NONE = 0,
    EV_PREFS,          /* data = (char *) key; key "*" once after an import/batch with many keys */
    EV_THEME,          /* theme resolved anew (skin, override, custom skin); caches keyed on theme_gen() */
    EV_LANG,           /* UI language changed (followed by app_restart_ui) */
    EV_IMAGE,          /* a picture arrived (a = img group): redraw if visible */
    EV_STORE,          /* a = StoreKind (store.h) */
    EV_ACCOUNT,        /* signed in / out / profile refreshed */
    EV_MEDIA,          /* a = new media state (media.h) */
    EV_CHAT,           /* new chat lines (a = channel generation) */
    EV_HUB_CMD,        /* data = HubCmd* (companion, MQTT): dispatched to REGISTER_HUB sinks by hub.c */
    EV_REMOTE_KEY,     /* a = KeyCode from the phone (already injected into the key layer; informational) */
    EV_REMOTE_TEXT,    /* data = UTF-8 text from the phone (already delivered to the top screen's text();
                          informational: a listener that inserted it too would type it twice) */
    EV_FOLLOW,         /* data = (char *) user id; follow state changed */
    EV_NOTIFY,         /* data = Item* (a followed channel went live) */
    EV_COMPANION,      /* a = 1 phone paired (data = char * label for companion_phone_connected, freed by the
                          bus), 0 offer expired, 2 device list changed */
    EV_PLAYER,         /* a = PlayerEvent (player.h): opened, closed, item changed, position checkpoint */
    EV_FOREGROUND,     /* a = 1 in front, 0 hidden */
    /* v1 appends after wave 2 (integrator, follow-up list in cr_P16.md / cr_P19.md) */
    EV_LAUNCH,         /* data = (char *) webOS launch parameters JSON of a relaunch of the running app (cr_P16.md
                          2; emitted once P37 has measured how webOS hands them over) */
    EV_HOME_READY,     /* the home screen has rows or finished loading (start splash, SplashRules ready; cr_P19.md
                          1); also when the load failed or found the user signed out */
    EV_UI_RESIZE,      /* SCREEN_W/SCREEN_H changed (Windows app only: window size, "Interface size", the title bar's
                          strip coming or going); pages with a kept layout lay out anew */
    EV_NET,            /* the network status changed (netstat.h): a = 1 back online after an
                          outage, 0 offline */
    EV_USER = 1000
};

/* Package-private events need no change of this header: package Pnn uses EV_PKG(nn, k) with k 0..99 (e.g. P24's clip
 * feed refresh = EV_PKG(24, 0)), declared in its own .c/.h. Shared events still go above EV_USER by contract request. */
#define EV_PKG(pkg_no, k) (EV_USER + 100 * (pkg_no) + (k))

#endif
