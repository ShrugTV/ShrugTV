/* NEEDS-CONTRACT: app.h */
/*
 * Unit test of src/gfx/bgload.c: pictures are made one after the other on one other thread,
 * their results come back on the main thread in the same order, exactly once each, also when one failed.
 */
#define SDL_MAIN_HANDLED
#include "bgload.h"
#include "app.h"

#include <SDL2/SDL_image.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- fakes ---- */
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); exit(1); }
const char *app_asset_dir(void) { return "as/"; }
static int warnings;
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; warnings++; }

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static struct { void (*fn)(void *); void *ud; } posts[64];
static int n_posts;
void app_post(void (*fn)(void *), void *ud)
{
    pthread_mutex_lock(&mu);
    posts[n_posts].fn = fn;
    posts[n_posts++].ud = ud;
    pthread_mutex_unlock(&mu);
}

/* a file "x.png" loads and converts; anything else is missing */
static SDL_Surface loaded, converted;
static char path_seen[64];
static int freed;
SDL_Surface *SDLCALL IMG_Load(const char *file)
{
    snprintf(path_seen, sizeof path_seen, "%s", file);
    return strstr(file, "x.png") ? &loaded : NULL;
}
SDL_Surface *SDLCALL SDL_ConvertSurfaceFormat(SDL_Surface *s, Uint32 f, Uint32 flags)
{
    (void)flags;
    return s == &loaded && f == SDL_PIXELFORMAT_ARGB8888 ? &converted : NULL;
}
void SDLCALL SDL_FreeSurface(SDL_Surface *s) { freed += s == &loaded; }
const char *SDLCALL SDL_GetError(void) { return "no such file"; }

static pthread_t main_thread;
static int order[64], n_done, off_main, busy, overlap;
static SDL_Surface pics[64];

static SDL_Surface *make(void *ud)
{
    int i = (int)(intptr_t)ud;
    off_main += !pthread_equal(pthread_self(), main_thread);
    if (__atomic_add_fetch(&busy, 1, __ATOMIC_SEQ_CST) != 1) overlap = 1;
    struct timespec t = { 0, 200000 };
    nanosleep(&t, NULL);
    __atomic_sub_fetch(&busy, 1, __ATOMIC_SEQ_CST);
    return i % 5 == 4 ? NULL : &pics[i];
}

static void done(void *ud, SDL_Surface *s)
{
    int i = (int)(intptr_t)ud;
    CHECK(pthread_equal(pthread_self(), main_thread));
    CHECK(s == (i % 5 == 4 ? NULL : &pics[i]));
    order[n_done++] = i;
}

int main(void)
{
    main_thread = pthread_self();
    for (int i = 0; i < 40; i++) bgload(make, done, (void *)(intptr_t)i);
    CHECK(n_done == 0);                                 /* never inside the call */
    int ran = 0;
    for (int wait = 0; ran < 40 && wait < 5000; wait++) {
        struct timespec t = { 0, 1000000 };
        nanosleep(&t, NULL);
        for (;;) {
            pthread_mutex_lock(&mu);
            int have = ran < n_posts;
            pthread_mutex_unlock(&mu);
            if (!have) break;
            posts[ran].fn(posts[ran].ud);
            ran++;
        }
    }
    CHECK(n_done == 40 && off_main == 40 && !overlap);
    for (int i = 0; i < n_done; i++) CHECK(order[i] == i);

    CHECK(bgload_png("icons/x.png") == &converted && !strcmp(path_seen, "as/icons/x.png") && freed == 1 && !warnings);
    CHECK(bgload_png("icons/y.png") == NULL && freed == 1 && warnings == 1);
    printf("test_bgload: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
