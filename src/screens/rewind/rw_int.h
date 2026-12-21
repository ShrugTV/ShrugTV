/*
 * Package-local state of live rewind and instant replay (P34). Only src/screens/rewind/ and src/screens/highlights/
 * include it; other packages see nothing of it (the player knows the feature only as the PlayerExt "rewind").
 *
 * Reused from P27 (no copy of the rules): the seek stepper, the time texts and the chapter rules of
 * src/screens/playervod/vodnav.h, and its chapters request twv_chapters (tw_vod.c, declared in P27's pv_int.h, which
 * also carries P27's private state, so the one prototype is repeated below). cr_P34.md 1 asks to move both to a
 * shared header.
 */
#ifndef SHRUG_RW_INT_H
#define SHRUG_RW_INT_H

#include "anim.h"
#include "app.h"
#include "model.h"
#include "player.h"
#include "rw_rules.h"
#include "types.h"
#include "vodnav.h"

int twv_chapters(const char *video_id, VodChapter *out, int max);   /* P27, tw_vod.c (worker thread) */

#define RW_HUD_NOTE_MS 2000
#define RW_HUD_SEEK_MS 1200
#define RW_REPLAY_TICK_MS 250

typedef enum { RWS_NONE, RWS_TO_ARCHIVE, RWS_TO_LIVE } RwSwitch;   /* LiveRewindController.switch */

typedef struct {
    int open;                     /* a player is open */
    Item cur;                     /* the item shown (from the player's events) */
    int has_cur;
    int live;                     /* cur is a live stream or channel */
    int in_archive;               /* cur is the recording of the live stream (Movie.archiveOfLive) */

    /* the lookup (6 tries, one a minute) */
    unsigned seq;                 /* per lookup: late answers of an older one are dropped */
    int tries;
    AppTimer lookup_timer;
    int lookup_waiting;           /* the first try waits for the picture (or 2 s): the start goes first */
    int found;
    RwArchive arch;

    /* chapters of the found recording (10.5) */
    VodChapter ch[VOD_CHAPTERS_MAX];
    int nch;
    unsigned ch_seq;

    /* switching between the live stream and its recording */
    RwSwitch sw;
    long long sw_target_vod;      /* the recording a switch to it starts (0 = to live) */
    Uint32 sw_t0;                 /* app_now() at the switch: time to its first picture */
    int loading;                  /* the recording loads (LiveRewindController.loading) */
    long seek_target;             /* where it should start; moves with presses while loading (-1 none) */
    Item origin;                  /* the live stream while its recording plays (liveOrigin) */
    int has_origin;
    AppTimer watcher;             /* 1 s: the recording's last 15 s go back to live */

    /* instant replay */
    int replay;
    long replay_len, replay_played;
    char replay_login[64];
    AppTimer replay_timer;

    /* pause on live: only with a found recording; the point it goes on from */
    int pause_set;
    long pause_pos;               /* timeline ms of the paused point */
    int n_resumes[2];             /* testdrive: resumes in the live pipeline / into the recording */

    /* seeking */
    SeekStepper stepper;

    /* centre column: HUD (seek targets, replay, back to live, chapters) and the archive switch note */
    char hud[160];
    Uint32 hud_until;
    Tween hud_fade;

    /* timeline row, re-read every 500 ms while the bar is open */
    long tl_pos, tl_dur;
    Uint32 tl_at;
    Uint32 fresh_at;              /* the archive's kept list was asked for again (bar open) */
    int row_focused;              /* the core's row focus as last drawn (bar_row_draw) */

    /* measurements (testdrive, log): key to the first picture of the switch target, ms */
    long ms_to_archive, ms_to_live;
    int n_lookups;                /* lookups sent in this player (testdrive) */
    int n_switches;               /* switches done (testdrive: "until metric rewind_switches >= n") */
} Rw;

extern Rw rw;

/* rewind.c */
int  rw_active(void);             /* LiveRewindController.isActive: live with a found recording, or that recording */
void rw_timeline(long *pos, long *dur);
void rw_seek_step(int dir);
void rw_replay(void);
void rw_jump_to_live(void);
void rw_enter_archive(long target_ms);
void rw_exit_archive(void);
void rw_jump_chapter(int dir);
void rw_chapters_open(void);      /* live bar button 4: P27's chapters overlay with the recording's chapters */
void rw_hud(const char *text, int ms);
void rw_lookup_now(void);         /* testdrive and the deferred first try */
int64_t rw_stream_start(const Item *live);   /* the found recording's stream start, else the item's, 0 unknown */
int  rw_pause_offered(void);      /* PlayerExt.pause_offered: live with a found recording (#623) */
#ifdef SHRUG_DESKTOP
extern int rw_lookup_interval_ms; /* PC: testdrive shortens the minute */
#endif

/* rw_draw.c */
float rw_timeline_height(void);
void  rw_timeline_draw(Rectf area, int focused);
void  rw_centre_draw(void);

/* tw_rewind.c (worker thread): PlayerLookups.liveArchive; 0 = found */
int  twr_live_archive(const char *user_id, const char *login, RwArchive *out);

#endif
