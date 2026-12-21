/*
 * Pure rules of live rewind and instant replay (P34). See rw_rules.h; Android player/LiveRewind.kt,
 * player/InstantReplay.kt, ui/tv/player/PlayerLookups.kt.
 */
#include "rw_rules.h"

#include "clock.h"
#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int rw_match(const char *stream_id, int64_t stream_start_ms, const RwCandidate *c, int n)
{
    if (stream_id && stream_id[0])
        for (int i = 0; i < n; i++)
            if (!strcmp(c[i].stream_id, stream_id)) return i;
    if (stream_start_ms <= 0) return -1;
    int best = -1;
    long long best_d = 0;
    for (int i = 0; i < n; i++) {
        if (c[i].created_ms <= 0) continue;
        long long d = c[i].created_ms - stream_start_ms;
        if (d < 0) d = -d;
        if (d > RW_MATCH_TOLERANCE_MS) continue;
        if (best < 0 || d < best_d) { best = i; best_d = d; }     /* minByOrNull: the first of equals */
    }
    return best;
}

void rw_live_timeline(int64_t now_ms, int64_t start_ms, long live_offset_ms, long *pos, long *dur)
{
    int64_t d = now_ms - start_ms;
    if (d < 0) d = 0;
    long off = live_offset_ms > 0 ? live_offset_ms : 0;
    int64_t p = d - off;
    if (p < 0) p = 0;
    if (p > d) p = d;
    *dur = (long)d;
    *pos = (long)p;
}

long rw_window_position(long window_len_ms, long live_offset_ms)
{
    if (window_len_ms <= 0 || live_offset_ms < 0) return 0;
    long p = window_len_ms - live_offset_ms;
    return p < 0 ? 0 : p > window_len_ms ? window_len_ms : p;
}

RwPlan rw_plan_from_live(long delta_ms, long pos_ms, long dur_ms, long window_pos_ms)
{
    RwPlan p = { RWP_IN_WINDOW, delta_ms, 0 };
    if (delta_ms >= 0 || window_pos_ms + delta_ms >= RW_WINDOW_MARGIN_MS) return p;
    long t = pos_ms + delta_ms;
    if (t < 0) t = 0;
    if (t > dur_ms) t = dur_ms;
    if (t > dur_ms - RW_EDGE_GUARD_MS && window_pos_ms <= 0 && dur_ms > RW_EDGE_GUARD_MS) {
        /* no live window (the TV's bridge stream cannot seek): the recording's safe end, or every step would stay
         * live and the recording could never be reached */
        t = dur_ms - RW_EDGE_GUARD_MS;
    } else if (t > dur_ms - RW_EDGE_GUARD_MS) {
        /* too close to the end of the recording to rely on it: as far back as the live window goes */
        long back = window_pos_ms - RW_WINDOW_MARGIN_MS;
        p.delta_ms = -(back > 0 ? back : 0);
        return p;
    }
    p.kind = RWP_INTO_ARCHIVE;
    p.delta_ms = 0;
    p.target_ms = t;
    return p;
}

RwPlan rw_plan_in_archive(long delta_ms, long pos_ms, long dur_ms)
{
    RwPlan p = { RWP_IN_ARCHIVE, 0, 0 };
    long hi = dur_ms > 0 ? dur_ms : 0;
    long t = pos_ms + delta_ms;
    if (t < 0) t = 0;
    if (t > hi) t = hi;
    if (delta_ms > 0 && dur_ms > 0 && t >= dur_ms - RW_EDGE_GUARD_MS) { p.kind = RWP_BACK_TO_LIVE; return p; }
    p.target_ms = t;
    return p;
}

int rw_should_leave_archive(long pos_ms, long dur_ms)
{
    return dur_ms > 0 && dur_ms - pos_ms < RW_ARCHIVE_EXIT_MS;
}

RwPlan rw_plan_resume(long pause_pos_ms, long dur_now_ms, long window_len_ms)
{
    RwPlan p = { RWP_IN_WINDOW, 0, 0 };
    long t = pause_pos_ms < 0 ? 0 : pause_pos_ms > dur_now_ms ? dur_now_ms : pause_pos_ms;
    long behind = dur_now_ms - t;
    if (behind < RW_EDGE_GUARD_MS) return p;
    if (window_len_ms > 0 && behind <= window_len_ms - RW_WINDOW_MARGIN_MS) return p;
    p.kind = RWP_INTO_ARCHIVE;
    p.target_ms = t;
    return p;
}

long rw_replay_length_ms(long long seconds)
{
    if (seconds <= 0) seconds = 30;             /* InstantReplay.lengthMs: missing or odd -> 30 */
    if (seconds < 5) seconds = 5;
    if (seconds > 120) seconds = 120;
    return (long)seconds * 1000L;
}

int rw_replay_tick(long *played_ms, long length_ms, long delta_ms, int playing)
{
    if (playing && delta_ms > 0) *played_ms += delta_ms;
    return *played_ms >= length_ms;
}

int rw_parse_stream(const Sj *root, char user_id[24], char stream_id[32], int64_t *started_ms)
{
    Sj *s = sj_at(sj_get(root, "data"), 0);
    if (!s) return -1;
    const char *uid = sj_str(s, "user_id");
    if (!uid[0] || atoll(uid) <= 0) return -1;      /* toIntOrNull */
    snprintf(user_id, 24, "%s", uid);
    snprintf(stream_id, 32, "%s", sj_str(s, "id"));
    const char *st = sj_str(s, "started_at");
    int64_t t = st[0] ? parse_rfc3339_ms(st) : 0;
    *started_ms = t > 0 ? t : 0;
    return 0;
}

int rw_parse_videos(const Sj *root, RwCandidate *out, int max)
{
    Sj *d = sj_get(root, "data");
    int n = 0;
    for (int i = 0; i < sj_len(d) && n < max; i++) {
        Sj *v = sj_at(d, i);
        long long id = sj_ll(v, "id", 0);
        if (id <= 0) continue;
        RwCandidate *c = &out[n++];
        memset(c, 0, sizeof *c);
        c->video_id = id;
        const char *sid = sj_str_or_null(v, "stream_id");
        snprintf(c->stream_id, sizeof c->stream_id, "%s", sid ? sid : "");
        const char *ca = sj_str(v, "created_at");
        int64_t t = ca[0] ? parse_rfc3339_ms(ca) : 0;
        c->created_ms = t > 0 ? t : 0;
    }
    return n;
}
