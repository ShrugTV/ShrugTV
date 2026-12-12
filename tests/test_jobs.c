/* NEEDS-CONTRACT: jobs.h app.h */
/* LINK: io.c */
/*
 * Unit test of src/sys/jobs.c and io.c (P07): the ui lane runs five jobs at once and keeps
 * two workers for JP_VISIBLE, jobs_set_group_prio and jobs_current_prio, priority order within the ui lane (FIFO within a priority), JP_IDLE held while a prefetch is
 * pending or other ui work runs, the play lane runs only JP_PLAY/JP_PREFETCH and never waits behind ui work, dedupe
 * tags (also one at a time per tag), fire-and-forget jobs with the same run() in submission order, group drop (queued
 * and running, per worker), done() exactly once on the main thread, jobs_queued, and io writes in order with io_quit
 * draining them.
 */
#define SDL_MAIN_HANDLED
#include "jobs.h"
#include "app.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static void sleep_ms(int ms) { Sleep(ms); }
#else
#include <unistd.h>
static void sleep_ms(int ms) { usleep(ms * 1000); }
#endif

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

enum { UI_WORKERS = 5, UI_LOW_MAX = 3 };   /* jobs.c */

/* ---- fakes of the kernel ---- */
static pthread_t main_thread;
static volatile int posts;
void app_post(void (*fn)(void *ud), void *ud) { (void)fn; (void)ud; posts++; }
int app_is_main_thread(void) { return pthread_equal(pthread_self(), main_thread); }
void io_quit(void);

/* ---- a recorder ---- */
static pthread_mutex_t rec_lock = PTHREAD_MUTEX_INITIALIZER;
static char ran[128];
static char done_order[128];
static int done_calls, dropped_calls, done_off_main;
static volatile int running_now, running_max;

typedef struct {
    char tag;
    volatile int *hold;              /* run() waits while *hold != 0 */
    volatile pthread_t who;
    volatile int started;
    int saw_cancel;
    int prio_seen;                   /* jobs_current_prio() inside run() */
} T;

static void run_rec(void *ud)
{
    T *t = ud;
    pthread_mutex_lock(&rec_lock);
    t->who = pthread_self();
    t->started = 1;
    t->prio_seen = (int)jobs_current_prio();
    if (++running_now > running_max) running_max = running_now;
    pthread_mutex_unlock(&rec_lock);
    while (t->hold && *t->hold) {
        if (jobs_cancelled()) t->saw_cancel = 1;
        sleep_ms(1);
    }
    if (jobs_cancelled()) t->saw_cancel = 1;
    pthread_mutex_lock(&rec_lock);
    running_now--;
    size_t n = strlen(ran);
    ran[n] = t->tag;
    ran[n + 1] = 0;
    pthread_mutex_unlock(&rec_lock);
}

/* the same as run_rec, as another run() function (the same-run serialisation looks at the pointer) */
static void run_other(void *ud) { run_rec(ud); }

static void done_rec(void *ud, int dropped)
{
    T *t = ud;
    size_t n = strlen(done_order);
    if (n + 1 < sizeof done_order) { done_order[n] = t->tag; done_order[n + 1] = 0; }
    done_calls++;
    dropped_calls += dropped;
    if (!app_is_main_thread()) done_off_main++;
}

static T *mk(char tag, volatile int *hold)
{
    T *t = calloc(1, sizeof *t);
    t->tag = tag;
    t->hold = hold;
    return t;
}

/* pumps until n done() calls happened (or 3 s) */
static void pump_until(int n)
{
    for (int i = 0; i < 3000 && done_calls < n; i++) {
        jobs_pump();
        if (done_calls < n) sleep_ms(1);
    }
}

static void wait_running(T *t)
{
    for (int i = 0; i < 3000 && !t->started; i++) sleep_ms(1);
}

static void reset(void)
{
    jobs_pump();
    ran[0] = 0;
    done_order[0] = 0;
    done_calls = dropped_calls = 0;
    running_now = running_max = 0;
}

/* occupies every ui worker with a JP_VISIBLE job of its own group (groups keep them apart from the same-run rule) */
static void block_ui(T *gates[UI_WORKERS], const char *tags, volatile int *holds)
{
    for (int i = 0; i < UI_WORKERS; i++) {
        gates[i] = mk(tags[i], &holds[i]);
        jobs_submit(JP_VISIBLE, 900 + (unsigned)i, NULL, run_rec, done_rec, gates[i]);
    }
    for (int i = 0; i < UI_WORKERS; i++) wait_running(gates[i]);
}

static void test_parallel(void)
{
    reset();
    volatile int hold = 1;
    T *t[UI_WORKERS], *d = mk('d', NULL);
    for (int i = 0; i < UI_WORKERS; i++) {
        t[i] = mk((char)('a' + i), &hold);
        jobs_submit(JP_VISIBLE, 1, NULL, run_rec, done_rec, t[i]);
    }
    for (int i = 0; i < UI_WORKERS; i++) wait_running(t[i]);
    for (int i = 0; i < UI_WORKERS; i++) CHECK(t[i]->started);  /* all at once */
    CHECK(running_max == UI_WORKERS);
    for (int i = 0; i < UI_WORKERS; i++)
        for (int k = i + 1; k < UI_WORKERS; k++) CHECK(!pthread_equal(t[i]->who, t[k]->who));
    jobs_submit(JP_VISIBLE, 1, NULL, run_rec, done_rec, d);
    sleep_ms(30);
    CHECK(!d->started);                                       /* one more waits for a free worker */
    CHECK(jobs_queued(JP_VISIBLE) == UI_WORKERS + 1);
    hold = 0;
    pump_until(UI_WORKERS + 1);
    CHECK(done_calls == UI_WORKERS + 1 && dropped_calls == 0 && done_off_main == 0);
    CHECK(d->started && running_max == UI_WORKERS);
    for (int i = 0; i < UI_WORKERS; i++) free(t[i]);
    free(d);
}

static void test_priority_order(void)
{
    reset();
    volatile int holds[UI_WORKERS] = { 1, 1, 1, 1, 1 };
    T *g[UI_WORKERS];
    block_ui(g, "ghkmn", holds);
    T *b1 = mk('b', NULL), *i1 = mk('i', NULL), *v1 = mk('v', NULL), *v2 = mk('w', NULL), *b2 = mk('c', NULL);
    jobs_submit(JP_BACKGROUND, 1, NULL, run_rec, done_rec, b1);
    jobs_submit(JP_IDLE, 1, NULL, run_rec, done_rec, i1);
    jobs_submit(JP_VISIBLE, 1, NULL, run_rec, done_rec, v1);
    jobs_submit(JP_VISIBLE, 1, NULL, run_rec, done_rec, v2);
    jobs_submit(JP_BACKGROUND, 1, NULL, run_rec, done_rec, b2);
    CHECK(jobs_queued(JP_VISIBLE) == UI_WORKERS + 2);   /* the gates running + v1 + v2 */
    CHECK(jobs_queued(JP_IDLE) == UI_WORKERS + 5);
    /* jobs_group_pending: only that group and exactly that priority, queued or running */
    CHECK(jobs_group_pending(1, JP_VISIBLE) == 2);
    CHECK(jobs_group_pending(1, JP_BACKGROUND) == 2);
    CHECK(jobs_group_pending(900, JP_VISIBLE) == 1);              /* a running gate */
    CHECK(jobs_group_pending(2, JP_VISIBLE) == 0 && jobs_group_pending(0, JP_VISIBLE) == 0);
    holds[0] = 0;                                /* one worker frees: best priority first, FIFO within one */
    pump_until(5);
    CHECK(!strcmp(ran, "gvwbc"));
    if (strcmp(ran, "gvwbc")) printf("  ui order %s, expected gvwbc\n", ran);
    CHECK(!i1->started);                         /* JP_IDLE waits while other ui jobs run */
    for (int i = 1; i < UI_WORKERS; i++) holds[i] = 0;
    pump_until(UI_WORKERS + 5);
    CHECK(strlen(ran) == UI_WORKERS + 5 && ran[UI_WORKERS + 4] == 'i');
    CHECK(done_calls == UI_WORKERS + 5 && dropped_calls == 0 && done_off_main == 0);
    CHECK(jobs_queued(JP_IDLE) == 0);
    CHECK(jobs_group_pending(1, JP_VISIBLE) == 0 && jobs_group_pending(900, JP_VISIBLE) == 0);
    for (int i = 0; i < UI_WORKERS; i++) free(g[i]);
    free(b1); free(i1); free(v1); free(v2); free(b2);
}

/* JP_BACKGROUND takes at most UI_LOW_MAX ui workers: two JP_VISIBLE jobs of a page start at once */
static void test_visible_reserve(void)
{
    reset();
    volatile int hold = 1, vhold = 1;
    T *b[UI_LOW_MAX + 1];
    for (int i = 0; i <= UI_LOW_MAX; i++) {
        b[i] = mk((char)('1' + i), i < UI_LOW_MAX ? &hold : NULL);
        jobs_submit(JP_BACKGROUND, 2, NULL, run_rec, done_rec, b[i]);
    }
    T *idl = mk('i', NULL), *v = mk('V', &vhold), *w = mk('W', NULL);
    jobs_submit(JP_IDLE, 2, NULL, run_rec, done_rec, idl);
    for (int i = 0; i < UI_LOW_MAX; i++) wait_running(b[i]);
    sleep_ms(30);
    CHECK(!b[UI_LOW_MAX]->started && !idl->started);
    jobs_submit(JP_VISIBLE, 2, NULL, run_rec, done_rec, v);
    jobs_submit(JP_VISIBLE, 2, NULL, run_rec, done_rec, w);
    wait_running(v);
    for (int i = 0; i < 1000 && done_calls < 1; i++) { jobs_pump(); sleep_ms(1); }
    CHECK(v->started && w->started && done_calls == 1 && !strcmp(ran, "W"));   /* both beside the held ones */
    CHECK(!b[UI_LOW_MAX]->started);
    hold = vhold = 0;
    pump_until(UI_LOW_MAX + 4);
    CHECK(done_calls == UI_LOW_MAX + 4 && ran[UI_LOW_MAX + 3] == 'i');
    for (int i = 0; i <= UI_LOW_MAX; i++) free(b[i]);
    free(idl); free(v); free(w);
}

/* jobs_set_group_prio: a queued prefetch of a group becomes JP_VISIBLE and passes the background cap, and back to
 * JP_BACKGROUND it waits for the cap again; jobs_current_prio tells run() the priority it was picked with */
static void test_raise(void)
{
    reset();
    volatile int hold = 1;
    T *b[UI_LOW_MAX];
    for (int i = 0; i < UI_LOW_MAX; i++) {
        b[i] = mk((char)('1' + i), &hold);
        jobs_submit(JP_BACKGROUND, 2, NULL, run_rec, done_rec, b[i]);
    }
    for (int i = 0; i < UI_LOW_MAX; i++) wait_running(b[i]);
    T *p = mk('p', NULL), *o = mk('o', NULL);
    jobs_submit(JP_BACKGROUND, 77, NULL, run_rec, done_rec, p);
    jobs_submit(JP_BACKGROUND, 78, NULL, run_rec, done_rec, o);
    sleep_ms(30);
    CHECK(!p->started && !o->started);                       /* the background cap holds them */
    CHECK(jobs_set_group_prio(77, JP_PLAY) == 0);            /* another lane: not moved */
    CHECK(jobs_set_group_prio(0, JP_VISIBLE) == 0);
    CHECK(jobs_set_group_prio(77, JP_VISIBLE) == 1);
    for (int i = 0; i < 1000 && done_calls < 1; i++) { jobs_pump(); sleep_ms(1); }
    CHECK(p->started && done_calls == 1 && !strcmp(ran, "p"));
    CHECK(p->prio_seen == JP_VISIBLE && b[0]->prio_seen == JP_BACKGROUND);
    CHECK(!o->started);
    CHECK(jobs_set_group_prio(77, JP_VISIBLE) == 0);         /* nothing queued in it any more */
    /* lowered: the page that raised it is gone */
    volatile int vhold = 1;
    T *v1 = mk('v', &vhold), *v2 = mk('w', &vhold), *q = mk('q', NULL);
    jobs_submit(JP_VISIBLE, 2, NULL, run_rec, done_rec, v1);
    jobs_submit(JP_VISIBLE, 2, NULL, run_rec, done_rec, v2);
    wait_running(v1);
    wait_running(v2);
    jobs_submit(JP_VISIBLE, 80, NULL, run_rec, done_rec, q);  /* all five workers busy: queued */
    sleep_ms(20);
    CHECK(!q->started);
    CHECK(jobs_set_group_prio(80, JP_BACKGROUND) == 1);
    CHECK(jobs_set_group_prio(80, JP_BACKGROUND) == 0);      /* already there */
    vhold = 0;
    pump_until(3);
    sleep_ms(30);
    CHECK(done_calls == 3 && !q->started);                   /* two workers free, but the background cap holds it */
    hold = 0;
    pump_until(UI_LOW_MAX + 5);
    CHECK(done_calls == UI_LOW_MAX + 5 && o->started && q->started && q->prio_seen == JP_BACKGROUND);
    for (int i = 0; i < UI_LOW_MAX; i++) free(b[i]);
    free(p); free(o); free(v1); free(v2); free(q);
}

static void test_play_lane(void)
{
    reset();
    volatile int holds[UI_WORKERS] = { 1, 1, 1, 1, 1 };
    T *g[UI_WORKERS];                            /* long page parses on every ui worker */
    block_ui(g, "uxyst", holds);
    T *start = mk('P', NULL), *pre = mk('F', NULL);
    jobs_submit(JP_PREFETCH, 0, NULL, run_rec, done_rec, pre);
    jobs_submit(JP_PLAY, 0, NULL, run_rec, done_rec, start);
    pump_until(2);                               /* both finish while the ui lane is still busy */
    CHECK(done_calls == 2);
    CHECK(start->who && pre->who && pthread_equal(start->who, pre->who));
    for (int i = 0; i < UI_WORKERS; i++) CHECK(!pthread_equal(start->who, g[i]->who));
    /* JP_VISIBLE never runs on the play lane, even while the play lane is idle and the ui lane busy */
    T *vis = mk('V', NULL);
    jobs_submit(JP_VISIBLE, 5, NULL, run_rec, done_rec, vis);
    sleep_ms(30);
    CHECK(!vis->started);
    for (int i = 0; i < UI_WORKERS; i++) holds[i] = 0;
    pump_until(UI_WORKERS + 3);
    CHECK(vis->started && !pthread_equal(vis->who, start->who));
    CHECK(!strncmp(ran, "FP", 2) || !strncmp(ran, "PF", 2));
    CHECK(strlen(ran) == UI_WORKERS + 3 && strchr(ran + 3, 'V'));     /* after a page parse freed its worker */
    /* play before prefetch when both wait */
    reset();
    volatile int hold2 = 1;
    T *blk = mk('x', &hold2);
    jobs_submit(JP_PREFETCH, 0, NULL, run_rec, done_rec, blk);
    wait_running(blk);
    T *f2 = mk('f', NULL), *p2 = mk('p', NULL);
    jobs_submit(JP_PREFETCH, 0, NULL, run_rec, done_rec, f2);
    jobs_submit(JP_PLAY, 0, NULL, run_rec, done_rec, p2);
    hold2 = 0;
    pump_until(3);
    CHECK(!strcmp(ran, "xpf"));
    for (int i = 0; i < UI_WORKERS; i++) free(g[i]);
    free(start); free(pre); free(vis); free(blk); free(f2); free(p2);
}

static void test_idle_waits_for_prefetch(void)
{
    reset();
    volatile int hold = 1;
    T *pre = mk('F', &hold);
    jobs_submit(JP_PREFETCH, 0, NULL, run_rec, done_rec, pre);
    wait_running(pre);
    CHECK(jobs_prefetch_pending());
    T *idle = mk('I', NULL);
    jobs_submit(JP_IDLE, 0, NULL, run_rec, done_rec, idle);
    sleep_ms(40);
    CHECK(!idle->started);                       /* held: a prefetch is running */
    hold = 0;
    pump_until(2);
    CHECK(!strcmp(ran, "FI"));
    CHECK(!jobs_prefetch_pending());
    free(pre); free(idle);
}

static void test_dedupe(void)
{
    reset();
    volatile int holds[UI_WORKERS] = { 1, 1, 1, 1, 1 };
    T *g[UI_WORKERS];
    block_ui(g, "ghkmn", holds);
    T *a = mk('a', NULL), *b = mk('b', NULL), *c = mk('c', NULL);
    CHECK(jobs_submit(JP_VISIBLE, 0, "search", run_rec, done_rec, a) != NULL);
    CHECK(jobs_submit(JP_VISIBLE, 0, "search", run_rec, done_rec, b) != NULL);
    CHECK(jobs_submit(JP_VISIBLE, 0, "other", run_rec, done_rec, c) != NULL);
    for (int i = 0; i < UI_WORKERS; i++) holds[i] = 0;
    pump_until(UI_WORKERS + 3);
    CHECK(done_calls == UI_WORKERS + 3 && dropped_calls == 1);
    CHECK(strchr(ran, 'b') && strchr(ran, 'c') && !strchr(ran, 'a'));
    CHECK(!a->started);
    for (int i = 0; i < UI_WORKERS; i++) free(g[i]);
    free(a); free(b); free(c);
}

/* a queued job waits while one with its tag runs, so the done() calls keep the submission order */
static void test_tag_one_at_a_time(void)
{
    reset();
    volatile int hold = 1;
    T *a = mk('a', &hold), *b = mk('b', NULL), *o = mk('o', NULL);
    jobs_submit(JP_VISIBLE, 3, "search", run_rec, done_rec, a);
    wait_running(a);
    jobs_submit(JP_VISIBLE, 3, "search", run_rec, done_rec, b);
    jobs_submit(JP_VISIBLE, 3, "other", run_rec, done_rec, o);
    pump_until(1);
    CHECK(done_calls == 1 && !strcmp(ran, "o"));  /* another tag runs beside it */
    sleep_ms(30);
    CHECK(!b->started);
    hold = 0;
    pump_until(3);
    CHECK(done_calls == 3 && dropped_calls == 0);
    CHECK(!strcmp(done_order, "oab"));
    free(a); free(b); free(o);
}

/* fire-and-forget jobs (no group, no tag) with the same run(): in submission order, one at a time; others beside */
static void test_same_run_in_order(void)
{
    reset();
    volatile int hold = 1;
    T *m1 = mk('1', &hold), *m2 = mk('2', NULL), *m3 = mk('3', NULL), *x = mk('x', NULL), *y = mk('y', NULL);
    jobs_submit(JP_VISIBLE, 0, NULL, run_rec, done_rec, m1);
    wait_running(m1);
    jobs_submit(JP_VISIBLE, 0, NULL, run_rec, done_rec, m2);
    jobs_submit(JP_VISIBLE, 0, NULL, run_rec, done_rec, m3);
    jobs_submit(JP_VISIBLE, 0, NULL, run_other, done_rec, x);   /* another run(): beside it */
    jobs_submit(JP_VISIBLE, 4, NULL, run_rec, done_rec, y);     /* with a group: beside it */
    pump_until(2);
    CHECK(done_calls == 2 && x->started && y->started);
    CHECK(!m2->started && !m3->started);
    hold = 0;
    pump_until(5);
    CHECK(done_calls == 5);
    CHECK(strstr(done_order, "123") != NULL);
    free(m1); free(m2); free(m3); free(x); free(y);
}

static void test_group_drop(void)
{
    reset();
    volatile int hold = 1, hold_other = 1;
    T *run7 = mk('r', &hold);                    /* running job of group 7 */
    T *other = mk('o', &hold_other);             /* running beside it, group 8 */
    jobs_submit(JP_VISIBLE, 7, NULL, run_rec, done_rec, run7);
    jobs_submit(JP_VISIBLE, 8, NULL, run_rec, done_rec, other);
    wait_running(run7);
    wait_running(other);
    T *fill = mk('f', &hold);                    /* the other ui workers, groups 9 to 11 */
    jobs_submit(JP_VISIBLE, 9, NULL, run_rec, done_rec, fill);
    wait_running(fill);
    T *fills[UI_WORKERS - 3];
    for (int i = 0; i < UI_WORKERS - 3; i++) {
        fills[i] = mk('F', &hold);
        jobs_submit(JP_VISIBLE, 10 + (unsigned)i, NULL, run_rec, done_rec, fills[i]);
        wait_running(fills[i]);
    }
    T *q7 = mk('q', NULL), *q8 = mk('k', NULL), *p7 = mk('p', NULL);
    jobs_submit(JP_BACKGROUND, 7, NULL, run_rec, done_rec, q7);
    jobs_submit(JP_BACKGROUND, 8, NULL, run_rec, done_rec, q8);
    volatile int hold_play = 1;
    T *pblk = mk('z', &hold_play);
    jobs_submit(JP_PLAY, 9, NULL, run_rec, done_rec, pblk);
    wait_running(pblk);
    jobs_submit(JP_PREFETCH, 7, NULL, run_rec, done_rec, p7);
    jobs_drop_group(7);
    for (int i = 0; i < 200 && !run7->saw_cancel; i++) sleep_ms(1);
    CHECK(run7->saw_cancel);                     /* jobs_cancelled() turned 1 inside run() */
    hold = 0;
    hold_play = 0;
    pump_until(UI_WORKERS + 3);
    hold_other = 0;
    pump_until(UI_WORKERS + 4);
    CHECK(done_calls == UI_WORKERS + 4);
    CHECK(dropped_calls == 3);                   /* q7, p7 (queued) and run7 (running when dropped) */
    CHECK(!q7->started && !p7->started && q8->started);
    CHECK(pblk->saw_cancel == 0 && other->saw_cancel == 0 && fill->saw_cancel == 0);   /* per worker */
    free(run7); free(other); free(fill); free(q7); free(q8); free(p7); free(pblk);
    for (int i = 0; i < UI_WORKERS - 3; i++) free(fills[i]);
}

/* ---- io ---- */
static char io_seq[256];
static int io_n;
static pthread_t io_who;
static void io_write(void *ud)
{
    io_who = pthread_self();
    sleep_ms(io_n % 7 == 0 ? 2 : 0);
    io_seq[io_n++] = (char)(intptr_t)ud;
    io_seq[io_n] = 0;
}

static void test_io(void)
{
    char expect[201];
    for (int i = 0; i < 200; i++) {
        expect[i] = (char)('A' + i % 26);
        io_submit(io_write, (void *)(intptr_t)expect[i]);
    }
    expect[200] = 0;
    io_quit();                                   /* waits until every queued write ran */
    CHECK(io_n == 200);
    CHECK(!strcmp(io_seq, expect));
    CHECK(io_who && !pthread_equal(io_who, main_thread));
    io_submit(io_write, (void *)(intptr_t)'z');  /* after quit: written at once, still in order */
    CHECK(io_n == 201 && io_seq[200] == 'z');
}

int main(void)
{
    main_thread = pthread_self();
    CHECK(jobs_init() == 0);
    CHECK(jobs_init() == 0);                     /* twice is harmless */
    test_parallel();
    test_priority_order();
    test_visible_reserve();
    test_raise();
    test_play_lane();
    test_idle_waits_for_prefetch();
    test_dedupe();
    test_tag_one_at_a_time();
    test_same_run_in_order();
    test_group_drop();
    CHECK(posts > 0);
    test_io();
    jobs_quit();
    printf("test_jobs: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
