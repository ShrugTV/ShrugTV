/* CONTRACT v1 - owner: P00b (kernel, real in wave 0). Destination: src/app/scr.h.
 * Screen stack, overlays, modals and the route table between packages.
 *  - A screen is a const ScreenDef + per-instance state (state_size bytes, zeroed, freed by the framework).
 *  - Screens never include another package's screen header: they open each other with nav_go(NavRoute, NavArg),
 *    resolved through REGISTER_ROUTE (screen prio 10; unregistered = "not ported yet").
 *  - Screen.gen is unique per instance and doubles as its job/image group: on leave, queued jobs of the group are
 *    dropped and late results ignored (Android CallGroup, uncovered U9).
 *  - tick() never draws; it returns 1 when the screen must be redrawn. draw() never changes state and never
 *    rasterises (text/shape/image caches only). */
#ifndef SHRUG_SCR_H
#define SHRUG_SCR_H

#include "types.h"
#include "keys.h"
#include "model.h"

enum {
    SCR_OPAQUE         = 1,   /* covers everything below: screens below are not drawn */
    SCR_OVERLAY        = 2,   /* drawn over the nearest opaque screen below */
    SCR_MODAL          = 4,   /* takes all keys (dialogs) */
    SCR_VIDEO          = 8,   /* punches the video plane (gfx_punch) before drawing */
    SCR_TICK_BELOW     = 16,  /* keep ticking while covered (player under a dialog) */
    SCR_SCRIM          = 32,  /* framework draws the theme scrim below this overlay */
    SCR_PASS_UNHANDLED = 64,  /* overlay: keys it does not consume go to the screen below */
    SCR_OK_ON_DOWN     = 128  /* v1 append: nothing here uses a long OK, so OK acts on the press:
                                 the screen gets KA_DOWN and right after it KA_CLICK; the CLICK of the release is
                                 dropped. A deliberate difference to Android, which acts on the release */
};

/* as `in` of an overlay TRANS_SLIDE_UP is the way dialogs and menus come in (rise.h); every other
 * one but TRANS_NONE is the page fade */
typedef enum { TRANS_NONE, TRANS_FADE, TRANS_FADE_SCALE, TRANS_SLIDE_LEFT, TRANS_SLIDE_UP } Transition;

typedef struct Screen Screen;

typedef struct ScreenDef {
    const char *name;                      /* "home", "settings", "player": testdrive, deep links, hub */
    size_t state_size;
    unsigned flags;
    Transition in, out;
    void (*enter)(Screen *s, const void *arg);   /* arg = what the route's open function passed (copy it) */
    void (*leave)(Screen *s);                    /* free own resources; the framework frees s->st */
    void (*pause)(Screen *s);                    /* an opaque screen covers it */
    void (*resume)(Screen *s);                   /* back on top (Android onRestart: home reloads here) */
    int  (*key)(Screen *s, const KeyEv *k);      /* 1 = consumed */
    void (*text)(Screen *s, const char *utf8);   /* OSK-less text (PC keyboard, phone text) */
    int  (*tick)(Screen *s, Uint32 now);         /* cheap; 1 = needs redraw */
    void (*draw)(Screen *s);
    void (*event)(Screen *s, int ev, int a, void *data);   /* bus events broadcast to every screen on the stack */
    void (*result)(Screen *s, int code, const void *data); /* a child closed with nav_pop_result(); data valid only
                                                               during the call */
} ScreenDef;

/* A Screen is allocated on its own and never moves while the instance is open, so a Screen * may be kept in job and
 * dialog user data; check nav_alive(gen) (or the job's dropped flag) before using it after an asynchronous step. */
struct Screen {
    const ScreenDef *def;
    void *st;                     /* state_size bytes */
    unsigned gen;                 /* unique instance id = job and image group */
    int depth;                    /* 0 = bottom */
    Uint32 entered_at;            /* app_now() at enter */
};

/* v1 append: called by a screen while it handles KA_DOWN of OK/Enter - the focused element has
 * no long press, so the CLICK comes now, not on the release (SCR_OK_ON_DOWN for one element) */
void    nav_ok_on_down(void);
Screen *nav_push(const ScreenDef *d, const void *arg);
void    nav_pop(void);                            /* closes the top */
void    nav_pop_result(int code, const void *data);   /* closes the top and calls result() of the one below */
void    nav_close(Screen *s);                     /* closes a screen below the top (channel page after "Watch") */
void    nav_replace(const ScreenDef *d, const void *arg);
void    nav_reset(const ScreenDef *root, const void *arg);   /* sign-out, language change */
Screen *nav_top(void);
Screen *nav_find(const ScreenDef *d);             /* topmost instance or NULL */
int     nav_alive(unsigned gen);                  /* the instance with that gen is still open (late callbacks) */
int     nav_depth(void);
unsigned nav_version(void);                       /* bumps on every stack change */
/* app.c only */
void    nav_key(const KeyEv *k);
void    nav_text(const char *utf8);
int     nav_tick(Uint32 now);                     /* 1 = something needs a redraw */
void    nav_draw(void);
int     nav_cover_only(void);                      /* the last frame drew only the covering splash: keep the state of home */
void    nav_broadcast(int ev, int a, void *data);

/* ---- routes between packages ---- */
typedef enum {
    NAV_SPLASH, NAV_LOGIN, NAV_HOME, NAV_SEARCH, NAV_CATEGORY, NAV_CHANNEL, NAV_CLIPS, NAV_STATS,
    NAV_SETTINGS, NAV_SETTINGS_PAGE, NAV_INFO_PAGE, NAV_PLAYER, NAV_CTXMENU, NAV_FOLLOW_QR, NAV_PAIR, NAV_DEVICES,
    NAV_SIGNOUT, NAV_DEBUG, NAV_GALLERY, NAV_NOT_PORTED,
    NAV_BROWSE,                   /* v1 append: top categories and top streams (category.c) */
    NAV__N
} NavRoute;

typedef struct NavArg {
    const Item *item;             /* the card that was opened (copied by the open function) */
    const ItemList *queue;        /* player: zapping row / clip queue (copied) */
    int index;                    /* position of item in queue */
    RowType row;                  /* where it came from */
    long start_ms;                /* VOD/clip start position, -1 = resume rule */
    const char *key;              /* settings page key, info page id, category tab, search query */
    int flags;                    /* NAVF_* */
} NavArg;

enum {
    NAVF_FROM_DEEPLINK = 1,       /* Back from such a player opens home (login_misc-22) */
    NAVF_CLOSE_CALLER  = 2,       /* the opener closes itself (channel page "Watch live") */
    NAVF_AUTOPLAY      = 4,
    NAVF_MULTIVIEW     = 8,       /* player: queue->v[0] is the stream, queue->v[1] the second one beside it */
    NAVF_ROW_FIXED     = 16       /* player: zap through the handed-over queue as it is, never fetch the row again
                                   * (a category or browse list in another order than Helix') */
};

void nav_go(NavRoute r, const NavArg *a);         /* main thread; a may be NULL; everything a points to is copied */
/* All nav_* functions are main-thread only (ASSERT_MAIN); other threads use app_post or hub_dispatch. */
const char *nav_route_name(NavRoute r);
NavRoute nav_route_by_name(const char *name);     /* NAV__N when unknown */

#endif
