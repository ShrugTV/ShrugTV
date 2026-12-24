/* Tests for src/play/health.c: the stall watch (Android PlaybackHealthTest, every case ported) and the error retry
 * policy, on a fake clock. python tools/build.py test --only test_health */
#include "health.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("FAIL line %d: %s = %lld, want %lld\n", __LINE__, #got, g_, w_); failures++; } } while (0)

/* media_force_error is a media-layer internal named in health.h; the watch itself never calls it */
void media_force_error(const char *why) { (void)why; }

typedef long long (*PosFn)(long long t);
static long long pos_t(long long t) { return t; }
static long long pos_0(long long t) { (void)t; return 0; }
static long long pos_4000(long long t) { (void)t; return 4000; }
static long long pos_5000(long long t) { (void)t; return 5000; }

/* One check per second from `from`; collects every verdict that is not Ok (at most 64) */
typedef struct { HealthVerdict v[64]; int n; } Verdicts;

static Verdicts run(Health *h, long long from, int seconds, int wants, int buffering, int ready, PosFn pos)
{
    Verdicts out;
    out.n = 0;
    for (int i = 0; i < seconds; i++) {
        long long t = from + i * 1000LL;
        HealthVerdict v = health_check(h, t, wants, buffering, ready, pos(t));
        if (v.type != HV_OK && out.n < 64) out.v[out.n++] = v;
    }
    return out;
}

static int count(const Verdicts *v, HealthVerdictType t)
{
    int n = 0;
    for (int i = 0; i < v->n; i++) n += v->v[i].type == t;
    return n;
}

static void append(Verdicts *a, Verdicts b)
{
    for (int i = 0; i < b.n && a->n < 64; i++) a->v[a->n++] = b.v[i];
}

int main(void)
{
    Health h;
    Verdicts v;

    /* healthyPlaybackReportsNothing */
    health_init(&h);
    v = run(&h, 0, 120, 1, 0, 1, pos_t);
    CHECK_EQ(v.n, 0);

    /* shortBufferingIsLoggedButNotReloaded */
    health_init(&h);
    run(&h, 0, 5, 1, 0, 1, pos_t);
    v = run(&h, 5000, 4, 1, 1, 0, pos_5000);
    append(&v, run(&h, 9000, 3, 1, 0, 1, pos_t));
    CHECK_EQ(v.n, 2);
    CHECK(v.v[0].type == HV_STALL_STARTED && v.v[0].kind == HK_BUFFERING);
    CHECK(v.v[1].type == HV_STALL_ENDED && v.v[1].kind == HK_BUFFERING);
    CHECK_EQ(v.v[1].ms, 4000);

    /* loadingBeforeTheFirstPictureIsNoStall */
    health_init(&h);
    v = run(&h, 0, 30, 1, 1, 0, pos_0);
    CHECK_EQ(v.n, 0);

    /* longBufferingReloadsAfterTenSeconds */
    health_init(&h);
    run(&h, -1000, 1, 1, 0, 1, pos_0);
    v = run(&h, 0, 12, 1, 1, 0, pos_0);
    CHECK(v.n >= 2);
    CHECK(v.v[0].type == HV_STALL_STARTED && v.v[0].kind == HK_BUFFERING);
    CHECK(v.v[1].type == HV_RELOAD && v.v[1].kind == HK_BUFFERING);
    CHECK_EQ(v.v[1].ms, 10000);
    CHECK_EQ(v.v[1].attempt, 1);

    /* the TV swallowed the play after the buffer filled: reload after 4 s of the stall, not 10 */
    health_init(&h);
    run(&h, -1000, 1, 1, 0, 1, pos_0);
    v = run(&h, 0, 3, 1, 1, 0, pos_0);
    health_set_play_lost(&h, 1);
    append(&v, run(&h, 3000, 2, 1, 1, 0, pos_0));
    CHECK_EQ(count(&v, HV_RELOAD), 1);
    for (int i = 0; i < v.n; i++) if (v.v[i].type == HV_RELOAD) CHECK_EQ(v.v[i].ms, 4000);
    /* a frozen picture, a play that came through after all and a new item keep the 10 s */
    health_init(&h);
    run(&h, 0, 5, 1, 0, 1, pos_t);
    health_set_play_lost(&h, 1);
    v = run(&h, 5000, 8, 1, 0, 1, pos_4000);
    CHECK_EQ(count(&v, HV_RELOAD), 0);
    for (int k = 0; k < 2; k++) {
        health_init(&h);
        run(&h, -1000, 1, 1, 0, 1, pos_0);
        health_set_play_lost(&h, 1);
        if (k) {
            health_reset(&h, 1);
            run(&h, -500, 1, 1, 0, 1, pos_0);
        } else {
            health_set_play_lost(&h, 0);
        }
        v = run(&h, 0, 10, 1, 1, 0, pos_0);
        CHECK_EQ(count(&v, HV_RELOAD), 0);
    }

    /* frozenPictureCountsFromTheLastMovement */
    health_init(&h);
    run(&h, 0, 5, 1, 0, 1, pos_t);
    v = run(&h, 5000, 12, 1, 0, 1, pos_4000);
    CHECK(v.n >= 2);
    CHECK(v.v[0].type == HV_STALL_STARTED && v.v[0].kind == HK_FROZEN);
    CHECK(v.v[1].type == HV_RELOAD && v.v[1].kind == HK_FROZEN);
    CHECK_EQ(v.v[1].ms, 10000);
    CHECK_EQ(v.v[1].attempt, 1);

    /* pausedOrHeldIsNoStall */
    health_init(&h);
    v = run(&h, 0, 60, 0, 1, 0, pos_0);
    CHECK_EQ(v.n, 0);
    v = run(&h, 60000, 60, 0, 0, 1, pos_0);
    CHECK_EQ(v.n, 0);

    /* givesUpAfterThreeReloadsAndOnlyOnce */
    health_init(&h);
    v.n = 0;
    for (int k = 0; k < 4; k++) {
        append(&v, run(&h, k * 20000LL, 1, 1, 0, 1, pos_0));
        append(&v, run(&h, k * 20000LL + 1000, 12, 1, 1, 0, pos_0));
    }
    {
        int attempts[8], na = 0;
        for (int i = 0; i < v.n; i++) if (v.v[i].type == HV_RELOAD && na < 8) attempts[na++] = v.v[i].attempt;
        CHECK_EQ(na, 3);
        CHECK(na == 3 && attempts[0] == 1 && attempts[1] == 2 && attempts[2] == 3);
    }
    CHECK_EQ(count(&v, HV_GIVE_UP), 1);
    v = run(&h, 90000, 30, 1, 1, 0, pos_0);
    CHECK_EQ(v.n, 0);

    /* aMinuteOfHealthyPlaybackResetsTheCounter */
    health_init(&h);
    run(&h, -1000, 1, 1, 0, 1, pos_0);
    run(&h, 0, 12, 1, 1, 0, pos_0);           /* reload 1 */
    run(&h, 12000, 61, 1, 0, 1, pos_t);
    v = run(&h, 73000, 12, 1, 1, 0, pos_0);
    CHECK_EQ(count(&v, HV_RELOAD), 1);
    for (int i = 0; i < v.n; i++) if (v.v[i].type == HV_RELOAD) CHECK_EQ(v.v[i].attempt, 1);

    /* newItemResetsTheCounter */
    health_init(&h);
    for (int k = 0; k < 4; k++) {
        run(&h, k * 20000LL, 1, 1, 0, 1, pos_0);
        run(&h, k * 20000LL + 1000, 12, 1, 1, 0, pos_0);
    }
    health_reset(&h, 1);
    run(&h, 89000, 1, 1, 0, 1, pos_0);
    v = run(&h, 90000, 12, 1, 1, 0, pos_0);
    CHECK_EQ(count(&v, HV_RELOAD), 1);
    for (int i = 0; i < v.n; i++) if (v.v[i].type == HV_RELOAD) CHECK_EQ(v.v[i].attempt, 1);

    /* aPauseIsNoStandstill */
    health_init(&h);
    run(&h, 0, 5, 1, 0, 1, pos_t);
    run(&h, 5000, 120, 0, 0, 1, pos_5000);
    v = run(&h, 125000, 2, 1, 0, 1, pos_5000);
    CHECK_EQ(count(&v, HV_STALL_STARTED), 0);

    /* the watch's own reload (reset(0)) keeps the counter: the next reload is attempt 2 */
    health_init(&h);
    run(&h, -1000, 1, 1, 0, 1, pos_0);
    v = run(&h, 0, 12, 1, 1, 0, pos_0);
    CHECK_EQ(count(&v, HV_RELOAD), 1);
    health_reset(&h, 0);
    run(&h, 12000, 1, 1, 0, 1, pos_0);
    v = run(&h, 13000, 12, 1, 1, 0, pos_0);
    CHECK_EQ(count(&v, HV_RELOAD), 1);
    for (int i = 0; i < v.n; i++) if (v.v[i].type == HV_RELOAD) CHECK_EQ(v.v[i].attempt, 2);

    /* a stall that changes kind keeps its start: frozen at 4 000 (since 4 000), then buffering, reload at 14 000 */
    health_init(&h);
    run(&h, 0, 5, 1, 0, 1, pos_t);
    v = run(&h, 5000, 4, 1, 0, 1, pos_4000);           /* frozen from t = 7 000 on (3 s after the last move) */
    append(&v, run(&h, 9000, 6, 1, 1, 0, pos_4000));   /* then buffering: same stall */
    CHECK_EQ(count(&v, HV_STALL_STARTED), 1);
    CHECK_EQ(count(&v, HV_RELOAD), 1);
    for (int i = 0; i < v.n; i++) if (v.v[i].type == HV_RELOAD) { CHECK_EQ(v.v[i].ms, 10000); CHECK(v.v[i].kind == HK_BUFFERING); }

    /* retry policy: 2 s, 4 s, then the error stands; a reset starts over */
    Retry r;
    retry_reset(&r);
    CHECK_EQ(retry_next(&r), 2000);
    CHECK_EQ(retry_next(&r), 4000);
    CHECK_EQ(retry_next(&r), -1);
    CHECK_EQ(retry_next(&r), -1);
    retry_reset(&r);
    CHECK_EQ(retry_next(&r), 2000);

    CHECK(!strcmp(health_kind_name(HK_FROZEN), "FROZEN"));

    /* edge keep: plays 3-5 s behind; a stall that pushes it 6 s past that goes back to the edge */
    EdgeKeep k;
    edge_keep_reset(&k);
    CHECK_EQ(edge_keep_after_stall(&k, 20000, 4000), 0);   /* nothing noted yet */
    edge_keep_note(&k, 5000);
    edge_keep_note(&k, 3000);
    edge_keep_note(&k, -1);                                 /* unknown is ignored */
    edge_keep_note(&k, 4500);
    CHECK_EQ(k.base, 3000);
    CHECK_EQ(edge_keep_after_stall(&k, 6500, 4000), 0);     /* 3.5 s past its normal place: stays */
    CHECK_EQ(edge_keep_after_stall(&k, 9000, 4000), 1);     /* 6 s past: back to the edge */
    CHECK_EQ(edge_keep_after_stall(&k, -1, 4000), 0);
    CHECK_EQ(edge_keep_after_stall(&k, 9000, 8000), 0);     /* without low latency the bar is higher */
    /* rewound or paused on purpose before the stall: it stays behind */
    edge_keep_note(&k, 40000);
    CHECK_EQ(edge_keep_after_stall(&k, 50000, 4000), 0);
    /* back at the edge (Live key): it counts again */
    edge_keep_note(&k, 3500);
    CHECK_EQ(edge_keep_after_stall(&k, 12000, 4000), 1);

    /* quality watch: the second counted stall within 60 s lowers, one step up after 10 calm min */
    QualityWatch q;
    qwatch_reset(&q);
    CHECK_EQ(qwatch_stall(&q, 1000), 0);
    CHECK_EQ(qwatch_stall(&q, 70000), 0);                   /* 69 s later: a new first */
    CHECK_EQ(qwatch_stall(&q, 100000), 1);                  /* 30 s later: lower */
    CHECK_EQ(qwatch_raise_due(&q, 100000 + QWATCH_CALM_MS, QWATCH_CALM_MS), 0);   /* nothing lowered yet */
    qwatch_stepped(&q, 101000, -1);
    CHECK_EQ(q.steps, 1);
    CHECK_EQ(qwatch_stall(&q, 120000), 0);                  /* the stall before the step does not count twice */
    CHECK_EQ(qwatch_raise_due(&q, 120000 + QWATCH_CALM_MS - 1, QWATCH_CALM_MS), 0);
    CHECK_EQ(qwatch_raise_due(&q, 120000 + QWATCH_CALM_MS, QWATCH_CALM_MS), 1);
    qwatch_stepped(&q, 720000, 1);
    CHECK_EQ(q.steps, 0);
    CHECK_EQ(qwatch_raise_due(&q, 9000000, QWATCH_CALM_MS), 0);
    qwatch_stepped(&q, 720000, 1);                          /* never below 0 */
    CHECK_EQ(q.steps, 0);

    if (failures) { printf("test_health: %d failure(s)\n", failures); return 1; }
    printf("test_health: ok\n");
    return 0;
}
