/* The muted parts of the recordings read last (mutedparts.h): a few of them, because a prepared
 * next recording must not push out the one that plays. */
#include "mutedparts.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEPT 4

static SDL_SpinLock mx;
static struct { long long id; int n; PlRange r[MUTED_MAX]; } kept[KEPT];
static int next_slot;
static SDL_atomic_t version;

long long muted_vod_id(const char *master_url)
{
    const char *p = master_url ? strstr(master_url, "/vod/") : NULL;
    if (!p) return 0;
    p += 5;
    if (!strncmp(p, "v2/", 3)) p += 3;
    return strtoll(p, NULL, 10);
}

void muted_put(long long vod_id, const PlRange *r, int n)
{
    if (vod_id <= 0) return;
    if (n < 0) n = 0;
    if (n > MUTED_MAX) n = MUTED_MAX;
    int changed = 0;
    SDL_AtomicLock(&mx);
    int i = 0;
    while (i < KEPT && kept[i].id != vod_id) i++;
    if (i == KEPT) { i = next_slot; next_slot = (next_slot + 1) % KEPT; changed = 1; }
    else changed = kept[i].n != n || (n && memcmp(kept[i].r, r, (size_t)n * sizeof *r));
    if (changed) {
        kept[i].id = vod_id;
        kept[i].n = n;
        if (n) memcpy(kept[i].r, r, (size_t)n * sizeof *r);
    }
    SDL_AtomicUnlock(&mx);
    if (!changed) return;
    SDL_AtomicAdd(&version, 1);
    long sum = 0;
    for (int k = 0; k < n; k++) sum += r[k].to_ms - r[k].from_ms;
    if (n) fprintf(stderr, "recording %lld: %d muted part(s), %ld s in all\n", vod_id, n, sum / 1000);
}

void muted_put_segs(const char *master_url, const PlSeg *segs, int n)
{
    long long id = muted_vod_id(master_url);
    if (!id) return;
    PlRange r[MUTED_MAX];
    muted_put(id, r, pl_muted_ranges(segs, n, r, MUTED_MAX));
}

void muted_put_text(const char *master_url, const char *playlist)
{
    if (!playlist || !muted_vod_id(master_url)) return;
    if (!strstr(playlist, "muted")) { muted_put(muted_vod_id(master_url), NULL, 0); return; }
    PlSeg *sg = NULL;
    int n = pl_vod_segments(playlist, "https://x/", &sg);
    if (n >= 0) muted_put_segs(master_url, sg, n);
    pl_segs_free(sg, n > 0 ? n : 0);
}

unsigned muted_version(void) { return (unsigned)SDL_AtomicGet(&version); }

int muted_get(long long vod_id, PlRange *out, int max)
{
    int n = -1;
    SDL_AtomicLock(&mx);
    for (int i = 0; i < KEPT && n < 0 && vod_id > 0; i++) {
        if (kept[i].id != vod_id) continue;
        n = kept[i].n < max ? kept[i].n : max;
        if (n > 0) memcpy(out, kept[i].r, (size_t)n * sizeof *out);
    }
    SDL_AtomicUnlock(&mx);
    return n;
}
