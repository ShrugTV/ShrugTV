/* Package-local header of P18 (ARCHITECTURE.md 8.4: included only by P18's own files). Destination:
 * src/play/playlist.h. Pure HLS playlist text helpers (no SDL, no network), unit-tested in tests/test_playlist.c, and
 * the few bridge internals media_webos.c and playstart.c read (implemented in hlsbridge.c, TV build only). */
#ifndef SHRUG_PLAYLIST_H
#define SHRUG_PLAYLIST_H

#include <stddef.h>

/* Duration Android's parser gives an #EXT-X-TWITCH-PREFETCH segment: the target duration, which it fixes at 2 s for
 * Twitch (TwitchHlsPlaylistParser.java:1003, 1468-1471). */
#define PL_PREFETCH_SECONDS "2.000"

/* "unmuted.ts" -> "muted.ts" on every line (rewriteUnmutedSegments: muted parts of a recording answer 403 under the
 * unmuted name). In place; returns the new length (never longer). */
size_t pl_unmute(char *text, size_t len);
/* Every "#EXT-X-TWITCH-PREFETCH:<url>" line -> "#EXTINF:2.000,\n<url>" (player_live-v3), so a standard HLS reader
 * fetches the segments low latency adds. In place (each line gets 8 bytes shorter); cap only bounds the terminating
 * zero. Returns the new length; *converted (may be NULL) = how many lines became segments. */
size_t pl_prefetch_to_segments(char *text, size_t len, size_t cap, int *converted);
/* Number of "#EXT-X-TWITCH-PREFETCH:" lines. */
int  pl_prefetch_count(const char *text);
/* 1 = the media playlist is finished (#EXT-X-ENDLIST): a live stream that ended, or a recording. */
int  pl_has_endlist(const char *text);
/* Sum of the #EXTINF durations in ms; -1 when there is none. */
long pl_duration_ms(const char *text);
/* uncovered-9 / ClipAwareMediaSourceFactory.isFile: the URL's path (before '?' or '#') ends in ".mp4", ignoring case.
 * Such a URL is a progressive file (clips, the bridge's /live.mp4); everything else is HLS. */
int  pl_is_file_url(const char *url);
/* A playlist line's URI made absolute against the playlist's own URL (RFC 3986 for the forms HLS uses: absolute,
 * "//host/..", "/path", relative). 0 = ok. */
int  pl_resolve(const char *base, const char *ref, char *out, size_t n);
/* A finished media playlist rewritten so it can be served from 127.0.0.1 (bridge VOD mode, player_vod-v1): unmuted ->
 * muted, every segment and EXT-X-MAP URI absolute against base. Returns a malloc'd text (caller frees), NULL on OOM. */
char *pl_vod_serveable(const char *playlist, const char *base);
/* One segment of a recording for the bridge's remuxing VOD mode: absolute URL (unmuted ->
 * muted), start and length in s; muted: Twitch took its sound out ("-unmuted" or "-muted" in its name). */
typedef struct { char *url; double start, dur; int muted; } PlSeg;
/* The segments of a media playlist in order. Returns their number (0 when there is none) and a malloc'd array in
 * *out (free with pl_segs_free); -1 on OOM. */
int  pl_vod_segments(const char *playlist, const char *base, PlSeg **out);
void pl_segs_free(PlSeg *segs, int n);
/* The segment that holds t (s): clamped to the first and last; *skip = t - its start (0..its length). -1 when n = 0. */
int  pl_seg_at(const PlSeg *segs, int n, double t, double *skip);
/* The muted parts: neighbouring muted segments as one range, in ms. Returns how many (<= max). */
typedef struct { long from_ms, to_ms; } PlRange;
int  pl_muted_ranges(const PlSeg *segs, int n, PlRange *out, int max);

/* ---- bridge internals (hlsbridge.c on the TV; not in the PC build, where hlsbridge_stub.c stands in) ---- */
/* The slot whose local URL url is ("http://127.0.0.1:<port>/..."), -1 when url is no bridge URL. */
int    bridge__slot_of(const char *url);
/* The slot whose stream the TV plays now: its fetches go at NETP_PLAY, the other slot's at NETP_PREFETCH. */
void   bridge__set_playing(int slot);
/* EXT-X-PROGRAM-DATE-TIME (s since 1970) of media time 0 of that slot's stream; 0 = unknown. */
double bridge__pdt_at_zero(int slot);
/* Media time (s) up to which that slot's stream has fragments ready; -1 = unknown. */
double bridge__ready_until(int slot);
/* 1 while that slot still serves a live stream that has not ended (no EXT-X-ENDLIST, not halted): the TV's
 * "endOfStream" for its live.mp4 is then no end. Also 1 for a remuxed recording until its last
 * segment was fed (#474). */
int    bridge__live_streaming(int slot);
/* Remuxing VOD mode: recording time (s) of the stream's media time 0, -1 when that slot plays
 * no recording this way; the recording's length (s); and a seek, which starts the slot anew at ms (worker thread,
 * blocks like bridge_resolve_vod; out = the new local URL). */
double bridge__vod_base(int slot);
/* Bits per second of that slot's fragments in the ring, -1 = unknown (stats overlay). */
double bridge__bitrate(int slot);
/* Media time (s) at which /live.mp4 began on its latest connection: the TV's position when it starts playing, since it
 * sends no currentTime for the bridge's stream. -1 = no bridge. */
double bridge__served_from(int slot);
double bridge__vod_total(int slot);
/* Length (s) of the recording last handed out as a playlist the TV fetches itself (its sourceInfo says 0 while the
 * stream is still live); grows with the clock while the recording grows. -1 = another URL. */
double bridge__vod_direct_total(const char *url);
/* 1 = that recording's stream was still live when its playlist was read (no EXT-X-ENDLIST): the TV starts such a
 * playlist at its live end. */
int    bridge__vod_direct_growing(const char *url);
int    bridge__vod_reseek(int slot, long ms, char *out, int n);
/* 1 = url is a TS stream the TV gets unpacked, because no FFmpeg was found, neither the app's nor its own
 * */
int    bridge__no_lib(const char *url);

#endif
