/* Tests for src/play/quality.c: the quality list of a master playlist (Android PlaybackUrlResolverTest, on its
 * live_master.m3u8 fixture), the height cap of the setting and the variant picked within it (player_live-v6), and
 * the menu names (QualityMatchTest). python tools/build.py test --only test_quality */
#include "quality.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("FAIL line %d: %s = %lld, want %lld\n", __LINE__, #got, g_, w_); failures++; } } while (0)
#define CHECKS(got, want) do { const char *g_ = (got), *w_ = (want); \
    if (strcmp(g_, w_)) { printf("FAIL line %d: %s = [%s], want [%s]\n", __LINE__, #got, g_, w_); failures++; } } while (0)

/* app/src/test/resources/playlists/live_master.m3u8 of the Android app (anonymised by its authors, kept verbatim but
 * for the long TWITCH-INFO line) */
static const char MASTER[] =
    "#EXTM3U\n"
    "#EXT-X-TWITCH-INFO:NODE=\"x\",MANIFEST-NODE-TYPE=\"weaver_cluster\",SUPPRESS=\"true\",B=\"false\",E=\"x7d1991c775\"\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"chunked\",NAME=\"1080p60 (source)\",AUTOSELECT=YES,DEFAULT=YES\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=9006343,RESOLUTION=1920x1080,CODECS=\"avc1.64002A,mp4a.40.2\",VIDEO=\"chunked\",FRAME-RATE=60.000\n"
    "https://euc13.playlist.ttvnw.net/v1/playlist/xd1811a7fc1.m3u8\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"720p60\",NAME=\"720p60\",AUTOSELECT=YES,DEFAULT=YES\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=3422999,RESOLUTION=1280x720,CODECS=\"avc1.4D401F,mp4a.40.2\",VIDEO=\"720p60\",FRAME-RATE=60.000\n"
    "https://euc13.playlist.ttvnw.net/v1/playlist/x03eda5ec34.m3u8\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"480p30\",NAME=\"480p\",AUTOSELECT=YES,DEFAULT=YES\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=1427999,RESOLUTION=852x480,CODECS=\"avc1.4D401F,mp4a.40.2\",VIDEO=\"480p30\",FRAME-RATE=30.000\n"
    "https://euc13.playlist.ttvnw.net/v1/playlist/x9abe600f0e.m3u8\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"360p30\",NAME=\"360p\",AUTOSELECT=YES,DEFAULT=YES\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=630000,RESOLUTION=640x360,CODECS=\"avc1.4D401F,mp4a.40.2\",VIDEO=\"360p30\",FRAME-RATE=30.000\n"
    "https://euc13.playlist.ttvnw.net/v1/playlist/x359e2f65e6.m3u8\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"160p30\",NAME=\"160p\",AUTOSELECT=YES,DEFAULT=YES\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=230000,RESOLUTION=284x160,CODECS=\"avc1.4D401F,mp4a.40.2\",VIDEO=\"160p30\",FRAME-RATE=30.000\n"
    "https://euc13.playlist.ttvnw.net/v1/playlist/xfca1ba548b.m3u8\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"audio_only\",NAME=\"audio_only\",AUTOSELECT=NO,DEFAULT=NO\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=160000,CODECS=\"mp4a.40.2\",VIDEO=\"audio_only\"\n"
    "https://euc13.playlist.ttvnw.net/v1/playlist/x43ac98abbd.m3u8\n";

/* Twitch's older order (audio only in the middle), a 1440p source, a premium entry and CRLF line ends */
static const char MASTER2[] =
    "#EXTM3U\r\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"chunked\",NAME=\"1440p60 (source)\",AUTOSELECT=YES,DEFAULT=YES\r\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=12000000,RESOLUTION=2560x1440,VIDEO=\"chunked\",FRAME-RATE=60.000\r\n"
    "https://a.example/1440.m3u8\r\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"audio_only\",NAME=\"audio_only\",AUTOSELECT=NO,DEFAULT=NO\r\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=160000,CODECS=\"mp4a.40.2\",VIDEO=\"audio_only\"\r\n"
    "https://a.example/audio.m3u8\r\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"1080p60\",NAME=\"1080p60\",AUTOSELECT=YES,DEFAULT=YES\r\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=6000000,RESOLUTION=1920x1080,VIDEO=\"1080p60\",FRAME-RATE=60.000\r\n"
    "https://a.example/1080p60.m3u8\r\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"1080p30\",NAME=\"1080p30\",AUTOSELECT=YES,DEFAULT=YES\r\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=4500000,RESOLUTION=1920x1080,VIDEO=\"1080p30\",FRAME-RATE=30.000\r\n"
    "https://a.example/1080p30.m3u8\r\n"
    "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"720p30\",NAME=\"720p30\",AUTOSELECT=YES,DEFAULT=YES\r\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=1280x720,VIDEO=\"720p30\",FRAME-RATE=30.000\r\n"
    "PREMIUM_CONTENT\r\n";

int main(void)
{
    QVariant q[QUALITY_MAX];

    /* allLevelsFromTheMaster */
    int n = quality_from_master(MASTER, "https://master.example/x.m3u8", q, QUALITY_MAX);
    CHECK_EQ(n, 7);
    const char *names[] = { "Auto", "1080p60 (source)", "720p60", "480p", "360p", "160p", "audio_only" };
    for (int i = 0; i < 7 && i < n; i++) CHECKS(q[i].name, names[i]);
    CHECKS(q[0].url, "https://master.example/x.m3u8");
    for (int i = 1; i < n; i++) CHECK(!strncmp(q[i].url, "https://", 8) && strstr(q[i].url, ".m3u8"));
    CHECKS(q[2].url, "https://euc13.playlist.ttvnw.net/v1/playlist/x03eda5ec34.m3u8");
    CHECK_EQ(q[1].height, 1080);
    CHECK_EQ(q[1].fps, 60);
    CHECK_EQ(q[1].bandwidth, 9006343);
    CHECK_EQ(q[3].height, 480);
    CHECK_EQ(q[3].fps, 30);
    CHECK(q[6].audio_only && q[6].height == 0);
    CHECK(!q[1].audio_only);

    /* emptyMasterOnlyAuto */
    CHECK_EQ(quality_from_master("", "https://m", q, QUALITY_MAX), 1);
    CHECK_EQ(quality_from_master(NULL, "https://m", q, QUALITY_MAX), 1);
    CHECKS(q[0].name, "Auto");
    CHECKS(q[0].url, "https://m");

    /* the cap of the setting (QualityController.applyPreference) */
    CHECK_EQ(quality_cap(0), 1080);
    CHECK_EQ(quality_cap(1), 1080);
    CHECK_EQ(quality_cap(2), 720);
    CHECK_EQ(quality_cap(3), 480);
    CHECK_EQ(quality_cap(4), 1080);
    CHECK_EQ(quality_cap(-7), 1080);

    /* the highest variant within the cap */
    n = quality_from_master(MASTER, "https://master.example/x.m3u8", q, QUALITY_MAX);
    CHECKS(q[quality_pick(q, n, 1080)].name, "1080p60 (source)");
    CHECKS(q[quality_pick(q, n, 720)].name, "720p60");
    CHECKS(q[quality_pick(q, n, 480)].name, "480p");
    CHECKS(q[quality_pick(q, n, 0)].name, "1080p60 (source)");
    CHECKS(q[quality_pick(q, n, -1)].name, "audio_only");
    CHECKS(q[quality_pick(q, n, 100)].name, "160p");          /* nothing within: the smallest picture */
    CHECK_EQ(quality_pick(q, 1, 1080), -1);                    /* only "Auto" */

    /* 1440p source, audio only moved to the end, premium skipped, two 1080 variants: the higher bitrate */
    n = quality_from_master(MASTER2, "https://m2", q, QUALITY_MAX);
    CHECK_EQ(n, 5);
    const char *names2[] = { "Auto", "1440p60 (source)", "1080p60", "1080p30", "audio_only" };
    for (int i = 0; i < 5 && i < n; i++) CHECKS(q[i].name, names2[i]);
    CHECKS(q[quality_pick(q, n, 1080)].name, "1080p60");     /* the 1440p source is above the cap (Android: same) */
    CHECKS(q[quality_pick(q, n, 0)].name, "1440p60 (source)");
    CHECKS(q[quality_pick(q, n, 720)].name, "1080p30");       /* 720p30 had no URL; nothing within: smallest */
    CHECKS(q[quality_pick(q, n, -1)].name, "audio_only");
    /* audio only asked, none there: the smallest picture */
    n = quality_from_master(MASTER, "https://m", q, 6);
    CHECK_EQ(n, 6);
    CHECKS(q[quality_pick(q, n, -1)].name, "160p");

    /* QualityMatch.parse */
    int h, f;
    CHECK(quality_parse_name("1080p60 (source)", &h, &f) && h == 1080 && f == 60);
    CHECK(quality_parse_name("480p", &h, &f) && h == 480 && f == 30);
    CHECK(quality_parse_name("720p30", &h, &f) && h == 720 && f == 30);
    CHECK(quality_parse_name("1440p120", &h, &f) && h == 1440 && f == 120);
    CHECK(quality_parse_name("x12345p6", &h, &f) && h == 2345 && f == 30);
    CHECK(!quality_parse_name("Auto", &h, &f) && h == 0);
    CHECK(!quality_parse_name("audio_only", &h, &f));
    CHECK(!quality_parse_name(NULL, &h, &f));

    /* QualityMatch.displayName / isAudioOnly */
    char out[64];
    quality_display_name("1080p60 (source)", "Quelle", "Nur Audio", out, sizeof out);
    CHECKS(out, "1080p60 (Quelle)");
    quality_display_name("1080p60 (SOURCE)", "source", "Audio only", out, sizeof out);
    CHECKS(out, "1080p60 (source)");
    quality_display_name("audio_only", "source", "Audio only", out, sizeof out);
    CHECKS(out, "Audio only");
    quality_display_name("Audio Only", "source", "Nur Audio", out, sizeof out);
    CHECKS(out, "Nur Audio");
    quality_display_name("720p60", "source", "Audio only", out, sizeof out);
    CHECKS(out, "720p60");
    CHECK(quality_is_audio_only("AUDIO_ONLY"));
    CHECK(!quality_is_audio_only("audio"));
    CHECK(!quality_is_audio_only(NULL));

    /* the item's cap */
    quality_set_current(720);
    CHECK_EQ(quality_current(), 720);
    quality_set_current(-1);
    CHECK_EQ(quality_current(), -1);

    if (failures) { printf("test_quality: %d failure(s)\n", failures); return 1; }
    printf("test_quality: ok\n");
    return 0;
}
