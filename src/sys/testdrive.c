/*
 * Test driver of the PC build (testdrive v2, P00a): runs a script of keys, waits, shots and asserts, so screens can be
 * checked without a TV and without anyone at the keyboard. SHRUG_SCRIPT holds the script (or SHRUG_SCRIPT_FILE a file
 * with it), one command per line or separated by ';', '#' starts a comment line. The words are listed in testdrive.h;
 * tests/drive/README.md explains them with examples. A failed assert or an unknown word marks the run failed: the
 * script goes on, and at its end the program exits with code 1 (0 when everything held).
 *
 * Keys go through keys_inject(KS_SCRIPT), asserts read PerfStats, the screen stack and the draw log, REGISTER_TD words
 * run.
 * hold/long push real SDL key events (DOWN, repeats every 40 ms, UP), so key phases are exercised.
 * Environment: SHRUG_SHOT_DIR (where relative shot names go), SHRUG_DRAWLOG_DIR (a .tsv of the draw log per shot),
 * SHRUG_NET_DIR (where "net <scenario>" looks), SHRUG_NET_REPLAY (the recording the app starts with),
 * SHRUG_NET_OFFLINE (a real request fails the script), SHRUG_FAKE_NOW (read by clock.c; "wait" advances the fake clock).
 * Real mouse events are ignored during a run (SHRUG_SCRIPT_MOUSE=1 lets them through), so the cursor's position on the
 * desktop cannot move the focus.
 */
#ifdef SHRUG_DESKTOP
#include "testdrive.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
#include <SDL2/SDL_image.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("keys.h") && __has_include("scr.h") && __has_include("reg.h")
#define TD_KERNEL 1
#endif
#endif
#ifndef TD_KERNEL
#define TD_KERNEL 0
#endif

#if TD_KERNEL
#include "app.h"
#include "clock.h"
#include "gfx.h"
#include "img.h"
#include "keys.h"
#include "media.h"
#include "net.h"
#include "prefs.h"
#include "reg.h"
#include "scr.h"
#include "tr.h"
#endif

#if TD_KERNEL
#include "jobs.h"
int netreplay_real_requests(void);   /* netreplay.c */
int netreplay_running(void);
#endif

static Uint64 kf_t0;                  /* the key of key_frame_ms, 0 = none open */
static Uint32 wait_until;
static Uint32 frame_retry_at;         /* frame_us is measured again, not before this real tick (#651) */

/* ---- the test clock ----
 * 3,570 of the 4,500 s all scripts took together were "wait", "until idle" and "assert idle". In the PC test build every
 * SDL_GetTicks() of the program is clock_ticks() (build.py pc_cflags). It stands still during a pass of the loop, and
 * td_sleep() moves it on before the next one:
 *  - nothing to do: by the time the loop would have slept (at most 10 ms, and it does not sleep);
 *  - after a frame of an animation: by 1/60 s, by 0.1 s once it runs on and on (a progress bar);
 *  - while something is being worked on: by the real time, at most two frames a pass.
 * The same timers come in the same order at the same times as on a screen, only sooner, and a slow moment of the PC
 * shows neither in a picture nor in a duration. Other clocks stay real: sockets, the companion, MQTT, netstat's probes.
 * A script about them says "# TIME: real" (build.py sets SHRUG_REAL_TIME=1). */
#ifdef SHRUG_TEST_CLOCK
#undef SDL_GetTicks
extern DECLSPEC Uint32 SDLCALL SDL_GetTicks(void);
static Uint32 real_ticks(void) { return SDL_GetTicks(); }

#define FRAME_MS 16
#define LONG_RUN 30                   /* frames in a row without a word of the script: from then on LONG_FRAME_MS */
#define LONG_FRAME_MS 100
#define SETTLE_MS 30                  /* a thread that was just started or woken gets that long to show work */
#define LOAD_MS 1000                  /* a medium that loads longer is a stall the script waits for */
#define THREAD_CYCLES 200000          /* about 0.05 ms of the other threads between two passes */
#define HOLD_MS 1000                  /* in a pass longer than that the clock goes on, so nothing can wait for it forever */

static Uint64 pass;                   /* real ticks << 32 | test clock at the start of this pass; 0 = real time */
static Uint32 busy_at;                /* real ticks of the last pass in which something was being worked on */
static int frames_run;                /* frames in a row */

Uint32 clock_ticks(void);
Uint32 clock_ticks(void)
{
    Uint64 p = __atomic_load_n(&pass, __ATOMIC_ACQUIRE);
    Uint32 now = real_ticks(), since = now - (Uint32)(p >> 32);
    if (!p) return now;
    return (Uint32)p + (since > HOLD_MS ? since - HOLD_MS : 0);
}
#define SDL_GetTicks clock_ticks

/* CPU cycles of all threads but this one: decoders, chat, sockets, whatever a page started */
static Uint64 other_threads(void)
{
#ifdef _WIN32
    ULONG64 all = 0, own = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &all);
    QueryThreadCycleTime(GetCurrentThread(), &own);
    return all > own ? all - own : 0;
#else
    struct timespec all, own;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &all);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &own);
    return (Uint64)((all.tv_sec - own.tv_sec) * 1000000000LL + all.tv_nsec - own.tv_nsec) * 4;
#endif
}

enum { BUSY_NO, BUSY_JOBS, BUSY_NET, BUSY_IMAGES, BUSY_MEDIA, BUSY_THREADS, BUSY_SETTLE, BUSY_FRAME, BUSY_N };
static Uint32 spent[BUSY_N];          /* real ms per reason, for the line at the end */

static int working(Uint32 now)
{
    static Uint64 seen;
    static Uint32 load_at;
    /* Windows adds the running thread's cycles to the process late: the difference swings, only a new high counts */
    Uint64 c = other_threads(), d = c > seen ? c - seen : 0;
    seen += d;
    if (media_state() != MEDIA_LOADING) load_at = 0;
    else if (!load_at) load_at = now | 1;
    if (jobs_queued(JP_IDLE)) return BUSY_JOBS;
    if (netreplay_running()) return BUSY_NET;
    if (img_waiting()) return BUSY_IMAGES;
    if (load_at && now - load_at < LOAD_MS) return BUSY_MEDIA;
    if (frame_retry_at) return BUSY_FRAME;      /* the pause lets a burst of the other programs pass: real time */
    return d > THREAD_CYCLES ? BUSY_THREADS : BUSY_NO;
}
#else
#define real_ticks SDL_GetTicks
#endif

Uint32 td_sleep(Uint32 ms)
{
    if (ms > 10) ms = 10;             /* a script steps on the clock: look at it often, draw only when asked */
#ifdef SHRUG_TEST_CLOCK
    static int fast = -1;
    static Uint32 last;
    if (fast < 0) fast = !getenv("SHRUG_REAL_TIME");
    if (!fast) return ms;
    Uint32 now = real_ticks(), t = clock_ticks(), real = last ? now - last : 0;
    int why = working(now);
    /* a pass the PC was slow in is not a long one of the app; a simulated delay (net_replay_delay) sleeps in real time */
    Uint32 step = why != BUSY_NET && real > 2 * FRAME_MS ? 2 * FRAME_MS : real;
    last = now;
    if (why || !ms) busy_at = now;
    if (ms) frames_run = 0;
    if (!ms) {
        if (!why) step = ++frames_run <= LONG_RUN ? FRAME_MS : LONG_FRAME_MS;
        if (wait_until > t && wait_until - t < step) step = wait_until - t;
    } else if (now - busy_at < SETTLE_MS) {
        if (!why) step = 0;
        spent[why ? why : BUSY_SETTLE] += real;
        if (why) {
            if (ms > 2) ms = 2;
        } else {
            Uint64 c = SDL_GetPerformanceCounter();
            SDL_Delay(1);
            if (kf_t0) kf_t0 += SDL_GetPerformanceCounter() - c;     /* the driver's own wait is not the app's */
            ms = 0;
        }
    } else if (!SDL_HasEvents(SDL_FIRSTEVENT, SDL_LASTEVENT)) {       /* a post comes first */
        step = ms;
        if (kf_t0) kf_t0 -= ms * SDL_GetPerformanceFrequency() / 1000;    /* but the skipped time is */
        ms = 0;
    }
    __atomic_store_n(&pass, (Uint64)now << 32 | (Uint32)(t + step), __ATOMIC_RELEASE);
#endif
    return ms;
}

/* ---- script state ---- */
static char *script;
static char *pos;
static Uint32 last_step;
static int frame_tries;               /* frame_us measured again side by side */
static char shot_path[600];
static char typing[256];        /* 0.6.x "type": one key per character */
static size_t typing_pos;
static int failed, asserts, line_no;
static char cur_line[512];

/* hold/long: synthetic SDL key events */
static struct { SDL_Keycode sym; Uint32 until, next; int active; } hold;

/* asserts and untils that span time or frames */
enum { PA_NONE, PA_COUNTER_MS, PA_COUNTER_FRAMES, PA_FRAME, PA_TEXT, PA_UNTIL };
static struct {
    int kind;
    char what[64], op[4];
    double limit;
    Uint32 deadline;
    Uint64 start_value, start_frames;
    int frames_needed;
    char text[256];
    float x, y, dx, dy;
    int until_kind;             /* 1 screen, 2 text, 3 idle, 4 metric */
    Uint64 idle_frames;
    Uint32 idle_since, idle_quiet;  /* until idle: no frame for idle_quiet ms (default 500) */
} pend;

/* ---- draw log ---- */
typedef struct { char kind[12]; float x, y, w, h; Uint32 c; char *text; char tag[32]; } DlEntry;
typedef struct { DlEntry *e; int n, cap; } DlFrame;
static DlFrame dl_cur, dl_last;
static Uint64 td_frames;        /* frames closed by td_after_draw */

/* ---- metrics ---- */
static struct { char name[32]; double v; } metrics[64];
static int n_metrics;

/* key-to-frame (ARCHITECTURE.md goal): wall time from a script "key" to the end of the next drawn frame, real time
 * even under SHRUG_FAKE_NOW. Reported as the metrics key_frame_ms (last key) and key_frame_max_ms, summed up at the end
 * of the script. Every key starts its own measurement: a key that draws nothing leaves its time open, the next key
 * starts afresh and a settled "until idle" drops it uncounted, so a later key never inherits the wait (#444). */
static int kf_n;
static double kf_sum, kf_max;

void td_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "testdrive %u: ", SDL_GetTicks());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void td_fail(const char *fmt, ...)
{
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "testdrive FAIL line %d (%s): %s\n", line_no, cur_line, msg);
    failed++;
}

int td_args(const char *args, char *argv[], int max, char *buf, size_t n)
{
    int argc = 0;
    size_t o = 0;
    const char *p = args;
    while (*p && argc < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (o >= n) break;
        argv[argc++] = buf + o;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && o + 1 < n) {
                if (!strncmp(p, "{port}", 6)) {        /* the companion's port of this run (build.py free_port) */
                    const char *port = getenv("SHRUG_COMPANION_PORT");
                    int k = snprintf(buf + o, n - o, "%s", port && atoi(port) > 0 ? port : "8765");
                    o = o + (size_t)k < n ? o + (size_t)k : n - 1;
                    p += 6;
                    continue;
                }
                if (*p == '\\' && p[1]) p++;
                buf[o++] = *p++;
            }
            if (*p == '"') p++;
        } else {
            while (*p && *p != ' ' && *p != '\t' && o + 1 < n) buf[o++] = *p++;
        }
        buf[o++] = 0;
    }
    return argc;
}

void td_metric(const char *name, double value)
{
    for (int i = 0; i < n_metrics; i++)
        if (!strcmp(metrics[i].name, name)) { metrics[i].v = value; return; }
    if (n_metrics < (int)(sizeof metrics / sizeof metrics[0])) {
        snprintf(metrics[n_metrics].name, sizeof metrics[n_metrics].name, "%s", name);
        metrics[n_metrics++].v = value;
    }
}

static int metric(const char *name, double *v)
{
    for (int i = 0; i < n_metrics; i++)
        if (!strcmp(metrics[i].name, name)) { *v = metrics[i].v; return 1; }
    return 0;
}

void td_drawlog_add(const char *kind, float x, float y, float w, float h, Uint32 argb, const char *text,
                    const char *tag)
{
    if (!script) return;
    if (dl_cur.n == dl_cur.cap) {
        int cap = dl_cur.cap ? dl_cur.cap * 2 : 256;
        DlEntry *e = realloc(dl_cur.e, (size_t)cap * sizeof *e);
        if (!e) return;
        dl_cur.e = e;
        dl_cur.cap = cap;
    }
    DlEntry *d = &dl_cur.e[dl_cur.n++];
    snprintf(d->kind, sizeof d->kind, "%s", kind ? kind : "");
    d->x = x; d->y = y; d->w = w; d->h = h; d->c = argb;
    d->text = text ? strdup(text) : NULL;
    snprintf(d->tag, sizeof d->tag, "%s", tag ? tag : "");
}

static void dl_clear(DlFrame *f)
{
    for (int i = 0; i < f->n; i++) free(f->e[i].text);
    f->n = 0;
}

/* ---- init ---- */

#ifdef SHRUG_TEST_CLOCK
/* SDL stamps an event with its own clock; keys.c compares the stamps with now_ms() */
static int stamp(void *ud, SDL_Event *e)
{
    (void)ud;
    e->common.timestamp = SDL_GetTicks();
    return 1;
}
#endif

int td_init(void)
{
    const char *s = getenv("SHRUG_SCRIPT");
    const char *file = getenv("SHRUG_SCRIPT_FILE");
    if (file && *file) {
        FILE *f = fopen(file, "rb");
        if (!f) { fprintf(stderr, "testdrive: cannot read %s\n", file); return 0; }
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        script = calloc(1, (size_t)n + 1);
        if (script && fread(script, 1, (size_t)n, f) != (size_t)n) script[0] = 0;
        fclose(f);
    } else if (s && *s) {
        script = strdup(s);
    }
    if (!script) return 0;
    pos = script;
    line_no = 1;
    last_step = SDL_GetTicks();
#ifdef SHRUG_TEST_CLOCK
    SDL_SetEventFilter(stamp, NULL);
#endif
    /* The real pointer stays out of a script run: a window opened under the cursor otherwise gets
     * SDL_MOUSEMOTION, the pointer steers the focus to the card under it, and the same script ends on another card.
     * The script's own "mouse" words feed keys_feed_sdl directly and are not affected. SHRUG_SCRIPT_MOUSE=1 keeps it. */
    if (!getenv("SHRUG_SCRIPT_MOUSE")) {
        SDL_EventState(SDL_MOUSEMOTION, SDL_IGNORE);
        SDL_EventState(SDL_MOUSEBUTTONDOWN, SDL_IGNORE);
        SDL_EventState(SDL_MOUSEBUTTONUP, SDL_IGNORE);
        SDL_EventState(SDL_MOUSEWHEEL, SDL_IGNORE);
    }
#if TD_KERNEL
    gfx_drawlog_enable(1);
#endif
    fprintf(stderr, "testdrive: script mode (%s)\n", TD_KERNEL ? "kernel" : "0.6.x");
    return 1;
}

int td_active(void) { return script != NULL; }

/* ---- keys ---- */

static const struct { const char *name; SDL_Keycode sym; } KEYS[] = {
    { "left", SDLK_LEFT }, { "right", SDLK_RIGHT }, { "up", SDLK_UP }, { "down", SDLK_DOWN },
    { "ok", SDLK_RETURN }, { "enter", SDLK_RETURN }, { "back", SDLK_ESCAPE }, { "menu", SDLK_MENU },
    { "space", SDLK_SPACE }, { "del", SDLK_DELETE }, { "backspace", SDLK_BACKSPACE }, { "tab", SDLK_TAB },
    { "home", SDLK_HOME }, { "end", SDLK_END }, { "pageup", SDLK_PAGEUP }, { "pagedown", SDLK_PAGEDOWN },
    { "playpause", SDLK_AUDIOPLAY }, { "stop", SDLK_AUDIOSTOP }, { "next", SDLK_AUDIONEXT },
    { "prev", SDLK_AUDIOPREV }, { "ff", SDLK_AUDIOFASTFORWARD }, { "rw", SDLK_AUDIOREWIND },
};

static SDL_Keycode sdl_key(const char *n)
{
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        if (!strcmp(n, KEYS[i].name)) return KEYS[i].sym;
    if (strlen(n) == 1) return (SDL_Keycode)tolower((unsigned char)n[0]);
    if (n[0] == 'f' && isdigit((unsigned char)n[1])) return SDLK_F1 + atoi(n + 1) - 1;
    return 0;
}

static void push_key(SDL_Keycode sym, int down, int repeat)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.repeat = (Uint8)repeat;
#ifdef SHRUG_TEST_CLOCK
    frames_run = 0;                   /* a held key repeats every 40 ms: no long steps over it */
#endif
    e.key.keysym.sym = sym;
    e.key.keysym.scancode = SDL_GetScancodeFromKey(sym);
    SDL_PushEvent(&e);
}

/* ---- the words ---- */

static int need_kernel(const char *word)
{
    td_fail("'%s' needs the kernel of P00b (keys.h, scr.h, reg.h); this tree still runs the 0.6.x main.c", word);
    return 0;
}

static int cmp(double v, const char *op, double limit)
{
    if (!strcmp(op, "<")) return v < limit;
    if (!strcmp(op, "<=")) return v <= limit;
    if (!strcmp(op, "=") || !strcmp(op, "==")) return fabs(v - limit) < 1e-9;
    if (!strcmp(op, ">=")) return v >= limit;
    if (!strcmp(op, ">")) return v > limit;
    return 0;
}

static int valid_op(const char *op)
{
    return !strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, "=") || !strcmp(op, "==") || !strcmp(op, ">=") ||
           !strcmp(op, ">");
}

#if TD_KERNEL
/* PerfStats counters by name (the per-frame fields included) */
static int perf_value(const char *name, double *v)
{
    const PerfStats *p = app_perf();
    static const struct { const char *name; size_t off; int size; } F[] = {
#define F64(n, f) { n, offsetof(PerfStats, f), 8 }
#define F32(n, f) { n, offsetof(PerfStats, f), 4 }
        F64("frames", frames), F64("loops", loops), F64("text_renders", text_renders),
        F64("text_cache_hits", text_cache_hits), F64("glyph_renders", glyph_renders),
        F64("creations", tex_creations), F64("tex_creations", tex_creations), F64("uploads", tex_uploads),
        F64("tex_uploads", tex_uploads), F64("upload_bytes", tex_upload_bytes), F64("draw_calls_total", draw_calls),
        F64("target_switches_total", target_switches), F64("img_decodes", img_decodes),
        F64("net_requests", net_requests),
        F32("frame_us", last_frame_us), F32("max_frame_us", max_frame_us), F32("draw_calls", frame_draw_calls),
        F32("uploads_per_frame", frame_uploads), F32("target_switches", frame_target_switches),
#undef F64
#undef F32
    };
    for (size_t i = 0; i < sizeof F / sizeof F[0]; i++) {
        if (strcmp(F[i].name, name)) continue;
        const char *b = (const char *)p + F[i].off;
        *v = F[i].size == 8 ? (double)*(const Uint64 *)b : (double)*(const Uint32 *)b;
        return 1;
    }
    if (!strcmp(name, "rss_mb")) { *v = (double)p->rss_bytes / 1048576.0; return 1; }
    return 0;
}

static const char *top_screen(void)
{
    Screen *s = nav_top();
    return s && s->def && s->def->name ? s->def->name : "";
}
#endif

#if TD_KERNEL
static int dl_find(const char *text, float x, float y, float dx, float dy, int any_pos, DlEntry **hit)
{
    for (int i = 0; i < dl_last.n; i++) {
        DlEntry *e = &dl_last.e[i];
        if (!e->text || strcmp(e->text, text)) continue;
        if (any_pos || (fabsf(e->x - x) <= dx && fabsf(e->y - y) <= dy)) { if (hit) *hit = e; return 1; }
        if (hit && !*hit) *hit = e;
    }
    return 0;
}
#endif

int td_text_at(const char *text, int *x, int *y)
{
    for (int i = dl_last.n - 1; i >= 0; i--) {     /* the one drawn last lies on top */
        const DlEntry *e = &dl_last.e[i];
        if (!e->text || strcmp(e->text, text)) continue;
        *x = (int)(e->x + e->w / 2);
        *y = (int)(e->y + e->h / 2);
        return 1;
    }
    return 0;
}

static void cmd_assert(char *args)
{
    char *av[12], buf[512];
    int ac = td_args(args, av, 12, buf, sizeof buf);
    asserts++;
    if (ac < 1) { td_fail("assert: what?"); return; }
    memset(&pend, 0, sizeof pend);
    /* over "<a>" "<b>": the last frame drew a after b, so a lies on top where they meet */
    if (!strcmp(av[0], "over")) {
        int ia = -1, ib = -1;
        for (int i = 0; ac > 2 && i < dl_last.n; i++) {
            const char *t = dl_last.e[i].text;
            if (t && ia < 0 && !strcmp(t, av[1])) ia = i;
            if (t && !strcmp(t, av[2])) ib = i;
        }
        if (ac < 3) td_fail("assert over \"<a>\" \"<b>\"");
        else if (ia < 0 || ib < 0) td_fail("text \"%s\" not drawn in the last frame", ia < 0 ? av[1] : av[2]);
        else if (ia < ib) td_fail("\"%s\" lies under \"%s\"", av[1], av[2]);
        return;
    }
    /* text "<s>" x=<n>+-<d> y=<n>+-<d> */
    if (!strcmp(av[0], "text")) {
        if (ac < 2) { td_fail("assert text \"<s>\" [x=<n>+-<d> y=<n>+-<d>]"); return; }
        pend.kind = PA_TEXT;
        snprintf(pend.text, sizeof pend.text, "%s", av[1]);
        pend.dx = pend.dy = -1;
        for (int i = 2; i < ac; i++) {
            float v = 0, d = 0;
            if (sscanf(av[i], "x=%f+-%f", &v, &d) >= 1) { pend.x = v; pend.dx = d; }
            else if (sscanf(av[i], "y=%f+-%f", &v, &d) >= 1) { pend.y = v; pend.dy = d; }
            else { td_fail("assert text: cannot read %s", av[i]); pend.kind = PA_NONE; return; }
        }
        pend.deadline = SDL_GetTicks() + 3000;
        pend.start_frames = td_frames;
        if (!TD_KERNEL) { pend.kind = PA_NONE; need_kernel("assert text"); }
        return;
    }
    /* no_color <RRGGBB> [text]: nothing (no text) in the last frame has that colour, whatever its alpha
     * */
    if (!strcmp(av[0], "no_color")) {
        Uint32 rgb = ac > 1 ? (Uint32)strtoul(av[1], NULL, 16) : 0;
        int texts = ac > 2 && !strcmp(av[2], "text");
        if (ac < 2 || (ac > 2 && !texts)) td_fail("assert no_color <RRGGBB> [text]");
        for (int i = 0; ac > 1 && i < dl_last.n; i++) {
            const DlEntry *e = &dl_last.e[i];
            if ((e->c & 0xFFFFFFu) != rgb || !(e->c >> 24) || (texts && !e->text)) continue;
            td_fail("%s %08X at %.0f,%.0f %.0fx%.0f [%s] %s", e->kind, (unsigned)e->c, e->x, e->y, e->w, e->h, e->tag,
                    e->text ? e->text : "");
            break;
        }
        return;
    }
    if (!strcmp(av[0], "screen")) {
#if TD_KERNEL
        if (ac < 2 || strcmp(top_screen(), av[1])) td_fail("screen is '%s', not '%s'", top_screen(), ac > 1 ? av[1] : "");
#else
        need_kernel("assert screen");
#endif
        return;
    }
    if (!strcmp(av[0], "pref")) {
        if (ac < 4 || strcmp(av[2], "=")) { td_fail("assert pref <key> = <value>"); return; }
#if TD_KERNEL
        int is_bool = 0, b = 0;
        const char *s = NULL;
        char have[256];
        PrefId id = pref_id(av[1]);
        if (prefs_raw_get(av[1], &is_bool, &b, &s)) snprintf(have, sizeof have, "%s", is_bool ? (b ? "true" : "false") : s ? s : "");
        else if (id != PREF_NONE) snprintf(have, sizeof have, "%s", pref_def(id)->def);
        else have[0] = 0;
        if (strcmp(have, av[3])) td_fail("pref %s is '%s', not '%s'", av[1], have, av[3]);
#else
        need_kernel("assert pref");
#endif
        return;
    }
    /* idle <ms>: no frame drawn for that long */
    if (!strcmp(av[0], "idle")) {
        if (ac < 2) { td_fail("assert idle <ms>"); return; }
        snprintf(pend.what, sizeof pend.what, "frames");
        snprintf(pend.op, sizeof pend.op, "<=");
        pend.limit = 0;
        pend.kind = PA_COUNTER_MS;
        pend.deadline = SDL_GetTicks() + (Uint32)atoi(av[1]);
#if TD_KERNEL
        double v = 0;
        perf_value("frames", &v);
        pend.start_value = (Uint64)v;
#else
        pend.kind = PA_NONE;
        need_kernel("assert idle");
#endif
        return;
    }
    /* <counter> <max> over <ms> | <counter> <max> over <n> frames */
    if (ac >= 4 && !strcmp(av[2], "over")) {
        snprintf(pend.what, sizeof pend.what, "%s", av[0]);
        snprintf(pend.op, sizeof pend.op, "<=");
        pend.limit = atof(av[1]);
#if TD_KERNEL
        double v = 0, f = 0;
        if (!perf_value(av[0], &v)) { td_fail("unknown counter %s", av[0]); return; }
        perf_value("frames", &f);
        pend.start_value = (Uint64)v;
        pend.start_frames = (Uint64)f;
        if (ac >= 5 && !strcmp(av[4], "frames")) {
            pend.kind = PA_COUNTER_FRAMES;
            pend.frames_needed = atoi(av[3]);
            pend.deadline = SDL_GetTicks() + 10000;
        } else {
            pend.kind = PA_COUNTER_MS;
            pend.deadline = SDL_GetTicks() + (Uint32)atoi(av[3]);
        }
#else
        need_kernel("assert ... over");
#endif
        return;
    }
    /* <name> <op> <n>: a metric (td_metric) or a per-frame perf value of the next frame */
    if (ac >= 3 && valid_op(av[1])) {
        double v;
        if (metric(av[0], &v)) {
            if (!cmp(v, av[1], atof(av[2]))) td_fail("%s is %g, not %s %s", av[0], v, av[1], av[2]);
            else td_log("assert %s %s %s (%g)", av[0], av[1], av[2], v);   /* the measured value (cr_P07.md 3) */
            return;
        }
#if TD_KERNEL
        if (!perf_value(av[0], &v)) { td_fail("unknown value %s (no metric reported, no perf counter)", av[0]); return; }
        pend.kind = PA_FRAME;
        snprintf(pend.what, sizeof pend.what, "%s", av[0]);
        snprintf(pend.op, sizeof pend.op, "%s", av[1]);
        pend.limit = atof(av[2]);
        frame_tries = 0;
        frame_retry_at = 0;
        {   /* side by side (build.py drive) the frame clock counts the thread's own cycles, but
             * twelve instances on eight cores still share caches and the second thread of a core: measured up to
             * +13 % (ctxmenu 22.6 ms against 20 ms). SHRUG_FRAME_SLACK widens the upper frame budgets by that much;
             * "build.py drive --serial" runs them unwidened. */
            const char *sl = getenv("SHRUG_FRAME_SLACK");
            double f = sl ? atof(sl) : 0;
            if (f > 1.0 && f < 2.0 && av[1][0] == '<' && strstr(av[0], "frame_us")) pend.limit *= f;
        }
        pend.start_frames = td_frames;
        pend.deadline = SDL_GetTicks() + 3000;
#else
        td_fail("%s: no metric reported (perf counters need the kernel of P00b)", av[0]);
#endif
        return;
    }
    td_fail("assert: cannot read '%s'", args);
}

static void cmd_until(char *args)
{
    char *av[8], buf[512];
    int ac = td_args(args, av, 8, buf, sizeof buf);
    memset(&pend, 0, sizeof pend);
    if (ac < 2) { td_fail("until <screen name|text \"s\"|idle [quiet ms]|metric name op n> <timeout ms>"); return; }
    pend.kind = PA_UNTIL;
    pend.deadline = SDL_GetTicks() + (Uint32)atoi(av[ac - 1]);
    if (!strcmp(av[0], "screen") && ac == 3) { pend.until_kind = 1; snprintf(pend.text, sizeof pend.text, "%s", av[1]); }
    else if (!strcmp(av[0], "text") && ac == 3) { pend.until_kind = 2; snprintf(pend.text, sizeof pend.text, "%s", av[1]); }
    else if (!strcmp(av[0], "idle") && (ac == 2 || ac == 3)) {
        pend.until_kind = 3;
        pend.idle_since = SDL_GetTicks();
        pend.idle_frames = (Uint64)-1;
        pend.idle_quiet = ac == 3 ? (Uint32)atoi(av[1]) : 500;
    }
    else if (!strcmp(av[0], "metric") && ac == 5 && valid_op(av[2])) {
        pend.until_kind = 4;
        snprintf(pend.what, sizeof pend.what, "%s", av[1]);
        snprintf(pend.op, sizeof pend.op, "%s", av[2]);
        pend.limit = atof(av[3]);
    } else { td_fail("until: cannot read '%s'", args); pend.kind = PA_NONE; return; }
    if (!TD_KERNEL && pend.until_kind != 4) { pend.kind = PA_NONE; need_kernel("until"); }
}

/* 1 = the pending assert/until is settled (passed or failed) */
static int pend_settled(void)
{
    Uint32 now = SDL_GetTicks();
    switch (pend.kind) {
    case PA_NONE: return 1;
#if TD_KERNEL
    case PA_COUNTER_MS: {
        if (now < pend.deadline) return 0;
        double v = 0;
        perf_value(pend.what, &v);
        double d = v - (double)pend.start_value;
        if (!cmp(d, pend.op, pend.limit))
            td_fail("%s rose by %g (allowed %s %g)", pend.what, d, pend.op, pend.limit);
        return 1;
    }
    case PA_COUNTER_FRAMES: {
        double v = 0, f = 0;
        perf_value(pend.what, &v);
        perf_value("frames", &f);
        if ((Uint64)f - pend.start_frames < (Uint64)pend.frames_needed && now < pend.deadline) {
            app_dirty();
            return 0;
        }
        if ((Uint64)f - pend.start_frames < (Uint64)pend.frames_needed)
            td_fail("only %llu of %d frames drawn", (unsigned long long)((Uint64)f - pend.start_frames), pend.frames_needed);
        double d = v - (double)pend.start_value;
        if (!cmp(d, pend.op, pend.limit))
            td_fail("%s rose by %g over %d frames (allowed %s %g)", pend.what, d, pend.frames_needed, pend.op, pend.limit);
        return 1;
    }
    case PA_FRAME:
        if (frame_retry_at && (Sint32)(real_ticks() - frame_retry_at) < 0) return 0;    /* between two measurements */
        frame_retry_at = 0;
        if (td_frames == pend.start_frames && now < pend.deadline) { app_dirty(); return 0; }
        {
            double v = 0;
            perf_value(pend.what, &v);
            if (td_frames == pend.start_frames) td_fail("no frame drawn for %s", pend.what);
            else if (!cmp(v, pend.op, pend.limit)) {
                /* side by side (SHRUG_FRAME_SLACK set) one frame can land in a burst of
                 * the other instances: the best of up to eight frames 150 ms apart counts, a real slowdown misses
                 * all eight */
                if (getenv("SHRUG_FRAME_SLACK") && !strcmp(pend.what, "frame_us") && ++frame_tries < 8) {
                    td_log("%s is %g, measuring again (%d)", pend.what, v, frame_tries);
                    pend.start_frames = td_frames;
                    pend.deadline = now + 3150;
                    frame_retry_at = (real_ticks() + 150) | 1;
                    return 0;
                }
                td_fail("%s is %g, not %s %g", pend.what, v, pend.op, pend.limit);
            }
        }
        return 1;
    case PA_TEXT:
        if (td_frames == pend.start_frames && now < pend.deadline) { app_dirty(); return 0; }
        {
            DlEntry *hit = NULL;
            int any = pend.dx < 0 && pend.dy < 0;
            if (!dl_find(pend.text, pend.x, pend.y, pend.dx < 0 ? 1e9f : pend.dx, pend.dy < 0 ? 1e9f : pend.dy, any, &hit)) {
                if (hit) td_fail("text \"%s\" at x=%.1f y=%.1f, expected x=%.0f+-%.0f y=%.0f+-%.0f", pend.text, hit->x,
                                 hit->y, pend.x, pend.dx, pend.y, pend.dy);
                else td_fail("text \"%s\" not drawn in the last frame (%d primitives logged)", pend.text, dl_last.n);
            }
        }
        return 1;
#endif
    case PA_UNTIL: {
        int done = 0;
#if TD_KERNEL
        if (pend.until_kind == 1) done = !strcmp(top_screen(), pend.text);
        else if (pend.until_kind == 2) { done = dl_find(pend.text, 0, 0, 0, 0, 1, NULL); if (!done) app_dirty(); }
        else if (pend.until_kind == 3) {
            double f = 0;
            perf_value("frames", &f);
            if ((Uint64)f != pend.idle_frames) { pend.idle_frames = (Uint64)f; pend.idle_since = now; }
            done = now - pend.idle_since >= pend.idle_quiet;
            if (done) kf_t0 = 0;    /* a key that drew nothing until now is not timed (#444) */
        }
#endif
        if (pend.until_kind == 4) {
            double v;
            done = metric(pend.what, &v) && cmp(v, pend.op, pend.limit);
        }
        if (done) return 1;
        if (now >= pend.deadline) { td_fail("until: timed out"); return 1; }
        return 0;
    }
    default:
        return 1;
    }
}

static void shot_name(const char *arg)
{
    const char *dir = getenv("SHRUG_SHOT_DIR");
    int abs = arg[0] == '/' || arg[0] == '\\' || (arg[0] && arg[1] == ':');
    const char *ext = strrchr(arg, '.');
    const char *add = ext && !strcmp(ext, ".png") ? "" : ".png";
    if (dir && *dir && !abs) snprintf(shot_path, sizeof shot_path, "%s/%s%s", dir, arg, add);
    else snprintf(shot_path, sizeof shot_path, "%s%s", arg, add);
}

#if TD_KERNEL
/* "net tree/<path>": a package build runs in build/pc-<pkg>/ beside its copy of the tree; the plain build runs in
 * build/pc/, which has no tree/, so the path is taken from the tree that SHRUG_NET_DIR (<tree>/tests/net/<folder>) lies
 * in. Without this the plain build replayed nothing for such a script (P21/hero.td: no pictures, no cross-fade, #442). */
static void net_path(const char *arg, const char *base, char *out, size_t n)
{
    snprintf(out, n, "%s", arg);
    if (strncmp(arg, "tree/", 5) || !base || !*base) return;
    char probe[640];
    snprintf(probe, sizeof probe, "%s/index.tsv", arg);
    FILE *f = fopen(probe, "rb");
    if (f) { fclose(f); return; }
    char root[600];
    snprintf(root, sizeof root, "%s", base);
    for (int up = 0; up < 3; up++) {      /* <tree>/tests/net/<folder> -> <tree> */
        char *sl = strrchr(root, '/'), *bs = strrchr(root, '\\');
        if (bs > sl) sl = bs;
        if (!sl) return;
        *sl = 0;
    }
    snprintf(out, n, "%s/%s", root, arg + 5);
}
#endif

/* Runs one command; 1 = a key is due (0.6.x mode, *key set). */
static int run_cmd(char *word, char *arg, SDL_Keycode *key)
{
    char *av[8], buf[512];
    int ac;
    if (!strcmp(word, "wait")) { wait_until = SDL_GetTicks() + (Uint32)atoi(arg); return 0; }
    if (!strcmp(word, "key")) {
        ac = td_args(arg, av, 2, buf, sizeof buf);
        int n = ac > 1 ? atoi(av[1]) : 1;
        if (ac < 1) { td_fail("key <name> [n]"); return 0; }
#if TD_KERNEL
        KeyCode c = key_from_name(av[0]);
        kf_t0 = SDL_GetPerformanceCounter();
        for (int i = 0; i < n; i++) {
            if (c != K_NONE) keys_inject(c, KS_SCRIPT);
            else if (sdl_key(av[0])) { push_key(sdl_key(av[0]), 1, 0); push_key(sdl_key(av[0]), 0, 0); }
            else { td_fail("unknown key %s", av[0]); break; }
        }
        (void)key;
        return 0;
#else
        SDL_Keycode k = sdl_key(av[0]);
        if (!k) { td_fail("unknown key %s", av[0]); return 0; }
        for (int i = 1; i < n; i++) {     /* the rest as key events, read by main.c's event loop */
            push_key(k, 1, 0);
            push_key(k, 0, 0);
        }
        *key = k;
        return 1;
#endif
    }
    if (!strcmp(word, "hold") || !strcmp(word, "long")) {
        ac = td_args(arg, av, 2, buf, sizeof buf);
        SDL_Keycode k = ac > 0 ? sdl_key(av[0]) : 0;
        if (!k) { td_fail("%s <name>%s: unknown key", word, word[0] == 'h' ? " <ms>" : ""); return 0; }
        hold.sym = k;
        hold.active = 1;
        hold.until = SDL_GetTicks() + (Uint32)(word[0] == 'l' ? 600 : ac > 1 ? atoi(av[1]) : 600);
        hold.next = SDL_GetTicks() + 400;   /* the first repeat after the usual delay */
        push_key(k, 1, 0);
        return 0;
    }
    if (!strcmp(word, "type") || !strcmp(word, "text")) {
#if TD_KERNEL
        if (!strcmp(word, "text")) { keys_inject_text(arg, KS_SCRIPT); return 0; }
#endif
        snprintf(typing, sizeof typing, "%s", arg);
        typing_pos = 0;
        return 0;
    }
    if (!strcmp(word, "shot")) { shot_name(arg); return 0; }
    if (!strcmp(word, "assert")) { cmd_assert(arg); return 0; }
    if (!strcmp(word, "until")) { cmd_until(arg); return 0; }
    if (!strcmp(word, "log")) { td_log("%s", arg); return 0; }
    if (!strcmp(word, "quit")) return -1;
#if TD_KERNEL
    if (!strcmp(word, "open")) {
        const ScreenDef *d = reg_screen_by_name(arg);
        if (!d) td_fail("no screen named %s", arg);
        else nav_push(d, NULL);
        return 0;
    }
    if (!strcmp(word, "route")) {
        NavRoute r = nav_route_by_name(arg);
        if (r == NAV__N) td_fail("no route %s", arg);
        else nav_go(r, NULL);
        return 0;
    }
    if (!strcmp(word, "gallery")) {
        ac = td_args(arg, av, 2, buf, sizeof buf);
        for (int i = 0; i < reg_n_gallery; i++)
            if (ac > 0 && !strcmp(reg_gallery[i].name, av[0])) { reg_gallery[i].fn(ac > 1 ? atoi(av[1]) : 0); return 0; }
        td_fail("no gallery %s", ac > 0 ? av[0] : "");
        return 0;
    }
    if (!strcmp(word, "prefs") || !strcmp(word, "lang") || !strcmp(word, "theme")) {
        ac = td_args(arg, av, 2, buf, sizeof buf);
        const char *k = !strcmp(word, "lang") ? "pref_app_language" : !strcmp(word, "theme") ? "pref_skin" : ac ? av[0] : "";
        const char *v = !strcmp(word, "prefs") ? (ac > 1 ? av[1] : "") : (ac ? av[0] : "");
        PrefId id = pref_id(k);
        if (id != PREF_NONE && pref_def(id)->type == PT_BOOL) {
            /* "on" used to give false without a word */
            static const char *const yes[] = { "true", "1", "on", "yes" }, *const no[] = { "false", "0", "off", "no" };
            int val = -1;
            for (int i = 0; i < 4; i++) {
                if (!strcmp(v, yes[i])) val = 1;
                if (!strcmp(v, no[i])) val = 0;
            }
            if (val < 0) td_fail("prefs: %s is a bool, not \"%s\" (true/1/on/yes, false/0/off/no)", k, v);
            else pref_set_bool(id, val);
        } else if (id != PREF_NONE) pref_set_str(id, v);
        else prefs_raw_set_str(k, v);
        if (!strcmp(word, "lang")) tr_set_lang(tr_lang_from_code(v));
        return 0;
    }
    if (!strcmp(word, "media_sim")) { media_sim(atoi(arg)); return 0; }
    if (!strcmp(word, "clock")) {
        if (!clock_is_fake()) td_fail("clock: SHRUG_FAKE_NOW is not set");
        else clock_fake_advance((Uint32)atoi(arg[0] == '+' ? arg + 1 : arg));
        return 0;
    }
    if (!strcmp(word, "net")) {
        char dir[600];
        const char *base = getenv("SHRUG_NET_DIR");
        int path = strchr(arg, '/') || strchr(arg, '\\');
        if (!strncmp(arg, "record ", 7)) {
            snprintf(dir, sizeof dir, "%s%s%s", path || !base ? "" : base, path || !base ? "" : "/", arg + 7);
            net_set_replay(dir, 1);
        } else if (path) {
            net_path(arg, base, dir, sizeof dir);
            net_set_replay(dir, 0);
        } else {
            snprintf(dir, sizeof dir, "%s%s%s", base ? base : "", base ? "/" : "", arg);
            net_set_replay(dir, 0);
        }
        return 0;
    }
    for (int i = 0; i < reg_n_td; i++)
        if (!strcmp(reg_td[i].word, word)) {
            int rc = reg_td[i].fn(arg);
            if (rc) td_fail("%s returned %d", word, rc);
            return 0;
        }
#else
    if (!strcmp(word, "open") || !strcmp(word, "route") || !strcmp(word, "gallery") || !strcmp(word, "prefs") ||
        !strcmp(word, "lang") || !strcmp(word, "theme") || !strcmp(word, "media_sim") || !strcmp(word, "clock") ||
        !strcmp(word, "net"))
        return need_kernel(word);
#endif
    td_fail("unknown word %s", word);
    return 0;
}

static void finish(int *quit)
{
#if TD_KERNEL
    int real = netreplay_real_requests();
    if (real) td_fail("%d real network request(s) in an offline script (a live one says \"# NET: real\")", real);
#endif
    if (kf_n) fprintf(stderr, "testdrive key_frame: %d key(s), avg %.1f ms, max %.1f ms\n", kf_n, kf_sum / kf_n, kf_max);
#ifdef SHRUG_TEST_CLOCK
    fprintf(stderr, "testdrive clock: %u ms real, %d ms skipped; not skipped for jobs %u, net %u, images %u, media %u, "
            "threads %u, settling %u, frame times %u ms\n", real_ticks(), (int)(SDL_GetTicks() - real_ticks()), spent[BUSY_JOBS],
            spent[BUSY_NET], spent[BUSY_IMAGES], spent[BUSY_MEDIA], spent[BUSY_THREADS], spent[BUSY_SETTLE],
            spent[BUSY_FRAME]);
#endif
    if (failed) {
        fprintf(stderr, "testdrive FAIL: %d problem(s), %d assert(s)\n", failed, asserts);
        fflush(stderr);
        fflush(stdout);
        exit(1);   /* the app's own exit path returns 0 */
    }
    fprintf(stderr, "testdrive PASS: %d assert(s)\n", asserts);
    *quit = 1;
}

static int step(int *quit, SDL_Keycode *key)
{
    Uint32 now = SDL_GetTicks();
    Uint32 dt = now - last_step;
    last_step = now;
    if (!script) return 0;
    if (hold.active) {
        if (now >= hold.until) { push_key(hold.sym, 0, 0); hold.active = 0; }
        else if (now >= hold.next) { push_key(hold.sym, 1, 1); hold.next = now + 40; }
        return 0;
    }
    if (typing[typing_pos]) {
        SDL_Keycode k = (SDL_Keycode)(unsigned char)typing[typing_pos++];
        if (k == ' ') k = SDLK_SPACE;
        if (key) { *key = k; return 1; }
        push_key(k, 1, 0);
        push_key(k, 0, 0);
        return 0;
    }
    if (shot_path[0]) return 0;
    if (!pend_settled()) return 0;
    pend.kind = PA_NONE;
    if (now < wait_until) {
#if TD_KERNEL
        if (clock_is_fake()) clock_fake_advance(dt);
#endif
        return 0;
    }
    (void)dt;
    while (*pos) {
        while (*pos == ';' || *pos == '\n' || *pos == '\r' || *pos == ' ' || *pos == '\t') {
            if (*pos == '\n') line_no++;
            pos++;
        }
        if (!*pos) break;
        size_t n = strcspn(pos, ";\n");
        char line[512];
        if (*pos == '#') { pos += strcspn(pos, "\n"); continue; }
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, pos, n);
        line[n] = 0;
        pos += n;
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
        snprintf(cur_line, sizeof cur_line, "%s", line);
        char *arg = strchr(line, ' ');
        if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
        else arg = "";
        td_log("%s %s", line, arg);
#ifdef SHRUG_TEST_CLOCK
        busy_at = real_ticks();
        frames_run = 0;
#endif
        SDL_Keycode k = 0;
        int rc = run_cmd(line, arg, &k);
        if (rc < 0) { finish(quit); return 0; }
        if (rc > 0) {
            if (key) { *key = k; return 1; }
            push_key(k, 1, 0);
            push_key(k, 0, 0);
            return 0;
        }
        if (wait_until > SDL_GetTicks() || shot_path[0] || pend.kind != PA_NONE || typing[typing_pos] || hold.active)
            return 0;
    }
    finish(quit);
    return 0;
}

int td_step(int *quit) { return step(quit, NULL); }

int td_wants_frame(void)
{
    return shot_path[0] != 0 || pend.kind == PA_FRAME || pend.kind == PA_TEXT || pend.kind == PA_COUNTER_FRAMES ||
           (pend.kind == PA_UNTIL && pend.until_kind == 2);
}

static void write_drawlog(const char *png)
{
    const char *dir = getenv("SHRUG_DRAWLOG_DIR");
    if (!dir || !*dir) return;
    const char *base = strrchr(png, '/');
    const char *b2 = strrchr(png, '\\');
    if (b2 > base) base = b2;
    base = base ? base + 1 : png;
    char path[700];
    snprintf(path, sizeof path, "%s/%.*s.tsv", dir, (int)(strlen(base) > 4 ? strlen(base) - 4 : strlen(base)), base);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "kind\tx\ty\tw\th\tcolor\ttag\ttext\n");
    for (int i = 0; i < dl_last.n; i++) {
        DlEntry *e = &dl_last.e[i];
        fprintf(f, "%s\t%.1f\t%.1f\t%.1f\t%.1f\t%08X\t%s\t%s\n", e->kind, e->x, e->y, e->w, e->h, (unsigned)e->c,
                e->tag, e->text ? e->text : "");
    }
    fclose(f);
}

void td_after_draw(SDL_Renderer *r)
{
    if (!script) return;
    td_frames++;
    if (kf_t0) {
        double ms = (double)(SDL_GetPerformanceCounter() - kf_t0) * 1000.0 / (double)SDL_GetPerformanceFrequency();
        kf_t0 = 0;
        kf_n++;
        kf_sum += ms;
        if (ms > kf_max) kf_max = ms;
        td_metric("key_frame_ms", ms);
        td_metric("key_frame_max_ms", kf_max);
    }
    DlFrame t = dl_last;
    dl_last = dl_cur;
    dl_cur = t;
    dl_clear(&dl_cur);
    if (!shot_path[0]) return;
    int w, h;
    SDL_GetRendererOutputSize(r, &w, &h);
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Rect vp;                     /* the whole window: the Windows app's title bar lies outside the UI's viewport */
    SDL_RenderGetViewport(r, &vp);
    SDL_RenderSetViewport(r, NULL);
    int read = s ? SDL_RenderReadPixels(r, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch) : -1;
    SDL_RenderSetViewport(r, &vp);
    if (read == 0) {
        if (IMG_SavePNG(s, shot_path) == 0) fprintf(stderr, "testdrive: saved %s\n", shot_path);
        else td_fail("shot %s: %s", shot_path, IMG_GetError());
    } else {
        td_fail("shot %s: cannot read the frame", shot_path);
    }
    if (s) SDL_FreeSurface(s);
    write_drawlog(shot_path);
    shot_path[0] = 0;
}
#endif
