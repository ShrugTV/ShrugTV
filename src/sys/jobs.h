/* CONTRACT v1 - owner: P00b, implemented by P07. Destination: src/sys/jobs.h.
 * Background work with priorities, groups and dedupe; results come back on the main thread.
 * Lanes (stream start is priority 1):
 *   play lane  - one thread that only takes JP_PLAY and JP_PREFETCH; never runs UI work, so a start never waits
 *                behind a page parse;
 *   ui lane    - five threads for JP_VISIBLE, JP_BACKGROUND and JP_IDLE; JP_BACKGROUND and
 *                JP_IDLE together take at most three, so two stay for the page on screen; JP_IDLE runs only when no
 *                other ui job is queued or running and no prefetch is pending (notify ticker, stats). Jobs with the
 *                same dedupe tag, and jobs without group and tag that share their run(), run one at a time in
 *                submission order (jobs.c);
 *   io lane    - one thread for disk writes (prefs, stores), never network.
 * Network requests of all lanes (and of the image thread) pass the priority gate of net.c: up to 6 at once with a
 * thread-safe TLS library (the LG's OpenSSL 3.2.3), one slot always kept for visible work. */
#ifndef SHRUG_JOBS_H
#define SHRUG_JOBS_H

typedef enum {
    JP_PLAY = 0,        /* playback token, usher, bridge segment fetches of the playing slot */
    JP_PREFETCH = 1,    /* prefetch on dwell, neighbour prefetch */
    JP_VISIBLE = 2,     /* the page/row on screen */
    JP_BACKGROUND = 3,  /* follow states, clip feed pages, companion requests */
    JP_IDLE = 4         /* notify ticker, stats */
} JobPrio;

typedef void (*JobRun)(void *ud);               /* worker thread; may call net_request_ex / tapi_* */
typedef void (*JobDone)(void *ud, int dropped); /* main thread; dropped = 1 when its group closed (free ud only) */

typedef struct Job Job;

int  jobs_init(void);
/* Queue a job. Any thread (the httpd thread queues the work of deferred routes); done() always runs on the main thread.
 * group: Screen.gen (0 = none). dedupe_tag: a queued job with the same tag is replaced (search debounce, prefetch of
 * another card); the replaced job's done(ud, 1) still runs so its ud is freed. NULL = none. ud is owned by the job
 * until done() ran; done() runs exactly once per submitted job (dropped or not). The returned Job * is an opaque
 * handle valid only until done() was called; NULL on OOM (then nothing runs and ud stays the caller's). */
Job *jobs_submit(JobPrio p, unsigned group, const char *dedupe_tag, JobRun run, JobDone done, void *ud);
void jobs_drop_group(unsigned group);           /* queued: dropped; running: jobs_cancelled() turns 1 */
int  jobs_cancelled(void);                      /* inside run(): the current job's group was dropped */
/* v1 append: queued jobs of group in p's lane get p - raised when the user now waits for a
 * prefetch, lowered again when the page that waited is gone. Running jobs keep theirs. Returns how many changed. Any
 * thread. */
int  jobs_set_group_prio(unsigned group, JobPrio p);
/* v1 append: inside run(), the running job's priority as it was picked (a request can follow
 * it: a JP_BACKGROUND job asks at NETP_BACKGROUND); JP_VISIBLE outside a worker. */
JobPrio jobs_current_prio(void);
int  jobs_queued(JobPrio at_or_above);          /* "worker idle and nothing prepared" checks */
/* v1 append: queued or running jobs of group with exactly priority p (0 for group 0). app.c's
 * "page ready" counts only the JP_VISIBLE jobs of the screen on top with it. Any thread. */
int  jobs_group_pending(unsigned group, JobPrio p);
int  jobs_prefetch_pending(void);
void jobs_pump(void);                           /* app.c: runs done() callbacks */
void io_submit(void (*fn)(void *ud), void *ud); /* disk writes on the io thread, in order; fn frees ud; any thread */
void jobs_quit(void);

#endif
