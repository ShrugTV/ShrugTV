/* LINK: clock.c playerr.c */
/* Tests for the pure helpers of src/sys/media_windows.c: the live start index and mpv's time 0,
 * the local server's status lines and the failure text the Windows player leaves for playerr.c.
 * python tools/build.py test --only test_media_windows
 * The mpv log lines are FFmpeg's and mpv's own wording (http.c "HTTP error %d %s", hls.c "Failed to open segment",
 * stream.c "Failed to open"); a real 403 from Twitch through the Windows app was not captured [assumption]. */
#define SDL_MAIN_HANDLED                 /* media_windows.h pulls in SDL.h; this test has its own main */
#include "media_windows.h"
#include "playerr.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;

Uint32 SDL_GetTicks(void) { return 0; }    /* clock.c; tests do not link SDL */

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static PerrCause cause_of(const char *what, const char *line, int live)
{
    char t[200];
    mpvw_error_text(what, line, t, sizeof t);
    return perr_classify(t, live);
}

int main(void)
{
    /* the lead: low latency 2 segments, otherwise FFmpeg's default 3, never further back */
    CHECK(mpvw_lead_index(2) == -2);
    CHECK(mpvw_lead_index(4) == -3);
    CHECK(mpvw_lead_index(0) == -1);

    /* mpv's time 0: the date of the segment FFmpeg starts with */
    static const char pl[] =
        "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:10\n"
        "#EXT-X-PROGRAM-DATE-TIME:2026-12-20T10:00:00.000Z\n#EXTINF:2.000,\na.ts\n"
        "#EXT-X-PROGRAM-DATE-TIME:2026-12-20T10:00:02.000Z\n#EXTINF:2.000,\nb.ts\n"
        "#EXT-X-PROGRAM-DATE-TIME:2026-12-20T10:00:04.000Z\n#EXTINF:2.000,\nc.ts\n"
        "#EXTINF:2.000,\nd.ts\n"                      /* no date of its own: 10:00:06 */
        "#EXT-X-PROGRAM-DATE-TIME:2026-12-20T10:00:08.000Z\n#EXTINF:2.000,\ne.ts\n";
    double base = mpvw_start_pdt(pl, 1) - 8;          /* e */
    CHECK(base > 1.7e9);
    CHECK(fabs(mpvw_start_pdt(pl, 2) - (base + 6)) < 1e-6);    /* d */
    CHECK(fabs(mpvw_start_pdt(pl, 3) - (base + 4)) < 1e-6);    /* c */
    CHECK(fabs(mpvw_start_pdt(pl, 4) - (base + 4)) < 1e-6);    /* lead 4 starts like 3 */
    static const char two[] =
        "#EXT-X-PROGRAM-DATE-TIME:2026-12-20T10:00:00.000Z\n#EXTINF:2.000,\na.ts\n#EXTINF:2.000,\nb.ts\n";
    CHECK(fabs(mpvw_start_pdt(two, 3) - (base + 0)) < 1e-6);   /* fewer segments: FFmpeg starts at the first */
    CHECK(fabs(mpvw_start_pdt(two, 2) - (base + 0)) < 1e-6);
    CHECK(fabs(mpvw_start_pdt(two, 1) - (base + 2)) < 1e-6);
    CHECK(mpvw_start_pdt("#EXTM3U\n", 2) == 0);

    /* the local server's answer to Twitch's */
    CHECK(!strcmp(mpvw_bridge_status(403, 1), "403 Forbidden"));
    CHECK(!strcmp(mpvw_bridge_status(401, 1), "401 Unauthorized"));
    CHECK(!strcmp(mpvw_bridge_status(410, 1), "410 Gone"));
    CHECK(!strcmp(mpvw_bridge_status(404, 1), "404 Not Found"));
    CHECK(!strcmp(mpvw_bridge_status(500, 1), "502 Bad Gateway"));
    CHECK(!strcmp(mpvw_bridge_status(0, 0), "504 Gateway Timeout"));

    /* which log lines name a cause */
    CHECK(mpvw_cause_line("http: HTTP error 403 Forbidden\n"));
    CHECK(mpvw_cause_line("Failed to open https://example.invalid/x.m3u8?token=abc.\n"));
    CHECK(mpvw_cause_line("hls: Failed to open segment 1234 of playlist 0\n"));
    CHECK(mpvw_cause_line("Failed to initialize a decoder for codec 'av1'.\n"));
    CHECK(mpvw_cause_line("tcp: Connection timed out\n"));
    CHECK(!mpvw_cause_line("Using hardware decoding (d3d11va).\n"));
    CHECK(!mpvw_cause_line("Audio device underrun detected.\n"));
    CHECK(!mpvw_cause_line(NULL));

    /* a refused certificate: the shipped libmpv's line (2026-12-22) and OpenSSL's with its texts */
    CHECK(mpvw_cert_line("tls: error:0A000086:lib(20)::reason(134)\n"));
    CHECK(mpvw_cert_line("tls: error:0A000086:SSL routines::certificate verify failed\n"));
    CHECK(!mpvw_cert_line("tls: error:0A000126:lib(20)::reason(294)\n"));      /* unexpected end: no verdict on it */
    CHECK(!mpvw_cert_line("Failed to open https://example.invalid/x.\n"));
    CHECK(!mpvw_cert_line(NULL));

    /* what the picture thread does: a new frame is always taken from mpv, drawn if somebody sees it */
    CHECK(mpvw_pic_plan(1, 0, 1, 0, 16, 0) == PIC_DRAW);
    CHECK(mpvw_pic_plan(0, 0, 1, 0, 16, 0) == PIC_NONE);       /* woken for nothing */
    CHECK(mpvw_pic_plan(1, 0, 0, 0, 16, 0) == PIC_TAKE);       /* minimised, or no texture free */
    CHECK(mpvw_pic_plan(1, 1, 0, 0, 16, 0) == PIC_TAKE);
    CHECK(mpvw_pic_plan(0, 1, 0, 0, 16, 0) == PIC_NONE);
    CHECK(mpvw_pic_plan(0, 1, 1, 0, 0, 0) == PIC_DRAW);        /* back in sight, another size: at once */
    CHECK(mpvw_pic_plan(1, 0, 1, 1, 16, 0) == PIC_TAKE);       /* the last one was slow, the UI waits */
    CHECK(mpvw_pic_plan(1, 1, 1, 1, 16, 0) == PIC_DRAW);
    CHECK(mpvw_pic_plan(1, 0, 1, 0, 249, 250) == PIC_TAKE);    /* the warm neighbour: four a second */
    CHECK(mpvw_pic_plan(1, 0, 1, 0, 250, 250) == PIC_DRAW);
    /* slow: over 30 ms, but never what the screen's own refresh explains */
    CHECK(mpvw_pic_slow_ms(144) == 30);
    CHECK(mpvw_pic_slow_ms(0) == 30);
    CHECK(mpvw_pic_slow_ms(60) == 41);
    CHECK(mpvw_pic_slow_ms(30) == 83);

    /* the failure text: the URL (token) cut out, "HTTP <n>" for playerr.c */
    char t[200];
    mpvw_error_text("loading failed", "Failed to open https://usher.example.invalid/a.m3u8?sig=1&token=SECRET.\n", t, sizeof t);
    CHECK(!strstr(t, "SECRET") && !strstr(t, "usher") && strstr(t, "<url>"));
    CHECK(!strcmp(t, "mpv: loading failed (Failed to open <url>)"));
    mpvw_error_text("loading failed", "", t, sizeof t);
    CHECK(!strcmp(t, "mpv: loading failed"));
    mpvw_error_text("loading failed", NULL, t, sizeof t);
    CHECK(!strcmp(t, "mpv: loading failed"));
    mpvw_error_text("loading failed", "http: HTTP error 403 Forbidden\n", t, sizeof t);
    CHECK(!strcmp(t, "mpv: loading failed (http: HTTP 403 Forbidden)"));

    /* and the cause the error card shows for them */
    CHECK(cause_of("loading failed", "http: HTTP error 403 Forbidden\n", 1) == PERR_REFUSED);
    CHECK(cause_of("loading failed", "http: HTTP error 401 Unauthorized\n", 1) == PERR_REFUSED);
    CHECK(cause_of("loading failed", "http: HTTP error 404 Not Found\n", 1) == PERR_OFFLINE);
    CHECK(cause_of("loading failed", "http: HTTP error 404 Not Found\n", 0) == PERR_GONE);
    CHECK(cause_of("loading failed", "http: HTTP error 504 Gateway Timeout\n", 1) == PERR_NETWORK);
    CHECK(cause_of("loading failed", "tcp: Connection timed out\n", 1) == PERR_NETWORK);
    CHECK(cause_of("loading failed", "Failed to initialize a decoder for codec 'av1'.\n", 1) == PERR_DECODER);
    CHECK(cause_of("loading failed", "certificate refused", 1) == PERR_GENERIC);
    CHECK(cause_of("loading failed", "", 1) == PERR_GENERIC);

    if (failures) return 1;
    printf("test_media_windows: all passed\n");
    return 0;
}
