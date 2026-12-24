/* CONTRACT v1 - owner: P00b, implemented by P18 (hlsbridge.c exists). Destination: src/sys/hlsbridge.h.
 * HLS bridge for the TV: the TV's own player plays Twitch's fMP4 streams but stalls on MPEG-TS ones (measured on the
 * LG C3, 2026-11-30). For those the bridge fetches the TS segments, repackages them into fMP4 fragments with the TV's
 * own FFmpeg (libavformat.so.60, no re-encoding) and serves them as an HLS fMP4 playlist on 127.0.0.1.
 * Existing API kept verbatim; v1 appends the playlist hook (player_live-v3 rewrites; P32's seamless playback) and a
 * seekable VOD mode (player_vod-v1). */
#ifndef SHRUG_HLSBRIDGE_H
#define SHRUG_HLSBRIDGE_H

#include <stddef.h>

int  bridge_init(void);                   /* loads FFmpeg from the system; 0 = available */
/* Two instances (slot 0 and 1): one carries the stream that plays, the other prepares the next one.
 * fMP4 best variant: out = the master itself (with ahead set it goes through the bridge, unchanged); MPEG-TS: starts
 * the bridge on that variant and out = the local stream URL. Blocks for the first fetches (worker thread). 0 = ok. */
int  bridge_resolve(const char *master_url, char *out, int n, int ahead, int slot);
void bridge_halt(int slot);               /* tells the threads to end, without waiting (UI thread) */
void bridge_set_quality(int max_height);  /* 0 = best, -1 = audio only */
void bridge_stop(int slot);               /* ends the bridge and waits for its threads (worker thread) */

/* ---- v1 additions ---- */
/* Called on the bridge thread for every media playlist before it is parsed; may rewrite it in place
 * (unmuted.ts -> muted.ts, #EXT-X-TWITCH-PREFETCH -> segment). Returns the new length. NULL = no hook. */
typedef size_t (*BridgePlaylistHook)(int slot, char *playlist, size_t len, size_t cap);
void bridge_set_playlist_hook(BridgePlaylistHook hook);
/* VOD mode: a finite (ENDLIST) playlist served seekable instead of the live window. */
int  bridge_resolve_vod(const char *master_url, char *out, int n, long start_ms, int slot);

/* ---- v1 append (P32, cr_P32.md 1) ---- */
/* Called by bridge_resolve on its own thread with a live master playlist (URL and text) and the variant URL that
 * slot will follow, before the slot's producer starts (Android: registerMaster from the resolver).
 * NULL = none. While a playlist hook is set, a live fMP4 stream that was not prepared ahead also goes through the
 * bridge (passed on unchanged) instead of directly to the TV, so the hook sees every live media playlist
 * (player_live.md 17.8). */
typedef void (*BridgeMasterHook)(int slot, const char *master_url, const char *master, const char *variant_url);
void bridge_set_master_hook(BridgeMasterHook hook);

/* ---- v1 append (P18) ---- */
/* A recording the player may switch to soon (the live stream's archive): master and media playlist fetched and the
 * segment list kept under key (the video id), on a worker thread. 0 = kept (a TS recording the bridge remuxes). */
int  bridge_prepare_vod(const char *key, const char *master_url);
/* v1 append: the same with its own height cap instead of bridge_set_quality's, for a worker that
 * runs beside a start (the cap of bridge_set_quality is global and belongs to the start on the play lane) */
int  bridge_prepare_vod_cap(const char *key, const char *master_url, int cap);
/* v1 append: a start that was given up before its bridge_resolve began. bridge_halts is the
 * number of bridge_halt calls on the slot; the caller reads it when the start is asked for (main thread) and hands it
 * to bridge_expect_halts on the thread that resolves, right before. A halt in between then aborts that resolve
 * (it returns early, the caller releases the slot) instead of being cleared. -1 = no check (the default). */
int  bridge_halts(int slot);
/* Bytes the two bridges hold in buffers (TS input, fragment ring, init segment), for the TV's diag line
 *. */
size_t bridge_mem_bytes(void);
/* v1 append: bridge_stop for every slot that was told to end (bridge_halt) and not collected yet:
 * it keeps its buffers until the next start on it, 18-20 MB each on the C3. A slot still serving is left alone. On the
 * play lane, like bridge_resolve. Returns the bytes given back. */
size_t bridge_release_halted(void);
/* v1 append: how many pieces of the stream the slot holds ready, and how many seconds of it they
 * are (may be NULL), for the "playing after" line. 0 = none, or no bridge in this build. Any thread. */
int bridge_pieces(int slot, double *secs);
/* v1 append: ms since a live playlist last had nothing to send because the playlist hook hid a
 * section (the picture waits on purpose), -1 = never. A start that fails meanwhile is no failure. The TV's bridge keeps
 * its stream open and always says -1. Any thread. */
int bridge_held_ms(void);
/* v1 append: the "https://<host>/" of the live media playlists seen so far, one per line, newest
 * first, at most three ("" before the first). Twitch picks one of three hosts per start (33 starts on the C3), so the
 * next start can connect to them while its token is on the way. set: what an earlier run had. Any thread. */
void bridge_playlist_hosts(char *out, int n);
void bridge_set_playlist_hosts(const char *hosts);
void bridge_expect_halts(int n);
/* bridge_resolve_vod from what bridge_prepare_vod kept under key: no token, no playlist fetch (a recording that still
 * grows gets its media playlist fetched again when the kept one does not reach start_ms or is over 30 s old).
 * -1 = nothing kept under key. */
int  bridge_resolve_prepared_vod(const char *key, long start_ms, int slot, char *out, int n);
/* v1 append: fetches the media playlist of a kept recording that still grows again when it is
 * over 8 s old (worker thread), so a rewind does not wait for it. -1 = nothing kept under key, or no answer. */
int  bridge_refresh_prepared_vod(const char *key);

/* ---- v1 append (P18) ---- */
/* bridge_prepare_vod keeps up to three recordings (archive, focused card, next recording of the end card; the oldest
 * goes), each until its token runs out and only for the height cap it was prepared with; bridge_resolve_prepared_vod
 * returns -1 for an expired one or another cap. */
/* A newer seek of the remuxed recording in slot follows (main thread, right before media_seek): a reseek still waiting
 * for its first fragment stops waiting, so the play lane is free for the newer one at once. TV build only (the PC
 * build has no remuxing; playstart.c calls it under #ifndef SHRUG_DESKTOP). */
void bridge_vod_seek_abort(int slot);

/* v1 append: the master playlist of a live channel fetched ahead (with the height cap its start will
 * have) and its media playlist asked for once, without a bridge: bridge_resolve of the same URL within a minute skips the
 * master and finds the connection warm. Worker thread. 0 = kept; -1 = not, or a build without the TV's bridge. */
int  bridge_prepare_live(const char *master_url, int cap);

/* v1 append: live start lead in segments before the edge, 2..4 (4 = the default start) */
void bridge_set_live_lead(int n);

/* v1 append: the abort flag of the bridge slot this thread works for (its producer, or
 * bridge_resolve while it runs): != 0 once bridge_halt or bridge_stop asked the slot to end. A playlist hook that makes
 * requests of its own hands it to net_request_cancel and checks it between them, so bridge_stop, which waits for the
 * producer, is not held up by them. NULL on any other thread and where nothing waits for the hook. */
const volatile int *bridge_cancel_flag(void);

#endif
