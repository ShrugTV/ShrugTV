/* hlsbridge.h for the Windows app. libmpv plays Twitch's TS and fMP4 streams itself, so nothing
 * is remuxed here as on the TV; but mpv also fetches the playlists itself, and then the playlist hook of the edition
 * never sees one. So a live stream's media playlist goes through a small server on 127.0.0.1: every request
 * of the player fetches Twitch's playlist, rewrites it (unmute, the hook) and answers. The segments keep their own
 * URLs, mpv gets them from Twitch directly. Twitch's 401/403/404/410 go to mpv as they are (mpvw_bridge_status), so
 * its failure text names the cause.
 *
 * Recordings are handed over as they are, unless the variant lists muted parts: then it is rewritten once as on the
 * TV (pl_vod_serveable: "-unmuted.ts" -> "-muted.ts", absolute URLs) and served as a fixed text at
 * /<slot>/<gen>/vod.m3u8. A recording usher refuses returns -status, its error_code in out, as on the TV
 *; so does a refused live master, and media_prepare makes "!http <status> <code>" of it.
 *
 * The live start lead is kept per resolve: media_windows.c gives FFmpeg the matching live_start_index, and
 * mpvw_start_pdt takes the date of that segment as mpv's time 0. It is fixed at WIN_LIVE_LEAD (FFmpeg's own start);
 * the TV's bridge_set_live_lead is measured worse here (see WIN_LIVE_LEAD).
 *
 * The first answer of a stream waits until the playlist has a segment: the playlist hook of the edition may leave none,
 * and FFmpeg gives up on an empty first playlist, while a later empty one only lets it ask again.
 *
 * Compiles to nothing outside the Windows build, which has src/stubs/hlsbridge_stub.c instead. */
#ifdef SHRUG_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include "clock.h"
#include "hlsbridge.h"
#include "media_windows.h"
#include "net.h"
#include "playerr.h"
#include "mutedparts.h"
#include "playlist.h"
#include "prefs_ids.h"
#include "quality.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PL_CAP (512 * 1024)
#define FIRST_WAIT_MS 45000

static volatile Uint32 held_at;   /* last playlist whose hidden section left nothing to send (#656) */

static BridgePlaylistHook hook;
static BridgeMasterHook master_hook;
static SDL_mutex *mx;
static SOCKET listener = INVALID_SOCKET;
static int port;
/* FFmpeg's own start, 3 entries before the end. The local playlist carries Twitch's low-latency segments as normal
 * entries, so this already joins about 5 s behind live (README "Windows app"). Measured 2026-12-20, bonjwa 1080p60,
 * 3 starts each: with the TV's lead (2 or 4 entries) mpv rebuffered once or twice after the start and fell back to
 * software decoding; with 3 it played without a stall on d3d11va-copy. So the TV's lead (bridge_set_live_lead,
 *) does not apply here. */
#define WIN_LIVE_LEAD 3
static int live_lead = WIN_LIVE_LEAD;
static struct { int gen; char url[2048]; char *vod; int served, lead; Uint32 t0; double pdt0; } slots[2];

static int slot_gen(int slot)
{
    SDL_LockMutex(mx);
    int g = slots[slot].gen;
    SDL_UnlockMutex(mx);
    return g;
}


int bridge__slot_of(const char *url)
{
    int p = 0, s = -1;
    return sscanf(url, "http://127.0.0.1:%d/%d/", &p, &s) == 2 && p == port && (s == 0 || s == 1) ? s : -1;
}

/* A player (re)starts on the slot: its next answer is a first one again. */
void bridge__set_playing(int slot)
{
    SDL_LockMutex(mx);
    slots[slot].served = 0;
    slots[slot].pdt0 = 0;
    SDL_UnlockMutex(mx);
}

int bridge__win_lead(int slot)
{
    if (!mx || slot < 0 || slot > 1) return live_lead;
    SDL_LockMutex(mx);
    int l = slots[slot].lead ? slots[slot].lead : live_lead;
    SDL_UnlockMutex(mx);
    return l;
}

double bridge__pdt_at_zero(int slot)
{
    SDL_LockMutex(mx);
    double d = slots[slot].pdt0;
    SDL_UnlockMutex(mx);
    return d;
}

static void answer(SOCKET c, const char *status, const char *body, size_t n)
{
    char h[256];
    int k = snprintf(h, sizeof h, "HTTP/1.1 %s\r\nContent-Type: application/vnd.apple.mpegurl\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n", status, n);
    send(c, h, k, 0);
    while (n) {
        int s = send(c, body, n > 65536 ? 65536 : (int)n, 0);
        if (s <= 0) break;
        body += s;
        n -= (size_t)s;
    }
}

static int SDLCALL serve(void *ud)
{
    SOCKET c = (SOCKET)(uintptr_t)ud;
    char rq[2048];
    int len = 0, slot = -1, gen = -1;
    while (len < (int)sizeof rq - 1) {
        int k = recv(c, rq + len, (int)sizeof rq - 1 - len, 0);
        if (k <= 0) break;
        len += k;
        rq[len] = 0;
        if (strstr(rq, "\r\n\r\n")) break;
    }
    rq[len] = 0;
    char url[2048] = "";
    int served = 1;
    if (sscanf(rq, "GET /%d/%d/", &slot, &gen) == 2 && slot >= 0 && slot < 2) {
        size_t line = strcspn(rq, "\r\n");
        const char *v = strstr(rq, "/vod.m3u8");
        char *vod = NULL;
        SDL_LockMutex(mx);
        if (slots[slot].gen == gen) {
            if (v && v < rq + line) vod = slots[slot].vod ? strdup(slots[slot].vod) : NULL;
            else snprintf(url, sizeof url, "%s", slots[slot].url);
            served = slots[slot].served;
        }
        SDL_UnlockMutex(mx);
        if (v && v < rq + line) {
            /* a recording with muted parts: the text bridge_resolve rewrote, the same at every request */
            answer(c, vod ? "200 OK" : "404 Not Found", vod ? vod : "", vod ? strlen(vod) : 0);
            free(vod);
            shutdown(c, SD_SEND);
            closesocket(c);
            return 0;
        }
    }
    char *text = url[0] ? malloc(PL_CAP) : NULL;
    const char *status = "404 Not Found";
    size_t n = 0;
    Uint32 t0 = SDL_GetTicks();
    while (text && slot_gen(slot) == gen) {
        Buf b;
        NetOpts o = { .prio = NETP_PLAY, .timeout_ms = 8000 };
        int rc = net_request_ex(url, &o, &b);
        long st = b.status;
        int ok = !rc && st == 200 && b.data && b.len < PL_CAP;
        n = 0;
        if (ok) {
            memcpy(text, b.data, b.len + 1);
            n = pl_unmute(text, b.len);
            int held = strstr(text, "stitched") != NULL;
            if (hook) n = hook(slot, text, n, PL_CAP);
            /* the hook kept no segment of a section it hides: the picture waits on purpose */
            if (held && hook && !strstr(text, "#EXTINF")) held_at = SDL_GetTicks() | 1;
            /* the segments still being made, which Twitch announces for low latency: as ordinary ones (as on the TV) */
            n = pl_prefetch_to_segments(text, n, PL_CAP, NULL);
        }
        buf_free(&b);
        if (!ok) {
            status = mpvw_bridge_status(st, !rc);
            fprintf(stderr, "bridge (win): playlist HTTP %ld\n", st);
            n = 0;
            break;
        }
        status = "200 OK";
        if (served || strstr(text, "#EXTINF") || SDL_GetTicks() - t0 > FIRST_WAIT_MS) break;
        SDL_Delay(1000);
    }
    if (text && slot_gen(slot) != gen) { status = "404 Not Found"; n = 0; }
    answer(c, status, text ? text : "", n);
    if (n) {
        SDL_LockMutex(mx);
        if (slots[slot].gen == gen && !slots[slot].served) {
            slots[slot].served = 1;
            slots[slot].pdt0 = mpvw_start_pdt(text, slots[slot].lead);
        }
        SDL_UnlockMutex(mx);
    }
    free(text);
    shutdown(c, SD_SEND);
    closesocket(c);
    return 0;
}

static int SDLCALL accept_loop(void *ud)
{
    (void)ud;
    for (;;) {
        SOCKET c = accept(listener, NULL, NULL);
        if (c == INVALID_SOCKET) return 0;
        DWORD ms = 5000;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof ms);
        SDL_Thread *t = SDL_CreateThread(serve, "playlist", (void *)(uintptr_t)c);
        if (t) SDL_DetachThread(t);
        else closesocket(c);
    }
}

int bridge_init(void)
{
    WSADATA w;
    mx = SDL_CreateMutex();
    if (!mx || WSAStartup(MAKEWORD(2, 2), &w)) return -1;
    listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int al = sizeof a;
    if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr *)&a, sizeof a) || listen(listener, 8) ||
        getsockname(listener, (struct sockaddr *)&a, &al)) {
        fprintf(stderr, "bridge (win): no local server (%d): the playlist hook is not used\n", WSAGetLastError());
        return -1;
    }
    port = ntohs(a.sin_port);
    SDL_Thread *t = SDL_CreateThread(accept_loop, "bridge", NULL);
    if (t) SDL_DetachThread(t);
    return t ? 0 : -1;
}

/* A recording's variant (slot's generation already counted up): its text, rewritten where parts are muted and with
 * absolute segment URLs, on the local server, so mpv's only playlist request stays on this PC and a recording costs
 * no more round trips to Twitch than before. 0; when the variant could not be read in 4 s, out keeps its URL. */
static int vod_variant(const char *master_url, const char *variant, int slot, char *out, int n)
{
    snprintf(out, (size_t)n, "%s", variant);
    if (!port) return 0;
    Buf v;
    NetOpts o = { .prio = NETP_PLAY, .timeout_ms = 4000 };
    net_request_ex(variant, &o, &v);
    int muted = v.status == 200 && v.data && strstr(v.data, "unmuted");
    char *text = v.status == 200 && v.data ? pl_vod_serveable(v.data, variant) : NULL;
    if (text) muted_put_text(master_url, v.data);
    long st = v.status;
    buf_free(&v);
    if (!text) {
        if (st != 200) fprintf(stderr, "bridge (win): recording variant HTTP %ld, handed over as it is\n", st);
        return 0;
    }
    SDL_LockMutex(mx);
    free(slots[slot].vod);
    slots[slot].vod = text;
    slots[slot].url[0] = 0;
    int g = slots[slot].gen;
    SDL_UnlockMutex(mx);
    snprintf(out, (size_t)n, "http://127.0.0.1:%d/%d/%d/vod.m3u8", port, slot, g);
    fprintf(stderr, "bridge (win): recording%s, served as %s\n", muted ? " with muted parts" : "", out);
    return 0;
}

/* 0 = out is the URL to play; -status when usher refused the master (live 4xx/5xx, a recording 4xx, as hlsbridge.c),
 * out = its error_code or empty; -1 otherwise, out = the master. */
int bridge_resolve(const char *master_url, char *out, int n, int ahead, int slot)
{
    (void)ahead;
    snprintf(out, (size_t)n, "%s", master_url);
    if (pl_is_file_url(master_url)) return 0;
    slot = slot == 1;
    int live = !strstr(master_url, "/vod/");
    Buf b;
    NetOpts o = { .prio = NETP_PLAY };
    net_request_ex(master_url, &o, &b);
    QVariant *q = b.status == 200 && b.data ? calloc(QUALITY_MAX, sizeof *q) : NULL;
    int rc = -1;
    if (q) {
        int nq = quality_from_master(b.data, master_url, q, QUALITY_MAX);
        int k = nq > 1 ? quality_pick(q, nq, quality_current()) : -1;
        if (k > 0 && q[k].url[0]) {
            rc = 0;
            snprintf(out, (size_t)n, "%s", q[k].url);
            if (mx) {
                SDL_LockMutex(mx);
                int g = ++slots[slot].gen;
                free(slots[slot].vod);
                slots[slot].vod = NULL;
                snprintf(slots[slot].url, sizeof slots[slot].url, "%s", live ? q[k].url : "");
                slots[slot].served = 0;
                slots[slot].lead = live_lead;
                slots[slot].t0 = SDL_GetTicks();
                SDL_UnlockMutex(mx);
                if (live && port) {
                    if (master_hook) master_hook(slot, master_url, b.data, q[k].url);
                    snprintf(out, (size_t)n, "http://127.0.0.1:%d/%d/%d/live.m3u8", port, slot, g);
                } else if (!live) {
                    vod_variant(master_url, q[k].url, slot, out, n);
                }
            }
            fprintf(stderr, "bridge (win): variant %s%s\n", q[k].name, live && port ? ", over the local server" : "");
        }
        free(q);
    } else {
        long st = b.status;
        fprintf(stderr, "bridge (win): %s master playlist HTTP %ld\n", live ? "live" : "recording", st);
        if (st >= 400 && st < (live ? 600 : 500)) {
            /* playstart.c: offline, sub-only, gone ...; usher's error_code goes on */
            perr_usher_code(b.data, out, (size_t)n);
            rc = -(int)st;
        }
    }
    buf_free(&b);
    return rc;
}

void bridge_halt(int slot)
{
    if (!mx || slot < 0 || slot > 1) return;
    SDL_LockMutex(mx);
    slots[slot].gen++;
    SDL_UnlockMutex(mx);
}

void bridge_stop(int slot) { bridge_halt(slot); }
void bridge_set_quality(int max_height) { quality_set_current(max_height); }
void bridge_set_playlist_hook(BridgePlaylistHook h) { hook = h; }
/* the hook runs on the server thread of one request, and bridge_stop does not wait for it */
const volatile int *bridge_cancel_flag(void) { return NULL; }
void bridge_set_master_hook(BridgeMasterHook h) { master_hook = h; }

int bridge_resolve_vod(const char *master_url, char *out, int n, long start_ms, int slot)
{
    (void)start_ms;
    return bridge_resolve(master_url, out, n, 0, slot);
}

int bridge_prepare_vod(const char *key, const char *master_url) { (void)key; (void)master_url; return -1; }
int bridge_refresh_prepared_vod(const char *key) { (void)key; return -1; }
int bridge_prepare_live(const char *master_url, int cap) { (void)master_url; (void)cap; return -1; }
int bridge_halts(int slot) { (void)slot; return 0; }
size_t bridge_mem_bytes(void) { return 0; }
size_t bridge_release_halted(void) { return 0; }
int bridge_pieces(int slot, double *secs) { (void)slot; if (secs) *secs = 0; return 0; }

int bridge_held_ms(void)
{
    Uint32 h = held_at;
    return h ? (int)(SDL_GetTicks() - h) : -1;
}
void bridge_expect_halts(int n) { (void)n; }
int bridge_prepare_vod_cap(const char *key, const char *master_url, int cap) { (void)cap; return bridge_prepare_vod(key, master_url); }

int bridge_resolve_prepared_vod(const char *key, long start_ms, int slot, char *out, int n)
{
    (void)key; (void)start_ms; (void)slot; (void)out; (void)n;
    return -1;
}

void bridge_set_live_lead(int n) { (void)n; live_lead = WIN_LIVE_LEAD; }   /* see WIN_LIVE_LEAD */

#else
typedef int hlsbridge_windows_unused;   /* ISO C: no empty translation unit */
#endif
