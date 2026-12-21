/*
 * Pure rules of live rewind and instant replay (P34; player_live.md 10.2, 10.3; Android player/LiveRewind.kt,
 * player/InstantReplay.kt, ui/tv/player/PlayerLookups.kt liveArchive): which recording belongs to the running stream,
 * where the live timeline stands, what a seek does from live or inside the recording, when the recording is left by
 * itself, how long a replay is and when it is over, and the parsers of the two Helix answers of the lookup.
 * No SDL state, no network: tested by the testdrive word rw_selftest. Package-local header (P34 only).
 */
#ifndef SHRUG_RW_RULES_H
#define SHRUG_RW_RULES_H

#include <stddef.h>
#include <stdint.h>

struct Sj;

#define RW_MATCH_TOLERANCE_MS 180000L     /* a recording started this close to the stream belongs to it */
#define RW_EDGE_GUARD_MS 30000L           /* targets this close to the end of the recording stay live */
#define RW_ARCHIVE_EXIT_MS 15000L         /* playing this close to the end of the recording goes back to live */
#define RW_WINDOW_MARGIN_MS 2000L         /* kept at the start of the live window */
#define RW_LOOKUPS 6                      /* LiveRewindController.LOOKUPS */
#define RW_LOOKUP_INTERVAL_MS 60000       /* LOOKUP_INTERVAL_MS */
#define RW_LIVE_WINDOW_MS 30000L          /* the live window when the pipeline does not report one ([assumption]:
                                             Android measured 32 s on 2026-11-04; the PC simulator keeps 30 s) */

/* LiveRewind.Candidate: a video of the channel as the lookup sees it */
typedef struct {
    long long video_id;
    char stream_id[32];
    int64_t created_ms;                   /* 0 = unknown */
} RwCandidate;

/* LiveArchiveInfo: the recording of the running stream */
typedef struct {
    char user_id[24];
    char stream_id[32];
    long long video_id;
    int64_t stream_start_ms;
} RwArchive;

/* LiveRewind.match: same stream id, else the one created within the tolerance, closest first. Index or -1. */
int  rw_match(const char *stream_id, int64_t stream_start_ms, const RwCandidate *c, int n);

/* LiveRewind.liveTimeline: position and length since the stream started (offset = behind the live edge) */
void rw_live_timeline(int64_t now_ms, int64_t start_ms, long live_offset_ms, long *pos, long *dur);

/* LiveRewindController.liveWindowPosition: position inside the live window, 0 when unknown */
long rw_window_position(long window_len_ms, long live_offset_ms);

typedef enum { RWP_NONE, RWP_IN_WINDOW, RWP_INTO_ARCHIVE, RWP_IN_ARCHIVE, RWP_BACK_TO_LIVE } RwPlanKind;
typedef struct {
    RwPlanKind kind;
    long delta_ms;                        /* RWP_IN_WINDOW */
    long target_ms;                       /* RWP_INTO_ARCHIVE, RWP_IN_ARCHIVE */
} RwPlan;
RwPlan rw_plan_from_live(long delta_ms, long pos_ms, long dur_ms, long window_pos_ms);
RwPlan rw_plan_in_archive(long delta_ms, long pos_ms, long dur_ms);
int    rw_should_leave_archive(long pos_ms, long dur_ms);
/* Going on after a pause on live: the paused point behind the live edge now by dur_now - pause.
 * Inside the live window (its 2 s margin kept) or closer to the edge than the recording's safe end (30 s) the pipeline
 * goes on where it stands (RWP_IN_WINDOW, delta 0); further back the recording at the paused point
 * (RWP_INTO_ARCHIVE). window_len_ms 0 = no window (the bridge streams of the TV and Windows). */
RwPlan rw_plan_resume(long pause_pos_ms, long dur_now_ms, long window_len_ms);

/* InstantReplay: the length from the setting (30 s when missing, 5..120 s), and the watch (1 = played again) */
long rw_replay_length_ms(long long seconds);
int  rw_replay_tick(long *played_ms, long length_ms, long delta_ms, int playing);

/* The Helix answers of PlayerLookups.liveArchive. 0 = ok. */
int  rw_parse_stream(const struct Sj *root, char user_id[24], char stream_id[32], int64_t *started_ms);
int  rw_parse_videos(const struct Sj *root, RwCandidate *out, int max);   /* count */

#endif
