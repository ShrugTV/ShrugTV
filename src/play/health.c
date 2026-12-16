/*
 * Stall watch and error retry of the main player (health.h), a 1:1 port of the Android app's PlaybackHealth
 * (player/PlaybackHealth.kt) and of the retry in PlayerViewModel.kt:554-579. The start path (playstart.c) feeds it
 * once a second with the pipeline's state and acts on its verdicts.
 */
#include "health.h"

#include <stddef.h>

void health_init(Health *h)
{
    h->stall_kind = HK_NONE;
    h->stall_since = 0;
    h->last_pos = 0;
    h->have_pos = 0;
    h->last_move_at = 0;
    h->reloads = 0;
    h->healthy_since = 0;
    h->gave_up = 0;
    h->started = 0;
}

void health_reset(Health *h, int new_item)
{
    h->stall_kind = HK_NONE;
    h->have_pos = 0;
    h->started = 0;
    if (new_item) {
        h->reloads = 0;
        h->gave_up = 0;
    }
    h->healthy_since = 0;
}

static HealthVerdict verdict(HealthVerdictType t, HealthKind k, long long ms, int attempt)
{
    HealthVerdict v = { t, k, ms, attempt };
    return v;
}

HealthVerdict health_check(Health *h, long long now, int wants, int buffering, int ready, long long pos)
{
    if (h->gave_up) return verdict(HV_OK, HK_NONE, 0, 0);
    if (!h->started) {
        if (!ready) return verdict(HV_OK, HK_NONE, 0, 0);
        h->started = 1;
    }
    long long d = pos - h->last_pos;
    if (!h->have_pos || d > HEALTH_MOVE_TOLERANCE || d < -HEALTH_MOVE_TOLERANCE) {
        h->last_pos = pos;
        h->have_pos = 1;
        h->last_move_at = now;
    }
    /* A pause (Home button, a picture held on purpose, user pause) is no standstill: the frozen timer starts again when
     * playing resumes */
    if (!wants) h->last_move_at = now;
    HealthKind kind = !wants ? HK_NONE
                    : buffering ? HK_BUFFERING
                    : ready && now - h->last_move_at >= HEALTH_FROZEN_AFTER_MS ? HK_FROZEN
                    : HK_NONE;
    if (kind == HK_NONE) {
        HealthKind ended = h->stall_kind;
        h->stall_kind = HK_NONE;
        if (wants && ready) {
            if (h->healthy_since == 0) h->healthy_since = now;
            if (now - h->healthy_since >= HEALTH_HEALTHY_RESET_MS) h->reloads = 0;
        } else {
            h->healthy_since = 0;
        }
        return ended != HK_NONE ? verdict(HV_STALL_ENDED, ended, now - h->stall_since, 0) : verdict(HV_OK, HK_NONE, 0, 0);
    }
    h->healthy_since = 0;
    if (h->stall_kind == HK_NONE) {
        h->stall_kind = kind;
        /* A frozen picture started when the position last moved, a buffering phase now */
        h->stall_since = kind == HK_FROZEN ? h->last_move_at : now;
        return verdict(HV_STALL_STARTED, kind, 0, 0);
    }
    h->stall_kind = kind;
    long long ms = now - h->stall_since;
    if (ms < HEALTH_STALL_LIMIT_MS) return verdict(HV_OK, HK_NONE, 0, 0);
    if (h->reloads >= HEALTH_MAX_RELOADS) {
        h->gave_up = 1;
        return verdict(HV_GIVE_UP, kind, ms, 0);
    }
    h->reloads++;
    h->stall_kind = HK_NONE;
    h->have_pos = 0;
    h->started = 0;
    return verdict(HV_RELOAD, kind, ms, h->reloads);
}

const char *health_kind_name(HealthKind k)
{
    return k == HK_BUFFERING ? "BUFFERING" : k == HK_FROZEN ? "FROZEN" : "NONE";
}

void retry_reset(Retry *r) { r->attempts = 0; }

long retry_next(Retry *r)
{
    if (r->attempts >= RETRY_MAX) return -1;
    r->attempts++;
    return r->attempts == 1 ? 2000 : 4000;
}
