/* CONTRACT v1 - owner: P00b, implemented by P18 (media_webos.c on the TV, media_desktop.c on the PC).
 * Destination: src/sys/media.h. Video playback. The first block is the existing API (kept verbatim, the start path
 * depends on it); the second block is the control API of player_vod.md 13.1 / player_live.md 22.3.
 * webOS calls marked [assumption] in those specs are verified by P37 on the TV; the PC build simulates them with a
 * fake media clock (position advances with clock.h, media_sim raises ENDED/ERROR/stall). */
#ifndef SHRUG_MEDIA_H
#define SHRUG_MEDIA_H

#include "types.h"

/* States: values 0..3 as before; PAUSED and ENDED appended (player_live-v1: end of stream is not an error). */
enum { MEDIA_IDLE, MEDIA_LOADING, MEDIA_PLAYING, MEDIA_ERROR, MEDIA_PAUSED, MEDIA_ENDED };

int  media_init(const char *app_id);   /* registers with luna; 0 = ok */
/* Off the UI thread, before media_play: the URL the player should get (on the TV MPEG-TS goes through the bridge).
 * ahead: prepared while the focus rests on a card; slot: which of the two bridges. */
void media_prepare(const char *master_url, char *out, int n, int ahead, int slot);
void media_release(int slot);
/* the item's height cap (0 = none, -1 = audio only), held until the next item; the caller reloads with
 * ps_play_live/ps_play_vod of the same item (every quality change is a reload on webOS, player_live.md 7.3) */
void media_set_quality(int max_height);
void media_play(const char *hls_url);     /* loads and plays; replaces what plays */
void media_stop(void);
void media_pump(void);                    /* luna callbacks; app.c once per loop pass */
int  media_state(void);
int  media_shows_video(void);             /* 0 in the PC build */
const char *media_error(void);
void media_quit(void);

/* ---- control API (v1 additions) ---- */
void media_play_at(const char *hls_url, long start_ms);   /* VOD/clip start or resume position */
void media_pause(void);                   /* luna com.webos.media/pause */
void media_resume(void);                  /* luna com.webos.media/play */
void media_seek(long ms);
void media_set_rate(float rate);          /* 0.25..2.0 (player_vod speed menu) */
int  media_can_rate(void);                /* 0: this source plays only at normal speed (TV: a recording through the bridge) */
long media_position_ms(void);             /* -1 unknown */
long media_duration_ms(void);             /* -1 unknown / live */
long media_live_offset_ms(void);          /* behind the live edge, -1 unknown (back-to-live, chat delay) */
long media_buffered_ms(void);             /* -1 unknown (stats overlay) */
int  media_stats(char *out, int n);       /* resolution, fps, bitrate, dropped frames as "k=v;" (stats overlay) */
void media_set_window(Rectf r);           /* video rect (side-by-side chat shrink); full screen by default */
void media_set_volume(int pct);           /* 0..100 (hub "volume") */
int  media_volume(void);
void media_keep_last_frame(int on);       /* player_live-v4: no black flash on live<->recording/channel switch */
void media_sim(int what);                 /* PC only: 1 ENDED, 2 ERROR, 3 stall 5 s, 4 resume, 5 frozen picture
                                             (PLAYING, position stops; ended by 4) */
/* v1 append (P18): 1 = a live stream can be seeked within its window. 0 for the bridge's live.mp4
 * on the TV ("seekable":false), whose position and live offset are still known (stats, chat delay). */
int  media_live_seekable(void);

/* v1 append: the muted preview on the pages plays in the same player; only multiview needs a
 * second one. */
void media_set_muted(int on);             /* apart from the volume (the hub's and the player's 0..100 stay as set) */
int  media_has_picture(void);             /* 1 = a frame of what plays is on the screen */
void media_stop_but(int slot);            /* media_stop, but the bridge in slot (a prepared stream) keeps running */
/* The second video. 0 = this build or device cannot (the buttons for it stay away). Its URL comes from media_prepare in
 * a slot of its own; media_stop and media_play leave that slot's bridge alone while the second video uses it. */
int  media2_supported(void);
void media2_play(const char *hls_url, Rectf window, int volume_pct);
void media2_stop(void);
int  media2_state(void);                  /* MEDIA_* */
void media2_set_window(Rectf r);
void media2_set_volume(int pct);

#endif
