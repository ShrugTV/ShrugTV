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
#include "mutedparts.h"
#include "player.h"
#include "types.h"
#include "vodnav.h"

typedef enum { PVS_BUFFERING, PVS_PLAYING, PVS_PAUSED, PVS_ENDED, PVS_ERROR } PvStatus;
typedef enum { PVO_NONE, PVO_SPEED, PVO_CHAPTERS } PvOverlay;
/* the seek previews' storyboard of the current recording */
typedef enum { PVSB_IDLE, PVSB_LOADING, PVSB_READY, PVSB_NONE } PvSbState;

#define PV_HUD_SEEK_MS 1200
#define PV_HUD_NOTE_MS 2000
#define PV_COUNTDOWN_S 15
#define PV_NEXT_CLIP_MS 1200
#define PV_SEEK_DEBOUNCE_MS 250
#define PV_RESUME_NOTE_MS 3000    /* "Resumed at 1:23:45 · OK: from the beginning" */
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
    /* the resume note: shown once when the resumed recording first plays; OK on the picture
     * starts it from 0 while the note shows (any other HUD text ends the offer) */
    int resume_note;              /* 1 = to show at the first picture */
    Uint32 resume_offer;          /* app_now() until which OK means "from the beginning", 0 = no offer */
    int ok_swallow;               /* the OK press that took the offer: its release is not the bar's */
    long tl_end_min;              /* the end's wall-clock minute last drawn (a paused bar ticks with the clock) */
    int preview_on;               /* the HUD shows a seek step: the seek preview may show with it */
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
    int card_sel;                 /* the status card's focused pill: 0 = OK's action, 1 = Back's (pv_card_pills) */
    Item sugg;
    Uint32 sugg_at;
    /* clips (8) */
    Uint32 end_at;                /* the next clip after an error (1200 ms end job) */
    int src_ready, chan_live;
    ClipSourceInfo src;
    Tween title_fade;
    Uint32 last_back;
    int internal;                 /* a switch made by this mode: the clip queue stays */
    int perr_cap;                 /* the height cap OK on the error card lowered to (0 none) */
} Pv;

extern Pv pv;

/* playervod.c */
void pv_seek_step(int dir);
void pv_seek_flush(void);        /* a debounced seek series goes out now (key released) */
#ifdef SHRUG_DESKTOP
extern int pv_dbg_bridged;      /* testdrive vod_debounce: treat the recording as remuxed (the PC has no bridge) */
#endif
void pv_seek_relative(long delta_ms);
void pv_skip_to(long ms);        /* goes on there, without a HUD text */
void pv_jump_chapter(int dir);
void pv_toggle_pause(void);
void pv_save_progress(void);
/* the error card: the cause's sentence id (-1 none), the label of OK's pill (0 = OK leaves,
 *), and OK's action */
int  pv_cause_text(void);
int  pv_card_action_label(char *out, size_t n);
void pv_card_ok(void);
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
/* the status card's pills (0 = no card); keeps card_sel in range and puts it back on the first pill when another
 * card shows. Left/Right move between them, OK fires the focused one, so a pointer click steers there and presses OK
 * */
int  pv_card_pills(void);
void pv_card_fire(void);
long pv_position(void);
extern const float PV_SPEEDS[6];
extern const char *const PV_SPEED_LABELS[6];

/* pv_muted.c: the parts Twitch muted */
void pv_muted_reset(void);
int  pv_muted_tick(Uint32 now);  /* 1 = needs a redraw */
void pv_muted_draw(void);        /* the note, in the note stack */
int  pv_muted_ok(void);          /* OK on the plain picture: 1 = the note took it */
int  pv_muted_button(void);      /* 1 = the bar offers to skip */
void pv_muted_skip(void);
const PlRange *pv_muted_parts(int *n);   /* for the timeline */
#ifdef SHRUG_DESKTOP
int  pv_muted_dbg(void);         /* the note: 0 none, 1 without, 2 with "OK skips" */
#endif

/* pv_draw.c */
void  pv_draw_overlays(void);
void  pv_card_dim(void);         /* the status card dims the picture under the bar (vod_ext draw) */
#define PV_CH_EDGE dp(48)        /* the chapter strip's left edge: the bar's edge (pl_bar.c BAR_MARGIN) */
float pv_timeline_height(void);
void  pv_timeline_draw(Rectf area, int focused);
int   pv_left_text(long pos, long dur, char *out, size_t n);   /* "-42:10 · ends at 23:15", 0 = none (a clip) */
float pv_chapters_strip_x(int i);
const VodChapter *pv_chapter_list(int *n);   /* the overlay's list: the other extension's, else the mode's */

/* pv_preview.c: seek previews from the recording's storyboards */
void      pv_preview_want(long target_ms);   /* a seek step: loads the storyboard (first time), then the tile's sheet */
int       pv_preview_tick(void);             /* uploads one band of a decoded sheet; 1 = redraw */
void      pv_preview_reset(void);            /* frees everything (another item, player closed) */
int       pv_preview_size(float *w, float *h);   /* 0 = nothing to draw */
void      pv_preview_draw(float x, float y, long target_ms);
int       pv_preview_seekline(Rectf va);       /* bar closed: seek line + preview at the target; 1 = drawn */
PvSbState pv_preview_state(void);
int       pv_preview_sheets(void);           /* sheets uploaded */

/* tw_vod.c (worker threads) */
int twv_chapters(const char *video_id, VodChapter *out, int max);
int twv_clip_source(const char *slug, ClipSourceInfo *out);
int twv_video(const char *video_id, Item *out);   /* Helix videos?id=: 0 = filled (a recording opened by a link) */
int twv_user_live(const char *login);
int twv_next_candidates(const char *video_id, char user_id[24], long long *pub_ms, ItemList *out);
int twv_avatar(const char *user_id, char *avatar, size_t n);
int twv_storyboard(const char *video_id, char *info_url, size_t n, VodStoryboard *sb);   /* 0 = usable */

#endif
