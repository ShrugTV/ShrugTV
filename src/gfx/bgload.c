/* See bgload.h. The thread starts with the first picture and stays; results come back with app_post. */
#include "bgload.h"
#include "app.h"
#include "crash.h"
#include "log.h"

#include <SDL2/SDL_image.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Item {
    struct Item *next;
    BgMake make;
    BgDone done;
    void *ud;
    SDL_Surface *s;
} Item;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static Item *head, *tail;
static int started;                       /* main thread: 1 = the thread runs, -1 = there is none */

static void deliver(void *ud)
{
    Item *it = ud;
    it->done(it->ud, it->s);
    free(it);
}

static void *loader(void *unused)
{
    (void)unused;
    crash_thread_enter();
    pthread_mutex_lock(&lock);
    for (;;) {
        while (!head) pthread_cond_wait(&wake, &lock);
        Item *it = head;
        head = it->next;
        if (!head) tail = NULL;
        pthread_mutex_unlock(&lock);
        it->s = it->make(it->ud);
        app_post(deliver, it);
        pthread_mutex_lock(&lock);
    }
    return NULL;
}

void bgload(BgMake make, BgDone done, void *ud)
{
    ASSERT_MAIN();
    Item *it = calloc(1, sizeof *it);
    if (!it) { done(ud, NULL); return; }
    it->make = make;
    it->done = done;
    it->ud = ud;
    if (!started) {
        pthread_t t;
        started = pthread_create(&t, NULL, loader, NULL) == 0 ? 1 : -1;
        if (started > 0) pthread_detach(t);
        else LOGW("bgload", "no thread, pictures are read on the main thread");
    }
    if (started < 0) {
        it->s = make(ud);
        app_post(deliver, it);
        return;
    }
    pthread_mutex_lock(&lock);
    if (tail) tail->next = it;
    else head = it;
    tail = it;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}

SDL_Surface *bgload_png(const char *rel)
{
    char path[800];
    snprintf(path, sizeof path, "%s%s", app_asset_dir(), rel);
    SDL_Surface *s = IMG_Load(path);
    SDL_Surface *c = s ? SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ARGB8888, 0) : NULL;
    if (!c) LOGW("bgload", "%s: %s", path, SDL_GetError());
    if (s) SDL_FreeSurface(s);
    return c;
}
