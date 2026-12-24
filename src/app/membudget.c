/*
 * What the caches may hold, and giving memory back when nobody sees the app (membudget.h).
 *
 * Budgets: the numbers of app.h; on a device with less than 1500 MB half of it for pictures, texts and animated
 * emotes. A memory warning of the system halves them (a second one again, never below what the background keeps); ten
 * minutes without another one take one step back.
 *
 * Behind another app (measured on the C3, 2026-12-21: 60-93 MB of textures and 36-41 MB of bridge buffers stayed for as
 * long as the app was hidden, 375 MB in all, and once webOS closed it there):
 *   after 1 s   the two bridges, whose threads were told to end when the stream stopped, are collected and their
 *               buffers freed on the play lane (bridge_release_halted); a paused recording keeps its own;
 *   after 5 s   pictures, texts, animated emotes, baked shapes and layers go down to the background's budgets, then the
 *               heap gives its free pages back (heap.c). A short look at another app costs nothing that way.
 * Android stops the main thread as soon as it saw the event, so there everything happens at once.
 * Back in front the old budgets apply again; what was dropped comes from the disk when a page asks for it.
 *
 * A player that closed leaves the same buffers behind: 2 s later they go, too, and the heap is trimmed.
 *
 * Log: "mem: <ram> MB, budgets: ...", "mem: background, textures <a> -> <b> kB (pictures <a> -> <b>, texts <a> -> <b>)",
 * "mem: bridges gave back <n> kB (<why>)", "mem: short of memory (step <n>) ...".
 */
#include "membudget.h"

#include "app.h"
#include "events.h"
#include "gfx.h"
#include "heap.h"
#include "hlsbridge.h"
#include "img.h"
#include "jobs.h"
#include "player.h"
#include "reg.h"
#include "text.h"

#define EMOTE_ANIM_DECLS_ONLY
#include "emote_anim.c"       /* ea_set_budget */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB (1u << 20)
#define SMALL_RAM_MB 1500
#define BACK_BRIDGES_MS 1000
#define BACK_RELEASE_MS 5000
#define LEFT_PLAYER_MS 2000
#define RELAX_MS (10 * 60000)

/* ---- the table ---- */

static size_t half(size_t v, int low, size_t least)
{
    v >>= low;
    return v < least ? least : v;
}

void membudget_pick(int ram_mb, int back, int low, MemBudget *b)
{
    static const MemBudget behind = { 12 * MB, 4 * MB, 1 * MB, 0, 1 * MB, 4 * MB };
    MemBudget m = { BUDGET_IMG, BUDGET_TEXT, BUDGET_GLYPH, BUDGET_LAYER, BUDGET_SHAPE, 16 * MB };
    if (back) { *b = behind; return; }
    if (ram_mb > 0 && ram_mb < SMALL_RAM_MB) {
        m.img /= 2;
        m.text /= 2;
        m.anim /= 2;
    }
    b->img = half(m.img, low, behind.img);
    b->text = half(m.text, low, behind.text);
    b->glyph = half(m.glyph, low, behind.glyph);
    b->layer = half(m.layer, low, behind.layer);
    b->shape = half(m.shape, low, behind.shape);
    b->anim = half(m.anim, low, behind.anim);
}

/* ---- who does it when ---- */

static struct {
    int ram_mb, back, released, low;
    AppTimer bridges, release, relax;
} mb;

static void apply(void)
{
    MemBudget b;
    membudget_pick(mb.ram_mb, mb.back, mb.low, &b);
    img_set_budget(b.img);
    text_set_budget(b.text, b.glyph);
    gfx_set_budget(b.shape, b.layer);
    ea_set_budget(b.anim);
}

static void cancel(AppTimer *t)
{
    if (*t) app_timer_cancel(*t);
    *t = 0;
}

/* The bridges, on the play lane as every start and stop of theirs; done on the main thread */
static void bridges_run(void *ud)
{
    size_t n = bridge_release_halted();
    if (n) fprintf(stderr, "mem: bridges gave back %zu kB (%s)\n", n >> 10, (const char *)ud);
}

static void bridges_done(void *ud, int dropped)
{
    (void)ud;
    /* behind another app the trim comes with the caches; a player open again has the heap busy */
    if (!dropped && !mb.back && !player_is_open()) heap_trim("player closed");
}

static void bridges_go(void *ud)
{
    mb.bridges = 0;
    jobs_submit(JP_PLAY, 0, "mem-bridges", bridges_run, bridges_done, ud);
}

static void release_now(void *ud)
{
    (void)ud;
    mb.release = 0;
    mb.released = 1;
    const PerfStats *p = app_perf();
    size_t tex = p->tex_bytes, img = p->img_bytes, text = p->text_bytes;
    apply();
    fprintf(stderr, "mem: background, textures %zu -> %zu kB (pictures %zu -> %zu, texts %zu -> %zu)\n", tex >> 10,
            p->tex_bytes >> 10, img >> 10, p->img_bytes >> 10, text >> 10, p->text_bytes >> 10);
    heap_trim("background");
}

void membudget_foreground(int on)
{
    if (mb.back == !on) return;
    mb.back = !on;
    cancel(&mb.bridges);
    cancel(&mb.release);
    if (on) {
        if (mb.released) apply();
        mb.released = 0;
        return;
    }
#ifdef SHRUG_ANDROID
    release_now(NULL);
#else
    mb.bridges = app_timer(BACK_BRIDGES_MS, bridges_go, "background");
    mb.release = app_timer(BACK_RELEASE_MS, release_now, NULL);
#endif
}

static void relax(void *ud)
{
    (void)ud;
    mb.relax = 0;
    if (mb.low > 0) mb.low--;
    if (mb.low) mb.relax = app_timer(RELAX_MS, relax, NULL);
    if (!mb.back) apply();
    fprintf(stderr, "mem: no warning for 10 min (step %d)\n", mb.low);
}

void membudget_low(void)
{
    if (mb.low < 2) mb.low++;
    cancel(&mb.relax);
    mb.relax = app_timer(RELAX_MS, relax, NULL);
    const PerfStats *p = app_perf();
    size_t tex = p->tex_bytes;
    apply();
    fprintf(stderr, "mem: short of memory (step %d), textures %zu -> %zu kB\n", mb.low, tex >> 10, p->tex_bytes >> 10);
    heap_trim("short of memory");
}

static void on_player(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (mb.back) return;                /* the background's own steps follow */
    if (a == PEV_OPENED) cancel(&mb.bridges);
    else if (a == PEV_CLOSED) {
        cancel(&mb.bridges);
        mb.bridges = app_timer(LEFT_PLAYER_MS, bridges_go, "player closed");
    }
}

REGISTER_INIT(membudget_init, INIT_TEXT + 2);
int membudget_init(void)
{
    mb.ram_mb = SDL_GetSystemRAM();
#ifdef SHRUG_DESKTOP
    const char *e = getenv("SHRUG_RAM_MB");
    if (e && *e) mb.ram_mb = atoi(e);
#endif
    apply();
    app_listen(EV_PLAYER, on_player, NULL);
    MemBudget b;
    membudget_pick(mb.ram_mb, 0, 0, &b);
    fprintf(stderr, "mem: %d MB, budgets: pictures %zu MB, texts %zu MB, animations %zu MB\n", mb.ram_mb, b.img >> 20,
            b.text >> 20, b.anim >> 20);
    return 0;
}

/* ---- testdrive (PC) ---- */
#ifdef SHRUG_DESKTOP
#include "testdrive.h"

int heap__trims(void);

/* membudget low      the system's memory warning, as SDL sends it (SDL_APP_LOWMEMORY)
 * membudget report   metrics mem_back (behind another app and released), mem_low (warnings that count), mem_trims (heap
 *                    trims so far), mem_layer_mb; the textures come from the word "mem" (src/sys/dev_mem.c) */
REGISTER_TD("membudget", td_membudget);
int td_membudget(const char *td_args_)
{
    if (td_args_ && !strcmp(td_args_, "low")) {
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_APP_LOWMEMORY;
        SDL_PushEvent(&e);
        return 0;
    }
    if (!td_args_ || strcmp(td_args_, "report")) return 1;
    td_metric("mem_back", mb.released);
    td_metric("mem_low", mb.low);
    td_metric("mem_trims", heap__trims());
    td_metric("mem_layer_mb", (double)app_perf()->layer_bytes / MB);
    return 0;
}
#endif
