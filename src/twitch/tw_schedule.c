/*
 * The next planned stream of a channel (tw_schedule.h).
 * GET helix/schedule?broadcaster_id=<id>&first=10 answers the segments that end after now, in order; 404 = the channel
 * never made a schedule. A segment does not count when this one date is cancelled (canceled_until), when its start is
 * more than SCHED_LATE_MS past, or when it lies in the channel's holiday ("vacation"). If the holiday hides all ten, one
 * more request asks from its end on.
 * The answers are kept for the process, per channel, not per account: a schedule is public.
 */
#include "tw_schedule.h"

#include "account.h"
#include "clock.h"
#include "jobs.h"
#include "tapi.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

#define KEEP_MS (30 * 60000u)
#define KEEP_NONE_MS (3 * 3600000u)
#define SEGMENTS 10
enum { KEPT = 128 };                          /* more than the 100 favourites home asks for */

static struct { char uid[24]; Uint32 at; int has; SchedNext next; } kept[KEPT];
static SDL_SpinLock lock;
static SDL_atomic_t requests;

int tw_schedule_requests(void) { return SDL_AtomicGet(&requests); }

int tw_schedule_peek(const char *uid, SchedNext *out)
{
    int rc = -1;
    if (!uid || !*uid) return -1;
    int64_t now = wall_ms();
    SDL_AtomicLock(&lock);
    for (int i = 0; i < KEPT && kept[i].uid[0]; i++) {
        if (strcmp(kept[i].uid, uid)) continue;
        int has = kept[i].has;
        if (now_ms() - kept[i].at < (has ? KEEP_MS : KEEP_NONE_MS) &&
            (!has || kept[i].next.start_ms > now - SCHED_LATE_MS)) {
            rc = has;
            if (has && out) *out = kept[i].next;
        }
        break;
    }
    SDL_AtomicUnlock(&lock);
    return rc;
}

static void keep(const char *uid, int has, const SchedNext *next)
{
    Uint32 now = now_ms();
    int at = 0;
    SDL_AtomicLock(&lock);
    for (int i = 0; i < KEPT; i++) {
        if (!kept[i].uid[0] || !strcmp(kept[i].uid, uid)) { at = i; break; }
        if (now - kept[i].at > now - kept[at].at) at = i;              /* full: the oldest goes */
    }
    snprintf(kept[at].uid, sizeof kept[at].uid, "%s", uid);
    kept[at].at = now;
    kept[at].has = has;
    kept[at].next = *next;
    SDL_AtomicUnlock(&lock);
}

static void cut(char *dst, size_t n, const char *src)      /* never inside a character */
{
    size_t len = strlen(src);
    if (len >= n) for (len = n - 1; len && ((unsigned char)src[len] & 0xC0) == 0x80; len--) {}
    memcpy(dst, src, len);
    dst[len] = 0;
}

int tw__schedule_pick(const Sj *root, int64_t now, SchedNext *out, int64_t *holiday)
{
    const Sj *data = sj_get(root, "data"), *segs = sj_get(data, "segments"), *off = sj_get(data, "vacation");
    int64_t off0 = parse_rfc3339_ms(sj_str(off, "start_time")), off1 = parse_rfc3339_ms(sj_str(off, "end_time"));
    memset(out, 0, sizeof *out);
    *holiday = 0;
    for (const Sj *s = segs && segs->type == SJ_ARR ? segs->child : NULL; s; s = s->next) {
        int64_t t = parse_rfc3339_ms(sj_str(s, "start_time"));
        if (t <= now - SCHED_LATE_MS || sj_str(s, "canceled_until")[0]) continue;
        if (off0 >= 0 && t >= off0 && t < off1) { *holiday = off1; continue; }
        if (out->start_ms && t >= out->start_ms) continue;
        const Sj *cat = sj_get(s, "category");
        out->start_ms = t;
        cut(out->title, sizeof out->title, sj_str(s, "title"));
        cut(out->game_id, sizeof out->game_id, sj_str(cat, "id"));
        cut(out->game, sizeof out->game, sj_str(cat, "name"));
    }
    cut(out->login, sizeof out->login, sj_str(data, "broadcaster_login"));
    cut(out->name, sizeof out->name, sj_str(data, "broadcaster_name"));
    return out->start_ms > 0;
}

/* one page from the segment running at from_ms on (0 = now); 1/0/-1 as tw_schedule_next */
static int ask(const TapiOpts *o, const char *uid, int64_t from_ms, SchedNext *out, int64_t *holiday)
{
    char path[160], from[48] = "";
    if (from_ms) {
        char t[32];
        fmt_rfc3339_ms(from_ms, 0, t);
        snprintf(from, sizeof from, "&start_time=%s", t);
    }
    snprintf(path, sizeof path, "schedule?broadcaster_id=%s&first=%d%s", uid, SEGMENTS, from);
    Sj *root = NULL;
    SDL_AtomicAdd(&requests, 1);
    int st = tapi_helix(o, path, &root);
    int rc = -1;
    if (st == 200 && root) rc = tw__schedule_pick(root, wall_ms(), out, holiday);
    else if (st >= 400 && st < 500 && st != 401 && st != 429) rc = 0;      /* also a closed channel: nothing to wait for */
    sj_free(root);
    return rc;
}

int tw_schedule_next(const char *uid, SchedNext *out)
{
    memset(out, 0, sizeof *out);
    int rc = tw_schedule_peek(uid, out);
    if (rc >= 0 || !uid || !*uid || !acc_signed_in()) return rc;
    TapiOpts o = { jobs_current_prio() >= JP_BACKGROUND ? NETP_BACKGROUND : NETP_VISIBLE, 0, 0 };
    int64_t holiday = 0;
    rc = ask(&o, uid, 0, out, &holiday);
    if (rc == 0 && holiday) rc = ask(&o, uid, holiday, out, &holiday);
    if (rc >= 0) keep(uid, rc, out);
    return rc;
}
