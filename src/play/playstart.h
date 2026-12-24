/* CONTRACT v1 - owner: P00b (moved verbatim from main.c in wave 0), then P18. FROZEN TIMING.
 * Destination: src/play/playstart.h. The tuned stream start path: prefetch on a 700 ms dwell, two bridge slots,
 * hand-over between them, low-latency flag per prepared URL, passthrough of fMP4. Only re-plumbed onto JP_PLAY /
 * JP_PREFETCH; its log lines ("time %u: ...") stay the regression measurement and testdrive asserts start time.
 * Rules: nobody but P18 edits playstart.c; a change that makes "assert start_ms" slower than the recorded baseline
 * fails the package. A prepared URL is never reused with another pref_low_latency value (player_live-v2). */
#ifndef SHRUG_PLAYSTART_H
#define SHRUG_PLAYSTART_H

#include "types.h"
#include "model.h"

void ps_dwell(const Item *it);            /* focus rests on a card: maybe prefetch after 700 ms */
void ps_dwell_clear(void);
/* Start live playback of list[at] (zapping row kept by the player). Returns at once; state via media_state(). */
void ps_play_live(const ItemList *list, int at);
void ps_play_vod(const Item *vod_or_clip, long start_ms);
/* v1 append (P18): a recording the player may switch to soon (the live stream's archive) is
 * prepared in the background (token, playlists), so a later ps_play_vod of it starts without them. */
void ps_prepare_vod(const char *vod_id);
/* v1 append: the prepared recording's list again (while the control bar is open on a live stream
 * with an archive), and the token of the stream a launch link names, asked for before the window exists */
void ps_refresh_vod(const char *vod_id);
void ps_prepare_start(const char *login);
void ps_prefetch_neighbour(const Item *it);   /* player: the neighbour the next zap goes to (pl_zap.c ahead) */
int  ps_tick(Uint32 now);                     /* app.c; 1 = needs redraw */
void ps_stop(void);
int  ps_current_slot(void);

/* Hooks for later packages that must change start requests without editing playstart.c (P38 proxy option).
 * Registered from REGISTER_INIT (main thread); called on the play lane, so they must be fast and thread-safe. A hook that returns 0 leaves the request unchanged. Prepared URLs remember the hook results
 * like pref_low_latency (a prepared URL is not reused when they differ). */
typedef struct {
    /* Rewrites the usher master playlist URL (proxy prefix). 1 = out holds the new URL. */
    int (*usher_url)(const char *login, const char *url, char *out, size_t n);
} PsHooks;
void ps_set_hooks(const PsHooks *h);          /* member-wise: NULL members keep what is set; NULL clears all */

/* ---- appended 2026-12-01 (P00b, wave 0; append-only) ---- */
/* The player shows "Playback failed", the notify ticker waits for an idle start path. */
const char *ps_error(void);                   /* "" or why the last start failed (main thread) */
int  ps_idle(void);                           /* 1 = nothing is being started or prepared */

/* ---- appended 2026-12-08 (P32, cr_P32.md 2; append-only) ---- */
/* Something other than the pipeline holds the picture back (P32 while its live segments are awaited, "picture is
 * waiting"): while holds() returns 1 the stall watch does not count (player_live.md 17.7). Main thread, called once a
 * second; NULL = nothing holds. */
void ps_set_hold(int (*holds)(void));

/* ---- appended 2026-12-10 (P18,; append-only) ---- */
/* Back in the player, the Live key, fast-forward to live: the live stream that plays is loaded again at its live edge
 * while its bridge still runs (no token, no bridge; a prepared neighbour is given up, because the TV halts its bridge,
 * and prepared again 3 s after the picture). 1 = done; 0 = not possible (no running bridge, an error, a start under
 * way): the caller restarts as before. Main thread. */
int  ps_reload_live(void);
/* The live master playlist of login (malloc'd text, caller frees; NULL = none) with the token the start path keeps,
 * for the player's quality list; a refused kept token is replaced once. Worker thread. */
char *ps_live_master(const char *login);
/* Stage 1 only for login: its playback token on the ui lane, no bridge (the player's channel switcher while the focus
 * has not rested long enough for ps_prefetch_neighbour). Main thread. */
void ps_prepare_token(const char *login);

/* ---- appended 2026-12-10 (P18,; append-only) ----
 * ps_dwell also prepares recording and clip cards now (after the same dwell, on the ui lane): a recording's token and
 * playlists (bridge_prepare_vod), a clip's URL. ps_prepare_vod prepares with the recording setting's cap. */
/* A clip the player may start soon (the next one of the queue): its URL is fetched ahead and kept while its token holds,
 * so ps_play_vod of it skips the clip GQL. Main thread. */
void ps_prepare_clip(const Item *clip);
/* 1 = the recording that plays is remuxed by the bridge (a seek restarts the bridge: worth debouncing). Main thread. */
int  ps_vod_bridged(void);
/* A newer seek of that recording follows (call right before media_seek): a reseek still waiting for its first fragment
 * gives up, so the play lane is free for the newer one. Main thread; nothing when not bridged. */
void ps_vod_seek_abort(void);

/* ---- appended 2026-12-12 (append-only) ---- */
/* The muted preview of a page (src/play/preview.h drives it): a live stream or a clip in the one player, while no
 * player screen is open. ps_play_live of the stream that previews takes it over without a new start. 1 = started. */
int  ps_preview(const Item *it);
void ps_preview_stop(void);                   /* nothing when none plays, or when the player took it over */
enum { PREVIEW_NONE, PREVIEW_LOADING, PREVIEW_PICTURE, PREVIEW_ENDED, PREVIEW_FAILED };
int  ps_preview_state(void);
void ps_preview_again(void);                  /* an ended clip from its start */
/* The mini player: the live stream that plays goes on in window, with sound, while the player
 * screen closes; ps_play_live of the same stream takes it back without a new start, any other start ends it. Page
 * previews stay off meanwhile. ps_preview_state() tells how it goes. 1 = it goes on. */
int  ps_to_mini(Rectf window);
int  ps_mini_on(void);
void ps_mini_stop(void);
/* Multiview: a second live stream beside the one that plays. It starts once the first one has its picture, retries
 * twice (MEDIA_ERROR after that) and ends with ps_stop or a recording. No neighbour is prepared meanwhile. */
int  ps_second(const Item *it, Rectf window, int volume_pct);   /* 1 = asked for; 0 = this device has no second video */
void ps_second_stop(void);
int  ps_second_state(void);                   /* MEDIA_* */
void ps_second_window(Rectf r);
void ps_second_volume(int pct);
void ps_second_volume_apply(void);         /* the listener's level changed (volume.c) */

/* ---- appended 2026-12-21 (P18,; append-only) ---- */
/* The player paused the live stream (ps_note_pause) and resumes it in the live stream, not in the recording
 * (rewind.c's plan "in the live stream", or rewind.c did not take it): on a pipeline without a seek window (the TV's
 * bridge) after a pause longer than the bridge's ring the stream goes on at the live edge (1), else the caller
 * resumes (0). Main thread. */
void ps_note_pause(void);
int  ps_resume_live(void);
/* After the second stall within a minute of the live item that plays, step(-1, cap, login) asks the player for one
 * quality step lower than cap; after ten calm minutes step(1, ...) for one back up. The player refuses (0) a quality
 * chosen in the menu, its lowest step or another item; -1 = not now (not in the full player, e.g. the mini player):
 * a step up stays due and is asked again; 1 = it set the cap and started the quality change. Main thread; NULL =
 * none. */
void ps_set_quality_step(int (*step)(int dir, int cap, const char *login));

/* ---- appended 2026-12-21 (append-only) ---- */
/* The kept playback token of login is dropped, so the next start of it asks Twitch for a new one (the mini player's one
 * retry: the token may be what failed). Main thread. */
void ps_forget_token(const char *login);

/* ---- appended 2026-12-23 (append-only) ---- */
/* The player's other likely next channels, which have no bridge: once the neighbour (ps_prefetch_neighbour) is prepared
 * their token, master and media playlist are fetched ahead (TV build; elsewhere the token only). NULL forgets what is
 * still to do; then at most two calls count. Main thread. */
void ps_prepare_lists(const char *login);

#endif
