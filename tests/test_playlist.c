/* Tests for src/play/playlist.c: the Twitch playlist rewrites of the Android parser (unmuted, prefetch segments), end
 * and length of a media playlist, the progressive-file test (uncovered-9), URI resolution and the VOD-mode rewrite.
 * python tools/build.py test --only test_playlist */
#include "playlist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("FAIL line %d: %s = %lld, want %lld\n", __LINE__, #got, g_, w_); failures++; } } while (0)
#define CHECKS(got, want) do { const char *g_ = (got), *w_ = (want); \
    if (strcmp(g_, w_)) { printf("FAIL line %d: %s =\n[%s]\nwant\n[%s]\n", __LINE__, #got, g_, w_); failures++; } } while (0)

/* A low-latency live media playlist as usher serves it with fast_bread=true (shape of a real answer, URLs shortened) */
static const char LIVE[] =
    "#EXTM3U\n"
    "#EXT-X-VERSION:3\n"
    "#EXT-X-TARGETDURATION:6\n"
    "#EXT-X-MEDIA-SEQUENCE:4211\n"
    "#EXT-X-TWITCH-ELAPSED-SECS:8422.000\n"
    "#EXT-X-PROGRAM-DATE-TIME:2026-11-30T18:22:08.035Z\n"
    "#EXTINF:2.000,live\n"
    "https://video-edge-1.example/v1/segment/a.ts\n"
    "#EXT-X-PROGRAM-DATE-TIME:2026-11-30T18:22:10.035Z\n"
    "#EXTINF:2.000,live\n"
    "https://video-edge-1.example/v1/segment/b.ts\n"
    "#EXT-X-TWITCH-PREFETCH:https://video-edge-1.example/v1/segment/c.ts\n"
    "#EXT-X-TWITCH-PREFETCH:https://video-edge-1.example/v1/segment/d.ts\n";

static const char LIVE_REWRITTEN[] =
    "#EXTM3U\n"
    "#EXT-X-VERSION:3\n"
    "#EXT-X-TARGETDURATION:6\n"
    "#EXT-X-MEDIA-SEQUENCE:4211\n"
    "#EXT-X-TWITCH-ELAPSED-SECS:8422.000\n"
    "#EXT-X-PROGRAM-DATE-TIME:2026-11-30T18:22:08.035Z\n"
    "#EXTINF:2.000,live\n"
    "https://video-edge-1.example/v1/segment/a.ts\n"
    "#EXT-X-PROGRAM-DATE-TIME:2026-11-30T18:22:10.035Z\n"
    "#EXTINF:2.000,live\n"
    "https://video-edge-1.example/v1/segment/b.ts\n"
    "#EXTINF:2.000,\nhttps://video-edge-1.example/v1/segment/c.ts\n"
    "#EXTINF:2.000,\nhttps://video-edge-1.example/v1/segment/d.ts\n";

/* A recording with muted parts, relative segment names as usher's VOD playlists have them */
static const char VOD[] =
    "#EXTM3U\r\n"
    "#EXT-X-VERSION:3\r\n"
    "#EXT-X-TARGETDURATION:10\r\n"
    "#ID3-EQUIV-TDTG:2026-11-30T19:00:00\r\n"
    "#EXT-X-PLAYLIST-TYPE:EVENT\r\n"
    "#EXT-X-MEDIA-SEQUENCE:0\r\n"
    "#EXT-X-TWITCH-ELAPSED-SECS:0.000\r\n"
    "#EXT-X-TWITCH-TOTAL-SECS:25.500\r\n"
    "#EXTINF:10.000,\r\n"
    "0.ts\r\n"
    "#EXTINF:10.000,\r\n"
    "1-unmuted.ts\r\n"
    "#EXTINF:5.500,\r\n"
    "2-muted.ts\r\n"
    "#EXT-X-ENDLIST\r\n";

int main(void)
{
    /* unmuted -> muted (every occurrence, in place, shorter) */
    {
        char t[] = "a/1-unmuted.ts\nb/2-unmuted.ts?x=unmuted.ts\nc/3-muted.ts\n";
        size_t n = pl_unmute(t, strlen(t));
        CHECK_EQ(n, strlen(t));
        CHECKS(t, "a/1-muted.ts\nb/2-muted.ts?x=muted.ts\nc/3-muted.ts\n");
        char u[] = "nothing to do";
        CHECK_EQ(pl_unmute(u, strlen(u)), 13);
        CHECKS(u, "nothing to do");
    }

    /* prefetch lines -> segments of the fixed 2 s target duration */
    {
        char t[sizeof LIVE + 64];
        snprintf(t, sizeof t, "%s", LIVE);
        CHECK_EQ(pl_prefetch_count(t), 2);
        int conv = -1;
        size_t n = pl_prefetch_to_segments(t, strlen(t), sizeof t, &conv);
        CHECK_EQ(conv, 2);
        CHECK_EQ(n, strlen(LIVE_REWRITTEN));
        CHECKS(t, LIVE_REWRITTEN);
        CHECK_EQ(pl_prefetch_count(t), 0);
        CHECK(!pl_has_endlist(t));
        CHECK_EQ(pl_duration_ms(t), 8000);   /* 2 + 2 + the two prefetch segments of 2 s */
        /* the tag only at a line start; a playlist without it is unchanged */
        char u[] = "#EXTINF:2.000,\nx.ts?q=#EXT-X-TWITCH-PREFETCH:y\n";
        CHECK_EQ(pl_prefetch_to_segments(u, strlen(u), sizeof u, &conv), strlen(u));
        CHECK_EQ(conv, 0);
    }

    /* end and length */
    CHECK(pl_has_endlist(VOD));
    CHECK_EQ(pl_duration_ms(VOD), 25500);
    CHECK_EQ(pl_duration_ms("#EXTM3U\n"), -1);
    CHECK(!pl_has_endlist("foo#EXT-X-ENDLIST\n"));

    /* uncovered-9: .mp4 only in the path */
    CHECK(pl_is_file_url("https://production.assets.clips.twitchcdn.net/v2/media/x/video-1080.mp4?sig=abc&token=%7B%7D"));
    CHECK(pl_is_file_url("http://127.0.0.1:18430/live.mp4"));
    CHECK(pl_is_file_url("https://x.example/A.MP4"));
    CHECK(!pl_is_file_url("https://usher.ttvnw.net/api/channel/hls/x.m3u8?token=%7B%22a%22%3A%22b.mp4%22%7D"));
    CHECK(!pl_is_file_url("https://x.example/clip.mp4.m3u8"));
    CHECK(!pl_is_file_url("https://x.example/v#frag.mp4"));
    CHECK(!pl_is_file_url(""));
    CHECK(!pl_is_file_url(NULL));

    /* URI resolution */
    {
        char o[512];
        const char *base = "https://d1m7jfoe9zdc1j.cloudfront.net/abc_123/chunked/index-dvr.m3u8?t=1";
        CHECK(pl_resolve(base, "0.ts", o, sizeof o) == 0);
        CHECKS(o, "https://d1m7jfoe9zdc1j.cloudfront.net/abc_123/chunked/0.ts");
        CHECK(pl_resolve(base, "/root/x.ts", o, sizeof o) == 0);
        CHECKS(o, "https://d1m7jfoe9zdc1j.cloudfront.net/root/x.ts");
        CHECK(pl_resolve(base, "//cdn.example/y.ts", o, sizeof o) == 0);
        CHECKS(o, "https://cdn.example/y.ts");
        CHECK(pl_resolve(base, "https://other.example/z.ts", o, sizeof o) == 0);
        CHECKS(o, "https://other.example/z.ts");
        CHECK(pl_resolve("https://host.example", "a.ts", o, sizeof o) == 0);
        CHECKS(o, "https://host.example/a.ts");
        CHECK(pl_resolve("not a url", "a.ts", o, sizeof o) != 0);
        CHECK(pl_resolve(base, "0.ts", o, 10) != 0);
    }

    /* VOD mode: absolute, unmuted -> muted, line ends normalised, tags kept */
    {
        char *s = pl_vod_serveable(VOD, "https://cdn.example/abc/chunked/index-dvr.m3u8");
        CHECK(s != NULL);
        if (s) {
            CHECK(strstr(s, "\nhttps://cdn.example/abc/chunked/0.ts\n") != NULL);
            CHECK(strstr(s, "\nhttps://cdn.example/abc/chunked/1-muted.ts\n") != NULL);
            CHECK(strstr(s, "\nhttps://cdn.example/abc/chunked/2-muted.ts\n") != NULL);
            CHECK(strstr(s, "unmuted") == NULL);
            CHECK(strstr(s, "\r") == NULL);
            CHECK(pl_has_endlist(s));
            CHECK_EQ(pl_duration_ms(s), 25500);
            CHECK(!strncmp(s, "#EXTM3U\n#EXT-X-VERSION:3\n", 25));
            free(s);
        }
        char *m = pl_vod_serveable("#EXTM3U\n#EXT-X-MAP:URI=\"init-0.mp4\",BYTERANGE=\"1@0\"\n#EXTINF:2.0,\nseg.m4s\n",
                                   "https://cdn.example/v/index.m3u8");
        CHECK(m && strstr(m, "#EXT-X-MAP:URI=\"https://cdn.example/v/init-0.mp4\",BYTERANGE=\"1@0\"\n") != NULL);
        CHECK(m && strstr(m, "\nhttps://cdn.example/v/seg.m4s\n") != NULL);
        free(m);
        char *e = pl_vod_serveable("", "https://cdn.example/v/index.m3u8");
        CHECK(e && !e[0]);
        free(e);
    }

    /* remuxing VOD mode: segment list and the segment of a position */
    {
        PlSeg *sg = NULL;
        int n = pl_vod_segments(VOD, "https://cdn.example/abc/chunked/index-dvr.m3u8", &sg);
        CHECK_EQ(n, 3);
        if (n == 3) {
            CHECKS(sg[0].url, "https://cdn.example/abc/chunked/0.ts");
            CHECKS(sg[1].url, "https://cdn.example/abc/chunked/1-muted.ts");
            CHECK_EQ((long)(sg[2].start * 1000), 20000);
            CHECK_EQ((long)(sg[2].dur * 1000), 5500);
            double k = -1;
            CHECK_EQ(pl_seg_at(sg, n, 0, &k), 0);
            CHECK_EQ((long)(k * 1000), 0);
            CHECK_EQ(pl_seg_at(sg, n, 14.5, &k), 1);
            CHECK_EQ((long)(k * 1000), 4500);
            CHECK_EQ(pl_seg_at(sg, n, 20.0, &k), 2);
            CHECK_EQ((long)(k * 1000), 0);
            CHECK_EQ(pl_seg_at(sg, n, 99.0, &k), 2);
            CHECK_EQ((long)(k * 1000), 5500);
            CHECK_EQ(pl_seg_at(sg, n, -3.0, &k), 0);
            CHECK_EQ((long)(k * 1000), 0);
        }
        pl_segs_free(sg, n > 0 ? n : 0);
        PlSeg *none = NULL;
        CHECK_EQ(pl_vod_segments("#EXTM3U\n", "https://cdn.example/v/i.m3u8", &none), 0);
        double k = 1;
        CHECK_EQ(pl_seg_at(none, 0, 3.0, &k), -1);
        free(none);
    }

    if (failures) { printf("test_playlist: %d failure(s)\n", failures); return 1; }
    printf("test_playlist: ok\n");
    return 0;
}
