/*
 * The io lane of jobs.h (P07): disk writes (prefs, stores) on one thread, strictly in submission order, never network.
 * io_submit() takes the write from any thread and returns at once; fn(ud) runs on the io thread and frees ud.
 * jobs_quit() calls io_quit(), which waits (at most 5 s) until every queued write is done, so a value set just
 * before the app ends still reaches the disk.
 */
#include "jobs.h"
#include "crash.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct IoItem { struct IoItem *next; void (*fn)(void *ud); void *ud; } IoItem;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;     /* the io thread waits for work */
static pthread_cond_t idle = PTHREAD_COND_INITIALIZER;     /* io_quit waits for an empty queue */
static IoItem *head, *tail;
static int busy, started, failed, stopping;

void io_quit(void);

static void *io_thread(void *unused)
{
    (void)unused;
    crash_thread_enter();   /* */
    pthread_mutex_lock(&lock);
    for (;;) {
        while (!head && !stopping) pthread_cond_wait(&wake, &lock);
        if (!head) break;
        IoItem *it = head;
        head = it->next;
        if (!head) tail = NULL;
        busy = 1;
        pthread_mutex_unlock(&lock);
        it->fn(it->ud);
        free(it);
        pthread_mutex_lock(&lock);
        busy = 0;
        if (!head) pthread_cond_broadcast(&idle);
    }
    pthread_cond_broadcast(&idle);
    pthread_mutex_unlock(&lock);
    return NULL;
}

void io_submit(void (*fn)(void *ud), void *ud)
{
    if (!fn) return;
    IoItem *it = malloc(sizeof *it);
    pthread_mutex_lock(&lock);
    if (!started && !failed) {
        pthread_t t;
        if (pthread_create(&t, NULL, io_thread, NULL) == 0) {
            pthread_detach(t);
            started = 1;
        } else {
            failed = 1;
            fprintf(stderr, "io: no thread, writing on the caller's thread\n");
        }
    }
    if (!it || failed || stopping) {
        /* no thread (or quitting): write right here; order still holds because the queue is drained first */
        pthread_mutex_unlock(&lock);
        free(it);
        fn(ud);
        return;
    }
    it->next = NULL;
    it->fn = fn;
    it->ud = ud;
    if (tail) tail->next = it;
    else head = it;
    tail = it;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}

void io_quit(void)
{
    pthread_mutex_lock(&lock);
    if (started) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 5;
        while ((head || busy) && pthread_cond_timedwait(&idle, &lock, &until) != ETIMEDOUT) { }
        if (head || busy) fprintf(stderr, "io: writes still pending after 5 s\n");
    }
    stopping = 1;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}
