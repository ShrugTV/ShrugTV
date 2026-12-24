/* CONTRACT v1 - owner: P00b, implemented by P26 (live player). Destination: src/contracts/player.h.
 * What other packages may know about the player, without including its internals:
 *  - VOD and clip playback plug in as a PlayerMode (P27) registered from a REGISTER_INIT function;
 *  - the chat view (P28) and the live card (P31) ask for the video rect and their area;
 *  - stats tracking (P25) listens to EV_PLAYER; hub snapshots come from the mode's fill_hub;
 *  - features that live inside the player but belong to later packages (live rewind / instant replay / highlights P34,
 *    seamless playback P32, multiview P35) plug in as a PlayerExt, so P26 never edits for them and they never edit P26.
 * Main thread only. */
#ifndef SHRUG_PLAYER_H
#define SHRUG_PLAYER_H

#include "types.h"
#include "model.h"
#include "keys.h"
#include "icons.h"

struct HubState;

typedef struct PlayerMode {
    const char *name;                             /* "live", "vod", "clip" */
    int  (*accepts)(const Item *it);              /* 1 = this mode plays it */
    void (*open)(const Item *it, const ItemList *queue, int index, long start_ms);
    int  (*key)(const KeyEv *k);                  /* 1 = consumed (before the player's common keys) */
    int  (*tick)(Uint32 now);                     /* 1 = needs redraw */
    void (*draw)(void);                           /* the mode's overlays (bar, HUD, cards) */
    void (*close)(void);
    void (*fill_hub)(struct HubState *s);
} PlayerMode;

void player_register_mode(const PlayerMode *m);   /* from REGISTER_INIT */

/* Switches what plays inside the open player screen (no new screen): live -> recording at a position (live rewind),
 * recording -> live, next recording, highlight clip queue. Picks the mode by accepts(), closes the old mode, emits
 * PEV_ITEM_CHANGED, reopens the chat panel for the new item. Opens the player through nav_go when none is open. */
void   player_switch(const Item *it, const ItemList *queue, int index, long start_ms);
/* A mode tells the core that its current item changed by itself (clip queue autoplay, zapping): updates
 * player_current(), chat panel, hub snapshot, EV_PLAYER PEV_ITEM_CHANGED. */
void   player_item_changed(const Item *it);
void   player_close(void);                        /* leaves the player like Back (deep-link rule included) */

/* ---- extensions ---- */
typedef struct {
    IconId icon;
    int    label;                                 /* StrId */
    int    active, disabled;
    void (*run)(void);                            /* OK on the button */
} PlayerBarButton;

typedef struct PlayerExt {
    const char *name;                             /* "rewind", "replay", "highlights", "seamless", "multiview" */
    int  order;                                   /* ascending: key/draw order among extensions */
    int  (*key)(const KeyEv *k);                  /* before the mode; 1 = consumed (e.g. timeline row focused) */
    int  (*tick)(Uint32 now);                     /* 1 = needs redraw */
    void (*draw)(void);                           /* after the mode's overlays (signs, strips) */
    void (*event)(int pev, const Item *it);       /* PlayerEvent of the current item */
    /* Extra round buttons of the control bar, inserted at Android's positions by `slot` (player_live.md 3.5). */
    int  (*bar_buttons)(PlayerBarButton *out, int max, int *slot);
    /* An extra bar row above the buttons (live rewind timeline): height in px when present, 0 = none. */
    float (*bar_row_height)(void);
    void (*bar_row_draw)(Rectf area, int focused);
    /* v1 append: a live stream is paused only where it can go on from the paused point (live
     * rewind with a found recording, P34). The first extension with pause_offered decides; with none a live stream
     * is not paused at all (a short hint instead). Recordings and clips pause as before. */
    int  (*pause_offered)(void);                  /* 1 = the live stream shown may be paused */
    void (*paused)(void);                         /* the core paused the live stream: note the point */
    int  (*resume)(void);                         /* 1 = went on by itself (inside the window or into the recording) */
} PlayerExt;
void player_register_ext(const PlayerExt *e);     /* from REGISTER_INIT; NULL members = not used */
int  player_bar_open(void);                       /* control bar shown (extensions draw their row only then) */
void player_bar_show(int on);                     /* open/close the control bar (instant replay closes it) */

typedef enum {
    PEV_OPENED = 1, PEV_CLOSED, PEV_ITEM_CHANGED, PEV_PLAYING, PEV_PAUSED, PEV_CHECKPOINT /* every 60 s of playing */
} PlayerEvent;                                    /* a of EV_PLAYER; data = const Item* (valid during the call) */

int    player_is_open(void);
int    player_current(Item *out);                 /* 1 = something plays */
Rectf  player_video_rect(void);                   /* full screen, or shrunk for the side-by-side chat (170 ms glide) */
void   player_set_chat_area(Rectf panel, int side_by_side);   /* chat view tells where it is (0x0 = none) */
Rectf  player_card_area(void);                    /* where the live/raid cards go (next to the chat, player_live.md 5) */
int    player_multiview(void);                   /* two streams side by side (pl_multi.c) */
int    player_overlay_open(void);                 /* a player overlay (bar, switcher, menu) is shown */

/* v1 append: the mini player, the live stream in a window over the pages (pl_mini.c) */
int    mini_on(void);
int    mini_key(const KeyEv *k);                  /* keys.c, before nav_key; 1 = consumed */
void   mini_draw(void);                           /* app.c, after nav_draw */
/* v1 append: the colour keys on the pages (colorkeys.c); the player keeps its own */
int    colorkey(const KeyEv *k);                  /* keys.c, after mini_key; 1 = consumed */
/* v1 append: the pointer over the mini player: a click opens the player, the page under it gets
 * neither hover nor click nor wheel. keys.c, before the page's pointer; 1 = consumed */
int    mini_pointer(const SDL_Event *e);
/* v1 append: back to the live channel watched before (pl_last.c), in the player and on the pages */
int    last_channel_key(const KeyEv *k);          /* 1 = its key: 0 on a remote, Tab on the keyboard */
int    last_channel(void);                        /* 1 = there is one to go to */
void   last_channel_open(void);                   /* goes there; without one a short hint */
/* v1 append: what the mini player plays with no player open, 0 = nothing (Windows' media controls,
 * winmedia.c) */
int    mini_current(Item *out);

#endif
