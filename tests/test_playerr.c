/* Tests for src/play/playerr.c: the failure texts the start path and the media layers leave
 * behind, classified into the error card's cause and action. python tools/build.py test --only test_playerr
 * The texts are the ones the code writes (playstart.c, media_desktop.c, media_webos.c, ShrugPlayer.java: Media3's
 * getErrorCodeName). usher's refusal bodies follow its JSON form; geo block and subscriber codes were not captured
 * from a real refusal yet [assumption]. */
#include "playerr.h"
#include "strings_ids.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CAUSE(why, live, want) do { PerrCause g_ = perr_classify(why, live); if (g_ != (want)) { \
    printf("FAIL line %d: \"%s\" -> %s, want %s\n", __LINE__, why, perr_name(g_), perr_name(want)); failures++; } \
} while (0)

int main(void)
{
    /* nothing failed */
    CAUSE("", 1, PERR_NONE);
    CHECK(perr_classify(NULL, 0) == PERR_NONE);
    CHECK(perr_text(PERR_NONE) == -1 && !strcmp(perr_name(PERR_NONE), ""));

    /* the start path's own texts */
    CAUSE("no network", 1, PERR_NETWORK);
    CAUSE("token refused", 1, PERR_REFUSED);
    CAUSE("Channel offline", 1, PERR_OFFLINE);
    CAUSE("Playback failed", 1, PERR_GENERIC);
    CAUSE("Playback stalled (buffering)", 1, PERR_SLOW);
    CAUSE("Playback stalled (frozen)", 0, PERR_SLOW);
    CAUSE("master HTTP 403", 1, PERR_REFUSED);
    CAUSE("master HTTP 401", 1, PERR_REFUSED);
    CAUSE("master HTTP 403 content_geoblocked", 1, PERR_GEO);
    CAUSE("master HTTP 403 unauthorized_entitlements", 1, PERR_SUBS);
    CAUSE("master HTTP 403 vod_manifest_restricted", 0, PERR_SUBS);
    CAUSE("master HTTP 403 restricted_content", 0, PERR_RESTRICTED);
    CAUSE("master HTTP 404", 0, PERR_GONE);           /* a recording that was deleted */
    CAUSE("mpv: loading failed (HTTP 410)", 0, PERR_GONE);   /* the Windows bridge passes Gone on */
    CAUSE("mpv: loading failed (HTTP 410)", 1, PERR_OFFLINE);
    CAUSE("master HTTP 404", 1, PERR_OFFLINE);
    CAUSE("master HTTP 503", 1, PERR_GENERIC);

    /* the PC engine (media_desktop.c) and Android (ShrugPlayer.java: "usher HTTP <status>") */
    CAUSE("usher HTTP 0", 1, PERR_NETWORK);
    CAUSE("usher HTTP 404", 1, PERR_OFFLINE);
    CAUSE("usher HTTP 403 content_geoblocked", 1, PERR_GEO);
    CAUSE("simulated error", 1, PERR_GENERIC);
    CAUSE("ERROR_CODE_IO_NETWORK_CONNECTION_FAILED: Unable to connect to https://usher.ttvnw.net/", 1, PERR_NETWORK);
    CAUSE("ERROR_CODE_IO_NETWORK_CONNECTION_TIMEOUT", 0, PERR_NETWORK);
    CAUSE("ERROR_CODE_BEHIND_LIVE_WINDOW: Source error", 1, PERR_SLOW);
    CAUSE("ERROR_CODE_DECODER_INIT_FAILED: Decoder init failed: c2.amlogic.hevc.decoder", 1, PERR_DECODER);
    CAUSE("ERROR_CODE_DECODING_FORMAT_EXCEEDS_CAPABILITIES", 1, PERR_DECODER);
    CAUSE("ERROR_CODE_DECODING_FORMAT_UNSUPPORTED", 0, PERR_DECODER);
    CAUSE("ERROR_CODE_IO_BAD_HTTP_STATUS: Response code: 404", 0, PERR_GONE);
    CAUSE("ERROR_CODE_PARSING_MANIFEST_MALFORMED", 1, PERR_GENERIC);

    /* the TV (media_webos.c): no luna, a load refused, the pipeline's error with code and text */
    CAUSE("no luna connection", 1, PERR_NETWORK);
    CAUSE("load refused", 1, PERR_GENERIC);
    CAUSE("playback error 0 ", 1, PERR_GENERIC);
    CAUSE("playback error 7 video codec not supported", 1, PERR_DECODER);
    CAUSE("the TV does not start this stream", 1, PERR_DEVICE);     /* no picture after three loads (#671) */
    CAUSE("the TV does not start this stream", 0, PERR_DEVICE);
    CAUSE("TS stream without FFmpeg", 1, PERR_LIB);

    /* every cause has a sentence and a name */
    for (int c = PERR_GENERIC; c < PERR__N; c++) {
        CHECK(perr_text((PerrCause)c) >= 0 && perr_text((PerrCause)c) < S__N);
        CHECK(perr_name((PerrCause)c)[0] != 0);
    }
    CHECK(!strcmp(perr_name(PERR_GEO), "geo") && !strcmp(perr_name(PERR_NETWORK), "network"));

    /* OK's action */
    CHECK(perr_action(PERR_NETWORK, 720, 0) == PERR_ACT_RETRY);
    CHECK(perr_action(PERR_REFUSED, 720, 0) == PERR_ACT_RETRY);
    CHECK(perr_action(PERR_GENERIC, 720, 0) == PERR_ACT_RETRY);
    CHECK(perr_action(PERR_GEO, 720, 1) == PERR_ACT_BACK);
    CHECK(perr_action(PERR_SUBS, 720, 1) == PERR_ACT_BACK);
    CHECK(perr_action(PERR_RESTRICTED, 720, 0) == PERR_ACT_BACK);
    CHECK(perr_action(PERR_GONE, 720, 0) == PERR_ACT_BACK);
    CHECK(perr_action(PERR_OFFLINE, 0, 1) == PERR_ACT_LAST_VOD);
    CHECK(perr_action(PERR_OFFLINE, 0, 0) == PERR_ACT_RETRY);
    CHECK(perr_action(PERR_SLOW, 480, 0) == PERR_ACT_LOWER);
    CHECK(perr_action(PERR_SLOW, 0, 0) == PERR_ACT_RETRY);      /* the lowest already */
    CHECK(perr_action(PERR_DECODER, 720, 0) == PERR_ACT_LOWER);
    CHECK(perr_action(PERR_DECODER, 0, 0) == PERR_ACT_RETRY);
    CHECK(perr_action(PERR_DEVICE, 720, 0) == PERR_ACT_LOWER);
    CHECK(perr_action(PERR_DEVICE, 0, 0) == PERR_ACT_RETRY);

    /* the next channel is offered only where nothing on this channel helps */
    CHECK(!perr_suggest_next(PERR_NETWORK) && !perr_suggest_next(PERR_SLOW) && !perr_suggest_next(PERR_DECODER));
    CHECK(!perr_suggest_next(PERR_DEVICE));
    CHECK(!perr_suggest_next(PERR_LIB) && perr_action(PERR_LIB, 720, 1) == PERR_ACT_BACK);
    CHECK(perr_suggest_next(PERR_GEO) && perr_suggest_next(PERR_GENERIC) && perr_suggest_next(PERR_REFUSED));

    /* the lower cap: the master's heights first, else the ladder */
    {
        int h[] = { 0, 1080, 720, 480, 360, 160, -1 };   /* Auto, ..., audio only */
        CHECK(perr_lower_cap(1080, h, 7) == 720);
        CHECK(perr_lower_cap(720, h, 7) == 480);
        CHECK(perr_lower_cap(160, h, 7) == 0);
        CHECK(perr_lower_cap(0, h, 7) == 1080);          /* no cap: below the best is the best one */
        CHECK(perr_lower_cap(-1, h, 7) == 0);            /* audio only */
        int g[] = { 0, 936, 648, 432 };                  /* odd heights of a 1664x936 source */
        CHECK(perr_lower_cap(1080, g, 4) == 936);
        CHECK(perr_lower_cap(936, g, 4) == 648);
        CHECK(perr_lower_cap(432, g, 4) == 360);         /* nothing below in the list: the ladder */
        CHECK(perr_lower_cap(1080, NULL, 0) == 720);
        CHECK(perr_lower_cap(480, NULL, 0) == 360);
        CHECK(perr_lower_cap(360, NULL, 0) == 160);
        CHECK(perr_lower_cap(100, NULL, 0) == 0);
    }

    /* usher's refusal body */
    {
        char code[48];
        perr_usher_code("[{\"url\":\"https://usher.ttvnw.net/api/channel/hls/x.m3u8\",\"error\":\"Content Restricted "
                        "In Region\",\"error_code\":\"content_geoblocked\",\"type\":\"error\"}]", code, sizeof code);
        CHECK(!strcmp(code, "content_geoblocked"));
        perr_usher_code("[{\"error_code\" : \"Unauthorized_Entitlements\"}]", code, sizeof code);
        CHECK(!strcmp(code, "unauthorized_entitlements"));
        perr_usher_code("{\"error_code\":\"a<b>c;rm -rf\"}", code, sizeof code);   /* only [a-z0-9_] */
        CHECK(!strcmp(code, "abcrmrf"));
        perr_usher_code("{\"error_code\":12000}", code, sizeof code);   /* not a string */
        CHECK(!strcmp(code, ""));
        perr_usher_code(NULL, code, sizeof code);
        CHECK(!strcmp(code, ""));
        perr_usher_code("", code, sizeof code);
        CHECK(!strcmp(code, ""));
        char small[5];
        perr_usher_code("{\"error_code\":\"content_geoblocked\"}", small, sizeof small);
        CHECK(!strcmp(small, "cont"));
    }

    printf("test_playerr: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
