/* LINK: playlist.c playerr.c */
/* Tests for src/sys/media_webos.c with a fake TV (luna calls are recorded, the test sends the pipeline's events, the
 * clock is the test's own): a start that never says "playing" keeps its position and stays off the end of a growing
 * recording, a "play" the TV swallows after a rebuffer is repeated, and a stream that never plays
 * ends in an error instead of loading for good. The order of the events is the C3's (log of
 * 2026-12-21). python tools/build.py test --only test_media_webos */
#define SDL_MAIN_HANDLED
#define SHRUG_MEDIA_TEST
#include <SDL2/SDL.h>
#include <stdbool.h>

/* ---- luna and glib, as far as media_webos.c uses them ---- */
typedef struct LSHandle LSHandle;
typedef struct LSMessage { const char *payload; } LSMessage;
typedef struct LSError { char *message; } LSError;
typedef bool (*LSFilterFunc)(LSHandle *h, LSMessage *msg, void *ctx);
typedef struct GMainLoop GMainLoop;
typedef struct GMainContext GMainContext;
#ifndef FALSE
#define FALSE 0
#endif
static void LSErrorInit(LSError *e) { e->message = NULL; }
static void LSErrorFree(LSError *e) { (void)e; }
static const char *LSMessageGetPayload(LSMessage *m) { return m->payload; }
static bool LSRegister(const char *name, LSHandle **h, LSError *e) { (void)name; (void)e; *h = (LSHandle *)1; return true; }
static bool LSGmainAttach(LSHandle *h, GMainLoop *l, LSError *e) { (void)h; (void)l; (void)e; return true; }
static GMainLoop *g_main_loop_new(void *c, int run) { (void)c; (void)run; return (GMainLoop *)1; }
static GMainContext *g_main_loop_get_context(GMainLoop *l) { (void)l; return NULL; }
static int g_main_context_iteration(GMainContext *c, int may_block) { (void)c; (void)may_block; return 0; }
const char *SDL_webOSCreateExportedWindow(int type) { (void)type; return "_Window_Id_1"; }
void SDL_webOSSetExportedWindow(const char *id, SDL_Rect *s, SDL_Rect *d) { (void)id; (void)s; (void)d; }
void SDL_webOSDestroyExportedWindow(const char *id) { (void)id; }
static bool LSCall(LSHandle *h, const char *uri, const char *payload, LSFilterFunc cb, void *ctx, void *tok, LSError *e);

#include "../src/sys/media_webos.c"
#include "playerr.h"
#include "log_stub.h"
void captions_reset(void) {}
void captions_at(int slot, long pos_ms) { (void)slot; (void)pos_ms; }

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("FAIL line %d: %s = %lld, want %lld\n", __LINE__, #got, g_, w_); failures++; } } while (0)

/* ---- the clock, the network, the job lanes, the app ---- */
static Uint32 clock_ms = 1000;
Uint32 SDL_GetTicks(void) { return clock_ms; }
static NetState net_state = NS_ONLINE;
NetState netstat_state(void) { return net_state; }
void netstat_link(int up) { (void)up; }
void net_log_url(const char *url, char *out, size_t n) { snprintf(out, n, "%s", url); }
void quality_set_current(int cap) { (void)cap; }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *)) { (void)ev; (void)a; if (free_fn) free_fn(data); }
void app_quit(void) { }
Job *jobs_submit(JobPrio p, unsigned group, const char *tag, JobRun run, JobDone done, void *ud)
{
    (void)p; (void)group; (void)tag;
    run(ud);
    done(ud, 0);
    return (Job *)1;
}

/* ---- the bridge ---- */
#define LIVE_URL "http://127.0.0.1:18430/live.mp4"
#define VOD_URL "https://d2vi6trrdongqn.cloudfront.net/x/chunked/index-dvr.m3u8"
static int growing;                 /* VOD_URL's stream is still live */
static double listed_s;             /* the end its playlist lists ... */
static Uint32 listed_at;            /* ... read then */
static double vod_base = -1;        /* LIVE_URL is a remuxed recording from here (s), -1 = a live stream */
static long reseek_ms = -1;
int bridge_init(void) { return 0; }
int bridge_resolve(const char *m, char *out, int n, int ahead, int slot) { (void)m; (void)out; (void)n; (void)ahead; (void)slot; return 0; }
void bridge_halt(int slot) { (void)slot; }
void bridge_set_quality(int cap) { (void)cap; }
int bridge__slot_of(const char *url) { return strstr(url, "127.0.0.1:18430") ? 0 : -1; }
void bridge__set_playing(int slot) { (void)slot; }
double bridge__pdt_at_zero(int slot) { (void)slot; return 0; }
double bridge__ready_until(int slot) { (void)slot; return -1; }
int bridge__live_streaming(int slot) { (void)slot; return 1; }
double bridge__vod_base(int slot) { (void)slot; return vod_base; }
double bridge__vod_total(int slot) { (void)slot; return vod_base >= 0 ? 7200 : -1; }
double bridge__bitrate(int slot) { (void)slot; return -1; }
double bridge__served_from(int slot) { (void)slot; return 0; }
double bridge__vod_direct_total(const char *url)
{
    if (strcmp(url, VOD_URL)) return -1;
    return growing ? listed_s + (clock_ms - listed_at) / 1000.0 : listed_s;
}
int bridge__vod_direct_growing(const char *url) { return growing && !strcmp(url, VOD_URL); }
static int no_lib;
int bridge__no_lib(const char *url) { (void)url; return no_lib; }
int bridge__vod_reseek(int slot, long ms, char *out, int n)
{
    (void)slot;
    reseek_ms = ms;
    vod_base = (double)ms / 1000.0;
    snprintf(out, (size_t)n, "%s", LIVE_URL);
    return 0;
}

/* ---- the TV ---- */
static struct { char method[24], payload[700]; } calls[300];
static int n_calls;
static LSFilterFunc ev_cb, load_cb, unload_cb;
static void *ev_ctx, *load_ctx;
static int media_n;

static bool LSCall(LSHandle *h, const char *uri, const char *payload, LSFilterFunc cb, void *ctx, void *tok, LSError *e)
{
    (void)h; (void)tok; (void)e;
    const char *m = strrchr(uri, '/') + 1;
    if (!strstr(uri, "com.webos.media/")) return true;
    if (n_calls < 300) {
        snprintf(calls[n_calls].method, sizeof calls[0].method, "%s", m);
        snprintf(calls[n_calls].payload, sizeof calls[0].payload, "%s", payload);
        n_calls++;
    }
    if (!strcmp(m, "load")) { load_cb = cb; load_ctx = ctx; }
    else if (!strcmp(m, "subscribe")) { ev_cb = cb; ev_ctx = ctx; }
    else if (!strcmp(m, "unload")) unload_cb = cb;
    return true;
}

static int count(const char *method)
{
    int n = 0;
    for (int i = 0; i < n_calls; i++) n += !strcmp(calls[i].method, method);
    return n;
}

/* the position of the last "seek", -1 = none since the last forget() */
static long seek_pos(void)
{
    for (int i = n_calls - 1; i >= 0; i--)
        if (!strcmp(calls[i].method, "seek")) return atol(strstr(calls[i].payload, "\"position\":") + 11);
    return -1;
}

static void forget(void) { n_calls = 0; }

static void event(const char *name)
{
    char p[200];
    snprintf(p, sizeof p, "{\"%s\":{\"mediaId\":\"_m%d\"}}", name, media_n);
    LSMessage m = { p };
    if (ev_cb) ev_cb(NULL, &m, ev_ctx);
}

/* the TV answers what is open (unload, load) and the time passes in steps of the main loop */
static void run_ms(int ms)
{
    for (int t = 0; t < ms; t += 10) {
        clock_ms += 10;
        media_pump();
        if (unload_cb) {
            LSFilterFunc cb = unload_cb;
            unload_cb = NULL;
            LSMessage m = { "{\"returnValue\":true}" };
            cb(NULL, &m, NULL);
        }
        if (load_cb) {
            LSFilterFunc cb = load_cb;
            load_cb = NULL;
            char p[80];
            snprintf(p, sizeof p, "{\"returnValue\":true,\"mediaId\":\"_m%d\"}", ++media_n);
            LSMessage m = { p };
            cb(NULL, &m, load_ctx);
        }
    }
}

/* a direct recording's start up to the point where it hung on 2026-12-21 */
static void start_hangs_after_seek(void)
{
    event("loadCompleted");
    event("bufferingStart");
    event("seekDone");
    event("bufferingEnd");
    event("bufferingStart");
}

static void quiet(void)
{
    media_stop();
    run_ms(20);
    growing = 0;
    vod_base = -1;
    net_state = NS_ONLINE;
    clock_ms += 60000;
    forget();
}

int main(void)
{
    CHECK_EQ(media_init("com.shrug.shrugtv.webos"), 0);

    /* a finished recording whose first load never plays: the second load starts at the same place */
    listed_s = 20000;
    media_play_at(VOD_URL, 3600000);
    run_ms(20);
    start_hangs_after_seek();
    CHECK_EQ(seek_pos(), 3600000);
    forget();
    run_ms(4000);
    CHECK_EQ(count("load"), 0);                     /* not before START_WAIT_MS */
    run_ms(1100);
    CHECK_EQ(count("unload"), 1);
    CHECK_EQ(count("load"), 1);
    event("loadCompleted");
    CHECK_EQ(seek_pos(), 3600000);
    event("seekDone");
    event("playing");
    CHECK_EQ(media_state(), MEDIA_PLAYING);
    CHECK(media_position_ms() >= 3600000 && media_position_ms() < 3600100);
    /* and a seek while it loads, before "loadCompleted", becomes its start */
    media_play_at(VOD_URL, 1000000);
    run_ms(20);
    forget();
    media_seek(2000000);
    CHECK_EQ(count("seek"), 0);
    event("loadCompleted");
    CHECK_EQ(seek_pos(), 2000000);
    quiet();

    /* a growing recording: a start behind the last safe place is moved there, a hang there costs 2.5 s and the next
     * load starts two segments earlier; the caller's correction back to its target is ignored, another seek is not */
    growing = 1;
    listed_s = 15500;
    listed_at = clock_ms;
    media_play_at(VOD_URL, 15511892);
    run_ms(20);
    start_hangs_after_seek();
    CHECK_EQ(seek_pos(), 15470000);
    forget();
    run_ms(2400);
    CHECK_EQ(count("load"), 0);
    run_ms(200);
    CHECK_EQ(count("load"), 1);
    event("loadCompleted");
    CHECK_EQ(seek_pos(), 15450000);
    event("seekDone");
    event("playing");
    forget();
    media_seek(15511892);                           /* rewind.c's on_ready */
    CHECK_EQ(count("seek"), 0);
    CHECK(media_position_ms() < 15451000);
    media_seek(12371892);                           /* the user went on rewinding meanwhile */
    CHECK_EQ(seek_pos(), 12371892);
    event("seekDone");
    event("playing");
    /* a seek near the end while it plays: to the last safe place, and nothing when it is there already */
    forget();
    run_ms(1000);
    media_seek(15520000);
    long safe = (long)((15500.0 + (clock_ms - listed_at) / 1000.0) * 1000.0) - 30000;
    CHECK_EQ(seek_pos(), safe);
    event("seekDone");
    event("playing");
    forget();
    media_seek(15530000);
    CHECK_EQ(count("seek"), 0);
    /* far from the end nothing changes: 5 s, the same place */
    media_play_at(VOD_URL, 9000000);
    run_ms(20);
    start_hangs_after_seek();
    forget();
    run_ms(4000);
    CHECK_EQ(count("load"), 0);
    run_ms(1100);
    event("loadCompleted");
    CHECK_EQ(seek_pos(), 9000000);
    /* its beginning is asked for (#535) */
    media_play_at(VOD_URL, 0);
    run_ms(20);
    event("loadCompleted");
    CHECK_EQ(seek_pos(), 0);
    quiet();

    /* a rebuffer whose play the TV swallows: three repeats, the last after a pause, then it counts as lost */
    media_play(LIVE_URL);
    run_ms(20);
    event("loadCompleted");
    event("bufferingEnd");
    event("playing");
    CHECK_EQ(media_state(), MEDIA_PLAYING);
    run_ms(5000);
    forget();
    event("bufferingStart");
    CHECK_EQ(media_state(), MEDIA_LOADING);
    run_ms(500);
    CHECK_EQ(count("play"), 0);
    event("bufferingEnd");
    CHECK_EQ(count("play"), 1);
    run_ms(650);
    CHECK_EQ(count("play"), 1);
    run_ms(100);
    CHECK_EQ(count("play"), 2);
    run_ms(700);
    CHECK_EQ(count("play"), 3);
    CHECK_EQ(count("pause"), 0);
    run_ms(700);
    CHECK_EQ(count("play"), 4);
    CHECK_EQ(count("pause"), 1);
    CHECK_EQ(media__play_lost(), 0);
    run_ms(700);
    CHECK_EQ(media__play_lost(), 1);
    run_ms(5000);
    CHECK_EQ(count("play"), 4);                     /* no more of them */
    CHECK_EQ(media_state(), MEDIA_LOADING);
    event("playing");
    CHECK_EQ(media__play_lost(), 0);
    CHECK_EQ(media_state(), MEDIA_PLAYING);
    /* answered in time: nothing is repeated; a new bufferingStart ends the wait; neither does a user's pause wait */
    forget();
    event("bufferingStart");
    event("bufferingEnd");
    run_ms(300);
    event("playing");
    run_ms(3000);
    CHECK_EQ(count("play"), 1);
    event("bufferingStart");
    event("bufferingEnd");
    run_ms(300);
    event("bufferingStart");
    run_ms(3000);
    CHECK_EQ(count("play"), 2);
    event("bufferingEnd");
    media_pause();
    run_ms(3000);
    CHECK_EQ(count("play"), 3);
    CHECK_EQ(media__play_lost(), 0);
    quiet();

    /* a TS stream on a TV without FFmpeg: one load, then the card names the library (#686) */
    int loads = count("load");
    no_lib = 1;
    media_play(LIVE_URL);
    run_ms(20);
    event("loadCompleted");
    run_ms(NO_LIB_MS - 200);
    CHECK_EQ(media_state(), MEDIA_LOADING);
    run_ms(400);
    CHECK_EQ(media_state(), MEDIA_ERROR);
    CHECK_EQ(count("load"), loads + 1);
    CHECK_EQ(perr_classify(media_error(), 1), PERR_LIB);
    media_stop();
    no_lib = 0;
    quiet();

    /* a stream that never plays: three loads, then the error the error card explains */
    media_play(LIVE_URL);
    run_ms(20);
    event("loadCompleted");
    event("bufferingStart");
    run_ms(5100);
    CHECK_EQ(count("load"), 2);
    event("loadCompleted");
    run_ms(5100);
    CHECK_EQ(count("load"), 3);
    event("loadCompleted");
    net_state = NS_OFFLINE;
    run_ms(12000);
    CHECK_EQ(media_state(), MEDIA_LOADING);         /* no network: playstart.c loads it again on its return */
    net_state = NS_ONLINE;
    run_ms(20);
    CHECK_EQ(media_state(), MEDIA_ERROR);
    CHECK_EQ(perr_classify(media_error(), 1), PERR_DEVICE);
    /* playstart.c's two retries: one load each */
    for (int i = 0; i < 2; i++) {
        media_stop();
        run_ms(i ? 4000 : 2000);
        forget();
        media_play(LIVE_URL);
        run_ms(9900);
        CHECK_EQ(media_state(), MEDIA_LOADING);
        run_ms(200);
        CHECK_EQ(count("load"), 1);
        CHECK_EQ(media_state(), MEDIA_ERROR);
    }
    /* the next start has its reloads again, although it comes at once */
    media_stop();
    run_ms(1000);
    forget();
    media_play(LIVE_URL);
    run_ms(5200);
    CHECK_EQ(count("load"), 2);
    quiet();

    /* a remuxed recording: the bridge starts again at its place, and it ends in the same error */
    vod_base = 1200;
    media_play_at(LIVE_URL, 1205000);
    run_ms(20);
    event("loadCompleted");
    CHECK_EQ(count("seek"), 0);
    run_ms(5100);
    CHECK_EQ(reseek_ms, 1205000);
    CHECK_EQ(count("load"), 2);
    run_ms(5100);
    CHECK_EQ(count("load"), 3);
    run_ms(10100);
    CHECK_EQ(media_state(), MEDIA_ERROR);

    if (failures) { printf("test_media_webos: %d failure(s)\n", failures); return 1; }
    printf("test_media_webos: ok\n");
    return 0;
}
