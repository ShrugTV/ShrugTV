/*
 * Internal state of the VOD and clip player mode (P27). Package-local: only src/screens/playervod/ includes it.
 * The mode plugs into P26's player core through player.h: a PlayerMode for recordings and clips (start, keys, status,
 * overlays) and two PlayerExt for the control bar (the buttons at Android's places 4 and 19, the timeline row).
 */
#ifndef SHRUG_PV_INT_H
#define SHRUG_PV_INT_H

#include "anim.h"
#include "menu.h"
#include "model.h"
#include "player.h"
#include "types.h"
#include "vodnav.h"

typedef enum { PVS_BUFFERING, PVS_PLAYING, PVS_PAUSED, PVS_ENDED, PVS_ERROR } PvStatus;
typedef enum { PVO_NONE, PVO_SPEED, PVO_CHAPTERS } PvOverlay;

#define PV_HUD_SEEK_MS 1200
#define PV_HUD_NOTE_MS 2000
#define PV_COUNTDOWN_S 15
#define PV_NEXT_CLIP_MS 1200
#define PV_SEEK_DEBOUNCE_MS 250
#define PV_END_RESTART_MS 10000   /* a saved position this close to the end starts the recording from the beginning */

typedef struct {
    int open;                     /* the mode plays (player open, current item a recording or clip) */
    Item cur;
    int clip;                     /* cur is a clip */
    long long vod_id;             /* recording id, 0 for a clip */
    unsigned seq;                 /* per item: late job answers are dropped */
    PvStatus status;
    int media_st;
    int started;                  /* the item showed its first picture */
    int covered;                  /* an opaque page lies over the player */
    Uint32 last_tick, played_ms;
    long last_pos;                /* last known position (retry, save after the pipeline stopped) */
    /* settings read once per player (PlayerViewModel.kt:90-112) */
    int set_next, set_title, set_autoplay, set_skip_seen;
    /* seeking (4.5) */
    SeekStepper stepper;
    long seek_target;
    Uint32 seek_at;
    /* a remuxed recording's seek series is sent once: PV_SEEK_DEBOUNCE_MS after its last step or
     * when the key is released */
    int seek_pending, seek_held;  /* held: a key repeat belongs to the series (its release sends it) */
    Uint32 seek_due;
    int seeks_sent;               /* media_seek calls of this player (testdrive) */
    Uint32 last_send_at;          /* app_now() of the last seek sent through the bridge (its log line) */
    /* the saved position may be the end: decided once the pipeline knows the length */
    int resume_check;
    long resume_pos;
    char hud[160];
    Uint32 hud_until;
    Tween hud_fade;
    /* timeline (3.1.1), refreshed every 500 ms while the bar is open */
    long tl_pos, tl_dur;
    Uint32 tl_at;
    int row_focused;              /* the core's bar row focus, as last drawn (bar_row_draw) */
    /* speed (9) */
    float rate;
    Menu speed;
    float speed_h;
    int ok_seen;
    PvOverlay ov, ov_drawn;       /* ov_drawn: still fading out */
    Tween ov_fade;
    /* chapters (6) */
    VodChapter ch[VOD_CHAPTERS_MAX];
    int nch, ch_focus;
    float ch_scroll;
    long ch_open_pos;
    /* the chapters overlay for another extension (pv_ext.h): its list and pick while the mode does not play */
    const VodChapter *xch;
    int xn;
    void (*xpick)(int idx);
    /* end of a recording (7) */
    int sugg_state;               /* 0 none, 1 looking up, 2 shown, 3 cancelled */
    Item sugg;
    Uint32 sugg_at;
    /* clips (8) */
    Uint32 end_at;                /* the next clip after an error (1200 ms end job) */
    int src_ready, chan_live;
    ClipSourceInfo src;
    Tween title_fade;
    Uint32 last_back;
    int internal;                 /* a switch made by this mode: the clip queue stays */
} Pv;

extern Pv pv;

/* playervod.c */
void pv_seek_step(int dir);
void pv_seek_flush(void);        /* a debounced seek series goes out now (key released) */
#ifdef SHRUG_DESKTOP
extern int pv_dbg_bridged;      /* testdrive vod_debounce: treat the recording as remuxed (the PC has no bridge) */
#endif
void pv_seek_relative(long delta_ms);
void pv_jump_chapter(int dir);
void pv_toggle_pause(void);
void pv_save_progress(void);
void pv_hud(const char *text, int ms);
void pv_speed_open(void);
void pv_chapters_open(void);
void pv_overlay_close(int back_to_bar);
void pv_speed_select(int i);
void pv_play_suggestion(void);
void pv_retry(void);
void pv_clip_step(int step);
void pv_clip_live(void);
void pv_clip_source(void);
int  pv_card_shown(void);
long pv_position(void);
extern const float PV_SPEEDS[6];
extern const char *const PV_SPEED_LABELS[6];

/* pv_draw.c */
void  pv_draw_overlays(void);
float pv_timeline_height(void);
void  pv_timeline_draw(Rectf area, int focused);
float pv_chapters_strip_x(int i);
const VodChapter *pv_chapter_list(int *n);   /* the overlay's list: the other extension's, else the mode's */

/* tw_vod.c (worker threads) */
int twv_chapters(const char *video_id, VodChapter *out, int max);
int twv_clip_source(const char *slug, ClipSourceInfo *out);
int twv_video(const char *video_id, Item *out);   /* Helix videos?id=: 0 = filled (a recording opened by a link) */
int twv_user_live(const char *login);
int twv_next_candidates(const char *video_id, char user_id[24], long long *pub_ms, ItemList *out);
int twv_avatar(const char *user_id, char *avatar, size_t n);

#endif
