/* The bridge's rules without its threads and FFmpeg (hlsbridge.c), so tests/test_bridgeutil.c runs them on the PC. Pure. */
#ifndef SHRUG_BRIDGEUTIL_H
#define SHRUG_BRIDGEUTIL_H

#include <stddef.h>
#include <stdint.h>

/* The fragment /live.mp4 begins with when a bridge has made `next` fragments (0 .. next-1) and the start lead is `lead`
 * segments: lead - 1 fragments before the newest end, as on a fresh start. With low latency (lead 2) that is one
 * fragment of 2 s, and the TV waited for the next one before it showed a picture: a prepared channel took 1242 ms
 * instead of 377 ms (C3). So a bridge that already holds two gives both. exact = the lead as it is
 * (measuring). */
long bu_live_start(long next, int lead, int exact);

/* The oldest fragment a live bridge still needs when it has made `next`: the newest `keep` for a TV that connects again
 * (bu_live_start needs three at most), and everything the slowest connection has not been sent yet (`at` = the fragment
 * it sends next, -1 = nobody is connected). A paused TV stops reading, so its part grows until the ring is full, as
 * before. Without a pause the TV reads along (385 of 386 closed connections were at most one fragment behind), and
 * the ring held 16 fragments of about 2 MB for nobody. */
long bu_live_first(long next, long at, int keep);

/* The ADTS header in front of an AAC packet: its length (7, or 9 with a checksum), 0 = none, -1 = a header with no sound
 * behind it. Such a packet of 7 or 8 bytes got a negative length once the header was cut. */
int bu_adts_cut(const unsigned char *p, int size);
/* The AudioSpecificConfig the MP4 track needs, from an ADTS header (TS carries it nowhere else). */
void bu_adts_config(const unsigned char *p, unsigned char out[2]);
/* The sample rate and the channels in it (0 = unknown): an FFmpeg without the AAC decoder leaves them open (#686) */
void bu_asc_read(const unsigned char asc[2], int *rate, int *channels);

/* How many of the newest fragments cover secs (never fewer than least): lengths newest first, n of them */
int  bu_keep(const double *lengths, int n, double secs, int least);

/* ---- the live media playlist ----
 * Its segments one after the other, after the rewrites (playlist.h): prefetches = how many of the last ones came from
 * prefetch lines, they are still being made. text must stay while the walk runs; url is not terminated. */
typedef struct {
    const char *at;
    long next_seq;
    int complete;               /* segments that are complete; the ones behind them are prefetch segments */
    /* the segment bu_walk_next found */
    int index;                  /* its place, from 1 */
    long seq;
    const char *url;
    size_t len;
    double dur;                 /* s; the last #EXTINF, 2 without one */
    char pdt[40];               /* the last program date, "" = none so far */
    int prefetch;
} BuWalk;
void bu_walk(BuWalk *w, const char *text, int prefetches);
int  bu_walk_next(BuWalk *w);                       /* 1 = the next segment, 0 = the end */
/* The place of the segment a start with that lead joins at (every one from there on is taken) */
int  bu_join(int complete, int lead);
/* The URI of the playlist's EXT-X-MAP into out; 0 = none */
int  bu_map_uri(const char *text, char *out, size_t n);
/* "2026-11-30T18:22:08.035Z" <-> seconds since 1970 (0 = unreadable) */
double bu_pdt_secs(const char *s);
void bu_pdt_text(double secs, char *out, size_t n);

/* ---- timestamps of the repackaged stream (90 kHz) ----
 * The stream begins at 0 with the first video key frame; what comes before it cannot be decoded, and with it the TV's
 * player sometimes buffered at position 0 for good (1 of 4 starts on the C3). Offset by a second it never played. A
 * recording begins at the first key frame at or after `skip` in its first segment. A key frame at least a second after the
 * last cut closes a fragment, so it holds whole GOPs like Twitch's own. */
#define BU_NONE INT64_MIN
typedef struct {
    int64_t skip;               /* a recording: to drop at its start; -1 = live */
    int64_t first;              /* a recording: the first video dts seen */
    int64_t offset;             /* dts of the key frame the stream begins with, BU_NONE = not yet */
    int64_t key_pts;            /* its pts */
    int64_t last[2];            /* the last dts handed on, video and audio */
    int64_t cut;                /* pts the open fragment began with, BU_NONE = none */
} BuTs;
typedef enum { BU_DROP, BU_KEEP, BU_CUT } BuTsWhat;
void bu_ts_reset(BuTs *t, int64_t skip);
/* One packet (dts and pts in, the stream's own out). BU_CUT: close the open fragment before this one; it began at
 * *start and lasted *secs. */
BuTsWhat bu_ts_packet(BuTs *t, int video, int key, int64_t *dts, int64_t *pts, double *start, double *secs);
/* The stream ended: the open fragment's start and length; 0 = nothing in it */
int bu_ts_end(const BuTs *t, double *start, double *secs);

/* ---- the token in a master URL ----
 * Its deadline on the clock `now` runs on (ms): "expires" of the URL-encoded JSON minus margin_s (at least 90 s from
 * now: a TV clock ahead of it), without one max_ms from now. wall_s: seconds since 1970. */
long bu_token_until(const char *url, long long wall_s, long now, long margin_s, long max_ms);

#endif
