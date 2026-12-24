/* LINK: mutedparts.c playlist.c */
/* The muted parts of a recording (src/play/mutedparts.c): out of a playlist with Twitch's names,
 * merged, kept per recording, and a version that counts only changes. */
#define SDL_MAIN_HANDLED
#include "mutedparts.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

/* one thread here */
void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
int SDL_AtomicAdd(SDL_atomic_t *a, int v) { int o = a->value; a->value = o + v; return o; }
int SDL_AtomicGet(SDL_atomic_t *a) { return a->value; }

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const char VOD[] =
    "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:10\n#EXT-X-PLAYLIST-TYPE:EVENT\n"
    "#EXTINF:10.000,\n0.ts\n#EXTINF:10.000,\n1-unmuted.ts\n#EXTINF:10.000,\n2-unmuted.ts\n#EXTINF:10.000,\n3.ts\n"
    "#EXTINF:10.000,\n4-muted.ts\n#EXTINF:4.500,\n5.ts\n#EXT-X-ENDLIST\n";
#define URL(id) "https://usher.ttvnw.net/vod/" id ".m3u8?player=twitchweb&token=x"

int main(void)
{
    PlRange r[8];
    CHECK(muted_vod_id(URL("2951051816")) == 2951051816LL);
    CHECK(muted_vod_id("https://usher.ttvnw.net/vod/v2/77.m3u8") == 77);
    CHECK(muted_vod_id("https://usher.ttvnw.net/api/channel/hls/x.m3u8") == 0 && muted_vod_id(NULL) == 0);

    CHECK(muted_get(5, r, 8) == -1 && muted_version() == 0);
    muted_put_text(URL("5"), VOD);
    CHECK(muted_get(5, r, 8) == 2);
    CHECK(r[0].from_ms == 10000 && r[0].to_ms == 30000 && r[1].from_ms == 40000 && r[1].to_ms == 50000);
    CHECK(muted_get(5, r, 1) == 1);
    CHECK(muted_version() == 1);
    muted_put_text(URL("5"), VOD);                          /* the same again: nobody has to look */
    CHECK(muted_version() == 1);

    muted_put_text(URL("6"), "#EXTM3U\n#EXTINF:10,\n0.ts\n#EXT-X-ENDLIST\n");
    CHECK(muted_get(6, r, 8) == 0 && muted_version() == 2);

    /* a folder named "muted" is no muted segment */
    muted_put_text(URL("7"), "#EXTM3U\n#EXTINF:10,\nhttps://h/unmuted.d/0.ts\n#EXT-X-ENDLIST\n");
    CHECK(muted_get(7, r, 8) == 0);

    /* four recordings are kept, the oldest goes */
    muted_put(8, r, 0);
    CHECK(muted_get(5, r, 8) == 2);
    muted_put(9, r, 0);
    CHECK(muted_get(5, r, 8) == -1 && muted_get(9, r, 8) == 0);
    muted_put_text("https://x/live.m3u8", VOD);             /* no recording */
    CHECK(muted_get(0, r, 8) == -1);

    printf(failures ? "test_mutedparts: %d FAILED\n" : "test_mutedparts: ok\n", failures);
    return failures != 0;
}
