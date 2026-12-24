/* Package-local header of P18: which parts of a recording Twitch muted. The segments of such a
 * part are named "...-unmuted.ts" or "...-muted.ts" in the recording's media playlist. Whoever reads that playlist notes
 * them here (the TV's bridge, the Windows app's bridge, ExoPlayer's manifest on Android), nobody fetches one for it; the
 * player asks by the recording's id. Any thread. */
#ifndef SHRUG_MUTEDPARTS_H
#define SHRUG_MUTEDPARTS_H

#include "playlist.h"

#define MUTED_MAX 128             /* parts kept per recording; more are left out at the end */

/* The recording's id out of its master URL ("https://usher.ttvnw.net/vod/<id>.m3u8?..."), 0 = none. */
long long muted_vod_id(const char *master_url);
void muted_put(long long vod_id, const PlRange *r, int n);          /* n = 0: known, nothing is muted */
void muted_put_segs(const char *master_url, const PlSeg *segs, int n);
void muted_put_text(const char *master_url, const char *playlist);  /* the media playlist as it came */
/* Counts up with every change of what is stored: the player compares it instead of asking for the parts. */
unsigned muted_version(void);
/* The muted parts of a recording in ms, ascending. Returns their number, -1 = its playlist was not read yet. */
int  muted_get(long long vod_id, PlRange *out, int max);

#endif
