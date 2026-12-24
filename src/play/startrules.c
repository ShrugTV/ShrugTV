/* See startrules.h. */
#include "startrules.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

long long sr_token_expires(const char *url)
{
    const char *p = strstr(url, "%22expires%22%3A");
    return p ? strtoll(p + 16, NULL, 10) : 0;
}

int sr_token_usable(const char *url, uint32_t age_ms, int warm, long long wall_s)
{
    if (age_ms < TOKEN_FRESH_MS) return 1;
    if (!warm) return 0;
    long long exp = sr_token_expires(url);
    return exp > 0 && exp - wall_s > TOKEN_EXPIRY_MARGIN_S;
}

int sr_clip_usable(const char *url, uint32_t age_ms, long long wall_s)
{
    /* a URL issued a moment ago holds: a wrong wall clock on the TV does not throw it away */
    if (age_ms < CLIP_URL_FRESH_MS) return 1;
    long long exp = sr_token_expires(url);
    if (exp > 0) return exp - wall_s > CLIP_URL_MARGIN_S;
    return age_ms < CLIP_URL_MAX_MS;
}

int sr_prepared_usable(uint32_t age_ms, int running) { return running || age_ms <= PREFETCH_FRESH_MS; }

/* A prepared bridge stays valid while it runs: only a direct URL ages within a minute. Asking again every 55 s rebuilt
 * the bridge, and OK in that second took the slower in-flight way. */
int sr_prefetch_holds(uint32_t age_ms, int bridged)
{
    return age_ms < (bridged ? BRIDGE_FRESH_MS : PREFETCH_FRESH_MS - 5000);
}

int sr_refused_status(const char *playable)
{
    return !strncmp(playable, "!http ", 6) ? atoi(playable + 6) : 0;
}

void sr_refusal_text(const char *playable, int status, char *out, size_t n)
{
    const char *code = !strncmp(playable, "!http ", 6) ? strchr(playable + 6, ' ') : NULL;
    snprintf(out, n, "master HTTP %d%s%.48s", status, code ? " " : "", code ? code + 1 : "");
}

const char *sr_token_failure(int rc) { return rc == -2 ? "no network" : "token refused"; }

SrMaster sr_master(int refused, int attempt)
{
    if (!refused) return SR_START;
    if (refused == 404) return SR_OFFLINE;
    if (refused != 401 && refused != 403) return SR_TRY_LATER;
    return attempt == 0 ? SR_NEW_TOKEN : SR_REFUSED;
}

SrFailed sr_failed(int final, int held_ms, uint32_t *held_since, Retry *r, uint32_t now, long *wait_ms)
{
    *wait_ms = 0;
    if (final) return SR_GIVE_UP;
    if (held_ms >= 0 && held_ms < HOLD_FRESH_MS && (!*held_since || now - *held_since < HOLD_MAX_MS)) {
        if (!*held_since) *held_since = now ? now : 1;
        *wait_ms = HOLD_AGAIN_MS;
        return SR_HOLD;
    }
    long d = retry_next(r);
    if (d < 0) return SR_GIVE_UP;
    *wait_ms = d;
    return SR_RETRY;
}

int sr_neighbour_due(uint32_t played, int zapped, long buffered)
{
    if (played >= PLAYER_PREFETCH_MS) return 1;
    return zapped && played >= ZAP_PREFETCH_MS && (buffered < 0 || buffered >= ZAP_BUFFER_MS);
}

int sr_second_cap(int cap) { return cap <= 0 || cap > SECOND_CAP ? SECOND_CAP : cap; }

int sr_pause_lost(uint32_t paused_ms, int low_latency)
{
    return paused_ms >= (uint32_t)((RING_SEGMENTS - (low_latency ? LL_LEAD : FULL_LEAD)) * SEGMENT_MS);
}
