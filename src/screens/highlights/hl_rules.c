/*
 * Pure rules of the highlights strip (P34; player_live.md 13; Android ui/tv/player/PlayerHighlights.kt,
 * PlayerHighlightsOverlay.kt HighlightCard, ui/tv/clips/ClipsFormat.kt).
 */
#include "hl_int.h"

#include "clock.h"
#include "fmt.h"
#include "strings_ids.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int64_t hl_since_ms(int64_t started_ms, int64_t now_ms)
{
    int64_t t = started_ms > 0 ? started_ms : now_ms - HL_FALLBACK_MS;
    if (t < 0) t = 0;
    return t - t % 1000;                        /* truncatedTo(SECONDS) */
}

int hl_pick(const Item *in, int n, Item *out, int max)
{
    int idx[64], k = 0;
    for (int i = 0; i < n && k < 64; i++)
        if (in[i].id[0]) idx[k++] = i;          /* clipSlug.isNotEmpty() */
    /* sortedByDescending(viewCount) is stable */
    for (int a = 1; a < k; a++) {
        int v = idx[a], b = a;
        while (b > 0 && in[idx[b - 1]].views < in[v].views) { idx[b] = idx[b - 1]; b--; }
        idx[b] = v;
    }
    int m = k < max ? k : max;
    for (int i = 0; i < m; i++) out[i] = in[idx[i]];
    return m;
}

long hl_seconds_into(int64_t clip_ms, int64_t start_ms)
{
    if (clip_ms <= 0 || start_ms <= 0) return -1;
    int64_t d = clip_ms - start_ms;
    if (d < 0) return -1;
    return (long)(d / 1000);                    /* Duration.seconds: whole seconds, toward zero */
}

void hl_duration(long sec, char *out, size_t n)
{
    if (sec < 0) sec = 0;
    long h = sec / 3600, m = sec % 3600 / 60, s = sec % 60;
    if (h > 0) snprintf(out, n, "%ld:%02ld:%02ld", h, m, s);
    else snprintf(out, n, "%ld:%02ld", m, s);
}

void hl_meta(const Item *clip, int64_t start_ms, char *out, size_t n)
{
    char after[96] = "", views[96], c[32], d[24];
    long into = hl_seconds_into(clip->published_ms, start_ms);
    if (into >= 0) {
        hl_duration(into, d, sizeof d);
        TRF(after, sizeof after, S_player_highlights_after, TA_S(d));
    }
    fmt_compact(clip->views, c, sizeof c);
    TRF(views, sizeof views, S_clips_views, TA_S(c));
    if (after[0]) snprintf(out, n, "%s  \xC2\xB7  %s", after, views);
    else snprintf(out, n, "%s", views);
}

void hl_cache_key(const char *user_id, int64_t since_ms, char *out, size_t n)
{
    char iso[32];
    fmt_rfc3339_ms(since_ms, 0, iso);
    snprintf(out, n, "%s@%s", user_id ? user_id : "", iso);
}
