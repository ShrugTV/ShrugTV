/* Tests of the playback URLs (src/twitch/tw_playback.c). LINK: sj.c
 * The GQL exchange is replaced by a fake that records the body and answers a canned JSON. */
#include "twitch.h"
#include "tapi.h"
#include "log.h"
#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static char last_body[1024];
static const char *answer;

void buf_free(Buf *b) { free(b->data); memset(b, 0, sizeof *b); }
void log_write(int l, const char *tag, const char *fmt, ...) { (void)l; (void)tag; (void)fmt; }
/* account.c's encoder, as far as these tokens need it */
void tw__form_enc(const char *s, char *out, size_t n)
{
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) out[i] = s[i] == ' ' ? '+' : s[i];
    out[i] = 0;
}

int tapi__gql_raw(const void *opts, const char *body, Buf *out)
{
    (void)opts;
    memset(out, 0, sizeof *out);
    snprintf(last_body, sizeof last_body, "%s", body);
    if (!answer) return -1;
    out->data = strdup(answer);
    out->len = strlen(answer);
    out->status = 200;
    return 0;
}

static const char VOD_TOKEN[] =
    "{\"data\":{\"videoPlaybackAccessToken\":{\"value\":\"{\\\"vod_id\\\":123,\\\"a\\\":\\\"b c\\\"}\","
    "\"signature\":\"deadbeef\"}},\"extensions\":{}}";

static const char CLIP_TOKEN[] =
    "{\"data\":{\"clip\":{\"videoQualities\":["
    "{\"frameRate\":30,\"quality\":\"360\",\"sourceURL\":\"https://c/360.mp4\"},"
    "{\"frameRate\":60,\"quality\":\"1080\",\"sourceURL\":\"https://c/1080.mp4\"},"
    "{\"frameRate\":30,\"quality\":\"1080\",\"sourceURL\":\"https://c/1080-30.mp4\"},"
    "{\"frameRate\":60,\"quality\":\"720\",\"sourceURL\":\"https://c/720.mp4\"}],"
    "\"playbackAccessToken\":{\"signature\":\"5ig\",\"value\":\"{\\\"clip_uri\\\":\\\"\\\"}\"}}}}";

int main(void)
{
    char buf[2048];
    /* VOD: token and signature URL-encoded into the usher URL */
    CHECK(tw__parse_vod_token(VOD_TOKEN, "123", buf, sizeof buf) == 0);
    CHECK(!strncmp(buf, "https://usher.ttvnw.net/vod/123.m3u8?", 37));
    /* PlaybackUrlResolver.buildVodPlaylistUrl: Android's order, type=any, p = 0..5 (player_vod-15) */
    CHECK(strstr(buf, "123.m3u8?player=twitchweb&&token=%7B%22vod_id%22%3A123%2C%22a%22%3A%22b%20c%22%7D&sig=deadbeef"
                      "&allow_audio_only=true&allow_source=true&playlist_include_framerate=true&type=any&p=") != NULL);
    {
        const char *p = strstr(buf, "&p=");
        CHECK(p && p[3] >= '0' && p[3] <= '5' && p[4] == 0);
    }
    CHECK(tw__parse_vod_token(VOD_TOKEN, "123", buf, 40) == -1);   /* too small: refused, not cut */
    CHECK(tw__parse_vod_token("{\"data\":{\"videoPlaybackAccessToken\":null}}", "1", buf, sizeof buf) == -1);

    /* Clip: 1080p60 beats 1080p30 and 720p60 */
    CHECK(tw__parse_clip_url(CLIP_TOKEN, buf, sizeof buf) == 0);
    CHECK(!strcmp(buf, "https://c/1080.mp4?sig=5ig&token=%7B%22clip_uri%22%3A%22%22%7D"));
    CHECK(tw__parse_clip_url("{\"data\":{\"clip\":null}}", buf, sizeof buf) == -1);

    answer = CLIP_TOKEN;
    CHECK(tw_clip_url("Slug-With_\"quote\"", buf, sizeof buf) == 0);
    CHECK(strstr(last_body, "clip(slug: \\\"Slug-With_quote\\\")") != NULL);
    answer = VOD_TOKEN;
    CHECK(tw_vod_url("v123", buf, sizeof buf) == 0 && strstr(buf, "/vod/123.m3u8?") != NULL);
    CHECK(strstr(last_body, "videoPlaybackAccessToken(id: \\\"123\\\"") != NULL);
    CHECK(strstr(last_body, "platform: \\\"android\\\"") && strstr(last_body, "playerType:\\\"mobile\\\""));
    {
        Sj *q = sj_parse(last_body);                 /* the \r\n of Android's query are JSON escapes, not raw bytes */
        CHECK(q && strstr(sj_str(q, "query"), "\r\n  videoPlaybackAccessToken"));
        sj_free(q);
    }
    /* no answer at all (status 0): -2, the error card says "no connection" */
    answer = NULL;
    CHECK(tw_vod_url("123", buf, sizeof buf) == -2 && tw_vod_url("", buf, sizeof buf) == -1);
    CHECK(tw_clip_url("slug", buf, sizeof buf) == -2);
    CHECK(tw_playback_url("Some_Login", buf, sizeof buf) == -2 && strstr(last_body, "\\\"some_login\\\""));
    /* an answer without a token: -1 */
    answer = "{\"errors\":[{\"message\":\"service error\"}],\"data\":{\"streamPlaybackAccessToken\":null}}";
    CHECK(tw_playback_url("Some_Login", buf, sizeof buf) == -1);
    CHECK(tw_vod_url("123", buf, sizeof buf) == -1);
    answer = "{\"data\":{\"streamPlaybackAccessToken\":{\"value\":\"a b\",\"signature\":\"5ig\"}}}";
    CHECK(tw_playback_url("Some_Login", buf, sizeof buf) == 0);
    CHECK(strstr(buf, "/api/channel/hls/some_login.m3u8?") && strstr(buf, "&&token=a+b&sig=5ig"));

    printf("test_tw_playback: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
