/* The start path's decisions without its threads, requests and player (playstart.c), so tests/test_startrules.c runs them
 * on the PC. Pure: the caller hands in the times. */
#ifndef SHRUG_STARTRULES_H
#define SHRUG_STARTRULES_H

#include "health.h"

#include <stddef.h>
#include <stdint.h>

/* ---- what may be taken again ---- */
#define TOKEN_FRESH_MS 50000
/* A quality change of the item that plays takes its token while Twitch still accepts it ("expires" in the token, with
 * this margin); the 50 s rule stays for every other start */
#define TOKEN_EXPIRY_MARGIN_S 120
#define CLIP_URL_MARGIN_S 60        /* a kept clip URL is taken while its token holds at least this long */
#define CLIP_URL_MAX_MS 600000      /* a clip URL without "expires": at most this old */
#define CLIP_URL_FRESH_MS 90000     /* just issued: taken whatever the TV's clock says of "expires" */
#define PREFETCH_FRESH_MS 60000
#define BRIDGE_FRESH_MS 600000      /* a prepared bridge: a stream that ended and began again left a dead one (#487) */

/* "expires" of the token in the usher URL (seconds since 1970), 0 = not found. The value is the token's JSON as
 * URLEncoder wrote it: ..%22expires%22%3A1765400000%2C.. */
long long sr_token_expires(const char *url);
/* A kept token of that age: warm = for a quality change of the item that plays */
int sr_token_usable(const char *url, uint32_t age_ms, int warm, long long wall_s);
int sr_clip_usable(const char *url, uint32_t age_ms, long long wall_s);
/* A URL prepared ahead: running = something still serves it (the TV's bridge, the warm player) */
int sr_prepared_usable(uint32_t age_ms, int running);
/* The focus rests on the card asked for age_ms ago: 1 = still prepared, 0 = ask again */
int sr_prefetch_holds(uint32_t age_ms, int bridged);

/* ---- what a refusal means ---- */
/* media_prepare's answer for a master usher refused ("!http <status> [<code>]", media_webos.c): the status, else 0 */
int sr_refused_status(const char *playable);
/* The failure text for playerr.c: "master HTTP <status> [<usher's error_code>]" */
void sr_refusal_text(const char *playable, int status, char *out, size_t n);
/* A token request that failed (tw_playback_url and the others: -2 = no answer at all) */
const char *sr_token_failure(int rc);
typedef enum {
    SR_START,               /* not refused */
    SR_NEW_TOKEN,           /* the kept token was refused: once more with a new one, at once */
    SR_OFFLINE,             /* 404: the message at once, no retry */
    SR_REFUSED,             /* a new token refused as well: final */
    SR_TRY_LATER            /* a server error: the usual retries */
} SrMaster;
SrMaster sr_master(int refused, int attempt);

/* ---- a start or a stream that failed ---- */
typedef enum { SR_GIVE_UP, SR_HOLD, SR_RETRY } SrFailed;
#define HOLD_FRESH_MS 5000
#define HOLD_MAX_MS 600000u
#define HOLD_AGAIN_MS 1000
/* final: no retry would help. held_ms: ms since the playlist hook last hid everything (bridge_held_ms, -1 = never):
 * then the picture waited on purpose, and it starts again without using up a retry, for at most ten minutes since
 * *held_since (0 = not yet, set here). *wait_ms: until the next start. */
SrFailed sr_failed(int final, int held_ms, uint32_t *held_since, Retry *r, uint32_t now, long *wait_ms);

/* ---- what is prepared when ---- */
#define PLAYER_PREFETCH_MS 3000
/* After a zap the next one often follows at once: about 45 zaps in the C3's logs started cold (median 1162 ms), mostly
 * because they came within 3 s of the picture before. Then the neighbour is prepared this soon
 * after the picture, as long as the stream that plays has ZAP_BUFFER_MS in hand - it comes first; a first start keeps
 * the 3 s */
#define ZAP_PREFETCH_MS 300
#define ZAP_BUFFER_MS 2000
/* played: ms since the picture; zapped: it took another live stream's place; buffered: ms in hand, -1 = unknown */
int sr_neighbour_due(uint32_t played, int zapped, long buffered);

/* ---- quality and the live edge ---- */
#define SECOND_CAP 720              /* the second video of multiview */
int sr_second_cap(int cap);
#define LL_LEAD 2                   /* live start lead in segments with low latency */
#define FULL_LEAD 4
#define RING_SEGMENTS 16
#define SEGMENT_MS 2000
/* A pause longer than the bridge's ring (16 segments of 2 s) minus the start lead lost its point: the TV's connection
 * fell behind the ring. Resumed without the recording (rewind.c offers the paused point with it), the stream goes on at
 * the edge instead of hanging until the stall watch reloads it 10 s later. */
int sr_pause_lost(uint32_t paused_ms, int low_latency);

#endif
