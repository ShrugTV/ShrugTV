/*
 * The PC test build has no TV media pipeline. It checks what it can instead: it loads the HLS master playlist the TV
 * would get and reports how many qualities it lists, so sign-in, token and usher URL are tested end to end; the
 * picture itself stays a test on the TV.
 *
 * Around that check runs a fake media clock (media.h v1, P18): once the check succeeded the position advances with
 * clock.h's now_ms() times the play rate (testdrive "wait"/"clock" move it), pause, seek and rate act on it, a
 * recording has its length (the sum of #EXTINF of its variant, the MP4's mvhd for a clip, else 3600 s) and ends with
 * MEDIA_ENDED, a live stream has a live edge that moves on while paused. media_sim raises what the TV's pipeline
 * reports, so the player, the stall watch and the cards can be driven by testdrive scripts:
 *   1 ENDED, 2 ERROR, 3 stall: buffering for 5 s, 4 resume (ends 3 and 5), 5 frozen picture: READY but the position
 *   stops (the stall watch's FROZEN case; an addition to the four of media.h, cr_P18.md 1).
 */
#include "media.h"
#include "log.h"
#include "app.h"
#include "clock.h"
#include "health.h"
#include "net.h"
#include "playerr.h"
#include "playlist.h"
#include "quality.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIM_STALL_MS 5000
#define LIVE_WINDOW_MS 30000        /* how far back a live seek may go (Twitch's live playlists offer ~30 s) */
#define CLIP_PROBE_BYTES 262144

static int state = MEDIA_IDLE;
static char info[160];
static SDL_atomic_t generation;

/* fake media clock (main thread) */
static int live;                    /* media_play (live) or media_play_at (recording, clip) */
static long start_pos;              /* position at clock_base */
static Uint32 clock_base;
static Uint32 live_epoch;           /* now_ms() when the live stream started: the edge moves on from there */
static float rate = 1.0f;
static long duration = -1;
static int user_paused;
static int frozen;                  /* media_sim 5 */
static Uint32 stall_until;          /* media_sim 3 */
static long load_start;             /* the position a load starts at */
static char stats[160];

static int volume = 100;
static Rectf window = { 0, 0, SCREEN_W, SCREEN_H };
static int keep_last;

/* what the check thread found, applied by media_pump on the main thread */
static SDL_mutex *res_lock;
static struct { int gen, have, ok; long duration; char info[160], stats[160]; } result;

typedef struct {
    int gen, at;
    char url[4400];
} Job;

static void wake(void *ud) { (void)ud; }

/* mvhd duration of an MP4 whose moov comes first (Twitch's clips are "fast start"); -1 when not found */
static long mp4_duration_ms(const unsigned char *d, size_t n)
{
    for (size_t i = 4; i + 32 <= n; i++) {
        if (memcmp(d + i, "mvhd", 4)) continue;
        const unsigned char *p = d + i + 4;
        unsigned long long scale, dur;
        if (p[0] == 1) {
            if (i + 4 + 32 > n) return -1;
            scale = ((unsigned long long)p[20] << 24) | (p[21] << 16) | (p[22] << 8) | p[23];
            dur = 0;
            for (int k = 0; k < 8; k++) dur = (dur << 8) | p[24 + k];
        } else {
            scale = ((unsigned long long)p[12] << 24) | (p[13] << 16) | (p[14] << 8) | p[15];
            dur = ((unsigned long long)p[16] << 24) | (p[17] << 16) | (p[18] << 8) | p[19];
        }
        return scale ? (long)(dur * 1000ULL / scale) : -1;
    }
    return -1;
}

static int check(void *arg)
{
    Job *job = arg;
    int ok = 0;
    long dur = -1;
    char msg[160] = "", st[160] = "";
    if (pl_is_file_url(job->url)) {
        /* a clip: the start of the file (status and, with the moov first, its length) */
        NetOpts o = { NETP_PLAY, 20000, NULL, NULL, NULL, CLIP_PROBE_BYTES };
        Buf b;
        net_request_ex(job->url, &o, &b);
        ok = (b.status == 200 || b.status == 206) && b.len > 0;
        if (ok) dur = mp4_duration_ms((const unsigned char *)b.data, b.len);
        snprintf(msg, sizeof msg, ok ? "MP4 ok (picture on the TV only)" : "clip HTTP %ld", b.status);
        buf_free(&b);
    } else {
        Buf b;
        net_request(job->url, NULL, NULL, &b);
        QVariant *q = calloc(QUALITY_MAX, sizeof *q);
        int nq = q ? quality_from_master(b.data, job->url, q, QUALITY_MAX) : 0;
        int variants = 0;
        for (const char *p = b.data; p && (p = strstr(p, "#EXT-X-STREAM-INF")); p++) variants++;
        int media_playlist = b.data && strstr(b.data, "#EXTINF") != NULL;
        ok = b.status == 200 && (variants > 0 || media_playlist);
        if (ok) {
            snprintf(msg, sizeof msg, "HLS ok: %d qualities (picture on the TV only)", variants ? variants : 1);
            int pick = nq > 1 ? quality_pick(q, nq, quality_current()) : -1;
            if (pick > 0)
                snprintf(st, sizeof st, "height=%d;fps=%d;bitrate=%ld;dropped=0;variant=%s;", q[pick].height,
                         q[pick].fps, q[pick].bandwidth, q[pick].name);
            if (job->at && media_playlist) {
                if (pl_has_endlist(b.data)) dur = pl_duration_ms(b.data);
            } else if (job->at && pick > 0) {
                Buf v;
                net_request(q[pick].url, NULL, NULL, &v);
                if (v.status == 200 && v.data && pl_has_endlist(v.data)) dur = pl_duration_ms(v.data);
                buf_free(&v);
            }
        } else {
            /* usher's error_code of a refusal goes on, like the TV's bridge */
            char code[48] = "";
            if (b.status >= 400) perr_usher_code(b.data, code, sizeof code);
            snprintf(msg, sizeof msg, "usher HTTP %ld%s%s", b.status, code[0] ? " " : "", code);
        }
        free(q);
        buf_free(&b);
    }
    SDL_LockMutex(res_lock);
    result.gen = job->gen;
    result.have = 1;
    result.ok = ok;
    result.duration = job->at ? (dur > 0 ? dur : 3600000L) : -1;
    snprintf(result.info, sizeof result.info, "%s", msg);
    snprintf(result.stats, sizeof result.stats, "%s", st);
    SDL_UnlockMutex(res_lock);
    SDL_free(job);
    app_post(wake, NULL);
    return 0;
}

/* ---- the fake clock ---- */

static long live_edge(void) { return (long)(now_ms() - live_epoch); }

static long clock_pos(void)
{
    long p = start_pos;
    if (state == MEDIA_PLAYING && !frozen) p += (long)((float)(now_ms() - clock_base) * rate);
    if (!live && duration > 0 && p > duration) p = duration;
    if (live && p > live_edge()) p = live_edge();
    return p;
}

static void rebase(void)
{
    start_pos = clock_pos();
    clock_base = now_ms();
}

static void reset_clock(void)
{
    start_pos = 0;
    clock_base = now_ms();
    duration = -1;
    frozen = 0;
    stall_until = 0;
    stats[0] = 0;
}

void media_prepare(const char *master_url, char *out, int n, int ahead, int slot)
{
    LOG_MEDIA_CALL(ahead ? "prepare ahead" : "prepare", master_url, slot, -1);
    (void)ahead;
    (void)slot;
    snprintf(out, (size_t)n, "%s", master_url);
}

int media_init(const char *app_id)
{
    (void)app_id;
    if (!res_lock) res_lock = SDL_CreateMutex();
    return 0;
}

static void load(const char *url, int at, long start_ms)
{
    media_stop();
    if (!res_lock) res_lock = SDL_CreateMutex();
    state = MEDIA_LOADING;
    info[0] = 0;
    live = !at;
    load_start = start_ms > 0 ? start_ms : 0;
    reset_clock();
    start_pos = load_start;
    live_epoch = now_ms();
    /* Its own thread so the UI does not wait; an outdated answer is dropped by the generation */
    Job *job = SDL_malloc(sizeof *job);
    if (!job) return;
    job->gen = SDL_AtomicGet(&generation);
    job->at = at;
    snprintf(job->url, sizeof job->url, "%s", url);
    SDL_DetachThread(SDL_CreateThread(check, "hls-check", job));
}

void media_play(const char *hls_url) { LOG_MEDIA_CALL("play", hls_url, -1, -1); load(hls_url, 0, 0); }
void media_play_at(const char *hls_url, long start_ms) { LOG_MEDIA_CALL("play at", hls_url, -1, start_ms); load(hls_url, 1, start_ms); }

void media_stop(void)
{
    LOG_MEDIA_CALL("stop", NULL, -1, -1);
    SDL_AtomicIncRef(&generation);
    state = MEDIA_IDLE;
    user_paused = 0;
    reset_clock();
}

void media_pump(void)
{
    if (res_lock) {
        SDL_LockMutex(res_lock);
        int have = result.have && result.gen == SDL_AtomicGet(&generation);
        if (have) {
            result.have = 0;
            snprintf(info, sizeof info, "%s", result.info);
            snprintf(stats, sizeof stats, "%s", result.stats);
            duration = result.duration;
            if (result.ok) {
                state = user_paused ? MEDIA_PAUSED : MEDIA_PLAYING;
                start_pos = load_start;
                clock_base = now_ms();
                if (live) live_epoch = now_ms();
            } else {
                state = MEDIA_ERROR;
            }
            fprintf(stderr, "media (PC): %s\n", info);
        } else if (result.have && result.gen != SDL_AtomicGet(&generation)) {
            result.have = 0;
        }
        SDL_UnlockMutex(res_lock);
    }
    if (state == MEDIA_LOADING && stall_until && (Sint32)(now_ms() - stall_until) >= 0) {
        stall_until = 0;
        clock_base = now_ms();
        state = user_paused ? MEDIA_PAUSED : MEDIA_PLAYING;
        fprintf(stderr, "media (PC): stall over\n");
    }
    if (state == MEDIA_PLAYING && !live && duration > 0 && clock_pos() >= duration) {
        start_pos = duration;
        clock_base = now_ms();
        state = MEDIA_ENDED;
        fprintf(stderr, "media (PC): end of stream\n");
    }
}

void media_release(int slot) { LOG_MEDIA_CALL("release", NULL, slot, -1); (void)slot; }
void media_set_quality(int max_height) { quality_set_current(max_height); }
int media_state(void) { return state; }
const char *media_error(void) { return info; }
int media_shows_video(void) { return 0; }

void media_quit(void)
{
    media_stop();
}

void media_force_error(const char *why)
{
    SDL_AtomicIncRef(&generation);
    rebase();
    snprintf(info, sizeof info, "%s", why ? why : "error");
    state = MEDIA_ERROR;
    fprintf(stderr, "media (PC): %s\n", info);
}

/* ---- control API of media.h v1 ---- */

void media_pause(void)
{
    LOG_MEDIA_CALL("pause", NULL, -1, -1);
    user_paused = 1;
    if (state == MEDIA_PLAYING) {
        rebase();
        state = MEDIA_PAUSED;
    }
}

void media_resume(void)
{
    LOG_MEDIA_CALL("resume", NULL, -1, -1);
    user_paused = 0;
    if (state == MEDIA_PAUSED) {
        clock_base = now_ms();
        state = stall_until ? MEDIA_LOADING : MEDIA_PLAYING;
    }
}

void media_seek(long ms)
{
    LOG_MEDIA_CALL("seek", NULL, -1, ms);
    if (state == MEDIA_IDLE || state == MEDIA_ERROR) return;
    rebase();
    long lo = 0, hi = live ? live_edge() : duration > 0 ? duration : ms;
    if (live && hi - LIVE_WINDOW_MS > 0) lo = hi - LIVE_WINDOW_MS;
    start_pos = ms < lo ? lo : ms > hi ? hi : ms;
    if (state == MEDIA_ENDED && (live || duration <= 0 || start_pos < duration))
        state = user_paused ? MEDIA_PAUSED : MEDIA_PLAYING;
}

void media_set_rate(float r)
{
    rebase();
    rate = r < 0.25f ? 0.25f : r > 2.0f ? 2.0f : r;
}

int media_can_rate(void) { return 1; }

long media_position_ms(void)
{
    if (state == MEDIA_IDLE) return -1;
    return clock_pos();
}

long media_duration_ms(void) { return live ? -1 : duration; }

long media_live_offset_ms(void)
{
    if (!live || state == MEDIA_IDLE || state == MEDIA_LOADING || state == MEDIA_ERROR) return -1;
    long off = live_edge() - clock_pos();
    return off < 0 ? 0 : off;
}

long media_buffered_ms(void)
{
    if (state == MEDIA_PLAYING || state == MEDIA_PAUSED) return 6000;   /* the simulated player holds 6 s ahead */
    if (state == MEDIA_LOADING) return 0;
    return -1;
}

int media_stats(char *out, int n)
{
    if (!out || n <= 0) return 0;
    if (state == MEDIA_IDLE || !stats[0]) { out[0] = 0; return 0; }
    int k = snprintf(out, (size_t)n, "%sbuffer=%ld;", stats, media_buffered_ms());
    return k < 0 ? 0 : k >= n ? n - 1 : k;
}

void media_set_window(Rectf r) { LOG_MEDIA_WINDOW(r); window = r; }
void media_set_volume(int pct) { volume = pct < 0 ? 0 : pct > 100 ? 100 : pct; }
int  media_volume(void) { return volume; }
void media_keep_last_frame(int on) { keep_last = on != 0; }

void media_sim(int what)
{
    switch (what) {
    case 1:
        rebase();
        state = MEDIA_ENDED;
        break;
    case 2:
        media_force_error("simulated error");
        break;
    case 3:
        rebase();
        stall_until = now_ms() + SIM_STALL_MS;
        if (!stall_until) stall_until = 1;
        state = MEDIA_LOADING;
        break;
    case 4:
        rebase();
        frozen = 0;
        stall_until = 0;
        if (state == MEDIA_LOADING || state == MEDIA_ENDED) state = user_paused ? MEDIA_PAUSED : MEDIA_PLAYING;
        break;
    case 5:
        rebase();
        frozen = 1;
        break;
    default:
        break;
    }
    fprintf(stderr, "media (PC): sim %d -> state %d\n", what, state);
}

int media_live_seekable(void) { return 1; }

/* ---- preview and second video: states only, there is no picture here ---- */
static int state2 = MEDIA_IDLE;
static Uint32 play2_at;

void media_set_muted(int on) { (void)on; }
int  media_has_picture(void) { return 0; }
void media_stop_but(int slot) { LOG_MEDIA_CALL("stop but", NULL, slot, -1); (void)slot; media_stop(); }
int  media2_supported(void) { return 1; }
void media2_play(const char *hls_url, Rectf r, int volume_pct)
{
    LOG_MEDIA_CALL("second play", hls_url, -1, volume_pct);
    (void)hls_url; (void)r; (void)volume_pct;
    state2 = MEDIA_LOADING;
    play2_at = now_ms();
}
void media2_stop(void) { LOG_MEDIA_CALL("second stop", NULL, -1, -1); state2 = MEDIA_IDLE; }
int  media2_state(void)
{
    if (state2 == MEDIA_LOADING && now_ms() - play2_at > 300) state2 = MEDIA_PLAYING;
    return state2;
}
void media2_set_window(Rectf r) { (void)r; }
void media2_set_volume(int pct) { (void)pct; }
