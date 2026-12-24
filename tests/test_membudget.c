/* LINK: heap.c */
/* NEEDS-CONTRACT: player.h img.h text.h gfx.h */
/*
 * Unit test of src/app/membudget.c and src/sys/heap.c with fakes for the caches, timers,
 * jobs and the io thread: the table (device memory, background, memory warnings and their floor), the steps behind
 * another app (bridges after 1 s, caches after 5 s, then the heap), a short look away that costs nothing, the way
 * back, a closed player, and when the heap is trimmed (free pages, growth since the last time, a resting screen).
 */
#define SDL_MAIN_HANDLED
#include "membudget.h"

#include "app.h"
#include "events.h"
#include "heap.h"
#include "jobs.h"
#include "player.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EMOTE_ANIM_DECLS_ONLY
#include "emote_anim.c"

int membudget_init(void);
int heap__trims(void);

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MB (1u << 20)

/* ---- fakes ---- */

static MemBudget set;                 /* what the caches were told last */
static int sets;
void img_set_budget(size_t b) { set.img = b; sets++; }
void text_set_budget(size_t t, size_t g) { set.text = t; set.glyph = g; }
void gfx_set_budget(size_t s, size_t l) { set.shape = s; set.layer = l; }
void ea_set_budget(size_t b) { set.anim = b; }

static Uint32 now = 1000;
Uint32 app_now(void) { return now; }
static PerfStats perf;
const PerfStats *app_perf(void) { return &perf; }
static int front = 1;
int app_foreground(void) { return front; }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *f, int l) { printf("thread violation %s:%d\n", f, l); exit(1); }

static struct { Uint32 at; void (*fn)(void *); void *ud; } timers[16];
AppTimer app_timer(Uint32 ms, void (*fn)(void *), void *ud)
{
    for (int i = 0; i < 16; i++)
        if (!timers[i].fn) { timers[i].at = now + ms; timers[i].fn = fn; timers[i].ud = ud; return i + 1; }
    return 0;
}
void app_timer_cancel(AppTimer t) { if (t) timers[t - 1].fn = NULL; }
static void pass(Uint32 ms, int frames)       /* ms go by in steps of 100, with so many frames in each */
{
    for (Uint32 k = 0; k < ms; k += 100) {
        now += 100;
        perf.frames += (Uint64)frames;
        for (int i = 0; i < 16; i++)
            if (timers[i].fn && now >= timers[i].at) {
                void (*fn)(void *) = timers[i].fn;
                timers[i].fn = NULL;
                fn(timers[i].ud);
            }
    }
}

static AppListener on_player;
int app_listen(int ev, AppListener fn, void *ud) { (void)ud; if (ev == EV_PLAYER) on_player = fn; return 1; }

static int bridges;                   /* times the halted slots were collected */
size_t bridge_release_halted(void) { bridges++; return 1000; }
static JobPrio lane;
Job *jobs_submit(JobPrio p, unsigned g, const char *tag, JobRun run, JobDone done, void *ud)
{
    (void)g; (void)tag;
    lane = p;
    run(ud);
    done(ud, 0);
    return (Job *)&lane;
}
void io_submit(void (*fn)(void *), void *ud) { fn(ud); }
static int player_open;
int player_is_open(void) { return player_open; }
void td_metric(const char *n, double v) { (void)n; (void)v; }
int SDL_GetSystemRAM(void) { return 0; }
int SDL_PushEvent(SDL_Event *e) { (void)e; return 1; }
void *SDL_memset(void *d, int c, size_t n) { return memset(d, c, n); }

static int same(const MemBudget *b)
{
    return set.img == b->img && set.text == b->text && set.glyph == b->glyph && set.layer == b->layer &&
           set.shape == b->shape && set.anim == b->anim;
}

/* ---- tests ---- */

static void test_table(void)
{
    MemBudget n, s, b, l1, l2;
    membudget_pick(3000, 0, 0, &n);
    CHECK(n.img == 48 * MB && n.text == 16 * MB && n.layer == 8 * MB && n.anim == 16 * MB, "normal budgets changed");
    membudget_pick(0, 0, 0, &s);
    CHECK(!memcmp(&n, &s, sizeof n), "unknown memory is not normal");
    membudget_pick(1400, 0, 0, &s);
    CHECK(s.img == 24 * MB && s.text == 8 * MB && s.anim == 8 * MB && s.shape == n.shape, "small device");
    membudget_pick(3000, 1, 0, &b);
    CHECK(b.img == 12 * MB && b.text == 4 * MB && b.layer == 0, "background");
    membudget_pick(3000, 0, 1, &l1);
    membudget_pick(3000, 0, 2, &l2);
    CHECK(l1.img == 24 * MB && l2.img == 12 * MB && l1.anim == 8 * MB && l2.anim == 4 * MB, "halved");
    membudget_pick(1400, 0, 2, &l2);
    CHECK(l2.img == b.img && l2.text == b.text && l2.anim == b.anim, "below the background's budgets");
}

static void test_background(void)
{
    MemBudget n, b;
    membudget_pick(3000, 0, 0, &n);
    membudget_pick(3000, 1, 0, &b);
    CHECK(same(&n), "not the normal budgets at the start");
    int s0 = sets, t0 = heap__trims();
    /* a short look at another app: the caches stay */
    front = 0;
    membudget_foreground(0);
    pass(500, 0);
    front = 1;
    membudget_foreground(1);
    pass(10000, 0);
    CHECK(bridges == 0 && sets == s0 && heap__trims() == t0, "half a second away cost something");
    /* a long one */
    front = 0;
    membudget_foreground(0);
    membudget_foreground(0);
    pass(1000, 0);
    CHECK(bridges == 1 && lane == JP_PLAY && same(&n) && heap__trims() == t0, "after 1 s: bridges %d", bridges);
    pass(4000, 0);
    CHECK(same(&b) && heap__trims() == t0 + 1, "after 5 s: pictures %zu MB, trims %d", set.img / MB, heap__trims() - t0);
    pass(60000, 0);
    CHECK(bridges == 1 && heap__trims() == t0 + 1, "the background repeats itself");
    front = 1;
    membudget_foreground(1);
    CHECK(same(&n), "back in front without the old budgets");
}

static void test_low(void)
{
    MemBudget n, l1, l2;
    membudget_pick(3000, 0, 0, &n);
    membudget_pick(3000, 0, 1, &l1);
    membudget_pick(3000, 0, 2, &l2);
    membudget_low();
    CHECK(same(&l1), "a warning halves");
    membudget_low();
    membudget_low();
    CHECK(same(&l2), "two steps at most");
    pass(10 * 60000 + 100, 0);
    CHECK(same(&l1), "one step back after 10 min");
    pass(10 * 60000 + 100, 0);
    CHECK(same(&n), "and another");
}

static void test_player(void)
{
    int b0 = bridges, t0 = heap__trims();
    on_player(EV_PLAYER, PEV_CLOSED, NULL, NULL);
    pass(1000, 0);
    on_player(EV_PLAYER, PEV_OPENED, NULL, NULL);      /* the next stream at once */
    pass(10000, 0);
    CHECK(bridges == b0 && heap__trims() == t0, "a quick next start is held up");
    on_player(EV_PLAYER, PEV_CLOSED, NULL, NULL);
    pass(2100, 0);
    CHECK(bridges == b0 + 1, "the bridges stay after the player");
    pass(5000, 1);                                      /* somebody walks over home: no trim meanwhile */
    CHECK(heap__trims() == t0, "trimmed while the screen moves");
    pass(2000, 0);
    CHECK(heap__trims() == t0 + 1, "not trimmed once it rests");
}

static void test_heap(void)
{
    CHECK(!heap_trim_due(39 * 1024, 400000, 0, 0), "little is free");
    CHECK(heap_trim_due(41 * 1024, 400000, 0, 0), "the first one");
    CHECK(!heap_trim_due(90 * 1024, 300000, 299000, 3600000), "no growth since");
    CHECK(!heap_trim_due(90 * 1024, 340000, 300000, 60000), "too soon");
    CHECK(heap_trim_due(90 * 1024, 320000, 300000, 5 * 60000), "grown again");
    /* never waits longer than a minute for a resting screen */
    int t0 = heap__trims();
    heap_trim("test");
    pass(58000, 2);
    CHECK(heap__trims() == t0, "trimmed too early");
    pass(5000, 2);
    CHECK(heap__trims() == t0 + 1, "never trimmed while an emote moves");
}

int main(void)
{
    putenv("SHRUG_RAM_MB=3000");
    CHECK(membudget_init() == 0 && on_player, "init");
    test_table();
    test_background();
    test_low();
    test_player();
    test_heap();
    printf("test_membudget: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
