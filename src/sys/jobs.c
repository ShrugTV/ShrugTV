/*
 * Background work in lanes (jobs.h, P07; ARCHITECTURE.md 2, home.md 8.4).
 *  - play lane: one thread for JP_PLAY and JP_PREFETCH only, so a stream start never waits behind a page parse;
 *  - ui lane: UI_WORKERS threads for JP_VISIBLE, JP_BACKGROUND and JP_IDLE (with one thread the
 *    profile and a dozen home rows ran one after another, and a page opened meanwhile queued behind them). Five since
 *: the workers wait on the network almost all the time, and net.c runs six requests at once, so
 *    three workers loaded home's nine row jobs in three waves and a page opened meanwhile waited for a free worker.
 *    Five = NET_SLOTS - 1: the ui lane alone never fills the last net slot, so a stream start (its own play lane,
 *    NETP_PLAY first in the gate) finds a free slot unless images take it, as before;
 *  - io lane: io.c (disk writes in order).
 * Within a lane the queued job with the best priority goes first, FIFO within a priority. Rules of the ui lane:
 *  - workers stay for JP_VISIBLE: JP_BACKGROUND and JP_IDLE jobs together run on at most UI_LOW_MAX workers (like
 *    net.c keeps one slot for visible work), so a page always finds UI_WORKERS - UI_LOW_MAX = 2 free workers;
 *  - JP_IDLE runs only when no other ui job is queued or running and no prefetch is queued or running (notify
 *    ticker, stats stay out of the way of a page and of a start);
 * Serialisation within a lane, so callers written for the single worker keep their order:
 *  - jobs with the same dedupe tag never run at the same time: a queued one waits for the running one (search,
 *    clip pages, notify poll: their done() calls keep the submission order);
 *  - jobs without group and tag (fire and forget: chat messages, account flow steps, companion routes) wait for a
 *    running job with the same run() function, so they run and finish in submission order like before.
 * Every submitted job gets exactly one done() call on the main thread (jobs_pump), with dropped = 1 when its group
 * closed or a newer job with the same dedupe tag replaced it.
 */
#include "jobs.h"
#include "app.h"
#include "crash.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LANE_PLAY, LANE_UI, LANES };
enum { PLAY_WORKERS = 1, UI_WORKERS = 5, UI_LOW_MAX = 3, WORKERS = PLAY_WORKERS + UI_WORKERS };

struct Job {
    struct Job *next;
    JobPrio prio;
    unsigned group;
    char tag[64];
    JobRun run;
    JobDone done;
    void *ud;
    int dropped;
};

typedef struct {
    pthread_cond_t cond;
    struct Job *queue;               /* FIFO in submission order; the pick looks for the best runnable priority */
} Lane;

typedef struct {
    pthread_t thread;
    int started;
    int lane;
    struct Job *running;
    int cancelled;                   /* the running job's group was dropped */
} Worker;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Lane lanes[LANES];
static Worker workers[WORKERS];
static struct Job *done_head, *done_tail;
static int inited, quitting;
static __thread Worker *me;          /* the worker of the calling thread, NULL elsewhere */

void io_quit(void);                  /* io.c: drains the queued writes */

static int lane_of(JobPrio p) { return p <= JP_PREFETCH ? LANE_PLAY : LANE_UI; }

static void noop(void *ud) { (void)ud; }

static void to_done(struct Job *j)   /* lock held */
{
    j->next = NULL;
    if (done_tail) done_tail->next = j;
    else done_head = j;
    done_tail = j;
}

static int prefetch_pending_locked(void)
{
    for (struct Job *j = lanes[LANE_PLAY].queue; j; j = j->next)
        if (j->prio == JP_PREFETCH) return 1;
    for (int w = 0; w < WORKERS; w++)
        if (workers[w].running && workers[w].running->prio == JP_PREFETCH) return 1;
    return 0;
}

/* May j start now? (lock held) */
static int runnable(int lane, const struct Job *j)
{
    int low = 0, busy = 0, idle = 0;
    for (int w = 0; w < WORKERS; w++) {
        const struct Job *r = workers[w].running;
        if (!r || workers[w].lane != lane) continue;
        if (j->tag[0] && !strcmp(r->tag, j->tag)) return 0;                 /* same tag: one at a time */
        if (!j->group && !j->tag[0] && !r->group && !r->tag[0] && r->run == j->run) return 0;
        busy++;
        low += r->prio >= JP_BACKGROUND;
        idle += r->prio == JP_IDLE;
    }
    if (lane != LANE_UI) return 1;
    if (j->prio >= JP_BACKGROUND && low >= UI_LOW_MAX) return 0;         /* workers stay for JP_VISIBLE */
    if (j->prio == JP_IDLE) {
        if (busy > 0 || idle > 0 || prefetch_pending_locked()) return 0;
        for (const struct Job *q = lanes[LANE_UI].queue; q; q = q->next)
            if (q->prio != JP_IDLE) return 0;
    }
    return 1;
}

/* The job this lane runs next, unlinked from its queue; NULL = nothing may run now. */
static struct Job *pick(int lane)    /* lock held */
{
    Lane *l = &lanes[lane];
    struct Job **best = NULL;
    for (struct Job **pp = &l->queue; *pp; pp = &(*pp)->next)
        if ((!best || (*pp)->prio < (*best)->prio) && runnable(lane, *pp)) best = pp;
    if (!best) return NULL;
    struct Job *j = *best;
    *best = j->next;
    j->next = NULL;
    return j;
}

static void *worker(void *arg)
{
    Worker *w = arg;
    Lane *l = &lanes[w->lane];
    me = w;
    crash_thread_enter();   /* a stack overflow in a job still writes last_crash.txt */
    pthread_mutex_lock(&lock);
    while (!quitting) {
        struct Job *j = pick(w->lane);
        if (!j) {
            pthread_cond_wait(&l->cond, &lock);
            continue;
        }
        w->running = j;
        w->cancelled = 0;
        pthread_mutex_unlock(&lock);
        if (j->run) j->run(j->ud);
        pthread_mutex_lock(&lock);
        w->running = NULL;
        j->dropped = j->dropped || w->cancelled;
        w->cancelled = 0;
        to_done(j);
        /* held jobs (tag, same run, reserved worker, JP_IDLE) may run now; a finished prefetch may free a JP_IDLE */
        pthread_cond_broadcast(&l->cond);
        if (w->lane == LANE_PLAY) pthread_cond_broadcast(&lanes[LANE_UI].cond);
        pthread_mutex_unlock(&lock);
        app_post(noop, NULL);        /* wake the loop for jobs_pump */
        pthread_mutex_lock(&lock);
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}

int jobs_init(void)
{
    pthread_mutex_lock(&lock);
    if (inited) {
        pthread_mutex_unlock(&lock);
        return 0;
    }
    inited = 1;
    quitting = 0;
    int rc = 0;
    for (int i = 0; i < LANES; i++) pthread_cond_init(&lanes[i].cond, NULL);
    for (int i = 0; i < WORKERS; i++) {
        Worker *w = &workers[i];
        w->lane = i < PLAY_WORKERS ? LANE_PLAY : LANE_UI;
        if (pthread_create(&w->thread, NULL, worker, w) == 0) {
            w->started = 1;
        } else {
            fprintf(stderr, "jobs: worker %d (lane %d) did not start\n", i, w->lane);
            rc = -1;
        }
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

Job *jobs_submit(JobPrio p, unsigned group, const char *dedupe_tag, JobRun run, JobDone done, void *ud)
{
    if (!inited) jobs_init();
    if ((int)p < JP_PLAY || p > JP_IDLE) p = JP_BACKGROUND;
    struct Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->prio = p;
    j->group = group;
    if (dedupe_tag) snprintf(j->tag, sizeof j->tag, "%s", dedupe_tag);
    j->run = run;
    j->done = done;
    j->ud = ud;
    pthread_mutex_lock(&lock);
    if (dedupe_tag && *dedupe_tag) {
        for (int i = 0; i < LANES; i++) {
            for (struct Job **pp = &lanes[i].queue; *pp;) {
                if (!strcmp((*pp)->tag, j->tag)) {
                    struct Job *old = *pp;
                    *pp = old->next;
                    old->dropped = 1;
                    to_done(old);
                } else {
                    pp = &(*pp)->next;
                }
            }
        }
    }
    Lane *l = &lanes[lane_of(p)];
    struct Job **tail = &l->queue;
    while (*tail) tail = &(*tail)->next;
    *tail = j;
    pthread_cond_broadcast(&l->cond);
    int had_done = done_head != NULL;
    pthread_mutex_unlock(&lock);
    if (had_done && !app_is_main_thread()) app_post(noop, NULL);   /* a replaced job's done() must still run */
    return j;
}

void jobs_drop_group(unsigned group)
{
    if (!inited || !group) return;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < LANES; i++) {
        for (struct Job **pp = &lanes[i].queue; *pp;) {
            if ((*pp)->group == group) {
                struct Job *old = *pp;
                *pp = old->next;
                old->dropped = 1;
                to_done(old);
            } else {
                pp = &(*pp)->next;
            }
        }
    }
    for (int w = 0; w < WORKERS; w++)
        if (workers[w].running && workers[w].running->group == group) workers[w].cancelled = 1;
    pthread_mutex_unlock(&lock);
}

int jobs_set_group_prio(unsigned group, JobPrio p)
{
    if (!inited || !group) return 0;
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < LANES; i++)
        for (struct Job *j = lanes[i].queue; j; j = j->next)
            if (j->group == group && j->prio != p && lane_of(p) == i && lane_of(j->prio) == i) { j->prio = p; n++; }
    if (n) for (int i = 0; i < LANES; i++) pthread_cond_broadcast(&lanes[i].cond);
    pthread_mutex_unlock(&lock);
    return n;
}

JobPrio jobs_current_prio(void)
{
    if (!inited || !me) return JP_VISIBLE;
    pthread_mutex_lock(&lock);
    JobPrio p = me->running ? me->running->prio : JP_VISIBLE;
    pthread_mutex_unlock(&lock);
    return p;
}

int jobs_cancelled(void)
{
    if (!inited || !me) return 0;
    pthread_mutex_lock(&lock);
    int c = me->cancelled;
    pthread_mutex_unlock(&lock);
    return c;
}

int jobs_queued(JobPrio at_or_above)
{
    if (!inited) return 0;
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < LANES; i++)
        for (struct Job *j = lanes[i].queue; j; j = j->next) n += j->prio <= at_or_above;
    for (int w = 0; w < WORKERS; w++)
        if (workers[w].running && workers[w].running->prio <= at_or_above) n++;
    pthread_mutex_unlock(&lock);
    return n;
}

int jobs_group_pending(unsigned group, JobPrio p)
{
    if (!inited || !group) return 0;
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < LANES; i++)
        for (struct Job *j = lanes[i].queue; j; j = j->next) n += j->group == group && j->prio == p;
    for (int w = 0; w < WORKERS; w++)
        if (workers[w].running && workers[w].running->group == group && workers[w].running->prio == p) n++;
    pthread_mutex_unlock(&lock);
    return n;
}

int jobs_prefetch_pending(void)
{
    if (!inited) return 0;
    pthread_mutex_lock(&lock);
    int p = prefetch_pending_locked();
    pthread_mutex_unlock(&lock);
    return p;
}

void jobs_pump(void)
{
    if (!inited) return;
    pthread_mutex_lock(&lock);
    struct Job *j = done_head;
    done_head = done_tail = NULL;
    pthread_mutex_unlock(&lock);
    while (j) {
        struct Job *next = j->next;
        if (j->done) j->done(j->ud, j->dropped);
        free(j);
        j = next;
    }
}

void jobs_quit(void)
{
    if (inited) {
        pthread_mutex_lock(&lock);
        quitting = 1;
        for (int i = 0; i < LANES; i++) pthread_cond_broadcast(&lanes[i].cond);
        pthread_mutex_unlock(&lock);
        /* a job may hang in the network; the process ends anyway */
        for (int i = 0; i < WORKERS; i++)
            if (workers[i].started) pthread_detach(workers[i].thread);
    }
    io_quit();                       /* queued disk writes are finished before the process ends */
}
