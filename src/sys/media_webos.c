/* Video on the TV: com.webos.media over luna-service2, shown on an SDL exported window. Only in the webOS build. */
#include "captions.h"
#include "app.h"
#include "events.h"
#include "health.h"
#include "hlsbridge.h"
#include "jobs.h"
#include "media.h"
#include "log.h"
#include "net.h"
#include "netstat.h"
#include "playlist.h"
#include "quality.h"
#include "sj.h"

#include <SDL2/SDL.h>
#ifndef SHRUG_MEDIA_TEST                /* tests/test_media_webos.c includes this file with fakes of both */
#include <glib.h>
#include <luna-service2/lunaservice.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/*
 * webOS 5 and later: SDL creates an "exported window" (a video plane under the app's graphics), and
 * com.webos.media loads the HLS playlist into it with the window's id. The app draws transparent pixels where
 * the video shows. The payload follows the webOS media API ("load" with uri, type and option.windowId);
 * whether the C3 (webOS 23) takes it exactly like this is still to be checked on the TV.
 *
 * The control API of media.h v1 (P18, player_vod.md 13.1, player_live.md 22.3) uses calls and events of the public
 * webOS media API that are NOT measured on the C3 yet; each is marked [assumption] and logged like the existing
 * "media:" lines, so the TV session of P37 can confirm or correct it:
 *   pause / play / seek {"position":ms} / setPlayRate {"playRate":r,"audioOutput":true} / setVolume {"volume":pct};
 *   subscription events "currentTime" (ms), "sourceInfo" (duration in ms, the video size), "videoInfo",
 *   "bufferingStart", "paused", "endOfStream".
 * A start position is a seek once the load completed (an unknown "load" option could make the TV refuse the load).
 */

static LSHandle *ls;
static GMainLoop *loop;
static char app[128];
static char window_id[64];
static char media_id[128];
static char error_text[160];
static int state = MEDIA_IDLE;
static unsigned generation;
/* A zap waits for the old pipeline's unload: loading at once left the new one at 10 % buffer for good, the decoder
 * still taken by the old one (measured on the C3, 2026-11-30). */
static char pending_url[4400];
static long pending_start = -1;
static Uint32 unload_sent_at;
static int unloading;
/* The stream loaded last, when, and how often it was loaded again because it did not start */
static char loaded_url[4400];
static Uint32 load_sent_at;
static int reloads;
/* A start the TV never answers with "playing" is loaded again after START_WAIT_MS, START_RELOADS times at most;
 * NO_START_MS after the last of them it has failed (it loaded for good before). playstart.c then
 * starts it twice more with a fresh token, 2 s and 4 s later: these two starts get one load each. */
#define START_WAIT_MS 5000u
#define START_RELOADS 2
#define NO_START_MS 10000u
#define NO_LIB_MS 8000              /* the one try of a TS stream without FFmpeg */
#define RETRY_START_MS 8000u
static int gave_up_n;               /* starts in a row that failed this way */
static Uint32 gave_up_at;
static int load_done;               /* this load's "loadCompleted" came: from here on a seek works */

/* Near the end of a recording that still grows a start can hang: seekDone, then only bufferingStart (2026-12-21, 8.4 s
 * until the picture; presumably the segment behind it is not listed yet). Starts and seeks there stay GROW_END_MS
 * before the listed end; one that hangs all the same is loaded again GROW_SEEK_WAIT_MS after its seek went out, two
 * segments earlier. */
#define GROW_END_MS 30000L
#define GROW_NEAR_MS 90000L         /* this close to the listed end is "near" */
#define GROW_BACK_MS 20000L
#define GROW_SEEK_WAIT_MS 2500u
static long asked_ms = -1;          /* where the caller wants the recording to start */
static int start_moved;             /* it starts earlier on purpose: the caller's correction back is no new seek */
static int start_near_end;
static Uint32 start_seek_at;        /* the start's seek went out then (0 = not yet) */

/* After "bufferingEnd" the TV sometimes swallows the "play": five times in the logs of ten days the picture stood for
 * 12 s until the stall watch loaded the stream again, with the network fine. Without a "playing"
 * within PLAY_WAIT_MS the play goes out again, PLAY_TRIES times, the last one after a pause (a pipeline that believes
 * it plays may ignore a plain one). When that did not help either, play_lost lets the stall watch reload sooner. */
#define PLAY_WAIT_MS 700u
#define PLAY_TRIES 3
static int play_waits;              /* a play after bufferingEnd is out, "playing" has not come */
static int play_tries;
static Uint32 play_sent_at;
static int play_lost;
static Uint32 rebuffer_at;          /* the running rebuffer began then (0 = none), for its log line */

/* control state (P18) */
static int is_live = 1;             /* media_play: live; media_play_at: a recording or clip */
static int user_paused;             /* the "play" repeats of the load path must not undo a pause */
static int ever_played;             /* this load reached "playing" once (a later bufferingStart is a rebuffer) */
static long start_at = -1;          /* seek here once the load completed */
static long ev_pos = -1;            /* last "currentTime" (ms) */
static Uint32 ev_pos_at;
static long seek_target = -1;       /* reported as the position until an event reaches it (player_vod 4.5) */
static long dur_ms = -1;
static float rate = 1.0f;
static int volume = 100;
static int muted;                   /* the preview on the pages */
static int slot2 = -1;              /* the bridge slot of the second video: main's stop and play leave it alone */
static Rectf window = { 0, 0, SCREEN_W, SCREEN_H };
static int video_w, video_h;
static double video_fps;
static int bridge_slot = -1;        /* the bridge slot the loaded URL comes from, -1 direct */
static long range_left_ms = -1;     /* last bufferRange.remainingTime (whole seconds from the TV) */
static long range_at_s = -1;        /* its beginTime: where the TV plays; it moves on when the picture runs */
/* A recording through the bridge's remux: the TV sees a stream from the segment that holds the
 * start, so positions are offset by vod_base_s; a seek starts the bridge anew there (worker) and loads its stream */
static int vod_bridge;
static double vod_base_s;
static long vod_total_ms = -1;
static long vod_seek_ms = -1;       /* reported as the position until the new stream plays */
static unsigned vod_seek_gen;
static int vod_seek_busy;

static void fail(const char *what)
{
    snprintf(error_text, sizeof error_text, "%s", what);
    state = MEDIA_ERROR;
    fprintf(stderr, "media: %s\n", what);
}

void media_force_error(const char *why) { fail(why && why[0] ? why : "error"); }

static Uint32 ticks_set(void) { Uint32 t = SDL_GetTicks(); return t ? t : 1; }   /* 0 means "none" in the marks above */

/* The latest place a start or seek may go to in the recording at url while its stream is live, -1 = anywhere */
static long grow_limit(const char *url)
{
    if (is_live || !bridge__vod_direct_growing(url)) return -1;
    double t = bridge__vod_direct_total(url);
    if (t <= 0) return -1;
    long l = (long)(t * 1000.0) - GROW_END_MS;
    return l > 0 ? l : 0;
}

/* The start of a load at ms (-1 = where the stream begins by itself), kept off the end of a growing recording */
static void set_start(const char *url, long ms)
{
    long l = grow_limit(url);
    start_at = ms > 0 ? ms : !is_live && bridge__vod_direct_growing(url) ? 0 : -1;
    if (l >= 0 && start_at > l) {
        fprintf(stderr, "media: start at %ld ms is %ld ms before the end of a growing recording, moved to %ld ms\n",
                start_at, l + GROW_END_MS - start_at, l);
        start_at = l;
    }
    start_near_end = l >= 0 && start_at > l - (GROW_NEAR_MS - GROW_END_MS);
    start_moved = start_at >= 0 && asked_ms - start_at > 2000;
}

static void play_wait_end(void) { play_waits = play_lost = 0; }

static void play_wait_start(void)
{
    if (!play_waits) play_tries = play_lost = 0;
    play_waits = 1;
    play_sent_at = SDL_GetTicks();
}

int media__play_lost(void) { return play_lost; }

/*
 * The app's lifecycle with the system: appinfo.json says nativeLifeCycleInterfaceVersion 2,
 * and an app that never calls registerApp is killed and started anew on every launch of its id (a channel start
 * from Home Assistant was a cold start with a new pid each time, measured on the C3 2026-12-10). Registered, the
 * running app gets {"event":"relaunch","parameters":{...}} and switches in place (EV_LAUNCH, launch.c), and
 * {"event":"close"} quits it through the normal way out (stores and position saved). Runs on the luna loop thread.
 */
static bool on_app_event(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h; (void)ctx;
    const char *p = LSMessageGetPayload(msg);
    if (!p) return true;
    Sj *o = sj_parse(p);
    const char *ev = o && o->type == SJ_OBJ ? sj_str(o, "event") : "";
    fprintf(stderr, "lifecycle: %s %.200s\n", ev[0] ? ev : "answer", p);
    if (!strcmp(ev, "relaunch")) {
        char *copy = strdup(p);
        if (copy) app_emit(EV_LAUNCH, 0, copy, free);
    } else if (!strcmp(ev, "close")) {
        app_quit();
    }
    sj_free(o);
    return true;
}

static void register_app(void)
{
    LSError err;
    LSErrorInit(&err);
    if (!LSCall(ls, "luna://com.webos.applicationManager/registerApp", "{}", on_app_event, NULL, NULL, &err)) {
        fprintf(stderr, "lifecycle: registerApp: %s\n", err.message ? err.message : "?");
        LSErrorFree(&err);
    }
}

/*
 * The network link for the status service (netstat.h): connectionmanager/getStatus with
 * subscribe answers at once and again on every change. isInternetConnectionAvailable false = offline at once, true =
 * one probe confirms it. The service is com.webos.service.connectionmanager on current webOS, com.palm.connectionmanager
 * on older ones; the second is asked when the first refuses. [Assumption: a native app may subscribe without an extra
 * permission; not yet measured on the C3, the answers are logged ("net" area, info) so the first run shows it.]
 */
static int conn_try;
static int conn_last = -1;

static void conn_subscribe(void);

static bool on_conn_status(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h; (void)ctx;
    const char *p = LSMessageGetPayload(msg);
    Sj *o = p ? sj_parse(p) : NULL;
    if (!o || o->type != SJ_OBJ || !sj_bool(o, "returnValue", 1)) {
        LOGAI(LA_NET, "netstat: connectionmanager (%d) refused: %.160s", conn_try, p ? p : "");
        sj_free(o);
        if (conn_try == 0) { conn_try = 1; conn_subscribe(); }
        return true;
    }
    int up = sj_bool(o, "isInternetConnectionAvailable", -1);
    sj_free(o);
    if (up < 0 || up == conn_last) return true;
    LOGAI(LA_NET, "netstat: connectionmanager says %s", up ? "connected" : "no internet");
    if (conn_last >= 0 || !up) netstat_link(up);   /* the first "connected" is no news */
    conn_last = up;
    return true;
}

static void conn_subscribe(void)
{
    static const char *const uri[] = { "luna://com.webos.service.connectionmanager/getStatus",
                                       "luna://com.palm.connectionmanager/getStatus" };
    LSError err;
    LSErrorInit(&err);
    if (!LSCall(ls, uri[conn_try], "{\"subscribe\":true}", on_conn_status, NULL, NULL, &err)) {
        LOGAI(LA_NET, "netstat: %s: %s", uri[conn_try], err.message ? err.message : "?");
        LSErrorFree(&err);
        if (conn_try == 0) { conn_try = 1; conn_subscribe(); }
    }
}

/*
 * Called before SDL_Init: SDL registers the app's own name with luna when it starts first ("a service name that
 * already exists"), and names below it are refused ("Invalid permissions"). An anonymous handle registers but
 * com.webos.media answers its load with "Message status unknown" (all measured on the C3, 2026-11-30).
 */
int media_init(const char *app_id)
{
    snprintf(app, sizeof app, "%s", app_id);
    loop = g_main_loop_new(NULL, FALSE);
    char names[3][160];
    snprintf(names[0], sizeof names[0], "%s", app_id);
    snprintf(names[1], sizeof names[1], "%s-media", app_id);
    names[2][0] = 0;
    for (int i = 0; i < 3; i++) {
        LSError err;
        LSErrorInit(&err);
        const char *name = names[i][0] ? names[i] : NULL;
        if (LSRegister(name, &ls, &err) && LSGmainAttach(ls, loop, &err)) {
            fprintf(stderr, "media: luna registered as %s\n", name ? name : "(anonymous)");
            if (i == 0) register_app();     /* only the app's own name may register its lifecycle */
            conn_subscribe();
            bridge_init();
            return 0;
        }
        fprintf(stderr, "media: luna register as %s failed: %s\n", name ? name : "(anonymous)",
                err.message ? err.message : "?");
        LSErrorFree(&err);
        ls = NULL;
    }
    return -1;
}


/* The payload with each URL shortened by net_log_url: a direct recording's URL carries a signed path
 * */
static void log_payload(const char *method, const char *payload)
{
    char out[512];
    size_t o = 0;
    const char *p = payload ? payload : "";
    while (*p && o + 1 < sizeof out) {
        if (!strncmp(p, "http", 4) && strstr(p, "://") && (size_t)(strstr(p, "://") - p) <= 5) {
            size_t e = strcspn(p, "\"\\ ");
            char u[512], lu[64];
            size_t k = e < sizeof u - 1 ? e : sizeof u - 1;
            memcpy(u, p, k);
            u[k] = 0;
            net_log_url(u, lu, sizeof lu);
            size_t l = strlen(lu);
            if (o + l + 1 >= sizeof out) break;
            memcpy(out + o, lu, l);
            o += l;
            p += e;
            continue;
        }
        out[o++] = *p++;
    }
    out[o] = 0;
    fprintf(stderr, "media: %s %s\n", method, out);
}
static void call_on(LSHandle *on, const char *method, const char *payload, LSFilterFunc cb, void *ctx)
{
    if (!on) { fail("no luna connection"); return; }
    char uri[96];
    snprintf(uri, sizeof uri, "luna://com.webos.media/%s", method);
    LSError err;
    LSErrorInit(&err);
    log_payload(method, payload);
    if (!LSCall(on, uri, payload, cb, ctx, NULL, &err)) {
        fprintf(stderr, "media: %s: %s\n", method, err.message ? err.message : "?");
        LSErrorFree(&err);
    }
}

static void call(const char *method, const char *payload, LSFilterFunc cb, void *ctx)
{
    call_on(ls, method, payload, cb, ctx);
}

static void call_media(const char *method, LSFilterFunc cb, void *ctx)
{
    char p[256];
    snprintf(p, sizeof p, "{\"mediaId\":\"%s\"}", media_id);
    call(method, p, cb, ctx);
}

/* A control call with one more member; the answer is only logged (P37 reads what the C3 says) */
static bool on_answer(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h;
    fprintf(stderr, "media: %s answer %.300s\n", (const char *)ctx, LSMessageGetPayload(msg));
    return true;
}

static void call_media_with(const char *method, const char *member)
{
    if (!media_id[0]) return;
    char p[320];
    if (member) snprintf(p, sizeof p, "{\"mediaId\":\"%s\",%s}", media_id, member);
    else snprintf(p, sizeof p, "{\"mediaId\":\"%s\"}", media_id);
    call(method, p, on_answer, (void *)method);
}

static void send_volume(void)
{
    char m[32];
    snprintf(m, sizeof m, "\"volume\":%d", muted ? 0 : volume);
    call_media_with("setVolume", m);
}

/* ---- position ---- */

static long now_pos(void)
{
    if (seek_target >= 0) return seek_target;
    if (ev_pos < 0) return -1;
    long p = ev_pos;
    /* between the events: interpolated with the play rate, so a 500 ms timeline moves smoothly */
    if (state == MEDIA_PLAYING) p += (long)((float)(SDL_GetTicks() - ev_pos_at) * rate);
    if (!is_live && !vod_bridge && dur_ms > 0 && p > dur_ms) p = dur_ms;   /* a remuxed recording: its sourceInfo length is no end */
    return p;
}

static void apply_window(void)
{
    if (!window_id[0]) return;
    SDL_Rect src = { 0, 0, SCREEN_W, SCREEN_H };
    SDL_Rect dst = { (int)(window.x + 0.5f), (int)(window.y + 0.5f), (int)(window.w + 0.5f), (int)(window.h + 0.5f) };
    SDL_webOSSetExportedWindow(window_id, &src, &dst);
}

/* Duration and video size from "sourceInfo": the C3 names the list "programInfo", duration in ms (a clip 40000, a
 * recording fetched as HLS 0, the bridge's stream a number without meaning; those two have their own length) */
static void take_source_info(const Sj *si)
{
    const Sj *prog = sj_at(sj_get(si, "programInfo"), 0);
    if (!prog) prog = sj_at(sj_get(si, "programs"), 0);
    long long d = sj_ll(prog, "duration", -1);
    if (d <= 0) d = sj_ll(si, "duration", -1);
    if (d > 0) dur_ms = (long)d;
    const Sj *vs = sj_at(sj_get(prog ? prog : si, "video_streams"), 0);
    if (vs) {
        video_w = (int)sj_ll(vs, "width", video_w);
        video_h = (int)sj_ll(vs, "height", video_h);
        video_fps = sj_dbl(vs, "frame_rate", video_fps);
    }
}

static bool on_event(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h;
    if ((unsigned)(uintptr_t)ctx != generation) return true;
    const char *p = LSMessageGetPayload(msg);
    Sj *o = sj_parse(p);
    int has_time = o && sj_has(o, "currentTime");
    /* currentTime and bufferRange come several times a second: not logged (90 % of a log) */
    if (!has_time && !(o && sj_has(o, "bufferRange"))) {
        int n = (int)strcspn(p, "\r\n");
        fprintf(stderr, "media: event %.*s\n", n < 300 ? n : 300, p);
    }
    int load_completed = o ? sj_has(o, "loadCompleted") : strstr(p, "loadCompleted") != NULL;
    int buffering_end = o ? sj_has(o, "bufferingEnd") : strstr(p, "bufferingEnd") != NULL;
    int buffering_start = o ? sj_has(o, "bufferingStart") : strstr(p, "bufferingStart") != NULL;
    int playing = o ? sj_has(o, "playing") : strstr(p, "\"playing\"") != NULL;
    int paused = o ? sj_has(o, "paused") : strstr(p, "\"paused\"") != NULL;
    int ended = o ? sj_has(o, "endOfStream") : strstr(p, "endOfStream") != NULL;
    int error = o ? sj_has(o, "error") && strstr(p, "errorCode") != NULL : strstr(p, "\"error\"") && strstr(p, "errorCode");
    /* A play sent before the load completed can be lost (seen with the bridge, which loads slower): repeat it, unless
     * the user paused meanwhile */
    if (load_completed) {
        load_done = 1;
        play_wait_end();
        if (start_at >= 0) {
            char m[48];
            snprintf(m, sizeof m, "\"position\":%ld", start_at);
            call_media_with("seek", m);
            seek_target = start_at;
            start_at = -1;
            start_seek_at = ticks_set();
        }
        if (rate != 1.0f && !vod_bridge) {
            char m[64];
            snprintf(m, sizeof m, "\"playRate\":%.2f,\"audioOutput\":true", (double)rate);
            call_media_with("setPlayRate", m);
        }
        if (volume != 100 || muted) send_volume();
        if (!user_paused) call_media("play", NULL, NULL);
        else if (vod_bridge) state = MEDIA_PAUSED;   /* a seek while paused stays paused, as on Android */
    }
    /* Seen on the C3: buffer full, "bufferingEnd", but no "playing" when the play came while it still buffered */
    if (buffering_end && rebuffer_at)
        fprintf(stderr, "media: rebuffer filled after %u ms, %ld ms buffered, the TV at %ld s\n",
                SDL_GetTicks() - rebuffer_at, range_left_ms, range_at_s);
    if (buffering_end && state != MEDIA_PLAYING && !user_paused) {
        call_media("play", NULL, NULL);
        play_wait_start();
    }
    if (buffering_start || playing || error || ended) {
        if (playing && play_waits && play_tries)
            fprintf(stderr, "media: playing after %d repeated play\n", play_tries);
        play_wait_end();
    }
    if (playing) {
        state = MEDIA_PLAYING;
        ever_played = 1;
        reloads = 0;                /* the bridge's URL stays the same across seeks: count per failed start only */
        gave_up_n = 0;
        load_done = 1;
        rebuffer_at = 0;
        if (vod_bridge) {
            vod_seek_ms = -1;
            double b = bridge_slot >= 0 ? bridge__vod_base(bridge_slot) : -1;
            if (b >= 0) vod_base_s = b;
            /* the C3 sends no currentTime for the remuxed stream: the position runs from here (now_pos) */
            if (ev_pos < 0) ev_pos = 0;
        } else if (!is_live) {
            /* a recording the TV fetches itself (fMP4): no currentTime either, it plays from 0 or from the seek below.
             * Without a position the stall watch saw it frozen and gave up after three reloads (2026-12-12) */
            if (ev_pos < 0 && seek_target < 0) ev_pos = 0;
        } else if (ev_pos < 0 && bridge_slot >= 0) {
            /* nor for the live bridge: it plays from the first fragment sent; live offset, buffer and the chat delay
             * need the position */
            double f = bridge__served_from(bridge_slot);
            if (f >= 0) ev_pos = (long)(f * 1000.0);
        }
        if (ev_pos >= 0) ev_pos_at = SDL_GetTicks();
        fprintf(stderr, "time %u: playing\n", SDL_GetTicks());
    } else if (error && strstr(p, "setPlayRate Failure")) {
        /* the stream plays on at normal speed: no playback error */
        if (ev_pos >= 0) { ev_pos = now_pos(); ev_pos_at = SDL_GetTicks(); }
        rate = 1.0f;
        fprintf(stderr, "media: the TV refuses another speed for this stream\n");
    } else if (error) {
        /* the pipeline's code and text go into the failure text, playerr.c reads the cause from it
         *; the C3's codes and texts are not catalogued yet */
        Sj *e = o ? sj_get(o, "error") : NULL;
        char why[160];
        snprintf(why, sizeof why, "playback error %lld %.100s", e ? sj_ll(e, "errorCode", 0) : 0LL,
                 e ? sj_str(e, "errorText") : "");
        fail(why);
    } else if (ended && (is_live || vod_bridge) && bridge_slot >= 0 && bridge__live_streaming(bridge_slot)) {
        /* The C3 reports endOfStream for the bridge's endless live.mp4 while the bridge still sends and the buffer
         * keeps growing (seen 1.5 to 3 s after a neighbour prefetch, 2026-12-08): no end, the stream plays on
         *. A real end comes with EXT-X-ENDLIST, which sets the bridge's "ended" first. */
        fprintf(stderr, "media: endOfStream ignored, bridge %d still streaming\n", bridge_slot);
    } else if (ended) {
        /* player_live-v1 / player_vod-2: the end of a stream or recording is no error */
        if (ev_pos >= 0) ev_pos = now_pos();
        state = MEDIA_ENDED;
        fprintf(stderr, "media: end of stream\n");
    } else if (paused && user_paused) {
        if (ev_pos >= 0) { ev_pos = now_pos(); ev_pos_at = SDL_GetTicks(); }
        state = MEDIA_PAUSED;
    } else if (buffering_start && ever_played && state == MEDIA_PLAYING) {
        if (ev_pos >= 0) { ev_pos = now_pos(); ev_pos_at = SDL_GetTicks(); }
        state = MEDIA_LOADING;      /* a rebuffer: the stall watch counts it */
        rebuffer_at = ticks_set();
        fprintf(stderr, "media: rebuffer, %ld ms buffered, the TV at %ld s\n", range_left_ms, range_at_s);
    }
    if (o && sj_has(o, "seekDone") && seek_target >= 0 && !is_live && !vod_bridge) {
        ev_pos = seek_target;
        ev_pos_at = SDL_GetTicks();
        seek_target = -1;
    }
    if (has_time) {
        long t = (long)sj_ll(o, "currentTime", -1);
        if (t >= 0) {
            /* the position moves again after a rebuffer: playing, whatever events the TV left out */
            if (state == MEDIA_LOADING && ever_played && !user_paused && ev_pos >= 0 && t > ev_pos + 200)
                state = MEDIA_PLAYING;
            ev_pos = t;
            ev_pos_at = SDL_GetTicks();
            static Uint32 vod_logged;
            if (vod_bridge && SDL_GetTicks() - vod_logged > 10000) {
                vod_logged = SDL_GetTicks();
                fprintf(stderr, "media: recording at %ld ms (stream %ld ms)\n", t + (long)(vod_base_s * 1000.0), t);
            }
            if (seek_target >= 0 && (t >= seek_target - 1500 && t <= seek_target + 5000)) seek_target = -1;
        }
    }
    if (o && sj_has(o, "bufferRange")) {
        long left = (long)sj_ll(sj_get(o, "bufferRange"), "remainingTime", -1);
        range_left_ms = left >= 0 ? left * 1000 : -1;
        range_at_s = (long)sj_ll(sj_get(o, "bufferRange"), "beginTime", -1);
    }
    if (o && sj_has(o, "sourceInfo")) take_source_info(sj_get(o, "sourceInfo"));
    if (o && sj_has(o, "videoInfo")) {
        const Sj *vi = sj_get(o, "videoInfo");
        video_w = (int)sj_ll(vi, "width", video_w);
        video_h = (int)sj_ll(vi, "height", video_h);
        video_fps = sj_dbl(vi, "frameRate", video_fps);
    }
    sj_free(o);
    return true;
}

static bool on_loaded(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h;
    if ((unsigned)(uintptr_t)ctx != generation) return true;
    const char *p = LSMessageGetPayload(msg);
    Sj *o = sj_parse(p);
    const char *id = sj_str(o, "mediaId");
    fprintf(stderr, "media: load answer %.400s\n", p);
    if (!id[0]) {
        fail("load refused");
    } else {
        snprintf(media_id, sizeof media_id, "%s", id);
        call_media("subscribe", on_event, ctx);
        call_media("notifyForeground", NULL, NULL);
        if (muted) send_volume();       /* before the first play: the preview must not be heard for a moment */
        if (!user_paused) call_media("play", NULL, NULL);
    }
    sj_free(o);
    return true;
}

static void load(const char *hls_url, long start_ms);

static bool on_unloaded(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h; (void)msg; (void)ctx;
    unloading = 0;
    if (pending_url[0]) {
        static char url[4400];
        snprintf(url, sizeof url, "%s", pending_url);
        long start = pending_start;
        pending_url[0] = 0;
        load(url, start);
    }
    return true;
}

static void stop_except(int keep_slot);
static char window2_id[64];

static void play(const char *hls_url, long start_ms, int live)
{
    is_live = live;
    asked_ms = live ? -1 : start_ms;
    /* a start from outside gets its own reloads (the bridge's URL is the same for every channel) */
    int again = gave_up_n > 0 && gave_up_n < 3 && SDL_GetTicks() - gave_up_at < RETRY_START_MS;
    if (!again) gave_up_n = 0;
    reloads = again ? START_RELOADS : 0;
    user_paused = 0;
    if (live) rate = 1.0f;
    if (media_id[0] || unloading) {
        /* Something plays or is being unloaded: load once the TV has let it go. The bridge that serves the new URL
         * (a prepared neighbour) keeps running: halting it left the TV loading a live.mp4 nobody served, 5 s until
         * the watchdog (measured on the C3, 2026-12-09) */
        if (media_id[0]) stop_except(bridge__slot_of(hls_url));
        snprintf(pending_url, sizeof pending_url, "%s", hls_url);
        pending_start = start_ms;
        state = MEDIA_LOADING;
        return;
    }
    load(hls_url, start_ms);
}

void media_play(const char *hls_url) { LOG_MEDIA_CALL("play", hls_url, -1, -1); play(hls_url, -1, 1); }
void media_play_at(const char *hls_url, long start_ms) { LOG_MEDIA_CALL("play at", hls_url, -1, start_ms); play(hls_url, start_ms, 0); }

static void load(const char *hls_url, long start_ms)
{
    captions_reset();
    generation++;
    if (!window_id[0]) {
        const char *id = SDL_webOSCreateExportedWindow(0);
        if (!id) { fail("no video window"); return; }
        snprintf(window_id, sizeof window_id, "%s", id);
        fprintf(stderr, "media: exported window %s\n", window_id);
    }
    apply_window();

    static char uri[4400], payload[5000];
    sj_escape(hls_url, uri, sizeof uri);
    snprintf(payload, sizeof payload,
             "{\"uri\":\"%s\",\"type\":\"media\",\"payload\":{\"option\":{\"appId\":\"%s\",\"windowId\":\"%s\","
             "\"mediaTransportType\":\"%s\"}}}", uri, app, window_id,
             /* the bridge's endless fMP4 and clips (MP4) are plain URIs, Twitch's own playlists are HLS; only the path
              * counts, a ".mp4" inside the token is no file (uncovered-9) */
             pl_is_file_url(hls_url) ? "URI" : "HLS");
    state = MEDIA_LOADING;
    error_text[0] = 0;
    ever_played = 0;
    ev_pos = -1;
    range_left_ms = range_at_s = -1;
    seek_target = -1;
    dur_ms = -1;
    video_w = video_h = 0;
    video_fps = 0;
    play_wait_end();
    rebuffer_at = 0;
    start_seek_at = 0;
    load_done = 0;
    /* a recording whose stream is still live starts at its live end by itself: 0 has to be asked for (#535) */
    set_start(hls_url, start_ms);
    bridge_slot = bridge__slot_of(hls_url);
    if (bridge_slot >= 0) bridge__set_playing(bridge_slot);
    vod_bridge = 0;
    if (!is_live && bridge_slot >= 0 && bridge__vod_base(bridge_slot) >= 0) {
        /* the bridge already starts at the position: no seek after the load */
        vod_bridge = 1;
        vod_base_s = bridge__vod_base(bridge_slot);
        double t = bridge__vod_total(bridge_slot);
        vod_total_ms = t > 0 ? (long)(t * 1000.0) : -1;
        start_at = -1;
        start_moved = start_near_end = 0;
    }
    snprintf(loaded_url, sizeof loaded_url, "%s", hls_url);
    load_sent_at = SDL_GetTicks();
    fprintf(stderr, "time %u: load\n", SDL_GetTicks());
    call("load", payload, on_loaded, (void *)(uintptr_t)generation);
}

/* A master playlist usher refused (bridge_resolve returns -status) gives no URL but
 * "!http <status> [<usher's error_code>]":
 * nothing to load, playstart.c reads the status (404 offline: the message at once; 401/403: once more with a new token).
 * Any other failure hands the master itself to the TV, as before. */
void media_prepare(const char *master_url, char *out, int n, int ahead, int slot)
{
    LOG_MEDIA_CALL(ahead ? "prepare ahead" : "prepare", master_url, slot, -1);
    out[0] = 0;
    int rc = bridge_resolve(master_url, out, n, ahead, slot);
    if (rc <= -400) {
        /* the bridge left usher's error_code in out: "!http 403 content_geoblocked" */
        char code[64];
        snprintf(code, sizeof code, "%s", out);
        snprintf(out, (size_t)n, "!http %d%s%s", -rc, code[0] ? " " : "", code);
    }
    else if (rc != 0) snprintf(out, (size_t)n, "%s", master_url);
}

void media_release(int slot) { LOG_MEDIA_CALL("release", NULL, slot, -1); bridge_halt(slot); }

void media_set_quality(int max_height)
{
    quality_set_current(max_height);
    bridge_set_quality(max_height);
}

void media_stop(void) { LOG_MEDIA_CALL("stop", NULL, -1, -1); stop_except(-1); }

static void stop_except(int keep_slot)
{
    for (int i = 0; i < 2; i++) if (i != keep_slot && i != slot2) bridge_halt(i);
    pending_url[0] = 0; /* Back while a zap waits: nothing starts after the unload */
    if (media_id[0]) {
        unloading = 1;
        unload_sent_at = SDL_GetTicks();
        call_media("unload", on_unloaded, NULL);
    }
    media_id[0] = 0;
    state = MEDIA_IDLE;
    user_paused = 0;
    play_wait_end();
    rebuffer_at = 0;
    ev_pos = -1;
    range_left_ms = range_at_s = -1;
    seek_target = -1;
    generation++;
    vod_seek_gen++;                 /* a seek still running is dropped */
    vod_seek_busy = 0;
    vod_seek_ms = -1;
    vod_bridge = 0;
}

static void vod_seek(long ms);

/* The start did not lead to a picture: the same stream again */
static void reload_start(Uint32 waited)
{
    reloads++;
    if (vod_bridge) {
        /* a remuxed recording: the bridge starts anew at the same place (the TV once took a seek's stream without
         * ever answering loadCompleted) */
        long at = media_position_ms();  /* an open seek's target */
        if (at < 0) at = asked_ms >= 0 ? asked_ms : (long)(vod_base_s * 1000.0);    /* the first start: never played */
        fprintf(stderr, "media: recording not playing after %u ms, starting the bridge again at %ld ms (%d)\n",
                (unsigned)waited, at, reloads);
        vod_seek(at);
        return;
    }
    /* a recording keeps its place: its seek went out after "loadCompleted", so start_at is -1 again by now */
    long at = is_live ? -1 : start_at >= 0 ? start_at : now_pos();
    if (at > 0 && start_near_end) at = at > GROW_BACK_MS ? at - GROW_BACK_MS : 0;
    fprintf(stderr, "media: not playing after %u ms, loading again (%d) at %ld ms\n", (unsigned)waited, reloads, at);
    snprintf(pending_url, sizeof pending_url, "%s", loaded_url);
    pending_start = at;
    unloading = 1;
    unload_sent_at = SDL_GetTicks();
    call_media("unload", on_unloaded, NULL);
    media_id[0] = 0;
    generation++;
}

/*
 * Not playing START_WAIT_MS after the load: load the same stream again (twice at most). About 1 start in 6 through the
 * bridge stayed at "bufferingStart" with 20 s buffered and never played; the same stream started at once in the other
 * five (measured on the C3, 2026-11-30). The bridge keeps running, so the second load is quick. A user pause during the
 * load is no hang. When the last load did not play either, the start has failed; not while the network is gone, then
 * playstart.c loads it again on its return.
 */
static void start_watch(void)
{
    if (state != MEDIA_LOADING || ever_played || user_paused || !media_id[0] || unloading || vod_seek_busy) return;
    Uint32 now = SDL_GetTicks(), waited = now - load_sent_at;
    if (bridge__no_lib(loaded_url)) {
        /* a TS stream without FFmpeg: the C3 never plays one, whether another model does nobody has tried. One try, then
         * the card says what is missing, instead of three loads and two retries */
        if (waited > NO_LIB_MS && netstat_state() != NS_OFFLINE) {
            fprintf(stderr, "media: no picture after %u ms, a TS stream and no FFmpeg on this TV\n", (unsigned)waited);
            fail("TS stream without FFmpeg");
        }
    } else if (reloads < START_RELOADS) {
        if (waited > START_WAIT_MS || (start_near_end && start_seek_at && now - start_seek_at > GROW_SEEK_WAIT_MS))
            reload_start(waited);
    } else if (waited > NO_START_MS && netstat_state() != NS_OFFLINE) {
        fprintf(stderr, "media: no picture after %d loads (%s, %ld ms buffered)\n", reloads + 1,
                bridge_slot >= 0 ? "bridge" : "direct", range_left_ms);
        gave_up_n++;
        gave_up_at = now;
        fail("the TV does not start this stream");
    }
}

/* The play after bufferingEnd stayed without "playing" (PLAY_WAIT_MS): again */
static void play_watch(void)
{
    if (!play_waits || play_lost || SDL_GetTicks() - play_sent_at < PLAY_WAIT_MS) return;
    if (state != MEDIA_LOADING || user_paused || !media_id[0]) { play_wait_end(); return; }
    if (play_tries >= PLAY_TRIES) {
        play_lost = 1;
        fprintf(stderr, "media: play lost, no \"playing\" after %d repeats, %ld ms buffered, the TV at %ld s\n",
                PLAY_TRIES, range_left_ms, range_at_s);
        return;
    }
    play_tries++;
    fprintf(stderr, "media: no \"playing\" %u ms after play, again (%d), %ld ms buffered, the TV at %ld s\n",
            (unsigned)(SDL_GetTicks() - play_sent_at), play_tries, range_left_ms, range_at_s);
    if (play_tries == PLAY_TRIES) call_media_with("pause", NULL);
    call_media_with("play", NULL);  /* with its answer in the log */
    play_sent_at = SDL_GetTicks();
}

void media_pump(void)
{
    if (loop) while (g_main_context_iteration(g_main_loop_get_context(loop), FALSE)) { }
    play_watch();
    start_watch();
    /* No answer to the unload within 3 s: load anyway rather than wait forever */
    if (unloading && SDL_GetTicks() - unload_sent_at > 3000) {
        fprintf(stderr, "media: no unload answer, loading anyway\n");
        on_unloaded(NULL, NULL, NULL);
    }
    /* the bridge's captions run with its media time */
    if (bridge_slot >= 0 && state == MEDIA_PLAYING) captions_at(bridge_slot, now_pos());
}

int media_state(void) { return state; }
const char *media_error(void) { return error_text; }

void media_quit(void)
{
    media2_stop();
    media_stop();
    media_pump();
    if (window2_id[0]) SDL_webOSDestroyExportedWindow(window2_id);
    window2_id[0] = 0;
    if (window_id[0]) SDL_webOSDestroyExportedWindow(window_id);
    window_id[0] = 0;
}

/* ---- control API of media.h v1 ---- */

void media_pause(void)
{
    LOG_MEDIA_CALL("pause", NULL, -1, -1);
    user_paused = 1;
    play_wait_end();
    if (!media_id[0]) return;
    if (ev_pos >= 0) { ev_pos = now_pos(); ev_pos_at = SDL_GetTicks(); }
    call_media_with("pause", NULL);
    if (state == MEDIA_PLAYING) state = MEDIA_PAUSED;
}

void media_resume(void)
{
    LOG_MEDIA_CALL("resume", NULL, -1, -1);
    user_paused = 0;
    if (!media_id[0]) return;
    call_media("play", NULL, NULL);
    if (state == MEDIA_PAUSED) {
        ev_pos_at = SDL_GetTicks();
        state = MEDIA_PLAYING;   /* "playing" confirms it; a rebuffer shows as bufferingStart */
    }
}

typedef struct { int slot; long ms; unsigned gen; int ok; char url[200]; } VodSeek;

static void vod_seek_run(void *ud)
{
    VodSeek *v = ud;
    v->ok = bridge__vod_reseek(v->slot, v->ms, v->url, sizeof v->url) == 0;
}

static void vod_seek_done(void *ud, int dropped)
{
    VodSeek *v = ud;
    if (!dropped && v->gen == vod_seek_gen) {
        vod_seek_busy = 0;
        if (!v->ok) {
            fail("seek failed");
        } else if (media_id[0] || unloading) {
            /* the old stream's pipeline goes first (a zap's rule); the bridge was already started anew */
            snprintf(pending_url, sizeof pending_url, "%s", v->url);
            pending_start = -1;
            if (media_id[0]) {
                unloading = 1;
                unload_sent_at = SDL_GetTicks();
                call_media("unload", on_unloaded, NULL);
                media_id[0] = 0;
            }
            generation++;
        } else {
            load(v->url, -1);
        }
    }
    free(v);
}

static void vod_seek(long ms)
{
    if (vod_total_ms > 0 && ms > vod_total_ms) ms = vod_total_ms;
    fprintf(stderr, "media: recording seek to %ld ms through the bridge\n", ms);
    vod_seek_ms = ms;
    vod_seek_gen++;
    vod_seek_busy = 1;
    generation++;                   /* the old stream's events (its end) count no more */
    play_wait_end();
    rebuffer_at = 0;
    ev_pos = -1;                    /* the new stream's time starts at its own 0 */
    state = user_paused ? MEDIA_PAUSED : MEDIA_LOADING;   /* paused: no stall watch while it waits */
    VodSeek *v = calloc(1, sizeof *v);
    if (!v) return;
    v->slot = bridge_slot;
    v->ms = ms;
    v->gen = vod_seek_gen;
    /* a newer seek replaces one still queued */
    if (!jobs_submit(JP_PLAY, 0, "media-vod-seek", vod_seek_run, vod_seek_done, v)) { free(v); vod_seek_busy = 0; }
}

void media_seek(long ms)
{
    LOG_MEDIA_CALL("seek", NULL, -1, ms);
    if (ms < 0) ms = 0;
    if (vod_bridge && !is_live && bridge_slot >= 0) { vod_seek(ms); return; }
    if (is_live && bridge_slot >= 0) {
        /* live.mp4 cannot be seeked ("seekable":false); a seek target would freeze the counted position */
        fprintf(stderr, "media: no seek in the live bridge stream\n");
        return;
    }
    if (!is_live && dur_ms > 0 && ms > dur_ms) ms = dur_ms;
    if (!media_id[0] || !load_done) {
        /* still loading: the seek becomes the start position (between the load's answer and "loadCompleted" too: the
         * start's own seek, sent then, undid one sent now) */
        asked_ms = ms;
        if (!media_id[0] && pending_url[0]) pending_start = ms;
        else set_start(loaded_url, ms);
        return;
    }
    int back = start_moved && labs(ms - asked_ms) <= 2000;
    start_moved = 0;
    if (back) {
        /* rewind.c corrects a start that missed its target: here it was moved away from it on purpose */
        fprintf(stderr, "media: no seek back to %ld ms, the start was moved to %ld ms\n", ms, now_pos());
        return;
    }
    long limit = grow_limit(loaded_url);
    if (limit >= 0 && ms > limit) {
        long pos = now_pos();
        fprintf(stderr, "media: seek to %ld ms in a growing recording ends at %ld ms, playing at %ld ms\n", ms, limit, pos);
        if (pos >= 0 && ms > pos && limit <= pos + 2000) return;    /* as far forward as it goes already */
        ms = limit;
    }
    play_wait_end();
    char m[48];
    snprintf(m, sizeof m, "\"position\":%ld", ms);
    call_media_with("seek", m);
    seek_target = ms;
    if (state == MEDIA_ENDED) state = user_paused ? MEDIA_PAUSED : MEDIA_LOADING;
}

/* The C3 answers setPlayRate with error 701 for the bridge's endless live.mp4 (every value, with and without audio,
 * 2026-12-12); HLS fetched by the TV itself takes it. */
int media_can_rate(void) { return !vod_bridge; }

void media_set_rate(float r)
{
    if (vod_bridge) r = 1.0f;
    rate = r < 0.25f ? 0.25f : r > 2.0f ? 2.0f : r;
    if (ev_pos >= 0) { ev_pos = now_pos(); ev_pos_at = SDL_GetTicks(); }
    char m[64];
    if (vod_bridge) return;
    snprintf(m, sizeof m, "\"playRate\":%.2f,\"audioOutput\":true", (double)rate);
    call_media_with("setPlayRate", m);
}

long media_position_ms(void)
{
    if (state == MEDIA_IDLE) return -1;
    if (vod_bridge && !is_live) {
        if (vod_seek_ms >= 0) return vod_seek_ms;
        long p = now_pos();
        return p < 0 ? -1 : p + (long)(vod_base_s * 1000.0);
    }
    return now_pos();
}

long media_duration_ms(void)
{
    if (is_live) return -1;
    if (vod_bridge && bridge_slot >= 0) {
        double t = bridge__vod_total(bridge_slot);   /* grows with the recording of a stream that is still live */
        if (t > 0) vod_total_ms = (long)(t * 1000.0);
    }
    if (!vod_bridge && dur_ms <= 0 && loaded_url[0]) {
        double t = bridge__vod_direct_total(loaded_url);
        if (t > 0) return (long)(t * 1000.0);
    }
    return vod_bridge ? vod_total_ms : dur_ms;
}

/* Through the bridge: the wall clock minus the program date of what plays (media time 0 of the bridge's stream is
 * its first fragment's EXT-X-PROGRAM-DATE-TIME). [assumption: "currentTime" is the media time of the stream] Direct
 * playlists and passed-through fMP4: unknown until P37 measures what the TV reports. */
long media_live_offset_ms(void)
{
    if (!is_live || bridge_slot < 0 || state == MEDIA_IDLE) return -1;
    long pos = now_pos();
    double pdt0 = bridge__pdt_at_zero(bridge_slot);
    if (pos < 0 || pdt0 <= 0) return -1;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    double now = (double)tv.tv_sec + tv.tv_usec / 1e6;
    double off = (now - (pdt0 + pos / 1000.0)) * 1000.0;
    return off < 0 ? 0 : (long)off;
}

long media_buffered_ms(void)
{
    if (state == MEDIA_IDLE) return -1;
    long pos = now_pos();
    double until = bridge_slot >= 0 ? bridge__ready_until(bridge_slot) : -1;
    /* the bridge knows its fragments to the ms; otherwise (direct HLS, a recording) what the TV reports */
    if (pos < 0 || until < 0 || vod_bridge) return range_left_ms;
    double b = until * 1000.0 - pos;
    return b < 0 ? 0 : (long)b;
}

int media_stats(char *out, int n)
{
    if (!out || n <= 0) return 0;
    if (state == MEDIA_IDLE) { out[0] = 0; return 0; }
    double br = bridge_slot >= 0 ? bridge__bitrate(bridge_slot) : -1;
    int k = snprintf(out, (size_t)n, "width=%d;height=%d;fps=%.0f;buffer=%ld;dropped=-1;path=%s;%s%.0f%s", video_w,
                     video_h, video_fps, media_buffered_ms(), bridge_slot >= 0 ? "bridge" : "direct",
                     br > 0 ? "bitrate=" : "", br > 0 ? br : 0.0, br > 0 ? ";" : "");
    return k < 0 ? 0 : k >= n ? n - 1 : k;
}

void media_set_window(Rectf r)
{
    LOG_MEDIA_WINDOW(r);
    window = r;
    apply_window();
}

void media_set_volume(int pct)
{
    volume = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    send_volume();
}

void media_set_muted(int on)
{
    if (muted == (on != 0)) return;
    muted = on != 0;
    send_volume();
}

int media_has_picture(void) { return ever_played && media_id[0] && state != MEDIA_IDLE && state != MEDIA_ERROR; }
void media_stop_but(int slot) { LOG_MEDIA_CALL("stop but", NULL, slot, -1); stop_except(slot); }

int media_volume(void) { return volume; }

/* PC only by contract; the TV build ignores it */
void media_sim(int what) { (void)what; }

int media_live_seekable(void) { return bridge_slot < 0; }

/* ---- the second video of multiview: a pipeline and an exported window of its own ----
 * Simpler than the first: live only, no position, no pause. The player stops and starts it. */
static char media2_id[128];
static int state2 = MEDIA_IDLE;
static unsigned generation2;
static int volume2;
static Rectf window2;

int media2_supported(void) { return 1; }

/*
 * The second player has a luna connection of its own: com.webos.media keeps one playing pipeline per client and drops
 * the first when the same client loads a second (measured on the C3, 2026-12-12). The role every native app gets
 * allows names below com.webos.media.client. Never an anonymous handle: its load restarts umediaserver.
 */
static LSHandle *ls2(void)
{
    static LSHandle *h;
    static int tried;
    if (tried) return h;
    tried = 1;
    char name[64];
    snprintf(name, sizeof name, "com.webos.media.client.shrugtv%d", (int)getpid());
    LSError err;
    LSErrorInit(&err);
    if (!LSRegister(name, &h, &err) || !LSGmainAttach(h, loop, &err)) {
        fprintf(stderr, "media2: luna register as %s failed: %s\n", name, err.message ? err.message : "?");
        LSErrorFree(&err);
        h = NULL;
    }
    return h;
}

static void call2(const char *method, const char *member, LSFilterFunc cb, void *ctx)
{
    if (!media2_id[0]) return;
    char p[320];
    snprintf(p, sizeof p, "{\"mediaId\":\"%s\"%s%s}", media2_id, member ? "," : "", member ? member : "");
    call_on(ls2(), method, p, cb, ctx);
}

static bool on_event2(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h;
    if ((unsigned)(uintptr_t)ctx != generation2) return true;
    const char *p = LSMessageGetPayload(msg);
    Sj *o = sj_parse(p);
    if (!o) return true;
    if (!sj_has(o, "currentTime") && !sj_has(o, "bufferRange")) {
        int n = (int)strcspn(p, "\r\n");
        fprintf(stderr, "media2: event %.*s\n", n < 300 ? n : 300, p);
    }
    if (sj_has(o, "loadCompleted") || (sj_has(o, "bufferingEnd") && state2 != MEDIA_PLAYING)) {
        media2_set_volume(volume2);
        call2("play", NULL, NULL, NULL);
    }
    if (sj_has(o, "playing")) state2 = MEDIA_PLAYING;
    else if (sj_has(o, "error") && strstr(p, "errorCode")) state2 = MEDIA_ERROR;
    sj_free(o);
    return true;
}

static bool on_loaded2(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h;
    const char *p = LSMessageGetPayload(msg);
    fprintf(stderr, "media2: load answer %.400s\n", p);
    Sj *o = sj_parse(p);
    const char *id = sj_str(o, "mediaId");
    if ((unsigned)(uintptr_t)ctx != generation2) {
        /* stopped while it loaded: the pipeline nobody wants any more goes at once */
        if (id[0]) {
            char u[200];
            snprintf(u, sizeof u, "{\"mediaId\":\"%s\"}", id);
            call_on(ls2(), "unload", u, NULL, NULL);
        }
    } else if (!id[0]) {
        state2 = MEDIA_ERROR;
    } else {
        snprintf(media2_id, sizeof media2_id, "%s", id);
        call2("subscribe", NULL, on_event2, ctx);
        media2_set_volume(volume2);
        call2("play", NULL, NULL, NULL);
    }
    sj_free(o);
    return true;
}

static void apply_window2(void)
{
    if (!window2_id[0]) return;
    SDL_Rect src = { 0, 0, SCREEN_W, SCREEN_H };
    SDL_Rect dst = { (int)(window2.x + 0.5f), (int)(window2.y + 0.5f), (int)(window2.w + 0.5f), (int)(window2.h + 0.5f) };
    SDL_webOSSetExportedWindow(window2_id, &src, &dst);
}

void media2_play(const char *hls_url, Rectf r, int volume_pct)
{
    LOG_MEDIA_CALL("second play", hls_url, -1, volume_pct);
    media2_stop();
    generation2++;
    window2 = r;
    volume2 = volume_pct;
    state2 = MEDIA_LOADING;
    if (!window2_id[0]) {
        const char *id = SDL_webOSCreateExportedWindow(0);
        if (!id || !id[0] || !strcmp(id, window_id)) {
            fprintf(stderr, "media2: no second video window\n");
            state2 = MEDIA_ERROR;
            return;
        }
        snprintf(window2_id, sizeof window2_id, "%s", id);
        fprintf(stderr, "media2: exported window %s\n", window2_id);
    }
    apply_window2();
    slot2 = bridge__slot_of(hls_url);
    static char uri[4400], payload[5000];
    sj_escape(hls_url, uri, sizeof uri);
    snprintf(payload, sizeof payload,
             "{\"uri\":\"%s\",\"type\":\"media\",\"payload\":{\"option\":{\"appId\":\"%s\",\"windowId\":\"%s\","
             "\"mediaTransportType\":\"%s\",\"avSink\":{\"videoSink\":{\"type\":\"sub_video\"},\"audioSink\":{\"type\":\"mixing_sound\"}}}}}",
             uri, app, window2_id, pl_is_file_url(hls_url) ? "URI" : "HLS");
    call_on(ls2(), "load", payload, on_loaded2, (void *)(uintptr_t)generation2);
}

void media2_stop(void)
{
    LOG_MEDIA_CALL("second stop", NULL, -1, -1);
    if (media2_id[0]) call2("unload", NULL, NULL, NULL);
    media2_id[0] = 0;
    generation2++;
    state2 = MEDIA_IDLE;
    if (slot2 >= 0) bridge_halt(slot2);
    slot2 = -1;
}

int media2_state(void) { return state2; }

void media2_set_window(Rectf r)
{
    window2 = r;
    apply_window2();
}

void media2_set_volume(int pct)
{
    volume2 = pct;
    char m[32];
    snprintf(m, sizeof m, "\"volume\":%d", pct);
    call2("setVolume", m, on_answer, "setVolume2");
}
