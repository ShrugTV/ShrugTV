/* LINK: clock.c */
/*
 * Unit test of src/twitch/tw_schedule.c: which segment is the next stream (cancelled dates, late
 * starts, the holiday, a missing category, order), what is kept and how long, the second request behind a holiday, and
 * what the statuses mean. Helix, the account and the kernel are fakes. The wall clock starts at 2026-12-01T12:00:00Z.
 * python tools/build.py test --pkg P13 --only test_tw_schedule
 */
#define SDL_MAIN_HANDLED
#include "tw_schedule.h"
#include "account.h"
#include "clock.h"
#include "jobs.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_, b_)) { printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_, b_); fails++; } } while (0)

static Uint32 ticks = 1000;
Uint32 SDL_GetTicks(void) { return ticks; }
void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
int SDL_AtomicAdd(SDL_atomic_t *a, int v) { int old = a->value; a->value += v; return old; }
int SDL_AtomicGet(SDL_atomic_t *a) { return a->value; }

static int signed_in = 1;
int acc_signed_in(void) { return signed_in; }
static JobPrio job = JP_BACKGROUND;
JobPrio jobs_current_prio(void) { return job; }

static struct { int status; const char *body; } answers[4];
static int n_answers, n_asked;
static char asked[4][200];
static int asked_prio;
int tapi_helix(const TapiOpts *o, const char *path, Sj **root)
{
    asked_prio = o->prio;
    if (n_asked < 4) snprintf(asked[n_asked], sizeof asked[0], "%s", path);
    int i = n_asked++;
    *root = NULL;
    if (i >= n_answers) return 0;
    if (answers[i].body) *root = sj_parse(answers[i].body);
    return answers[i].status;
}

static void reset(void) { n_answers = n_asked = 0; }
static void answer(int status, const char *body) { answers[n_answers].status = status; answers[n_answers++].body = body; }

#define SEG(start, title, cancel, cat) "{\"id\":\"x\",\"start_time\":\"" start "\",\"end_time\":null,\"title\":\"" title "\"," \
    "\"canceled_until\":" cancel ",\"category\":" cat ",\"is_recurring\":true}"
#define CHATTING "{\"id\":\"509658\",\"name\":\"Just Chatting\"}"
#define DATA(segs, vac) "{\"data\":{\"segments\":" segs ",\"broadcaster_id\":\"7\",\"broadcaster_name\":\"Seven\"," \
    "\"broadcaster_login\":\"seven\",\"vacation\":" vac "},\"pagination\":{}}"

static int pick(const char *body, SchedNext *out, int64_t *holiday)
{
    Sj *r = sj_parse(body);
    CHECK(r != NULL);
    int rc = tw__schedule_pick(r, wall_ms(), out, holiday);
    sj_free(r);
    return rc;
}

static void test_pick(void)
{
    SchedNext n;
    int64_t h;
    /* running since 11:20 (40 minutes late: over), a cancelled date, then the one at 19:00 */
    CHECK(pick(DATA("[" SEG("2026-12-01T11:20:00Z", "old", "null", "null") ","
                    SEG("2026-12-01T18:00:00Z", "no", "\"2026-12-01T20:00:00Z\"", CHATTING) ","
                    SEG("2026-12-01T19:00:00Z", "Tuesday", "null", CHATTING) ","
                    SEG("2026-12-02T19:00:00Z", "later", "null", "null") "]", "null"), &n, &h) == 1);
    CHECK(n.start_ms == parse_rfc3339_ms("2026-12-01T19:00:00Z") && h == 0);
    CHECKS(n.title, "Tuesday");
    CHECKS(n.game, "Just Chatting");
    CHECKS(n.game_id, "509658");
    CHECKS(n.login, "seven");
    CHECKS(n.name, "Seven");
    /* 25 minutes late still counts; no category, no title */
    CHECK(pick(DATA("[" SEG("2026-12-01T11:35:00Z", "", "null", "null") "]", "null"), &n, &h) == 1);
    CHECK(n.start_ms == parse_rfc3339_ms("2026-12-01T11:35:00Z") && !n.title[0] && !n.game[0] && !n.game_id[0]);
    /* the holiday hides what lies in it */
    CHECK(pick(DATA("[" SEG("2026-12-02T19:00:00Z", "a", "null", "null") "," SEG("2026-12-09T19:00:00Z", "b", "null", "null") "]",
                    "{\"start_time\":\"2026-12-01T00:00:00Z\",\"end_time\":\"2026-12-08T00:00:00Z\"}"), &n, &h) == 1);
    CHECKS(n.title, "b");
    CHECK(h == parse_rfc3339_ms("2026-12-08T00:00:00Z"));
    /* nothing planned, and answers without the fields */
    CHECK(pick(DATA("null", "null"), &n, &h) == 0 && h == 0 && n.start_ms == 0);
    CHECK(pick(DATA("[]", "null"), &n, &h) == 0);
    CHECK(pick("{}", &n, &h) == 0 && pick("[]", &n, &h) == 0);
    CHECK(pick(DATA("[{\"title\":\"no start\"}]", "null"), &n, &h) == 0);
    /* a long title is cut between two characters */
    char body[1200], title[401] = "";
    for (int i = 0; i < 200; i++) strcat(title, "\xC3\xA4");
    snprintf(body, sizeof body, DATA("[{\"start_time\":\"2026-12-01T19:00:00Z\",\"title\":\"%s\"}]", "null"), title);
    CHECK(pick(body, &n, &h) == 1);
    CHECK(strlen(n.title) == 198 && !strncmp(n.title, title, 198));
}

static void test_keep(void)
{
    SchedNext n;
    const char *plan = DATA("[" SEG("2026-12-01T19:00:00Z", "Tuesday", "null", CHATTING) "]", "null");
    CHECK(tw_schedule_peek("7", &n) == -1);
    /* signed out: no request, nothing known */
    reset();
    signed_in = 0;
    CHECK(tw_schedule_next("7", &n) == -1 && n_asked == 0);
    signed_in = 1;
    CHECK(tw_schedule_next("", &n) == -1 && tw_schedule_next(NULL, &n) == -1 && n_asked == 0);

    answer(200, plan);
    CHECK(tw_schedule_next("7", &n) == 1 && n_asked == 1 && tw_schedule_requests() == 1);
    CHECKS(asked[0], "schedule?broadcaster_id=7&first=10");
    CHECK(asked_prio == NETP_BACKGROUND);
    CHECKS(n.title, "Tuesday");
    memset(&n, 0, sizeof n);
    CHECK(tw_schedule_next("7", &n) == 1 && n_asked == 1);          /* kept */
    CHECKS(n.game, "Just Chatting");
    CHECK(tw_schedule_peek("7", NULL) == 1);
    ticks += 30 * 60000 - 1;
    CHECK(tw_schedule_peek("7", &n) == 1);
    ticks += 1;
    CHECK(tw_schedule_peek("7", &n) == -1);                         /* 30 minutes */

    /* an error is not kept, nor does it lose anything; a page's own job asks at the page's priority */
    reset();
    answer(503, NULL);
    answer(0, NULL);
    answer(401, "{\"status\":401}");
    answer(404, "{\"error\":\"Not Found\",\"status\":404}");
    job = JP_VISIBLE;
    CHECK(tw_schedule_next("7", &n) == -1 && asked_prio == NETP_VISIBLE);
    CHECK(tw_schedule_next("7", &n) == -1 && tw_schedule_next("7", &n) == -1 && n_asked == 3);
    job = JP_BACKGROUND;
    CHECK(tw_schedule_next("7", &n) == 0 && n_asked == 4);          /* never made a schedule */
    CHECK(tw_schedule_next("7", &n) == 0 && n_asked == 4 && n.start_ms == 0);
    ticks += 3 * 3600000 - 1;
    CHECK(tw_schedule_peek("7", &n) == 0);
    ticks += 1;
    CHECK(tw_schedule_peek("7", &n) == -1);                         /* 3 hours */

    /* a kept date that is over is asked for again */
    reset();
    answer(200, plan);
    CHECK(tw_schedule_next("7", &n) == 1);
    clock_fake_advance(7 * 3600000 + SCHED_LATE_MS - 1);            /* 19:29:59 */
    CHECK(tw_schedule_peek("7", &n) == 1);
    clock_fake_advance(1);
    CHECK(tw_schedule_peek("7", &n) == -1);
}

static void test_holiday(void)
{
    SchedNext n;
    reset();
    answer(200, DATA("[" SEG("2026-12-02T19:00:00Z", "a", "null", "null") "]",
                     "{\"start_time\":\"2026-12-01T00:00:00Z\",\"end_time\":\"2026-12-24T00:00:00Z\"}"));
    answer(200, DATA("[" SEG("2026-12-25T19:00:00Z", "back", "null", "null") "]",
                     "{\"start_time\":\"2026-12-01T00:00:00Z\",\"end_time\":\"2026-12-24T00:00:00Z\"}"));
    CHECK(tw_schedule_next("8", &n) == 1 && n_asked == 2);
    CHECKS(asked[1], "schedule?broadcaster_id=8&first=10&start_time=2026-12-24T00:00:00Z");
    CHECKS(n.title, "back");
    /* and nothing behind it either: "none", after two requests, not more */
    reset();
    for (int i = 0; i < 2; i++)
        answer(200, DATA("[" SEG("2026-12-02T19:00:00Z", "a", "null", "null") "]",
                         "{\"start_time\":\"2026-12-01T00:00:00Z\",\"end_time\":\"2026-12-24T00:00:00Z\"}"));
    CHECK(tw_schedule_next("9", &n) == 0 && n_asked == 2);
}

static void test_many(void)
{
    SchedNext n;
    /* 100 favourites fit beside each other; the oldest answers go first */
    for (int i = 0; i < 140; i++) {
        char id[16];
        snprintf(id, sizeof id, "%d", 1000 + i);
        reset();
        answer(404, "{}");
        CHECK(tw_schedule_next(id, &n) == 0);
        ticks += 10;
    }
    CHECK(tw_schedule_peek("1139", &n) == 0 && tw_schedule_peek("1040", &n) == 0 && tw_schedule_peek("1000", &n) == -1);
}

int main(void)
{
#ifdef _WIN32
    _putenv("SHRUG_FAKE_NOW=2026-12-01T12:00:00Z");
#else
    setenv("SHRUG_FAKE_NOW", "2026-12-01T12:00:00Z", 1);
#endif
    test_pick();
    test_keep();
    test_holiday();
    test_many();
    printf("test_tw_schedule: %s (%d checks)\n", fails ? "FAILED" : "ok", checks);
    return fails != 0;
}
