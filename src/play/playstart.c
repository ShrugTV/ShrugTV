/*
 * The tuned stream start path (playstart.h), moved from the 0.6.x main.c in wave 0 with its timing unchanged:
 * the playback token and, for a TS channel, the running bridge are prepared while the focus rests on a card
 * (700 ms dwell); OK then starts without waiting for either (together 1.5 s of the 1.9 s start, measured on the C3,
 * 2026-11-30). Two bridge slots: the stream that plays and the one being prepared; the hand-over ends the old
 * stream's bridge. In the player the neighbour the next zap goes to is prepared after the picture, so it starts at once.
 * The "time %u:" lines on stderr are the regression measurement; last_start_ms is key press to first picture
 * (testdrive start_ms).
 *
 * P18 (wave 2) added, without touching the timing:
 * - the requests run on the play lane of jobs.h (JP_PLAY for a start, JP_PREFETCH for a prepared stream; one dedupe
 *   tag, so a newer request replaces a queued one as the 0.6.x worker's single slot did);
 * - quality per item (player_live-v6): every new item starts with the setting's height cap (prefs_video_quality_v3,
 *   prefs_VOD_video_quality_v3: 1080/720/480); a menu choice (media_set_quality) holds until the next item;
 * - a prepared stream is reused only when it was prepared with the same low-latency setting, cap and usher hook
 *   result (player_live-v2; LowLatency.matches);
 * - the error retry (player_live-v7: 2 s, 4 s with a fresh token, then the error stands) and the stall watch
 *   (player_live-19: health.c, once a second, pref_player_self_heal);
 * - VOD and clip starts at a position (media_play_at), recordings through the bridge's VOD mode.
 *
 * Windows: the prepared neighbour is also buffered by the second player (warm_tick, media_warm in
 * media_windows.c), muted and unseen, while the player shows a live stream and nothing else needs that player; a zap to
 * it takes that player over (media_play of the same URL). Off with pref_win_zap_warm, in multiview, the mini player, a
 * page preview, audio only, a pause, the background and while a start or retry runs.
 */
#include "playstart.h"
#include "log.h"
#include "app.h"
#include "events.h"
#include "fsutil.h"
#include "health.h"
#include "hlsbridge.h"
#include "jobs.h"
#include "media.h"
#include "net.h"
#include "netstat.h"
#include "playerr.h"
#include "playlist.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "quality.h"
#include "startrules.h"
#include "twitch.h"
#include "volume.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif
#ifdef SHRUG_WINDOWS
#include "media_windows.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* 350 ms: an OK between 350 and 700 ms after the focus came started cold (1.6 s instead of 0.3 s
 * on the C3). Scrolling past a card costs at most its token: drop_stale_prefetch gives up a bridge whose card lost
 * the focus, and do_prefetch checks again after the token */
#define PREFETCH_DWELL_MS 350
/* Stage 1 of the prepared start: after 150 ms of focus only the playback token, on the ui lane,
 * so OK between 150 and 350 ms skips it (215 ms on the C3) and a speculative token never holds the play lane */
#define TOKEN_DWELL_MS 150
#define TOKEN_WAIT_MAX_MS 600       /* stage 2 waits at most this long for a stage 1 that has not run yet */
#define HEALTH_TICK_MS 1000
/* Keeping the live edge: a stall that left the picture this far past where the item normally
 * plays goes back to the edge (assumption, to be tuned on the TV: with low latency the user wants the edge, without
 * it a few seconds more are fine) */
#define EDGE_BEHIND_LL_MS 4000
#define EDGE_BEHIND_MS 8000
/* A step up the player could not make now (mini player) is asked again this much later (#568) */
#define QRAISE_RETRY_MS 2000

/* Recordings and clips are prepared too: a recording card after the dwell (token and playlists,
 * bridge_prepare_vod), the next recording of the end card, a clip card and the next clip of the queue (its URL) */
#define ITEM_PREP_FRESH_MS 60000    /* the same card is not prepared again within this (a failed one neither) */

enum { PS_NONE, PS_PLAY, PS_PREFETCH, PS_PLAY_VOD, PS_PREPARE_VOD, PS_TOKEN, PS_PREPARE_CLIP, PS_REFRESH_VOD, PS_SECOND, PS_LISTS };

/* One request of the start path; owned by the job until its done() */
typedef struct {
    int kind;
    unsigned seq;               /* PS_PLAY / PS_PLAY_VOD: the start it belongs to (a newer one supersedes it) */
    char login[64];
    Item item;                  /* PS_PLAY_VOD */
    long start_ms;              /* PS_PLAY_VOD */
    int cap;                    /* height cap for the bridge (quality.h) */
    char sig[160];              /* what the prepared URL depends on besides the login (prefetch) */
    int halts;                  /* bridge_halts of its slot when it was asked for */
    int warm;                   /* PS_PLAY: a quality change of the item that plays (its token while still valid) */
} PsJob;

static SDL_mutex *lock;

static char status_text[120];       /* "" or why the last start failed */
/* status_text is final, no retry: usher said the channel is offline, or refused a fresh token */
static int start_final;
/* The text of a start that found the channel offline (usher 404). player.c compares ps_error() with it and shows the
 * "stream ended" card instead of the playback error */
#define OFFLINE_TEXT "Channel offline"
static char play_url[4400];
static int play_ready;
static int play_prepared;           /* the URL was prepared ahead */
static int play_url_slot;           /* the bridge slot play_url comes from */
static long play_start_ms;          /* -1 live, else the VOD/clip start position */
static int play_slot;               /* where do_play prepares an unprepared stream */
static unsigned play_seq;           /* the newest start request */
/* The bridge slot of the stream that plays; anything prepared goes into the other one */
static int cur_slot;

/* Prepared while the focus rests on a card (or the neighbour in the player) */
static char pf_login[64];           /* asked for */
static char pf_ready_login[64];     /* prepared */
static char pf_url[4400];
static char pf_sig[160];            /* low latency, cap and usher hook result it was prepared with */
static char pf_ask_sig[160];        /* the same for the one asked for (in flight) */
static Uint32 pf_at;
static int pf_slot;
/* The last prefetch that failed (offline, refused, no token): not asked again for PREFETCH_FRESH_MS, so the focus on an
 * offline card does not fetch its master every loop pass */
static char pf_fail_login[64];
static Uint32 pf_fail_at;

/* main thread state */
static int started;                 /* the lock exists */
static int pending;                 /* jobs submitted and not done (stage 1 tokens not counted) */
static int tk_jobs;                 /* stage 1 token jobs submitted and not done */
static int bg_jobs;                 /* recording and clip preparations submitted and not done (ui lane) */
static struct { char key[ITEM_ID_MAX + 4]; Uint32 at; } item_asked[4];   /* item_prep_asked */
static char tk_asked[64];           /* the last stage 1 asked for, and when */
static Uint32 tk_asked_at;
/* ps_prepare_token while a stage 1 runs: the next one waits here and is asked when that job is
 * done, instead of replacing it in the queue (the player asks for both neighbours' tokens one after the other); a newer
 * call replaces a waiting one, as the queue's tag did */
static char tk_next[64];
static int warm_start;              /* the next start_live is a quality change of the item that plays */
static int started_cap = -2;        /* the cap the item that plays was started with */
/* What the TV was handed for the live stream that plays: a return to the player reloads it at the live edge while
 * its bridge runs (ps_reload_live) */
static char cur_url[4400];
static Uint32 cur_url_at;
static int edge_reloads;            /* testdrive */
static int cur_vod_bridged;         /* the recording that plays is remuxed by the bridge (ps_vod_bridged) */
static int preview;                 /* ps_preview: 0 no, 1 a live stream, 2 a clip plays muted on a page (want_play too),
                                     * 3 the mini player: the player's live stream goes on in a window (#552), 4 page_warm */
static int preview_failed;
/* The focused card's stream in the player ahead of OK, muted and behind the page: preview 4, the
 * preview_promote of the page previews takes it over. Developer switch, off: the file dev_warm in the app folder */
#define PAGE_WARM_REST_MS 700u
#define PAGE_WARM_HOLD_MS 60000u    /* about 1 MB/s for a card nobody opens: not for longer */
static int page_warm;               /* the switch */
static int page_warm_over;          /* this card had its turn (failed, or nobody pressed OK) */
static Uint32 page_warm_at;
/* the second video of multiview (ps_second): asked for, its URL on the way or handed to media2 */
static int second;                  /* 0 none, 1 waits for the first video's picture, 2 its URL is on the way, 3 loaded */
static int second_slot, second_ready, second_failed, second_tries, second_volume;
static unsigned second_seq;
static Uint32 second_at;            /* a retry is due then (0 = none) */
static char second_login[64];
static char second_url[4400];
static Rectf second_window;
static int want_play;               /* a player wants what is started (0.6.x: screen == SCREEN_PLAYER) */
static int is_live;
static Uint32 playing_since;
static Item dwell_item;             /* focused card */
static int dwell_set;
static Uint32 focus_since;
static Item neighbour;              /* the player's neighbour the next zap goes to */
static int neighbour_set;
static int zapped;                  /* the item that plays took another live stream's place in the player */
static char lists_login[2][64];     /* ps_prepare_lists: still to do, "" = none */
#ifdef SHRUG_DESKTOP
static char td_prep[64], td_lists[64];      /* testdrive ps_ahead_is: the last ones prepared */
#endif
static Uint32 ok_at;                /* key press of the running start */
static int waiting_first_picture;
static int waiting_picture;         /* the same until a frame of it is shown (picture_ms; PLAYING may come before) */
static int url_wanted;              /* a start has no URL yet: what plays meanwhile is the stream before it */
static Uint32 last_start_ms;
/* what the start had in hand when its URL went to the player, for the "playing after" line */
static struct { int prepared, pieces; double secs; Uint32 url_ms; } had;
static PsHooks hooks;

/* the item that plays: quality, error retry and stall watch */
static char cur_key[160];            /* "L:<login>", "V:<id>", "C:<slug>" */
static Item cur_item;
static Health health;
static int (*hold_fn)(void);        /* ps_set_hold: the picture waits on purpose, so the stall watch waits too */
static Retry retry;
static Uint32 retry_at;             /* a retry is due then (0 = none) */
static Uint32 held_since;           /* first start that failed while the picture waited on purpose (#656) */
static int final_error;             /* the retries or the watch gave up: the error stands until a new start */
static char last_error[160];
static Uint32 health_at;            /* next stall check */
static AppTimer health_timer;
static int health_reloads, retries; /* counters for the log and testdrive */
static EdgeKeep edge;               /* where the live item normally plays behind its edge */
static int edge_keeps;              /* testdrive: stalls after which it went back to the edge */
static Uint32 paused_at;            /* ps_note_pause: the live stream was paused then (0 = not) */
static QualityWatch qwatch;         /* stalls of the item and the steps down made for them */
static int (*qstep_fn)(int dir, int cap, const char *login);
static int qsteps;                  /* testdrive: steps made (down and up) */
static long long qcalm_ms = QWATCH_CALM_MS;
/* The network and the item that plays: net_lost = the network went away while it was wanted (or
 * it started without one); while offline no retry and no stall reload starts it again (each would only fail, and the
 * stall watch gave up after three), and EV_NET 1 loads it again at once unless its picture still moves. */
static int net_lost;
static int net_reloads;             /* testdrive: loads again on the network's return */
static long off_pos = -2;           /* the position at the last check while offline, and when it last moved */
static Uint32 off_move_at;
/* Last known position of the recording that plays: a reload or retry resumes there. The pipeline is already stopped
 * (IDLE, position -1) when a retry is due, and a fresh load reports no position until its first event. */
static long vod_pos;

/* ---- helpers ---- */

static void noop(void *ud) { (void)ud; }

/* Halts the play lane made itself (a superseded start releases its slot): they give up nothing that waits behind.
 * A start's count is taken without them and compared with them added; both under the lock. */
static int lane_halts[2];
static void lane_release(int slot)
{
    SDL_LockMutex(lock);
    lane_halts[slot ? 1 : 0]++;
    media_release(slot);
    SDL_UnlockMutex(lock);
}
static int halts_expected(const int halts, int slot)
{
    SDL_LockMutex(lock);
    int n = halts + lane_halts[slot ? 1 : 0];
    SDL_UnlockMutex(lock);
    return n;
}

static int in_background;           /* EV_FOREGROUND 0: nothing is prepared on a page */
static void on_foreground(int ev, int on, void *data, void *ud);
static void on_net(int ev, int a, void *data, void *ud);

static SDL_cond *tok_cond;

static void ensure_started(void)
{
    if (started) return;
    lock = SDL_CreateMutex();
    tok_cond = SDL_CreateCond();
    started = 1;
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    app_listen(EV_NET, on_net, NULL);
    in_background = !app_foreground();   /* the event before the first use is gone */
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
    char path[600];
    page_warm = fs_exists(fs_join(path, sizeof path, app_data_dir(), "dev_warm"));
    if (page_warm) fprintf(stderr, "playstart: dev_warm, the focused card loads behind the page\n");
#endif
}

/* The last playback tokens' master URLs, one per login: a prefetch dropped while its bridge started, a card visited
 * again, a retry or the neighbour take it instead of asking again (215 ms on the C3). Four places,
 * the oldest is replaced: with one, the neighbour's or the switcher card's token pushed out the one of the channel that
 * plays, and its quality change and quality list asked again. Six since: the player prepares the
 * tokens of the neighbour behind and the second one ahead beside the next one's. Only worker threads use them; restart_item
 * drops them
 * from the main thread, so they are read and written under the lock. Twitch's token holds far longer than
 * TOKEN_FRESH_MS.
 * One request per login at a time: a start or stage 2 that needs the token stage 1 is fetching right now waits for
 * that answer instead of asking a second time. */
#define TOK_CACHE 6
static struct { char login[64]; char url[4400]; Uint32 at; } tok_cache[TOK_CACHE];
#define TOK_BUSY 4
static char tok_busy[TOK_BUSY][64];    /* logins whose token is being fetched */
static int tok_requests;               /* tw_playback_url calls (testdrive ps_tokens) */
#ifdef SHRUG_DESKTOP
static int tok_mark;                   /* testdrive ps_tokens_mark: ps_tokens_since counts from here */
#endif

/* The kept token fits login (lock held). warm: a quality change of the item that plays, which takes it as long as
 * Twitch accepts it instead of only for TOKEN_FRESH_MS */
static int tok_at_login(const char *login)    /* lock held; -1 = none kept */
{
    for (int i = 0; i < TOK_CACHE; i++) if (tok_cache[i].login[0] && !strcmp(tok_cache[i].login, login)) return i;
    return -1;
}

/* The kept token of login, if usable (lock held): its index, else -1 */
static int token_usable(const char *login, int warm, Uint32 *age)
{
    int i = tok_at_login(login);
    if (i < 0) return -1;
    *age = SDL_GetTicks() - tok_cache[i].at;
    return sr_token_usable(tok_cache[i].url, *age, warm, (long long)time(NULL)) ? i : -1;
}

static void tok_store(const char *login, const char *url)   /* lock held */
{
    int i = tok_at_login(login);
    if (i < 0) {
        i = 0;
        for (int k = 0; k < TOK_CACHE; k++) {
            if (!tok_cache[k].login[0]) { i = k; break; }
            if ((Sint32)(tok_cache[k].at - tok_cache[i].at) < 0) i = k;
        }
    }
    snprintf(tok_cache[i].login, sizeof tok_cache[i].login, "%s", login);
    snprintf(tok_cache[i].url, sizeof tok_cache[i].url, "%s", url);
    tok_cache[i].at = SDL_GetTicks();
}

static int tok_busy_at(const char *login)     /* lock held; -1 = not being fetched */
{
    for (int i = 0; i < TOK_BUSY; i++) if (tok_busy[i][0] && !strcmp(tok_busy[i], login)) return i;
    return -1;
}

static int playback_url(const char *login, char *url, int n, int warm)
{
    SDL_LockMutex(lock);
    int waited = 0;
    for (;;) {
        Uint32 age = 0;
        int k = token_usable(login, warm, &age);
        if (k >= 0) {
            snprintf(url, (size_t)n, "%s", tok_cache[k].url);
            SDL_UnlockMutex(lock);
            fprintf(stderr, "time %u: token of %s reused (%u ms old%s)\n", SDL_GetTicks(), login, age,
                    waited ? ", after waiting for its request" : "");
            return 0;
        }
        /* the same token is on its way (stage 1): its answer, not a second request */
        if (tok_busy_at(login) < 0 || waited) break;
        waited = 1;
        fprintf(stderr, "time %u: token of %s: waiting for the running request\n", SDL_GetTicks(), login);
        while (tok_busy_at(login) >= 0)
            if (SDL_CondWaitTimeout(tok_cond, lock, 12000) == SDL_MUTEX_TIMEDOUT) break;
    }
    int b = -1;
    for (int i = 0; i < TOK_BUSY && b < 0; i++) if (!tok_busy[i][0]) b = i;
    if (b >= 0) snprintf(tok_busy[b], sizeof tok_busy[b], "%s", login);
    tok_requests++;
    SDL_UnlockMutex(lock);
    int rc = tw_playback_url(login, url, n);
    SDL_LockMutex(lock);
    if (b >= 0) tok_busy[b][0] = 0;
    if (rc == 0) tok_store(login, url);
    SDL_CondBroadcast(tok_cond);
    SDL_UnlockMutex(lock);
    return rc == 0 ? 0 : rc == -2 ? -2 : -1;      /* -2: no answer at all */
}

/* A start that failed must not take the same token again: it may be the cause. restart_item (every retry) and
 * fail_for_good (the error card, whose OK starts again at once) drop it - only the failed channel's
 *: forget_token(NULL) also threw away the prepared tokens of the neighbours */
static void forget_token(const char *login)
{
    SDL_LockMutex(lock);
    for (int i = 0; i < TOK_CACHE; i++)
        if (!login || !strcmp(tok_cache[i].login, login)) tok_cache[i].login[0] = 0;
    SDL_UnlockMutex(lock);
}

/* The mini player's retry (pl_mini.c): its new start must not take the token that may have failed */
void ps_forget_token(const char *login)
{
    if (!started || !login || !login[0]) return;
    forget_token(login);
    fprintf(stderr, "time %u: token of %s dropped (retry)\n", SDL_GetTicks(), login);
}

/* The last clip URLs: the next clip of the queue and a clip card the focus rested on are fetched
 * ahead on the ui lane, so their start skips the clip GQL (150-450 ms, estimated). A URL is taken while its token holds
 * (the URL-encoded "expires", CLIP_URL_MARGIN_S to spare). Worker threads, under the lock. */
#define CLIP_CACHE 4
static struct { char slug[ITEM_ID_MAX]; char url[4400]; Uint32 at; } clip_cache[CLIP_CACHE];
static int clip_preps;              /* clip URLs fetched ahead (testdrive ps_clip_preps) */
static int clip_hits;               /* starts that took one (testdrive ps_clip_hits) */

static int clip_valid(int i)        /* lock held */
{
    if (!clip_cache[i].slug[0]) return 0;
    return sr_clip_usable(clip_cache[i].url, SDL_GetTicks() - clip_cache[i].at, (long long)time(NULL));
}

static int clip_at(const char *slug)   /* lock held; -1 = none valid */
{
    for (int i = 0; i < CLIP_CACHE; i++)
        if (clip_cache[i].slug[0] && !strcmp(clip_cache[i].slug, slug)) return clip_valid(i) ? i : -1;
    return -1;
}

static void clip_store(const char *slug, const char *url)   /* lock held */
{
    int i = -1;
    for (int k = 0; k < CLIP_CACHE && i < 0; k++) if (!strcmp(clip_cache[k].slug, slug)) i = k;
    for (int k = 0; k < CLIP_CACHE && i < 0; k++) if (!clip_cache[k].slug[0]) i = k;
    if (i < 0) {
        i = 0;
        for (int k = 1; k < CLIP_CACHE; k++) if ((Sint32)(clip_cache[k].at - clip_cache[i].at) < 0) i = k;
    }
    snprintf(clip_cache[i].slug, sizeof clip_cache[i].slug, "%s", slug);
    snprintf(clip_cache[i].url, sizeof clip_cache[i].url, "%s", url);
    clip_cache[i].at = SDL_GetTicks();
}

/* A clip's URL: the kept one, else asked for (and kept). 0 = ok. */
static int clip_url(const char *slug, char *url, size_t n, int *kept)
{
    SDL_LockMutex(lock);
    int i = clip_at(slug);
    if (i >= 0) snprintf(url, n, "%s", clip_cache[i].url);
    SDL_UnlockMutex(lock);
    *kept = i >= 0;
    if (i >= 0) return 0;
    int rc = tw_clip_url(slug, url, n);
    if (rc != 0) return rc;                 /* -2: no answer (the error card's cause) */
    SDL_LockMutex(lock);
    clip_store(slug, url);
    SDL_UnlockMutex(lock);
    return 0;
}

/* A start that failed must not take the kept clip URL again (restart_item, fail_for_good) */
static void forget_clips(void)
{
    SDL_LockMutex(lock);
    for (int i = 0; i < CLIP_CACHE; i++) clip_cache[i].slug[0] = 0;
    SDL_UnlockMutex(lock);
}

/* The digits of a recording's id: the key bridge_prepare_vod keeps it under ("v123" and "123" are one recording) */
static void vod_key_of(const char *id, char *out, size_t n)
{
    size_t k = 0;
    for (const char *p = id ? id : ""; *p && k + 1 < n; p++) if (*p >= '0' && *p <= '9') out[k++] = *p;
    out[k] = 0;
}

/* The live master playlist with the settings applied.
 * No static buffers in this function or in the job functions below: jobs with the same tag type
 * may run on two ui-lane threads at once, and a shared buffer then hands one card's URL to the other. Local arrays of
 * a few KB are fine on the worker threads (default stack, do_token always had one). */
static int live_url(const char *login, char *url, int n, int warm)
{
    int rc = playback_url(login, url, n, warm);
    if (rc != 0) return rc;
    if (hooks.usher_url) {
        char alt[4400];
        if (hooks.usher_url(login, url, alt, sizeof alt)) snprintf(url, (size_t)n, "%s", alt);
    }
    /* Low latency as in the Android app: usher's fast_bread flag (pref_low_latency, on by default) */
    if (pref_bool(PREF_pref_low_latency) && strlen(url) + 20 < (size_t)n) strcat(url, "&fast_bread=true");
    /* and on the TV the bridge joins nearer the edge: the flag alone left the picture 8-10 s behind live, the same as
     * without it (measured on the C3) */
    bridge_set_live_lead(pref_bool(PREF_pref_low_latency) ? LL_LEAD : FULL_LEAD);
    return 0;
}

/* What a prepared URL of login depends on besides the login: the low-latency flag (player_live-v2), the height cap
 * and where the usher hook sends the request (its result up to the query). Main thread. */
static void config_sig(const char *login, int cap, char *out, size_t n)
{
    char base[120] = "";
    if (hooks.usher_url) {
        char probe[160], alt[400];
        snprintf(probe, sizeof probe, "https://usher.ttvnw.net/api/channel/hls/%s.m3u8", login);
        if (hooks.usher_url(login, probe, alt, sizeof alt)) {
            alt[strcspn(alt, "?")] = 0;
            snprintf(base, sizeof base, "%s", alt);
        }
    }
    snprintf(out, n, "ll=%d;cap=%d;usher=%s", pref_bool(PREF_pref_low_latency) ? 1 : 0, cap, base);
}

/* The setting's cap for a new item */
static int setting_cap(int vod)
{
    PrefId id = pref_id(vod ? "prefs_VOD_video_quality_v3" : "prefs_video_quality_v3");
    return quality_cap(id == PREF_NONE ? 0 : (int)pref_int(id));
}

/* A prepared URL for login, if still valid and prepared with the same settings; caller holds the lock */
static int prepared_for(const char *login, const char *sig, char *out, size_t n)
{
    if (!pf_ready_login[0] || strcmp(pf_ready_login, login) != 0) return 0;
    if (strcmp(pf_sig, sig) != 0) {
        fprintf(stderr, "playstart: prepared %s not used (%s, now %s)\n", login, pf_sig, sig);
        return 0;
    }
    int running = strstr(pf_url, "/live.mp4") != NULL;     /* the TV's bridge keeps producing */
#ifdef SHRUG_WINDOWS
    running = running || media_warm_plays(pf_url);          /* the warm player keeps fetching its playlist */
#endif
    if (!sr_prepared_usable(SDL_GetTicks() - pf_at, running)) return 0;
    snprintf(out, n, "%s", pf_url);
    play_url_slot = pf_slot;
    pf_ready_login[0] = 0;  /* from now on it is the stream that plays, not a prepared one */
    pf_login[0] = 0;
    return 1;
}

/* ---- the play lane (jobs.h) ---- */

/* A prefetch that gave nothing (worker thread): it is no longer in flight (ps_idle) and not asked again at once */
static void prefetch_failed(const char *login, const char *why)
{
    SDL_LockMutex(lock);
    if (!strcmp(pf_login, login)) {
        pf_login[0] = 0;
        pf_ready_login[0] = 0;
    }
    snprintf(pf_fail_login, sizeof pf_fail_login, "%s", login);
    pf_fail_at = SDL_GetTicks();
    SDL_UnlockMutex(lock);
    fprintf(stderr, "time %u: prefetch of %s failed (%s)\n", SDL_GetTicks(), login, why);
}

static int prefetch_failed_recently(const char *login)    /* main thread */
{
    SDL_LockMutex(lock);
    int f = pf_fail_login[0] && !strcmp(pf_fail_login, login) && SDL_GetTicks() - pf_fail_at < PREFETCH_FRESH_MS;
    SDL_UnlockMutex(lock);
    return f;
}

/* ---- connections while the token is on the way ----
 * A cold start asks for the token, then the master (usher), then the media playlist, and connected to the last two one
 * after the other. Now both connections are made while the token is fetched: a small request to each host parks a warm
 * handle in net.c's pool. The playlist is on one of three hosts, kept over runs in HOME/playlist_hosts.txt. At most once in WARM_HOSTS_MS; not on the PC (its recordings know no such request) and not
 * when the usher hook sends the master's request somewhere else. */
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)     /* ExoPlayer connects itself */
#define WARM_HOSTS_MS 8000
#define HOSTS_FILE "playlist_hosts.txt"
static int warm_host(void *ud)
{
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_PLAY;
    o.timeout_ms = 3000;
    o.max_bytes = 16384;
    Buf b;
    net_request_ex(ud, &o, &b);
    buf_free(&b);
    free(ud);
    return 0;
}

static void warm_hosts(const char *login, int warm)
{
    static Uint32 last;              /* play lane only */
    Uint32 age, now = SDL_GetTicks();
    SDL_LockMutex(lock);
    int kept = token_usable(login, warm, &age) >= 0;
    SDL_UnlockMutex(lock);
    if (kept || (last && now - last < WARM_HOSTS_MS)) return;
    last = now ? now : 1;
    char hosts[400], probe[160], alt[4400];
    snprintf(probe, sizeof probe, "https://usher.ttvnw.net/api/channel/hls/%s.m3u8", login);
    if (hooks.usher_url && hooks.usher_url(login, probe, alt, sizeof alt)) return;
    static int loaded;
    char path[640];
    if (!loaded) {
        loaded = 1;
        char *f = fs_read_all(fs_join(path, sizeof path, app_data_dir(), HOSTS_FILE), NULL);
        if (f) bridge_set_playlist_hosts(f);
        free(f);
    }
    int n = snprintf(hosts, sizeof hosts, "https://usher.ttvnw.net/\n");
    bridge_playlist_hosts(hosts + n, (int)sizeof hosts - n);
    for (char *p = hosts, *e; (e = strchr(p, '\n')) != NULL; p = e + 1) {
        *e = 0;
        char *c = strdup(p);
        SDL_Thread *t = c ? SDL_CreateThread(warm_host, "warmhost", c) : NULL;
        if (t) SDL_DetachThread(t);
        else free(c);
    }
}

static void write_hosts(void *ud)
{
    char path[640];
    fs_write_atomic(fs_join(path, sizeof path, app_data_dir(), HOSTS_FILE), ud, strlen(ud));
    free(ud);
}

/* A host that is new in the list goes to the disk, for the first start of the next run */
static void keep_hosts(void)
{
    static size_t kept;              /* play lane only; the list only grows up to three */
    char hosts[400];
    bridge_playlist_hosts(hosts, sizeof hosts);
    size_t n = strlen(hosts);
    if (n == kept) return;
    kept = n;
    char *c = strdup(hosts);
    if (c) io_submit(write_hosts, c);
}
#else
static void warm_hosts(const char *login, int warm) { (void)login; (void)warm; }
static void keep_hosts(void) { }
#endif

static void do_prefetch(PsJob *j)
{
    SDL_LockMutex(lock);
    int slot = pf_slot;
    int wanted = !strcmp(pf_login, j->login);
    SDL_UnlockMutex(lock);
    if (!wanted) return;      /* another card was asked for meanwhile */
    char url[4400], playable[4400];
    warm_hosts(j->login, 0);
    if (live_url(j->login, url, sizeof url, 0) != 0) { prefetch_failed(j->login, "no token"); return; }
    SDL_LockMutex(lock);
    wanted = !strcmp(pf_login, j->login);
    SDL_UnlockMutex(lock);
    if (!wanted) return;      /* dropped while the token came (drop_stale_prefetch): no bridge for it */
    bridge_set_quality(j->cap);
    bridge_expect_halts(halts_expected(j->halts, slot));
    media_prepare(url, playable, sizeof playable, 1, slot);
    bridge_expect_halts(-1);
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)     /* no bridge there, the halt count stays 0 */
    if (bridge_halts(slot) != halts_expected(j->halts, slot)) {
        /* halted while it resolved (the bridge returns -1 then, and media_prepare's fallback is
         * the master, which must not count as prepared): asked again by the usual rules */
        SDL_LockMutex(lock);
        if (!strcmp(pf_login, j->login)) pf_login[0] = 0;
        SDL_UnlockMutex(lock);
        fprintf(stderr, "time %u: prefetch of %s halted\n", SDL_GetTicks(), j->login);
        return;
    }
#endif
    int refused = sr_refused_status(playable);
    if (refused) {
        /* offline (404) or a refused token: nothing prepared, no bridge runs. A refused token is not taken again */
        char why[40];
        snprintf(why, sizeof why, "master HTTP %d", refused);
        if (refused == 401 || refused == 403) forget_token(j->login);
        prefetch_failed(j->login, why);
        return;
    }
    SDL_LockMutex(lock);
    wanted = !strcmp(pf_login, j->login);
    SDL_UnlockMutex(lock);
    if (!wanted) {
        /* dropped while its bridge started: it must not run on for nobody. Safe on this lane: every start and
         * prefetch runs here one after the other, and the next one stops the slot before it uses it */
        lane_release(slot);
        return;
    }
    SDL_LockMutex(lock);
    if (!strcmp(pf_login, j->login)) {
        snprintf(pf_ready_login, sizeof pf_ready_login, "%s", j->login);
        snprintf(pf_url, sizeof pf_url, "%s", playable);
        snprintf(pf_sig, sizeof pf_sig, "%s", j->sig);
        pf_at = SDL_GetTicks();
    }
    SDL_UnlockMutex(lock);
    fprintf(stderr, "time %u: prefetched %s\n", SDL_GetTicks(), j->login);
}

static void do_play(PsJob *j)
{
    SDL_LockMutex(lock);
    /* OK came while the prefetch for this channel ran: it is ready now */
    if (j->seq == play_seq && prepared_for(j->login, j->sig, play_url, sizeof play_url)) {
        play_ready = play_prepared = 1;
        play_start_ms = -1;
        SDL_UnlockMutex(lock);
        fprintf(stderr, "time %u: url ready (prefetched)\n", SDL_GetTicks());
        return;
    }
    int slot = play_slot;
    SDL_UnlockMutex(lock);
    char url[4400];
    warm_hosts(j->login, j->warm);
    int tok_rc = live_url(j->login, url, sizeof url, j->warm);
    int ok = tok_rc == 0;
    fprintf(stderr, "time %u: playback token\n", SDL_GetTicks());
    /* Superseded while the token came (the next zap, Back): no bridge for it. media_stop's abort is gone by now,
     * bridge_resolve clears it, so the bridge would be built in full with the next start waiting behind it on this
     * lane */
    SDL_LockMutex(lock);
    int live = j->seq == play_seq;
    SDL_UnlockMutex(lock);
    if (!live) {
        fprintf(stderr, "time %u: start of %s superseded\n", SDL_GetTicks(), j->login);
        return;
    }
    char playable[4400];
    int refused = 0;
    if (ok) {
        for (int attempt = 0;; attempt++) {
            bridge_set_quality(j->cap);
            bridge_expect_halts(halts_expected(j->halts, slot));
            media_prepare(url, playable, sizeof playable, 0, slot);
            bridge_expect_halts(-1);
            refused = sr_refused_status(playable);
            if (sr_master(refused, attempt) != SR_NEW_TOKEN) break;
            /* the kept token was refused: once more with a new one at once, not after the retry's 2 s */
            fprintf(stderr, "time %u: master of %s answered %d, new token\n", SDL_GetTicks(), j->login, refused);
            forget_token(j->login);
            tok_rc = live_url(j->login, url, sizeof url, 0);
            ok = tok_rc == 0;
            SDL_LockMutex(lock);
            live = j->seq == play_seq;
            SDL_UnlockMutex(lock);
            if (!live) {
                fprintf(stderr, "time %u: start of %s superseded\n", SDL_GetTicks(), j->login);
                return;
            }
            if (!ok) break;
        }
    }
    if (ok && refused) {
        /* usher refused: nothing is loaded on the TV (it fetched the same 404 itself before), no retry */
        fprintf(stderr, "time %u: %s: master HTTP %d, %s\n", SDL_GetTicks(), j->login, refused,
                refused == 404 ? "offline" : "refused");
    } else if (ok) {
        fprintf(stderr, "time %u: url ready\n", SDL_GetTicks());
        keep_hosts();
        snprintf(url, sizeof url, "%s", playable);
        SDL_LockMutex(lock);
        live = j->seq == play_seq;
        SDL_UnlockMutex(lock);
        if (!live) {
            /* superseded while its bridge started: nobody takes it over, so it must not run on. Safe on this lane,
             * as in do_prefetch: the next start stops the slot before it uses it */
            lane_release(slot);
            fprintf(stderr, "time %u: start of %s superseded, bridge released\n", SDL_GetTicks(), j->login);
            return;
        }
    }
    SDL_LockMutex(lock);
    if (j->seq == play_seq) {
        if (ok && !refused) {
            snprintf(play_url, sizeof play_url, "%s", url);
            play_url_slot = slot;
            play_start_ms = -1;
            play_ready = 1;
            play_prepared = 0;
        } else if (ok && sr_master(refused, 1) == SR_OFFLINE) {
            snprintf(status_text, sizeof status_text, "%s", OFFLINE_TEXT);
            start_final = 1;
        } else if (ok) {
            /* a fresh token refused as well: another one 2 s later would not do better. usher's error_code goes on
             * (geo block, subscribers only) */
            sr_refusal_text(playable, refused, status_text, sizeof status_text);
            start_final = sr_master(refused, 1) == SR_REFUSED;
        } else {
            snprintf(status_text, sizeof status_text, "%s", sr_token_failure(tok_rc));
        }
    }
    SDL_UnlockMutex(lock);
}

/* A recording the user may start soon: the live stream's archive before a rewind, the card the
 * focus rests on, the next recording of the end card. Kept by the bridge (several at once, until
 * their token runs out); a TS recording only, an fMP4 one is handed to the TV directly anyway. */
static void do_prepare_vod(PsJob *j)
{
    char url[4400];
    char key[32];
    vod_key_of(j->item.id, key, sizeof key);
    if (!key[0] || tw_vod_url(key, url, sizeof url) != 0) return;
    if (bridge_prepare_vod_cap(key, url, j->cap) == 0)
        fprintf(stderr, "time %u: recording %s prepared\n", SDL_GetTicks(), key);
}

/* A clip the user may start soon: its URL (the next clip of the queue, a focused clip card) */
static void do_prepare_clip(PsJob *j)
{
    char url[4400];
    SDL_LockMutex(lock);
    int have = clip_at(j->item.id) >= 0;
    SDL_UnlockMutex(lock);
    if (have) return;
    if (tw_clip_url(j->item.id, url, sizeof url) != 0) return;
    SDL_LockMutex(lock);
    clip_store(j->item.id, url);
    clip_preps++;
    SDL_UnlockMutex(lock);
    fprintf(stderr, "time %u: clip %s prepared\n", SDL_GetTicks(), j->item.id);
}

/* The second video of multiview: token and master, through the bridge slot the first video does not use */
static void do_second(PsJob *j)
{
    char url[4400], playable[4400] = "";
    SDL_LockMutex(lock);
    int wanted = j->seq == second_seq, slot = second_slot;
    SDL_UnlockMutex(lock);
    if (!wanted) return;
    int ok = live_url(j->login, url, sizeof url, 0) == 0;
    if (ok) {
        bridge_set_quality(j->cap);
        media_prepare(url, playable, sizeof playable, 1, slot);
        int refused = sr_refused_status(playable);
        if (refused) ok = 0;
        if (refused == 401 || refused == 403) forget_token(j->login);
    }
    SDL_LockMutex(lock);
    wanted = j->seq == second_seq;
    if (wanted && ok) {
        snprintf(second_url, sizeof second_url, "%s", playable);
        second_ready = 1;
    } else if (wanted) {
        second_failed = 1;
    }
    SDL_UnlockMutex(lock);
    if (!wanted && ok) lane_release(slot);
}

static void do_play_vod(PsJob *j)
{
    SDL_LockMutex(lock);
    int slot = play_slot;
    SDL_UnlockMutex(lock);
    /* A clip is a plain MP4 for the TV's own player; a recording goes through the bridge's VOD mode, which hands the
     * TV the variant within the cap (and serves the playlist itself when muted parts need the rewrite) */
    char url[4400], playable[4400];
    int ok = -1, prepared = 0;
    if (j->item.kind == IT_VOD) {
        /* prepared (the archive of the live stream): no token, no playlists */
        char key[32];
        vod_key_of(j->item.id, key, sizeof key);
        bridge_set_quality(j->cap);
        prepared = bridge_resolve_prepared_vod(key, j->start_ms, slot, playable, sizeof playable) == 0;
        if (prepared) {
            snprintf(url, sizeof url, "%s", playable);
            fprintf(stderr, "time %u: url ready (recording prepared)\n", SDL_GetTicks());
            ok = 0;
        } else {
            ok = tw_vod_url(j->item.id, url, sizeof url);
        }
    } else if (j->item.kind == IT_CLIP) {
        int kept = 0;
        ok = clip_url(j->item.id, url, sizeof url, &kept);
        if (ok == 0 && kept) {
            SDL_LockMutex(lock);
            clip_hits++;
            SDL_UnlockMutex(lock);
            prepared = 1;
            fprintf(stderr, "time %u: url ready (clip prepared)\n", SDL_GetTicks());
        }
    }
    char why[80] = "";
    int final = 0;
    if (ok != 0) snprintf(why, sizeof why, "%s", sr_token_failure(ok));
    ok = ok == 0;
    if (ok && j->item.kind == IT_VOD && !prepared) {
        int rc = bridge_resolve_vod(url, playable, sizeof playable, j->start_ms, slot);
        if (rc == 0) {
            snprintf(url, sizeof url, "%s", playable);
        } else if (rc <= -400) {
            /* usher refused the recording (gone, subscribers only, restricted; the code in playable): the TV would
             * fetch the same refusal. Final when it is gone or usher said why, else the retries run as before
             * */
            char code[80];
            snprintf(code, sizeof code, "!http %d %.48s", -rc, playable);
            sr_refusal_text(code, -rc, why, sizeof why);
            ok = 0;
            final = rc == -404 || playable[0];
        }
    }
    SDL_LockMutex(lock);
    if (j->seq == play_seq) {
        if (ok) {
            snprintf(play_url, sizeof play_url, "%s", url);
            play_url_slot = slot;
            play_start_ms = j->start_ms > 0 ? j->start_ms : 0;
            play_ready = 1;
            play_prepared = prepared;
        } else {
            snprintf(status_text, sizeof status_text, "%s", why[0] ? why : "Playback failed");
            start_final = final;
        }
    }
    SDL_UnlockMutex(lock);
}

/* Stage 1 (ui lane): the token only, while the focus is still on its card */
static void do_token(PsJob *j)
{
    SDL_LockMutex(lock);
    Uint32 age = 0;
    int skip = token_usable(j->login, 0, &age) >= 0 || tok_busy_at(j->login) >= 0;
    SDL_UnlockMutex(lock);
    if (skip) return;
    if (j->warm) warm_hosts(j->login, 0);      /* the start follows at once (ps_prepare_start) */
    char url[4400];
    if (playback_url(j->login, url, sizeof url, 0) == 0)
        fprintf(stderr, "time %u: token of %s prepared\n", SDL_GetTicks(), j->login);
}

/* The row's other side (ui lane): master and media playlist with the kept token (ps_prepare_lists) */
static void do_lists(PsJob *j)
{
    char url[4400];
    if (live_url(j->login, url, sizeof url, 0) == 0 && bridge_prepare_live(url, j->cap) == 0)
        fprintf(stderr, "time %u: playlists of %s prepared\n", SDL_GetTicks(), j->login);
}

static void job_run(void *ud)
{
    PsJob *j = ud;
    if (j->kind == PS_PLAY) do_play(j);
    else if (j->kind == PS_PREFETCH) do_prefetch(j);
    else if (j->kind == PS_SECOND) do_second(j);
    else if (j->kind == PS_PLAY_VOD) do_play_vod(j);
    else if (j->kind == PS_PREPARE_VOD) do_prepare_vod(j);
    else if (j->kind == PS_TOKEN) do_token(j);
    else if (j->kind == PS_PREPARE_CLIP) do_prepare_clip(j);
    else if (j->kind == PS_REFRESH_VOD) bridge_refresh_prepared_vod(j->item.id);
    else if (j->kind == PS_LISTS) do_lists(j);
}

static void item_prep_forget(char kind, const char *id);

static void job_done(void *ud, int dropped)
{
    PsJob *j = ud;
    if (j->kind == PS_TOKEN) {
        tk_jobs--;
        app_timer(1, noop, NULL);   /* stage 2 waited for it: decide in the next loop pass */
    } else if (j->kind == PS_REFRESH_VOD || j->kind == PS_LISTS) {
        bg_jobs--;
        if (j->kind == PS_LISTS && lists_login[0][0]) app_timer(1, noop, NULL);   /* the other channel's follow */
    } else if (j->kind == PS_PREPARE_VOD || j->kind == PS_PREPARE_CLIP) {
        bg_jobs--;
        if (dropped) item_prep_forget(j->kind == PS_PREPARE_CLIP ? 'C' : 'V', j->item.id);
    } else {
        pending--;
    }
    free(ud);
}

/* Main thread: queues a request; a queued older one is replaced (the 0.6.x worker's single slot) */
static void request(int kind, const char *login, const Item *item, long start_ms, int cap, const char *sig, int warm)
{
    PsJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = kind;
    if (login) snprintf(j->login, sizeof j->login, "%s", login);
    if (item) j->item = *item;
    j->start_ms = start_ms;
    j->cap = cap;
    j->warm = warm;
    if (sig) snprintf(j->sig, sizeof j->sig, "%s", sig);
    if (kind == PS_TOKEN) {
        /* the ui lane; one tag, so a newer card's token replaces a queued one and two never run at once */
        tk_jobs++;
        if (!jobs_submit(JP_BACKGROUND, 0, "playstart-tok", job_run, job_done, j)) { tk_jobs--; free(j); }
        return;
    }
    if (kind == PS_PREPARE_VOD || kind == PS_PREPARE_CLIP || kind == PS_REFRESH_VOD || kind == PS_LISTS) {
        /* The ui lane: requests nobody can abort, and on the play lane a zap right after a live start waited behind
         * them. They carry their own cap. A focused card has its own tag (warm != 0): a newer
         * card replaces its queued one, but never the archive's or the end card's preparation.
         * Not counted in pending: a live card's stage 2 does not wait for them. */
        const char *tag = kind == PS_LISTS ? "playstart-lists" : kind == PS_REFRESH_VOD ? "playstart-vodr" : kind == PS_PREPARE_CLIP ? (warm ? "playstart-clipf" : "playstart-clip")
                                                  : (warm ? "playstart-vodf" : "playstart-vod");
        bg_jobs++;
        if (!jobs_submit(JP_BACKGROUND, 0, tag, job_run, job_done, j)) { bg_jobs--; free(j); }
        return;
    }
    if (kind == PS_SECOND) {
        SDL_LockMutex(lock);
        j->seq = ++second_seq;
        SDL_UnlockMutex(lock);
        pending++;
        if (!jobs_submit(JP_PLAY, 0, "playstart-2", job_run, job_done, j)) { pending--; free(j); }
        return;
    }
    SDL_LockMutex(lock);
    if (kind != PS_PREFETCH) j->seq = ++play_seq;
    /* every halt of its slot from now on gives this start up (bridge_expect_halts) */
    {
        int slot = kind == PS_PREFETCH ? pf_slot : play_slot;
        j->halts = bridge_halts(slot) - lane_halts[slot ? 1 : 0];
    }
    SDL_UnlockMutex(lock);
    pending++;
    JobPrio prio = kind == PS_PREFETCH ? JP_PREFETCH : JP_PLAY;
    if (!jobs_submit(prio, 0, "playstart", job_run, job_done, j)) {
        pending--;
        free(j);
    }
}

static void forget_prefetch(void)
{
    SDL_LockMutex(lock);
    pf_ready_login[0] = 0;
    pf_login[0] = 0;
    SDL_UnlockMutex(lock);
#ifdef SHRUG_WINDOWS
    media_warm(NULL);               /* its local playlist goes with the slot */
#endif
}

static void ask_prefetch(const char *login)
{
    /* A prepared stream is always a new item: the setting's cap, not a menu choice of the one that plays */
    int cap = setting_cap(0);
    char sig[160];
    config_sig(login, cap, sig, sizeof sig);
    SDL_LockMutex(lock);
    snprintf(pf_login, sizeof pf_login, "%s", login);
    snprintf(pf_ask_sig, sizeof pf_ask_sig, "%s", sig);
    pf_ready_login[0] = 0;  /* the bridge of the one prepared before is replaced */
    pf_at = SDL_GetTicks(); /* counts as asked; set again when the result comes */
    pf_slot = 1 - cur_slot;
    SDL_UnlockMutex(lock);
    request(PS_PREFETCH, login, NULL, 0, cap, sig, 0);
}

/* Stage 1 for login (main thread); once per TOKEN_FRESH_MS, a failed one is not asked again at once */
static void ask_token(const char *login)
{
    if (!strcmp(tk_asked, login) && SDL_GetTicks() - tk_asked_at < TOKEN_FRESH_MS) return;
    snprintf(tk_asked, sizeof tk_asked, "%s", login);
    tk_asked_at = SDL_GetTicks();
    request(PS_TOKEN, login, NULL, 0, 0, NULL, 0);
}

/* Stage 2 waits for stage 1 of login: it is still queued or running (and not stuck behind other ui work) */
static int token_coming(const char *login)
{
    return tk_jobs > 0 && !strcmp(tk_asked, login) && SDL_GetTicks() - tk_asked_at < TOKEN_WAIT_MAX_MS;
}

static int token_fresh(const char *login)
{
    SDL_LockMutex(lock);
    Uint32 age = 0;
    int ok = token_usable(login, 0, &age) >= 0;
    SDL_UnlockMutex(lock);
    return ok;
}

/* ---- the item that plays: retry and stall watch ---- */

static void health_wake(void *ud) { (void)ud; }

/* A start from outside (player, screen, hub): a new item starts with the setting's quality; any outside start resets
 * the retry and the watch's counters (Android: retry() and every play() not started by the watch) */
static void begin_item(const char *key, const Item *it, int vod)
{
    if (strcmp(cur_key, key) != 0) {
        snprintf(cur_key, sizeof cur_key, "%s", key);
        quality_set_current(setting_cap(vod));
        qwatch_reset(&qwatch);      /* a quality change of the same item keeps its stalls and steps */
    }
    paused_at = 0;
    if (it) cur_item = *it;
    health_reset(&health, 1);
    retry_reset(&retry);
    held_since = 0;
    retry_at = 0;
    final_error = 0;
    last_error[0] = 0;
    health_at = 0;
    net_lost = netstat_state() == NS_OFFLINE;
    off_pos = -2;
    off_move_at = 0;
    if (!health_timer) health_timer = app_every(HEALTH_TICK_MS, health_wake, NULL);
}

static void start_live(const char *login);
static int second_tick(Uint32 now);
static void start_vod(const Item *it, long start_ms);

/* The watch or the retry starts the same item again: live at the live edge with a fresh token, a recording at its
 * position; the quality chosen for it (audio only included) is kept */
static void restart_item(void)
{
    zapped = 0;             /* the line may be the cause: the neighbour waits its 3 s */
    if (is_live) forget_token(cur_item.login);   /* the retry and the stall watch start with a new token, as before */
    forget_clips();
    long pos = is_live ? -1 : media_position_ms();
    if (pos < 0) pos = vod_pos;
    cur_url[0] = 0;
    media_stop();
    if (is_live) {
        forget_prefetch();
        start_live(cur_item.login);
    } else {
        start_vod(&cur_item, pos > 0 ? pos : 0);
    }
}

static void fail_for_good(const char *why)
{
    /* offline: the token was not the cause, an OK on the error card finds out again in one request; the same while
     * the network is gone */
    if (is_live && strcmp(why, OFFLINE_TEXT) != 0 && netstat_state() != NS_OFFLINE) forget_token(cur_item.login);
    forget_clips();
    final_error = 1;
    retry_at = 0;
    SDL_LockMutex(lock);
    snprintf(status_text, sizeof status_text, "%s", why);
    SDL_UnlockMutex(lock);
    if (media_state() != MEDIA_ERROR) media_force_error(why);
    fprintf(stderr, "playstart: %s, giving up (%s), cause %s\n", why, cur_key[0] ? cur_key : "-",
            perr_name(perr_classify(why, is_live)));
}

/* Back to the live edge: a seekable live stream seeks there; one whose bridge runs is loaded
 * again at the edge (ps_reload_live); else, when allowed, the item starts again (a fresh token, as the stall watch
 * would). 1 = done. */
static int to_live_edge(int may_restart, const char *why)
{
    long pos = media_position_ms(), off = media_live_offset_ms();
    if (pos >= 0 && off >= 0 && media_live_seekable()) {
        LOGAI(LA_MEDIA, "%s of %s: %ld ms behind, seek to the live edge", why, cur_item.login, off);
        media_seek(pos + off);
        edge_keep_reset(&edge);
        return 1;
    }
    if (ps_reload_live()) {
        LOGAI(LA_MEDIA, "%s of %s: %ld ms behind, loaded again at the live edge", why, cur_item.login, off);
        return 1;
    }
    if (!may_restart) {
        LOGAI(LA_MEDIA, "%s of %s: %ld ms behind, the edge is not reachable here", why, cur_item.login, off);
        return 0;
    }
    LOGAI(LA_MEDIA, "%s of %s: %ld ms behind, started again at the live edge", why, cur_item.login, off);
    restart_item();
    return 1;
}

static void keep_edge_after_stall(long long stall_ms)
{
    if (!is_live || preview || final_error || retry_at || waiting_first_picture) return;
    long off = media_live_offset_ms();
    long behind = pref_bool(PREF_pref_low_latency) ? EDGE_BEHIND_LL_MS : EDGE_BEHIND_MS;
    if (!edge_keep_after_stall(&edge, off, behind)) {
        LOGAD(LA_MEDIA, "stall of %lld ms of %s: %ld ms behind (normally %ld, before %ld), stays", stall_ms,
              cur_item.login, off, edge.base, edge.last);
        edge_keep_note(&edge, off);
        return;
    }
    if (to_live_edge(1, "after a stall")) edge_keeps++;
}

/* A counted stall of the live item: the second within a minute asks the player for one step
 * lower, which it refuses for a quality chosen in the menu or at its lowest step. 1 = the step was made (the lower
 * quality starts warm at the live edge). */
static int quality_stall(Uint32 now)
{
    if (!is_live || preview || final_error) return 0;
    if (!qwatch_stall(&qwatch, (long long)now)) {
        LOGAD(LA_MEDIA, "stall of %s counted for the quality (cap %d)", cur_item.login, quality_current());
        return 0;
    }
    int cap = quality_current();
    int r = qstep_fn ? qstep_fn(-1, cap, cur_item.login) : 0;
    if (r <= 0) {
        LOGAI(LA_MEDIA, "second stall of %s within %lld s: quality %d kept (%s)", cur_item.login,
              QWATCH_WINDOW_MS / 1000, cap, r < 0 ? "not in the full player" : "menu choice, lowest step or no player");
        return 0;
    }
    qwatch_stepped(&qwatch, (long long)now, -1);
    qsteps++;
    LOGAI(LA_MEDIA, "second stall of %s within %lld s: quality %d -> %d", cur_item.login, QWATCH_WINDOW_MS / 1000,
          cap, quality_current());
    return 1;
}

static void quality_raise(Uint32 now)
{
    int cap = quality_current();
    int r = qstep_fn ? qstep_fn(1, cap, cur_item.login) : 0;
    if (r < 0) {
        /* not now (the mini player, an overlay mode): the step stays due and is asked again QRAISE_RETRY_MS later,
         * else the lowered quality would hold until the next zap while the menu says Auto */
        LOGAD(LA_MEDIA, "%s calm for %lld s: step up postponed (not in the full player)", cur_item.login,
              qcalm_ms / 1000);
        qwatch.calm_since = (long long)now - qcalm_ms + QRAISE_RETRY_MS;
        return;
    }
    if (r == 0) {
        LOGAI(LA_MEDIA, "%s calm for %lld s: no step up (the menu chose since)", cur_item.login, qcalm_ms / 1000);
        qwatch_reset(&qwatch);
        return;
    }
    qwatch_stepped(&qwatch, (long long)now, 1);
    qsteps++;
    LOGAI(LA_MEDIA, "%s calm for %lld s: quality %d -> %d", cur_item.login, qcalm_ms / 1000, cap, quality_current());
}

static void watch(Uint32 now)
{
    if (!want_play || final_error) return;
    int st = media_state();
    if (preview) {
        /* no retries, no stall watch: a preview that fails leaves the still picture (preview.c), the mini player ends
         * (pl_mini.c). While the network is gone the failure is held instead: ps_preview_state says loading (the
         * still picture stays, the mini player waits) and EV_NET 1 starts it again. */
        SDL_LockMutex(lock);
        int bad = status_text[0] != 0;
        SDL_UnlockMutex(lock);
        if (st == MEDIA_ERROR) bad = 1;
        if (bad && !preview_failed && netstat_state() == NS_OFFLINE) {
            if (!net_lost) LOGAI(LA_MEDIA, "%s of %s failed while offline: held until the network is back",
                                 preview == 3 ? "mini player" : "preview", cur_key[0] ? cur_key : "-");
            net_lost = 1;
        } else if (bad) {
            preview_failed = 1;
        }
        return;
    }
    if (st == MEDIA_PLAYING) { retry_reset(&retry); held_since = 0; }
    if (!is_live && (st == MEDIA_PLAYING || st == MEDIA_PAUSED || st == MEDIA_LOADING)) {
        long p = media_position_ms();
        if (p >= 0) vod_pos = p;
    }
    /* Error: two retries (2 s, 4 s) with a fresh resolve, then the error stands (PlayerViewModel.kt:554-579). While
     * one waits the pipeline is stopped (IDLE), so the player shows loading, not the error. */
    char failed[160] = "";
    int final = 0;
    SDL_LockMutex(lock);
    if (status_text[0]) {
        snprintf(failed, sizeof failed, "%s", status_text);
        final = start_final;
    }
    SDL_UnlockMutex(lock);
    if (!failed[0] && st == MEDIA_ERROR) {
        snprintf(failed, sizeof failed, "%s", media_error()[0] ? media_error() : "error");
        /* the PC engine fetches the master itself ("usher HTTP 404"): the same offline the bridge reports on the TV */
        if (is_live && strstr(failed, "HTTP 404")) {
            snprintf(failed, sizeof failed, "%s", OFFLINE_TEXT);
            final = 1;
        }
        if (perr_classify(failed, is_live) == PERR_LIB) final = 1;     /* a retry finds no library either */
    }
    if (failed[0] && !retry_at) {
        snprintf(last_error, sizeof last_error, "%s", failed);
        long d;
        SrFailed what = sr_failed(final, is_live ? bridge_held_ms() : -1, &held_since, &retry, now, &d);
        if (what == SR_GIVE_UP) {
            /* offline or a refused fresh token: the message at once; or the retries are used up.
             * A failed start keeps its text for ps_error(), the pipeline shows the error */
            fail_for_good(last_error);
            return;
        }
        if (what == SR_HOLD) {
            /* the bridge had nothing to send because the playlist hook hides a section, and mpv gave up on the empty
             * playlist (Windows,: two such starts showed the error and the next channel) */
            fprintf(stderr, "playstart: %s, the picture waits on purpose, again in %ld ms\n", last_error, d);
        } else {
            retries++;
            fprintf(stderr, "playstart: %s, retry %d in %ld ms\n", last_error, retry.attempts, d);
        }
        SDL_LockMutex(lock);
        status_text[0] = 0;
        start_final = 0;
        SDL_UnlockMutex(lock);
        media_stop();
        retry_at = now + (Uint32)d;
        if (!retry_at) retry_at = 1;
        app_timer((Uint32)d + 5, noop, NULL);
        return;
    }
    if (retry_at) {
        if ((Sint32)(now - retry_at) >= 0) {
            retry_at = 0;
            if (netstat_state() == NS_OFFLINE) {
                /* the network is gone: a new start would fail the same way. The error stands now, EV_NET 1 starts
                 * the item again */
                net_lost = 1;
                LOGAI(LA_MEDIA, "retry of %s while offline: not started, waits for the network",
                      cur_key[0] ? cur_key : "-");
                fail_for_good(last_error);
                return;
            }
            restart_item();
        }
        return;
    }
    /* Stall watch once a second (PlaybackHealth): only after the item's first picture; a pause, the end or an idle
     * pipeline is no stall. Without a known position only buffering counts (the position "moves"). */
    if (health_at && (Sint32)(now - health_at) < 0) return;
    health_at = now + HEALTH_TICK_MS;
    if (!health_at) health_at = 1;
    if (netstat_state() == NS_OFFLINE) {
        /* no stall reloads while the network is gone: they would fail and use up the three
         * reloads before the give-up. The stall timers start again after the outage; whether the picture still moves
         * decides on EV_NET 1. */
        long p = media_position_ms();
        if (p != off_pos) { off_pos = p; off_move_at = now; }
        if (!net_lost) LOGAI(LA_MEDIA, "%s: network gone, stall watch paused", cur_key[0] ? cur_key : "-");
        net_lost = 1;
        health_reset(&health, 0);
        return;
    }
    int wants = (st == MEDIA_LOADING || st == MEDIA_PLAYING) && !(hold_fn && hold_fn());
    long pos = media_position_ms();
    int lost = 0;                   /* the TV swallowed the play after a rebuffer: the network is fine (#663) */
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
    lost = media__play_lost();
#endif
    health_set_play_lost(&health, lost);
    HealthVerdict v = health_check(&health, (long long)now, wants, st == MEDIA_LOADING, st == MEDIA_PLAYING,
                                   pos >= 0 ? (long long)pos : (long long)now);
    PrefId heal_id = pref_id("pref_player_self_heal");
    int heal = heal_id == PREF_NONE ? 1 : pref_bool(heal_id);
    switch (v.type) {
    case HV_STALL_STARTED:
        fprintf(stderr, "playstart: stall %s started\n", health_kind_name(v.kind));
        break;
    case HV_STALL_ENDED:
        fprintf(stderr, "playstart: stall %s ended after %lld ms\n", health_kind_name(v.kind), v.ms);
        if (v.ms >= QWATCH_MIN_STALL_MS && quality_stall(now)) break;   /* the lower quality starts at the edge */
        keep_edge_after_stall(v.ms);
        break;
    case HV_RELOAD:
        fprintf(stderr, "playstart: stall %s for %lld ms%s, reload %d%s\n", health_kind_name(v.kind), v.ms,
                lost ? " (play lost)" : "", v.attempt, heal ? "" : " (self heal off: only logged)");
        if (heal && !lost && quality_stall(now)) {
            health_reloads++;       /* the step down is the reload: a warm start in the lower quality */
            break;
        }
        if (heal) {
            health_reloads++;
            health_reset(&health, 0);
            /* a lost play leaves the bridge healthy: first only the TV's side again, without token and playlists */
            if (lost && v.attempt == 1 && ps_reload_live()) health.reloads = v.attempt;   /* it counts as a new item */
            else restart_item();
        }
        break;
    case HV_GIVE_UP:
        fprintf(stderr, "playstart: stall %s for %lld ms after %d reloads%s\n", health_kind_name(v.kind), v.ms,
                HEALTH_MAX_RELOADS, heal ? "" : " (self heal off: only logged)");
        if (heal) fail_for_good(v.kind == HK_FROZEN ? "Playback stalled (frozen)" : "Playback stalled (buffering)");
        break;
    default:
        if (st == MEDIA_PLAYING && wants && is_live && !preview) {
            /* only a picture that moves sets where the item plays: a frozen one (PLAYING, the position stands, the
             * watch calls it FROZEN after 3 s) grows its offset, and noting that made the stall look like a rewind */
            if (health.stall_kind == HK_NONE && health.last_move_at == (long long)now)
                edge_keep_note(&edge, media_live_offset_ms());
            if (qwatch_raise_due(&qwatch, (long long)now, qcalm_ms)) quality_raise(now);
        }
        break;
    }
}

/* ---- API (main thread) ---- */

void ps_dwell(const Item *it)
{
    ensure_started();
    if (!it) { ps_dwell_clear(); return; }
    if (dwell_set && dwell_item.kind == it->kind && !strcmp(dwell_item.id, it->id) &&
        !strcmp(dwell_item.login, it->login))
        return;
    dwell_item = *it;
    dwell_set = 1;
    page_warm_over = 0;
    focus_since = SDL_GetTicks();
    app_timer(TOKEN_DWELL_MS + 5, noop, NULL);      /* wake the loop for stage 1 */
    app_timer(PREFETCH_DWELL_MS + 5, noop, NULL);   /* and when the dwell is over */
    if (page_warm) app_timer(PAGE_WARM_REST_MS + 5, noop, NULL);
}

void ps_dwell_clear(void) { dwell_set = 0; }


/* The pipeline shows a picture that may stay while the same item is prepared in another quality */
static int keeps_playing(void)
{
    int st = media_state();
    return st == MEDIA_PLAYING || st == MEDIA_PAUSED;
}

/* Live start of login; the item's state (quality, retry, watch) is set by the caller */
static void start_live(const char *login)
{
    fprintf(stderr, "time %u: play %s\n", SDL_GetTicks(), login);
    edge_keep_reset(&edge);
    want_play = 1;
    is_live = 1;
    playing_since = 0;
    ok_at = SDL_GetTicks();
    waiting_first_picture = 1;
    waiting_picture = 1;
    url_wanted = 1;
    int cap = quality_current();
    int warm = warm_start;
    warm_start = 0;
    started_cap = cap;
    char sig[160];
    config_sig(login, cap, sig, sizeof sig);
    SDL_LockMutex(lock);
    status_text[0] = 0;
    start_final = 0;
    play_ready = 0;
    ++play_seq;                     /* a start still running for another item is superseded */
    int ready = prepared_for(login, sig, play_url, sizeof play_url);
    if (ready) { play_ready = play_prepared = 1; play_start_ms = -1; }
    SDL_UnlockMutex(lock);
    if (ready) {
        /* Prepared (focus on the card, or the neighbour in the player): nothing to stop, its bridge keeps running;
         * ps_tick ends the old stream's bridge when it hands over */
        fprintf(stderr, "time %u: url ready (prefetched)\n", SDL_GetTicks());
        return;
    }
    SDL_LockMutex(lock);
    int in_flight = !strcmp(pf_login, login) && !pf_ready_login[0] && !strcmp(pf_ask_sig, sig);
    SDL_UnlockMutex(lock);
    if (warm && keeps_playing() && !second) {
        /* a quality change: the stream in the old quality plays on until ps_tick hands the new URL over
         *; only the neighbour's bridge makes room */
        forget_prefetch();
        cur_url[0] = 0;
        media_release(1 - cur_slot);
    } else if (!in_flight) {
        forget_prefetch();
        cur_url[0] = 0;
        media_stop();
    }
    /* With the prefetch of this channel still running, do_play runs after it and takes its result: discarding it
     * made the first start take 3.0 s instead of 0.25 s (measured on the C3). In the player the old stream plays on
     * until then. */
    SDL_LockMutex(lock);
    play_slot = second ? cur_slot : 1 - cur_slot;   /* the other slot is the second video's */
    int ps_slot = play_slot;
    SDL_UnlockMutex(lock);
    LOGAD(LA_MEDIA, "start %s in slot %d (%s%s%s)", login, ps_slot, preview ? "preview" : "player",
          warm ? ", quality change" : "", in_flight ? ", prefetch still running" : "");
    if (warm) fprintf(stderr, "time %u: quality change of %s (cap %d), the token is kept while valid\n", SDL_GetTicks(),
                      login, cap);
    request(PS_PLAY, login, NULL, 0, cap, sig, warm);
}

static void start_vod(const Item *it, long start_ms)
{
    want_play = 1;
    is_live = 0;
    playing_since = 0;
    neighbour_set = 0;
    ok_at = SDL_GetTicks();
    waiting_first_picture = 1;
    url_wanted = 1;
    int warm = warm_start;
    warm_start = 0;
    started_cap = quality_current();
    SDL_LockMutex(lock);
    status_text[0] = 0;
    start_final = 0;
    play_ready = 0;
    play_slot = 1 - cur_slot;
    SDL_UnlockMutex(lock);
    forget_prefetch();
    cur_url[0] = 0;
    if (warm && keeps_playing()) {
        media_release(1 - cur_slot);    /* as in start_live: the old quality plays on until the hand-over */
    } else {
        cur_vod_bridged = 0;
        media_stop();
    }
    request(PS_PLAY_VOD, NULL, it, start_ms, quality_current(), NULL, 0);
}

/* The preview ends: the stream prepared for the focused card (the other slot) keeps running */
static void preview_halt(void)
{
    LOGAD(LA_MEDIA, "%s of %s ends, slot %d keeps its prepared stream", preview == 3 ? "mini player" : "preview",
          cur_key[0] ? cur_key : "-", 1 - cur_slot);
    preview = 0;
    preview_failed = 0;
    want_play = 0;
    waiting_first_picture = 0;
    waiting_picture = 0;
    url_wanted = 0;
    SDL_LockMutex(lock);
    play_ready = 0;
    ++play_seq;
    SDL_UnlockMutex(lock);
    cur_url[0] = 0;
    cur_key[0] = 0;
    media_stop_but(1 - cur_slot);
    media_set_window(rectf(0, 0, SCREEN_W, SCREEN_H));   /* the next one may be the player's */
    media_set_muted(0);
}

/* The player wants the stream whose preview plays: it goes on, with sound and over the whole screen */
static int preview_promote(const Item *it, const char *key)
{
    if ((preview != 1 && preview != 3 && preview != 4) || preview_failed || strcmp(cur_key, key) != 0) return 0;
    int picture = media_has_picture();
    if (preview == 4) fprintf(stderr, "playstart: OK %u ms after %s was loaded behind the page\n", SDL_GetTicks() - page_warm_at, it->login);
    preview = 0;
    begin_item(key, it, 0);
    media_set_window(rectf(0, 0, SCREEN_W, SCREEN_H));
    media_set_muted(0);
    ok_at = SDL_GetTicks();
    had.prepared = 1;
    had.url_ms = 0;
    had.pieces = 0;
    waiting_first_picture = !picture;
    if (picture) {
        last_start_ms = 0;
#ifdef SHRUG_DESKTOP
        td_metric("start_ms", 0);
#endif
    }
    fprintf(stderr, "time %u: preview of %s goes on in the player%s\n", SDL_GetTicks(), it->login,
            picture ? "" : " (no picture yet)");
    LOGAD(LA_MEDIA, "hand-over preview -> player of %s in slot %d, picture %s, window full screen, sound on", it->login,
          cur_slot, picture ? "yes" : "not yet");
    return 1;
}

int ps_preview(const Item *it)
{
    ensure_started();
    if (!it || (want_play && !preview) || preview == 3 || in_background) return 0;   /* no page preview under the mini player */
    int live = it->kind != IT_CLIP;
    if (live ? !it->login[0] : !it->id[0]) return 0;
    if (preview == 4 && live && !preview_failed && !strcmp(cur_item.login, it->login)) {
        preview = 1;                /* it is loaded already: now the page shows it */
        return 1;
    }
    if (preview) preview_halt();
    char key[160];
    snprintf(key, sizeof key, "%s:%s", live ? "L" : "C", live ? it->login : it->id);
    media_set_muted(1);
    warm_start = 0;
    begin_item(key, it, !live);
    if (health_timer) { app_timer_cancel(health_timer); health_timer = 0; }   /* no watch, no wake-ups */
    vod_pos = 0;
    preview = live ? 1 : 2;
    preview_failed = 0;
    if (live) start_live(it->login);
    else start_vod(it, 0);
    return 1;
}

void ps_preview_stop(void) { if (preview && preview != 3) preview_halt(); }

/* ---- the mini player ----
 * The live stream of the player goes on, with sound, in a window over the pages; it is a preview the player takes
 * over again without a new start (preview_promote). Like a preview it has no retries: a failure ends it (pl_mini.c). */
int ps_to_mini(Rectf window)
{
    if (!started || preview || !want_play || strncmp(cur_key, "L:", 2) != 0 || in_background) return 0;
    int st = media_state();
    if (st != MEDIA_PLAYING && st != MEDIA_LOADING && st != MEDIA_PAUSED) return 0;
    ps_second_stop();
    if (health_timer) { app_timer_cancel(health_timer); health_timer = 0; }
    preview = 3;
    preview_failed = 0;
    media_set_window(window);
    media_set_muted(0);
    if (st == MEDIA_PAUSED) media_resume();
    fprintf(stderr, "time %u: %s goes on in the mini player\n", SDL_GetTicks(), cur_key + 2);
    LOGAD(LA_MEDIA, "hand-over player -> mini player of %s in slot %d, window %.0f,%.0f %.0fx%.0f", cur_key + 2, cur_slot,
          window.x, window.y, window.w, window.h);
    return 1;
}

int  ps_mini_on(void) { return preview == 3; }
void ps_mini_stop(void) { if (preview == 3) preview_halt(); }

/* MemAvailable in MB, -1 = unknown: the TV's player runs in a process of its own */
static long mem_free_mb(void)
{
    long kb = -1;
#ifdef __linux__
    char l[128];
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld", &kb) == 1) break;
    if (f) fclose(f);
#endif
    return kb < 0 ? -1 : kb / 1024;
}

/* Every pass, only with the switch. It starts once the card's stream is prepared, so it never delays the prefetch */
static void page_warm_tick(void)
{
    int want = dwell_set && dwell_item.live && dwell_item.login[0] && !in_background;
    Uint32 now = SDL_GetTicks();
    if (preview == 4) {
        static int seen;
        if (waiting_first_picture) seen = 0;
        else if (!seen) {
            seen = 1;
            fprintf(stderr, "playstart: %s is loaded behind the page, %u ms, %ld MB free\n", cur_item.login, now - page_warm_at,
                    mem_free_mb());
        }
        int left = !want || strcmp(dwell_item.login, cur_item.login) != 0;
        if (!left && !preview_failed && now - page_warm_at < PAGE_WARM_HOLD_MS) return;
        fprintf(stderr, "playstart: %s behind the page ends after %u ms (%s)\n", cur_item.login, now - page_warm_at,
                left ? "focus left" : preview_failed ? "failed" : "no OK");
        if (!left) page_warm_over = 1;
        preview_halt();
        return;
    }
    if (!want || page_warm_over || preview || want_play || second || now - focus_since < PAGE_WARM_REST_MS) return;
    SDL_LockMutex(lock);
    int ready = !strcmp(pf_ready_login, dwell_item.login);
    SDL_UnlockMutex(lock);
    if (!ready) return;
    fprintf(stderr, "playstart: %s loads behind the page, %ld MB free\n", dwell_item.login, mem_free_mb());
    page_warm_at = now;
    Item it = dwell_item;
    if (!ps_preview(&it)) { page_warm_over = 1; return; }
    preview = 4;
    app_timer(PAGE_WARM_HOLD_MS + 5, noop, NULL);
}

int ps_preview_state(void)
{
    if (!preview) return PREVIEW_NONE;
    if (preview_failed) return PREVIEW_FAILED;
    if (url_wanted) return PREVIEW_LOADING;
    if (media_state() == MEDIA_ENDED) return PREVIEW_ENDED;
    return media_has_picture() ? PREVIEW_PICTURE : PREVIEW_LOADING;
}

void ps_preview_again(void)
{
    if (preview == 2 && media_state() == MEDIA_ENDED) media_play_at(play_url, 0);
}

/* ---- the second video of multiview ---- */

int ps_second(const Item *it, Rectf window, int volume_pct)
{
    ensure_started();
    if (!it || !it->login[0] || !media2_supported()) return 0;
    ps_second_stop();
    snprintf(second_login, sizeof second_login, "%s", it->login);
    second_window = window;
    second_volume = volume_pct;
    second_tries = 0;
    second_at = 0;
    second = 1;
    return 1;
}

void ps_second_stop(void)
{
    if (!second) return;
    SDL_LockMutex(lock);
    ++second_seq;
    second_ready = second_failed = 0;
    SDL_UnlockMutex(lock);
    second = 0;
    media2_stop();
}

int ps_second_state(void)
{
    if (!second) return MEDIA_IDLE;
    if (second_tries > 2) return MEDIA_ERROR;
    return second == 3 && media2_state() != MEDIA_ERROR ? media2_state() : MEDIA_LOADING;
}

void ps_second_window(Rectf r) { second_window = r; if (second == 3) media2_set_window(r); }
/* pct is the app's (heard 100, else 0); the player gets it with the listener's level on top (volume.h) */
void ps_second_volume(int pct) { second_volume = pct; if (second == 3) media2_set_volume(vol_scale(pct)); }
void ps_second_volume_apply(void) { if (second == 3) media2_set_volume(vol_scale(second_volume)); }

static void second_fail(Uint32 now)
{
    second_tries++;
    fprintf(stderr, "playstart: second video failed (%d)\n", second_tries);
    media2_stop();
    second = 1;
    second_at = now + 2000;
    if (!second_at) second_at = 1;
    app_timer(2005, noop, NULL);
}

/* It starts once the first video plays: two starts at once shared the network and, on the TV, the decoder */
static int second_tick(Uint32 now)
{
    if (!second || second_tries > 2) return 0;
    if (second == 1) {
        if (in_background || !want_play || url_wanted || waiting_first_picture) return 0;
        if (second_at && (Sint32)(now - second_at) < 0) return 0;
        second_at = 0;
        second = 2;
        SDL_LockMutex(lock);
        second_slot = 1 - cur_slot;
        second_ready = second_failed = 0;
        SDL_UnlockMutex(lock);
        forget_prefetch();
        media_release(second_slot);
        int cap = setting_cap(0);
        request(PS_SECOND, second_login, NULL, 0, sr_second_cap(cap), NULL, 0);
        return 0;
    }
    if (second == 2) {
        SDL_LockMutex(lock);
        int ready = second_ready, failed = second_failed;
        second_ready = second_failed = 0;
        SDL_UnlockMutex(lock);
        if (failed) { second_fail(now); return 1; }
        if (!ready) return 0;
        second = 3;
        fprintf(stderr, "time %u: second video %s\n", SDL_GetTicks(), second_login);
        media2_play(second_url, second_window, vol_scale(second_volume));
        return 1;
    }
    if (media2_state() == MEDIA_ERROR) { second_fail(now); return 1; }
    return 0;
}

void ps_play_live(const ItemList *list, int at)
{
    ensure_started();
    if (!list || at < 0 || at >= list->n) return;
    const Item *it = &list->v[at];
    char key[160];
    snprintf(key, sizeof key, "L:%s", it->login);
    zapped = want_play && !preview && is_live && strcmp(cur_key, key) != 0;
    if (preview_promote(it, key)) return;
    if (preview) preview_halt();
    /* the same live item again with another cap: a quality change (the menu set it with media_set_quality) */
    warm_start = is_live && want_play && !strcmp(cur_key, key) && quality_current() != started_cap;
    begin_item(key, it, 0);
    start_live(it->login);
}

void ps_play_vod(const Item *vod_or_clip, long start_ms)
{
    ensure_started();
    if (!vod_or_clip) return;
    char key[160];
    snprintf(key, sizeof key, "%s:%s", vod_or_clip->kind == IT_CLIP ? "C" : "V", vod_or_clip->id);
    if (preview) preview_halt();
    ps_second_stop();
    warm_start = !is_live && want_play && !strcmp(cur_key, key) && quality_current() != started_cap;
    begin_item(key, vod_or_clip, 1);
    vod_pos = start_ms > 0 ? start_ms : 0;
    start_vod(vod_or_clip, start_ms > 0 ? start_ms : 0);
}

void ps_prefetch_neighbour(const Item *it)
{
    if (!it) { neighbour_set = 0; return; }
    int changed = !neighbour_set || strcmp(neighbour.login, it->login) != 0;
    neighbour = *it;
    neighbour_set = 1;
    if (changed && started) app_timer(1, noop, NULL);   /* the switcher's card: decide in the next loop pass */
}

void ps_stop(void)
{
    if (!started) { media_stop(); return; }
    ps_second_stop();
    if (preview) { preview = preview_failed = 0; media_set_muted(0); }
    want_play = 0;
    neighbour_set = 0;
    waiting_first_picture = 0;
    waiting_picture = 0;
    url_wanted = 0;
    retry_at = 0;
    if (health_timer) { app_timer_cancel(health_timer); health_timer = 0; }
    SDL_LockMutex(lock);
    play_ready = 0;
    ++play_seq;                     /* a start still running is not handed over any more */
    SDL_UnlockMutex(lock);
    forget_prefetch();
    cur_url[0] = 0;
    media_stop();
    /* Leaving the player ends the item: the next one starts with the setting again */
    cur_key[0] = 0;
    quality_set_current(setting_cap(0));
}

int ps_current_slot(void)
{
    if (!started) return 0;
    SDL_LockMutex(lock);
    int s = cur_slot;
    SDL_UnlockMutex(lock);
    return s;
}

/* Member-wise: a NULL member keeps a hook another package set (P38 sets usher_url from its own REGISTER_INIT); NULL
 * clears all. */
void ps_set_hooks(const PsHooks *h)
{
    if (!h) { memset(&hooks, 0, sizeof hooks); return; }
    if (h->usher_url) hooks.usher_url = h->usher_url;
}
const char *ps_error(void) { return status_text; }
void ps_set_hold(int (*holds)(void)) { hold_fn = holds; }

int ps_idle(void)
{
    if (!started) return 1;
    SDL_LockMutex(lock);
    int idle = pending == 0 && (!pf_login[0] || pf_ready_login[0]);   /* token and card preparations are speculative */
    SDL_UnlockMutex(lock);
    return idle;
}

/* In the player: the neighbour is prepared, now the other side's playlists (ps_prepare_lists) */
static void maybe_prepare_lists(void)
{
    if (!lists_login[0][0] || pending || tk_jobs > 0 || in_background) return;
    char login[64];
    snprintf(login, sizeof login, "%s", lists_login[0]);
    snprintf(lists_login[0], sizeof lists_login[0], "%s", lists_login[1]);
    lists_login[1][0] = 0;
#ifdef SHRUG_DESKTOP
    snprintf(td_lists, sizeof td_lists, "%s", login);
#endif
    request(PS_LISTS, login, NULL, 0, setting_cap(0), NULL, 0);
}

/* In the player: once the stream played for a moment, prepare the neighbour the next zap goes to */
static void maybe_prefetch_neighbour(void)
{
    if (!is_live || !neighbour_set || second) return;     /* the second video has the other slot */
    if (media_state() != MEDIA_PLAYING) { playing_since = 0; return; }
    if (!playing_since) {
        playing_since = SDL_GetTicks();
        if (zapped) app_timer(ZAP_PREFETCH_MS + 5, noop, NULL);
        app_timer(PLAYER_PREFETCH_MS + 5, noop, NULL);
        return;
    }
    Uint32 played = SDL_GetTicks() - playing_since;
    if (!sr_neighbour_due(played, zapped, media_buffered_ms())) return;
    const char *login = neighbour.login;
    SDL_LockMutex(lock);
    int asked = !strcmp(pf_login, login);
    SDL_UnlockMutex(lock);
    if (asked || prefetch_failed_recently(login)) { maybe_prepare_lists(); return; }
    if (pending) return;
    /* its token first on the ui lane: a zap the other way must not wait behind it on the play lane (#487) */
    if (!token_fresh(login)) {
        if (token_coming(login)) return;
        if (tk_jobs > 0) return;    /* the other neighbours' tokens first; job_done wakes the loop */
        if (strcmp(tk_asked, login) != 0 || SDL_GetTicks() - tk_asked_at >= TOKEN_FRESH_MS) {
            ask_token(login);
            return;
        }
        /* stage 1 failed or is stuck: stage 2 fetches it itself */
    }
    fprintf(stderr, "time %u: preparing neighbour %s, %u ms after the picture%s, %ld ms buffered\n", SDL_GetTicks(),
            login, (unsigned)played, zapped ? " of a zap" : "", media_buffered_ms());
#ifdef SHRUG_DESKTOP
    snprintf(td_prep, sizeof td_prep, "%s", login);
    td_metric("ps_prep_ms", (double)played);
#endif
    ask_prefetch(login);
}

/* On a page: the focus left the card that is prepared (or being prepared). Its bridge kept fetching the playlist and
 * segments and held slots of the net gate for nothing; now it stops, its running downloads abort.
 * Only on a page: a start (want_play) takes over a prepared or in-flight stream, and the player's neighbour keeps
 * its own rules. Runs from ps_tick, after the key handling, so a screen that clears the dwell and starts the same
 * card in one go has already set want_play. */
static void drop_stale_prefetch(void)
{
    if (want_play && !preview) return;
    SDL_LockMutex(lock);
    int stale = pf_login[0] && (!dwell_set || !dwell_item.live || strcmp(dwell_item.login, pf_login) != 0);
    char login[64];
    snprintf(login, sizeof login, "%s", pf_login);
    int slot = pf_slot;
    int ready = pf_ready_login[0] != 0;
    if (stale) {
        pf_ready_login[0] = 0;
        pf_login[0] = 0;
    }
    SDL_UnlockMutex(lock);
    if (!stale) return;
    media_release(slot);
    fprintf(stderr, "time %u: prefetch of %s dropped (%s, focus left)\n", SDL_GetTicks(), login,
            ready ? "prepared" : "in flight");
}

/* The app left the screen with a stream prepared on a page: its bridge loaded the stream on for nobody. It stops;
 * back in front, the card that still has the focus is prepared again. The player handles its
 * own stream and neighbour. */
/* The network is back (EV_NET 1): the item that plays (player, mini player, page preview) loads
 * again at once when the outage broke it - an error, a retry or a held failure, a stall, no picture - with fresh
 * retries and stall reloads; a live picture that kept moving through a short outage plays on. One load per return of
 * the network: a failure after it takes the normal retries. */
static void on_net(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (!want_play) { net_lost = 0; return; }
    if (a == 0) { net_lost = 1; return; }
    if (!net_lost) return;
    net_lost = 0;
    if (url_wanted && !final_error && !preview_failed && !retry_at) {
        /* a start runs: it asks with the network. Unless it already failed (token or playlist) - a preview holds that
         * failure without retries, so it loads again here (or watch() would end it now that the network is there) */
        SDL_LockMutex(lock);
        int failed = status_text[0] != 0;
        SDL_UnlockMutex(lock);
        if (!failed) return;
    }
    int st = media_state();
    Uint32 now = app_now();
    int moving = 0;
    if (!final_error && !retry_at && !preview_failed) {
        if (preview) moving = st == MEDIA_PLAYING;
        else if (st == MEDIA_PAUSED) moving = 1;               /* paused on purpose: it loads when it resumes */
        else if (st == MEDIA_PLAYING)   /* the position moved at the last check while offline (or no check came) */
            moving = off_move_at ? now - off_move_at < HEALTH_TICK_MS * 2 + 500 : health.stall_kind == HK_NONE;
    }
    if (moving) {
        LOGAI(LA_MEDIA, "network back: %s still plays, no reload", cur_key[0] ? cur_key : "-");
        return;
    }
    LOGAI(LA_MEDIA, "network back: %s loads again (%s)", cur_key[0] ? cur_key : "-",
          final_error ? "error" : retry_at ? "retry waiting" : url_wanted ? "start failed" :
          preview ? "preview held or stalled" : "stalled");
    fprintf(stderr, "playstart: network back, %s loads again\n", cur_key[0] ? cur_key : "-");
    net_reloads++;
    final_error = 0;
    retry_reset(&retry);
    held_since = 0;
    retry_at = 0;
    last_error[0] = 0;
    preview_failed = 0;
    health_reset(&health, 1);
    health_at = 0;
    off_pos = -2;
    off_move_at = 0;
    restart_item();
    app_dirty();
}

static void on_foreground(int ev, int on, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    in_background = !on;
    if (!on && preview) preview_halt();
    if (!on && second > 1) {
        /* it starts again when the app is back (second_tick) */
        SDL_LockMutex(lock);
        ++second_seq;
        SDL_UnlockMutex(lock);
        media2_stop();
        second = 1;
    }
    if (on || want_play || !started) return;
    SDL_LockMutex(lock);
    int had = pf_login[0] != 0;
    int slot = pf_slot;
    pf_ready_login[0] = 0;
    pf_login[0] = 0;
    SDL_UnlockMutex(lock);
    if (!had) return;
    media_release(slot);
    fprintf(stderr, "time %u: prefetch dropped (app in the background)\n", SDL_GetTicks());
}

/* Asked for item's preparation within ITEM_PREP_FRESH_MS (main thread); else remembers it now */
/* a preparation replaced before it ran: the card may ask again when the focus comes back (main thread) */
static void item_prep_forget(char kind, const char *id)
{
    char key[ITEM_ID_MAX + 4];
    snprintf(key, sizeof key, "%c:%s", kind, id);
    for (int i = 0; i < 4; i++) if (!strcmp(item_asked[i].key, key)) item_asked[i].key[0] = 0;
}

static int item_prep_asked(const char *key)
{
    Uint32 now = SDL_GetTicks();
    int old = 0;
    for (int i = 0; i < 4; i++) {
        if (!strcmp(item_asked[i].key, key) && now - item_asked[i].at < ITEM_PREP_FRESH_MS) return 1;
        if ((Sint32)(item_asked[i].at - item_asked[old].at) < 0) old = i;
    }
    for (int i = 0; i < 4; i++) if (!strcmp(item_asked[i].key, key)) old = i;
    snprintf(item_asked[old].key, sizeof item_asked[old].key, "%s", key);
    item_asked[old].at = now;
    return 0;
}

/* A recording or clip the user may start soon (main thread). focus: the card the focus rests on (its own tag) */
static void prepare_item(const Item *it, int focus)
{
    if (!it || !pref_bool(PREF_pref_prefetch)) return;
    char key[ITEM_ID_MAX + 4];
    if (it->kind == IT_CLIP) {
        if (!it->id[0]) return;
        snprintf(key, sizeof key, "C:%s", it->id);
        if (item_prep_asked(key)) return;
        request(PS_PREPARE_CLIP, NULL, it, 0, 0, NULL, focus);
    } else if (it->kind == IT_VOD) {
        char id[32];
        if (it->vod_id > 0) snprintf(id, sizeof id, "%lld", it->vod_id);
        else vod_key_of(it->id, id, sizeof id);
        if (!id[0]) return;
        snprintf(key, sizeof key, "V:%s", id);
        if (item_prep_asked(key)) return;
        Item v;
        memset(&v, 0, sizeof v);
        v.kind = IT_VOD;
        snprintf(v.id, sizeof v.id, "%s", id);
        /* a recording starts with the setting's cap (begin_item): prepared with it, the start takes it */
        request(PS_PREPARE_VOD, NULL, &v, 0, setting_cap(1), NULL, focus);
    }
}

/* On a page: after the focus rested on a live card for a moment, prepare its stream */
static void maybe_prefetch(void)
{
    if (!pref_bool(PREF_pref_prefetch)) return;
    if (tk_next[0] && tk_jobs == 0) {
        /* the stage 1 that waited for the one before (ps_prepare_token) */
        char login[64];
        snprintf(login, sizeof login, "%s", tk_next);
        tk_next[0] = 0;
        if (!in_background && !token_fresh(login)) ask_token(login);
    }
    if (want_play && !preview) { maybe_prefetch_neighbour(); return; }
    if (in_background) return;
    drop_stale_prefetch();
    if (!dwell_set) return;
    const Item *it = &dwell_item;
    if ((it->kind == IT_VOD || it->kind == IT_CLIP) && !it->live) {
        /* a recording or clip card: after the dwell its token and playlists (clip: its URL), on the ui lane */
        if (SDL_GetTicks() - focus_since >= PREFETCH_DWELL_MS) prepare_item(it, 1);
        return;
    }
    if (!it->live || !it->login[0]) return;
    if ((preview == 1 || preview == 4) && !preview_failed && !strcmp(cur_item.login, it->login)) return;   /* it plays already */
    Uint32 rest = SDL_GetTicks() - focus_since;
    if (rest < TOKEN_DWELL_MS) return;
    SDL_LockMutex(lock);
    int bridged = pf_ready_login[0] && strstr(pf_url, "/live.mp4") != NULL;
    int asked = !strcmp(pf_login, it->login) && sr_prefetch_holds(SDL_GetTicks() - pf_at, bridged);
    SDL_UnlockMutex(lock);
    if (asked || prefetch_failed_recently(it->login)) return;
    if (rest < PREFETCH_DWELL_MS) {
        if (!token_fresh(it->login)) ask_token(it->login);   /* stage 1 */
        return;
    }
    /* stage 2 after stage 1's answer: a token request of its own would hold the play lane */
    if (pending || token_coming(it->login)) return;
    ask_prefetch(it->login);
}

#ifdef SHRUG_WINDOWS
/* The prepared neighbour into the second player: only while the live stream of the player plays
 * (not paused, no start or retry running, not audio only), nothing else wants that player (multiview, mini player, a
 * page preview) and the app is in front; everything else stops it. Called every loop pass: cheap when nothing changes. */
static int warm_wanted;             /* testdrive */
static void warm_tick(void)
{
    char url[4400] = "";
    int ok = pref_bool(PREF_pref_win_zap_warm) && pref_bool(PREF_pref_prefetch) && want_play && is_live && !preview &&
             !second && !in_background && !url_wanted && !waiting_first_picture && !final_error && !retry_at &&
             quality_current() >= 0 && setting_cap(0) >= 0 && media_state() == MEDIA_PLAYING && neighbour_set;
    if (ok) {
        SDL_LockMutex(lock);
        if (pf_ready_login[0] && !strcmp(pf_ready_login, neighbour.login) && strstr(pf_url, "127.0.0.1"))
            snprintf(url, sizeof url, "%s", pf_url);
        SDL_UnlockMutex(lock);
    }
    warm_wanted = url[0] != 0;
    media_warm(url[0] ? url : NULL);
}
#endif

int ps_tick(Uint32 now)
{
    if (!started) return 0;
    int redraw = 0;
    maybe_prefetch();
    SDL_LockMutex(lock);
    int ready = play_ready, prepared = play_prepared;
    int slot = play_url_slot;
    long start = play_start_ms;
    play_ready = 0;
    SDL_UnlockMutex(lock);
    if (ready && want_play) {
        /* Hand over: the stream before ends with its bridge (the pipeline is unloaded by media_play) */
        url_wanted = 0;
        had.prepared = prepared;
        had.url_ms = SDL_GetTicks() - ok_at;
        had.pieces = bridge_pieces(slot, &had.secs);
        if (LOG_ON(LA_MEDIA, LOG_DEBUG)) {
            char u[64];
            log_short_url(play_url, u, sizeof u);
            log_area(LA_MEDIA, LOG_DEBUG, "hand-over %s: slot %d -> %d%s, %s%s, %s", cur_key[0] ? cur_key : "-", cur_slot,
                     slot, slot != cur_slot ? " (old slot released)" : "", preview == 3 ? "mini player" : preview ? "preview" :
                     "player", start >= 0 ? " at a position" : "", u);
        }
        if (slot != cur_slot) media_release(cur_slot);
        SDL_LockMutex(lock);
        cur_slot = slot;
        SDL_UnlockMutex(lock);
        if (start >= 0) {
            cur_url[0] = 0;
            /* a remuxed recording: its seeks restart the bridge (playervod debounces them) */
            cur_vod_bridged = strstr(play_url, "127.0.0.1") != NULL && strstr(play_url, "/live.mp4") != NULL;
            media_play_at(play_url, start);
        } else {
            snprintf(cur_url, sizeof cur_url, "%s", play_url);
            cur_url_at = SDL_GetTicks();
            media_play(play_url);
        }
        redraw = 1;
    }
    if (second_tick(now)) redraw = 1;
    if (page_warm) page_warm_tick();
    if (waiting_first_picture && !url_wanted && preview) {
        if (media_has_picture()) {
            waiting_first_picture = 0;
            fprintf(stderr, "time %u: preview picture after %u ms\n", SDL_GetTicks(), SDL_GetTicks() - ok_at);
        }
    } else if (waiting_first_picture && !url_wanted && want_play && media_state() == MEDIA_PLAYING) {
        waiting_first_picture = 0;
        last_start_ms = SDL_GetTicks() - ok_at;
        char pieces[48] = "";
        if (had.pieces) snprintf(pieces, sizeof pieces, " with %d pieces of %.1f s", had.pieces, had.secs);
        fprintf(stderr, "time %u: playing after %u ms (%s, url after %u ms%s, buffered %ld ms)\n", SDL_GetTicks(),
                last_start_ms, had.prepared ? "prepared" : "not prepared", had.url_ms, pieces, media_buffered_ms());
#ifdef SHRUG_DESKTOP
        td_metric("start_ms", (double)last_start_ms);
#endif
        redraw = 1;
    }
    if (waiting_picture && !url_wanted && want_play && !preview && media_has_picture()) {
        /* key press to the first frame of the new stream (Windows: a taken-over warm player has it at once) */
        waiting_picture = 0;
        fprintf(stderr, "time %u: picture after %u ms\n", SDL_GetTicks(), SDL_GetTicks() - ok_at);
#ifdef SHRUG_DESKTOP
        td_metric("picture_ms", (double)(SDL_GetTicks() - ok_at));
#endif
    }
#ifdef SHRUG_WINDOWS
    warm_tick();
#endif
    int before = media_state();
    watch(now);
    if (media_state() != before) redraw = 1;
#ifdef SHRUG_DESKTOP
    if (td_active()) {
        td_metric("media_state", (double)media_state());
        td_metric("media_pos_ms", (double)media_position_ms());
        td_metric("media_dur_ms", (double)media_duration_ms());
        td_metric("live_offset_ms", (double)media_live_offset_ms());
        td_metric("ps_reloads", (double)health_reloads);
        td_metric("ps_retries", (double)retries);
        td_metric("ps_net_reloads", (double)net_reloads);
        td_metric("ps_final_error", (double)final_error);
        td_metric("ps_cap", (double)quality_current());
        td_metric("ps_edge_keeps", (double)edge_keeps);
        td_metric("ps_qsteps", (double)qsteps);
        SDL_LockMutex(lock);
        int pf = pf_ready_login[0] ? 2 : pf_login[0] ? 1 : 0;
        int toks = tok_requests;
        SDL_UnlockMutex(lock);
        td_metric("ps_prefetch", (double)pf);
        td_metric("ps_page_warm", (double)(preview != 4 ? 0 : media_has_picture() ? 2 : 1));
        td_metric("ps_tokens", (double)toks);
        td_metric("ps_edge_reloads", (double)edge_reloads);
        SDL_LockMutex(lock);
        int cp = clip_preps, ch = clip_hits;
        SDL_UnlockMutex(lock);
        td_metric("ps_clip_preps", (double)cp);
        td_metric("ps_clip_hits", (double)ch);
        td_metric("ps_bg_jobs", (double)bg_jobs);
        td_metric("ps_tokens_since", (double)(toks - tok_mark));
#ifdef SHRUG_WINDOWS
        td_metric("ps_warm", (double)warm_wanted);
#endif
    }
#endif
    return redraw;
}

/* ---- testdrive words (PC build only): start the start path without a screen, against the live network ----
 * ps_live [dwell]       plays the most watched live channel (anonymous GQL); "dwell" rests on it 1.5 s first, so the
 *                       start takes the prefetched path; start_ms is reported when the first picture comes;
 *                       "dwell_only" only rests on it (the prefetch, no start)
 * ps_neighbour          the second channel of that category becomes the neighbour (prepared 3 s after the
 *                       picture)
 * ps_ahead_is neighbour|lists <login>   the channel last prepared, or whose playlists were fetched ahead
 * ps_dwell_clear        the focus leaves the card (a prefetch of it is dropped)
 * ps_vod [start_ms]     plays the newest recording of that channel from start_ms
 * ps_login <login>      plays that channel (an unknown one gets no token and runs the error retry)
 * ps_offline [dwell_only]  plays (or only rests on) an official channel that is offline now: usher's 404 ends the
 *                       start at once, without retries
 * ps_media <what> [n]   the control API: pause, resume, seek <ms>, rate <r>, volume <pct>, quality <height>
 * ps_fail <text>        the item that plays fails for good with that text (the error card's cause)
 * ps_restart            the item that plays starts again in its mode (a new token), as the network's return does it
 * ps_stop               stops (Back out of the player)
 * ps_page_warm on|off   the developer switch dev_warm; metric ps_page_warm: 1 = loads behind the page, 2 = has a picture
 * ps_tick publishes media_state, media_pos_ms, media_dur_ms, live_offset_ms, ps_reloads, ps_retries,
 * ps_final_error, ps_cap and ps_prefetch (0 none, 1 in flight, 2 prepared) as metrics for "assert"/"until metric". */
#ifdef SHRUG_DESKTOP
#include "jobs.h"
#include "reg.h"
#include "tapi.h"
#include "testdrive.h"

#include <stdlib.h>

typedef struct { int vod, dwell; long start; Item it; int ok; int second; int offline; } TdPick;

/* ps_offline: the first of a few official channels that is offline right now (anonymous GQL), so the offline start
 * (usher 404) is tested against the live network without a channel that happens to be off */
static void td_pick_offline(TdPick *p)
{
    static const char q[] =
        "{\"query\":\"query { users(logins: [\\\"twitchdev\\\", \\\"twitch\\\", \\\"twitchgaming\\\", \\\"twitchmedia\\\", "
        "\\\"twitchsupport\\\", \\\"twitchmusic\\\"]) { login stream { id } } }\"}";
    TapiOpts o = { NETP_BACKGROUND, 10000, 1 };
    Sj *root = NULL;
    tapi_gql(&o, q, &root);
    Sj *users = sj_get(sj_get(root, "data"), "users");
    memset(&p->it, 0, sizeof p->it);
    for (int i = 0; i < 6 && !p->ok; i++) {
        Sj *u = sj_at(users, i);
        Sj *s = sj_get(u, "stream");
        if (!u || !sj_str(u, "login")[0] || (s && s->type != SJ_NULL)) continue;
        p->it.kind = IT_STREAM;
        p->it.live = 1;
        snprintf(p->it.login, sizeof p->it.login, "%s", sj_str(u, "login"));
        p->ok = 1;
    }
    sj_free(root);
}

static void td_pick_run(void *ud)
{
    TdPick *p = ud;
    if (p->offline) { td_pick_offline(p); return; }
    static const char live_q[] =
        "{\"query\":\"query { game(name: \\\"Just Chatting\\\") { streams(first: 1) { edges { node { id broadcaster { id login displayName } } } } } }\"}";
    /* ps_neighbour: its own query, so the recorded answers of ps_live (P38 proxy.td replays them) keep their key */
    static const char second_q[] =
        "{\"query\":\"query { game(name: \\\"Just Chatting\\\") { streams(first: 2) { edges { node { id broadcaster { id login displayName } } } } } }\"}";
    static const char vod_q[] =
        "{\"query\":\"query { game(name: \\\"Just Chatting\\\") { streams(first: 1) { edges { node { broadcaster { login videos(first: 1, type: ARCHIVE)"
        " { edges { node { id title } } } } } } } } }\"}";
    TapiOpts o = { NETP_BACKGROUND, 10000, 1 };
    Sj *root = NULL;
    tapi_gql(&o, p->vod ? vod_q : p->second ? second_q : live_q, &root);
    /* the top streams of one category: an anonymous streams(first: 1) answers with no edges since December 2026
     * */
    Sj *node = sj_get(sj_at(sj_get(sj_get(sj_get(sj_get(root, "data"), "game"), "streams"), "edges"), p->second), "node");
    Sj *b = sj_get(node, "broadcaster");
    memset(&p->it, 0, sizeof p->it);
    if (p->vod) {
        Sj *v = sj_get(sj_at(sj_get(sj_get(b, "videos"), "edges"), 0), "node");
        p->it.kind = IT_VOD;
        snprintf(p->it.id, sizeof p->it.id, "%s", sj_str(v, "id"));
        snprintf(p->it.login, sizeof p->it.login, "%s", sj_str(b, "login"));
        p->ok = p->it.id[0] != 0;
    } else {
        p->it.kind = IT_STREAM;
        p->it.live = 1;
        snprintf(p->it.id, sizeof p->it.id, "%s", sj_str(node, "id"));
        snprintf(p->it.user_id, sizeof p->it.user_id, "%s", sj_str(b, "id"));
        snprintf(p->it.login, sizeof p->it.login, "%s", sj_str(b, "login"));
        snprintf(p->it.name, sizeof p->it.name, "%s", sj_str(b, "displayName"));
        p->ok = p->it.login[0] != 0;
    }
    sj_free(root);
}

static Item td_item;
static Item td_neighbour;

static void td_play_now(void *ud)
{
    (void)ud;
    ItemList l;
    memset(&l, 0, sizeof l);
    l.v = &td_item;
    l.n = l.cap = 1;
    ps_play_live(&l, 0);
}

static void td_pick_done(void *ud, int dropped)
{
    TdPick *p = ud;
    if (!dropped && !p->ok) td_fail(p->offline ? "ps_offline: no offline channel found (network?)"
                                               : "ps_live/ps_vod: no live channel or recording found (network?)");
    if (!dropped && p->ok && p->second) {
        td_neighbour = p->it;
        td_log("ps: neighbour %s", p->it.login);
        ps_prefetch_neighbour(&td_neighbour);
    } else if (!dropped && p->ok) {
        td_item = p->it;
        td_log("ps: %s %s", p->vod ? "recording" : "channel", p->vod ? p->it.id : p->it.login);
        if (p->vod) {
            ps_play_vod(&td_item, p->start);
        } else if (p->dwell == 2) {
            ps_dwell(&td_item);             /* rests on it only: the prefetch, no start */
        } else if (p->dwell) {
            ps_dwell(&td_item);
            app_timer(1500, td_play_now, NULL);
        } else {
            td_play_now(NULL);
        }
    }
    free(p);
}

static int td_pick(int vod, int dwell, long start)
{
    TdPick *p = calloc(1, sizeof *p);
    if (!p) return 1;
    p->vod = vod;
    p->dwell = dwell;
    p->start = start;
    if (!jobs_submit(JP_BACKGROUND, 0, NULL, td_pick_run, td_pick_done, p)) { free(p); return 1; }
    return 0;
}

REGISTER_TD("ps_live", td_ps_live);
int td_ps_live(const char *td_args_)
{
    int dwell = !td_args_ ? 0 : !strcmp(td_args_, "dwell") ? 1 : !strcmp(td_args_, "dwell_only") ? 2 : 0;
    return td_pick(0, dwell, 0);
}

/* ps_neighbour: the second channel of the same category becomes the player's right neighbour (prepared 3 s after the
 * picture, as in the player) */
REGISTER_TD("ps_neighbour", td_ps_neighbour);
int td_ps_neighbour(const char *td_args_)
{
    (void)td_args_;
    TdPick *p = calloc(1, sizeof *p);
    if (!p) return 1;
    p->second = 1;
    if (!jobs_submit(JP_BACKGROUND, 0, NULL, td_pick_run, td_pick_done, p)) { free(p); return 1; }
    return 0;
}

REGISTER_TD("ps_offline", td_ps_offline);
int td_ps_offline(const char *td_args_)
{
    TdPick *p = calloc(1, sizeof *p);
    if (!p) return 1;
    p->offline = 1;
    p->dwell = td_args_ && !strcmp(td_args_, "dwell_only") ? 2 : 0;
    if (!jobs_submit(JP_BACKGROUND, 0, NULL, td_pick_run, td_pick_done, p)) { free(p); return 1; }
    return 0;
}

REGISTER_TD("ps_vod", td_ps_vod);
int td_ps_vod(const char *td_args_)
{
    return td_pick(1, 0, td_args_ && td_args_[0] ? atol(td_args_) : 0);
}

REGISTER_TD("ps_login", td_ps_login);
int td_ps_login(const char *td_args_)
{
    if (!td_args_ || !td_args_[0]) return 1;
    memset(&td_item, 0, sizeof td_item);
    td_item.kind = IT_STREAM;
    td_item.live = 1;
    snprintf(td_item.login, sizeof td_item.login, "%s", td_args_);
    td_play_now(NULL);
    return 0;
}

REGISTER_TD("ps_media", td_ps_media);
int td_ps_media(const char *td_args_)
{
    char what[16] = "";
    double v = 0;
    if (!td_args_ || sscanf(td_args_, "%15s %lf", what, &v) < 1) return 1;
    if (!strcmp(what, "pause")) media_pause();
    else if (!strcmp(what, "resume")) media_resume();
    else if (!strcmp(what, "seek")) media_seek((long)v);
    else if (!strcmp(what, "rate")) media_set_rate((float)v);
    else if (!strcmp(what, "volume")) media_set_volume((int)v);
    else if (!strcmp(what, "quality")) media_set_quality((int)v);
    else return 1;
    return 0;
}

/* ps_qcalm <ms>: the calm time before a step back up (10 min in the app) */
REGISTER_TD("ps_qcalm", td_ps_qcalm);
int td_ps_qcalm(const char *td_args_)
{
    long long ms = td_args_ ? atoll(td_args_) : 0;
    if (ms <= 0) return 1;
    qcalm_ms = ms;
    return 0;
}

REGISTER_TD("ps_dwell_clear", td_ps_dwell_clear);
int td_ps_dwell_clear(const char *td_args_)
{
    (void)td_args_;
    ps_dwell_clear();
    return 0;
}

/* ps_reload: ps_reload_live (Back in the player, Live key); ps_replay: the same channel again (a quality change after
 * "ps_media quality <h>") */
REGISTER_TD("ps_page_warm", td_ps_page_warm);
int td_ps_page_warm(const char *td_args_)
{
    page_warm = td_args_ && !strcmp(td_args_, "on");
    return 0;
}

REGISTER_TD("ps_reload", td_ps_reload);
int td_ps_reload(const char *td_args_)
{
    (void)td_args_;
    td_log("ps_reload: %s", ps_reload_live() ? "reloaded at the edge" : "not possible");
    return 0;
}

REGISTER_TD("ps_replay", td_ps_replay);
int td_ps_replay(const char *td_args_)
{
    (void)td_args_;
    if (!td_item.login[0]) return 1;
    td_play_now(NULL);
    return 0;
}

/* ps_fail <text>: the item that plays fails for good with that failure text, as the retries or the stall watch would
 * leave it (the error card's cause), e.g. "master HTTP 403 content_geoblocked" */
REGISTER_TD("ps_fail", td_ps_fail);
int td_ps_fail(const char *td_args_)
{
    if (!td_args_ || !*td_args_ || !want_play) return 1;
    fail_for_good(td_args_);
    return 0;
}

/* ps_restart: the item that plays starts again as the network's return does it (a new token, the same mode: player,
 * mini player or page preview), e.g. while offline, so its start fails at the token */
REGISTER_TD("ps_restart", td_ps_restart);
int td_ps_restart(const char *td_args_)
{
    (void)td_args_;
    if (!want_play) return 1;
    restart_item();
    return 0;
}

/* ps_zap: the neighbour of ps_neighbour plays, as a zap in the player starts it (the channel before becomes the
 * neighbour, so the next ps_zap goes back); picture_ms is key to first frame */
REGISTER_TD("ps_zap", td_ps_zap);
int td_ps_zap(const char *td_args_)
{
    (void)td_args_;
    if (!td_neighbour.login[0] || !td_item.login[0]) return 1;
    Item next = td_neighbour;
    td_neighbour = td_item;
    td_item = next;
    td_log("ps_zap: %s, neighbour now %s", td_item.login, td_neighbour.login);
    td_play_now(NULL);
    ps_prefetch_neighbour(&td_neighbour);
    return 0;
}

/* ps_tokens_mark: the metric ps_tokens_since counts token requests from now on */
REGISTER_TD("ps_tokens_mark", td_ps_tokens_mark);
int td_ps_tokens_mark(const char *td_args_)
{
    (void)td_args_;
    SDL_LockMutex(lock);
    tok_mark = tok_requests;
    SDL_UnlockMutex(lock);
    return 0;
}

/* ps_ahead_is neighbour|lists <login>: the channel last prepared as the neighbour / whose playlists were asked for;
 * metric ps_prep_ms = how long after the picture the neighbour was */
REGISTER_TD("ps_ahead_is", td_ps_ahead_is);
int td_ps_ahead_is(const char *td_args_)
{
    char buf[128], *argv[2];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) != 2) return 1;
    const char *have = !strcmp(argv[0], "neighbour") ? td_prep : !strcmp(argv[0], "lists") ? td_lists : NULL;
    if (!have) return 1;
    if (strcmp(have, argv[1])) td_fail("ps_ahead_is %s: \"%s\", expected \"%s\"", argv[0], have, argv[1]);
    else td_log("ps_ahead_is %s %s ok", argv[0], have);
    return 0;
}

REGISTER_TD("ps_stop", td_ps_stop);
int td_ps_stop(const char *td_args_)
{
    (void)td_args_;
    ps_dwell_clear();
    ps_stop();
    return 0;
}
#endif

void ps_prepare_vod(const char *vod_id)
{
    ensure_started();
    if (!vod_id || !*vod_id) return;
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_VOD;
    snprintf(it.id, sizeof it.id, "%s", vod_id);
    /* the setting's cap, not the live stream's: the recording starts as a new item with it */
    prepare_item(&it, 0);
}

void ps_prepare_clip(const Item *clip)
{
    ensure_started();
    if (clip && clip->kind == IT_CLIP) prepare_item(clip, 0);
}

int ps_vod_bridged(void)
{
    return started && want_play && !is_live && cur_vod_bridged;
}

void ps_vod_seek_abort(void)
{
    if (!ps_vod_bridged()) return;
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)     /* no bridge on Android */
    bridge_vod_seek_abort(ps_current_slot());
#endif
}

/* Back in the player, the Live key, fast-forward to live: the stream that plays is loaded again
 * at its live edge while its bridge still runs. The bridge kept producing meanwhile and a new connection starts at the
 * edge (hlsbridge.c stream_mp4), so neither a token nor a bridge is built again.
 * The prepared neighbour (or switcher card) does not survive it: on the TV media_play unloads the playing stream first
 * and halts every bridge but the one of the new URL (media_webos.c stop_except), so the other slot's bridge stops.
 * Kept as prepared, the next zap took a live.mp4 nobody served (5 s to the watchdog, C3 2026-12-09). So it is given up
 * here and prepared again PLAYER_PREFETCH_MS after the picture (its token is still kept: no new token request).
 * It always loads again, during a pause too: the TV read nothing and its old connection fell behind the ring. */
int ps_reload_live(void)
{
    if (!started || !want_play || !is_live || final_error || retry_at || waiting_first_picture || !cur_url[0]) return 0;
    int st = media_state();
    if (st != MEDIA_PLAYING && st != MEDIA_PAUSED && st != MEDIA_LOADING) return 0;
    if (strstr(cur_url, "/live.mp4")) {
#if defined(SHRUG_DESKTOP) || defined(SHRUG_ANDROID)
        return 0;                   /* no bridge in the PC and Android builds */
#else
        if (!bridge__live_streaming(cur_slot)) return 0;
#endif
    } else if (SDL_GetTicks() - cur_url_at >= TOKEN_FRESH_MS) {
        return 0;                   /* a direct master URL: only with a fresh token in it */
    }
    fprintf(stderr, "time %u: reload %s at the live edge (slot %d keeps running)\n", SDL_GetTicks(), cur_item.login,
            cur_slot);
    edge_reloads++;
    zapped = 0;
    edge_keep_reset(&edge);
    paused_at = 0;
    ok_at = SDL_GetTicks();
    waiting_first_picture = 1;
    playing_since = 0;
    health_reset(&health, 1);
    retry_reset(&retry);
    held_since = 0;
    SDL_LockMutex(lock);
    int had = pf_login[0] != 0;
    int slot = pf_slot;
    pf_ready_login[0] = 0;      /* a prefetch still on the lane sees it and releases its slot (do_prefetch) */
    pf_login[0] = 0;
    SDL_UnlockMutex(lock);
    if (had && slot != cur_slot) {
        media_release(slot);
        fprintf(stderr, "time %u: prepared neighbour given up (its bridge stops with the reload)\n", SDL_GetTicks());
    }
    media_play(cur_url);
    return 1;
}

void ps_note_pause(void)
{
    paused_at = SDL_GetTicks();
    if (!paused_at) paused_at = 1;
}

int ps_resume_live(void)
{
    Uint32 at = paused_at;
    paused_at = 0;
    if (!at || !started || !want_play || !is_live || preview) return 0;
    /* a seekable pipeline keeps its own window: rewind.c's plan decides there (window_length) */
    if (media_live_seekable()) return 0;
    Uint32 ms = SDL_GetTicks() - at;
    if (!sr_pause_lost(ms, pref_bool(PREF_pref_low_latency))) {
        LOGAD(LA_MEDIA, "resume of %s after a pause of %u ms: goes on where it stood", cur_item.login, (unsigned)ms);
        return 0;
    }
    LOGAI(LA_MEDIA, "resume of %s after a pause of %u ms: the paused point is gone", cur_item.login, (unsigned)ms);
    if (!to_live_edge(0, "resume")) return 0;
    if (media_state() == MEDIA_PAUSED) media_resume();   /* a seek keeps the pause; a reload plays by itself */
    return 1;
}

void ps_set_quality_step(int (*step)(int dir, int cap, const char *login)) { qstep_fn = step; }

void ps_prepare_token(const char *login)
{
    ensure_started();
    if (!login || !login[0] || in_background || !pref_bool(PREF_pref_prefetch)) return;
    if (token_fresh(login)) return;
    if (tk_jobs > 0) {
        /* one stage 1 runs or is queued: this one follows it (maybe_prefetch), a newer call replaces it */
        if (strcmp(tk_asked, login) != 0) snprintf(tk_next, sizeof tk_next, "%s", login);
        return;
    }
    ask_token(login);
}

void ps_prepare_lists(const char *login)
{
    ensure_started();
    if (!login) { lists_login[0][0] = lists_login[1][0] = 0; return; }
    if (!login[0] || !pref_bool(PREF_pref_prefetch) || !strcmp(login, lists_login[0])) return;
    snprintf(lists_login[lists_login[0][0] != 0], sizeof lists_login[0], "%s", login);
}

/* The app was started with a link to login's stream (app_run, before the window exists): its token and the hosts at
 * once; the player's start takes them or waits for the running request. */
void ps_prepare_start(const char *login)
{
    ensure_started();
    if (!login || !login[0]) return;
    snprintf(tk_asked, sizeof tk_asked, "%s", login);
    tk_asked_at = SDL_GetTicks();
    request(PS_TOKEN, login, NULL, 0, 0, NULL, 1);
}

/* The archive of the live stream a rewind may go to: its list is fetched again when it grew old (main thread) */
void ps_refresh_vod(const char *vod_id)
{
    ensure_started();
    Item v;
    memset(&v, 0, sizeof v);
    v.kind = IT_VOD;
    vod_key_of(vod_id, v.id, sizeof v.id);
    if (v.id[0] && !in_background) request(PS_REFRESH_VOD, NULL, &v, 0, 0, NULL, 0);
}

/* The live master playlist of login for the player's quality list (worker thread): with the token the start just
 * used, not a second one. A kept token that Twitch refuses is replaced once. */
char *ps_live_master(const char *login)
{
    if (!started || !login || !login[0]) return NULL;
    for (int attempt = 0; attempt < 2; attempt++) {
        char url[4400];
        if (playback_url(login, url, sizeof url, attempt == 0) != 0) return NULL;
        NetOpts o;
        memset(&o, 0, sizeof o);
        o.prio = NETP_BACKGROUND;
        o.timeout_ms = 10000;
        Buf b;
        memset(&b, 0, sizeof b);
        net_request_ex(url, &o, &b);
        if (b.status == 200 && b.data) return b.data;
        long status = b.status;
        buf_free(&b);
        if (status != 401 && status != 403) return NULL;
        fprintf(stderr, "playstart: master of %s answered %ld, new token\n", login, status);
        forget_token(login);
    }
    return NULL;
}
