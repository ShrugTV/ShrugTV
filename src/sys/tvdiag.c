/*
 * Running diagnostics on the TV: a line a minute with what the process costs, so a
 * leak, a busy loop or a slow page shows in the log of a normal evening, not only in a measuring session. The logs
 * of the last runs stay on the TV (app.c keeps HOME/logs/shrugtv.<n>.log); tools/tvdiag.py pulls and checks them.
 *
 *   diag <UTC time> up <s> s rss <kB> kB vsz <kB> kB threads <n> fds <n> cpu <%> sys <kB> kB page <name> log <kB> kB
 *        anon <kB> kB malloc <kB> kB free <kB> kB mmap <kB> kB   (RssAnon; mallinfo2: in use, free in the arenas, mmapped)
 *        tex <kB> kB img <kB> kB text <kB> kB layer <kB> kB glyph <kB> kB   (texture bytes of PerfStats)
 *        texts <n> emo <kB> kB pers <n> sw <entitlements>/<sets> bridge <kB> kB
 *          (text cache entries; emote lists and tables, personal tables, 7TV entitlements and personal sets held, the
 *           HLS bridges' buffers: what is not a texture and could grow while a stream plays)
 *   diag fg <0|1>                       the app went to the background / came back
 *
 * cpu is the process's share of one core over the last minute (/proc/self/stat), sys is MemAvailable.
 *
 * Disk: checked every 5 s, also with the diagnostics off. A run's log over 4 MB moves to
 * HOME/logs/shrugtv.<pid>.part<n>.log and starts again with the run's first line plus " part <n+1>", so
 * tools/tvdiag.py files every part under its run; from the fourth part on the log is only emptied (a stuck loop
 * that logs must not fill the disk). At start the logs folder is trimmed to 20 MB, oldest files first.
 * Diagnostics off while <data dir>/diag_off exists. The PC build has no /proc: nothing is written there.
 */
#include "app.h"
#include "events.h"
#include "reg.h"
#include "scr.h"
#include "emotes.h"
#include "hlsbridge.h"
#include "text.h"
#define SEVENWS_DECLS_ONLY
#include "sevenws.c"
#undef SEVENWS_DECLS_ONLY

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef SHRUG_DESKTOP
#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>

#define DIAG_PERIOD_MS 60000
#include <sys/stat.h>

#define LOG_CAP (4L * 1024 * 1024)
#define LOGS_BUDGET (20LL * 1024 * 1024)
#define CAP_PERIOD_MS 5000
#define MAX_PARTS 3

static unsigned long long last_ticks;
static Uint32 last_at;
static char run_head[160];          /* the log's first line ("run start ..."), repeated in every part */
static int part;

static long status_kb(const char *text, const char *key)
{
    const char *p = strstr(text, key);
    return p ? atol(p + strlen(key)) : -1;
}

static int read_file(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t k = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[k] = 0;
    return 0;
}

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1;   /* the directory's own descriptor */
}

/* utime + stime in clock ticks: fields 14 and 15, counted after the ")" of the command name */
static unsigned long long cpu_ticks(void)
{
    char b[1024];
    if (read_file("/proc/self/stat", b, sizeof b)) return 0;
    const char *p = strrchr(b, ')');
    if (!p) return 0;
    unsigned long long ut = 0, st = 0;
    int field = 2;
    for (p++; *p && field < 15; p++) {
        if (*p != ' ') continue;
        field++;
        if (field == 14) ut = strtoull(p + 1, NULL, 10);
        if (field == 15) st = strtoull(p + 1, NULL, 10);
    }
    return ut + st;
}

static void utc_now(char *out, size_t n)
{
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static void cap_log(void *ud)
{
    (void)ud;
    long size = ftell(stderr);
    if (size < LOG_CAP) return;
    const char *home = getenv("HOME") ? getenv("HOME") : "/tmp";
    char cur[600], cut[640];
    snprintf(cur, sizeof cur, "%s/shrugtv.log", home);
    snprintf(cut, sizeof cut, "%s/logs/shrugtv.%d.part%d.log", home, (int)getpid(), part + 1);
    fflush(stderr);
    int kept = part < MAX_PARTS && rename(cur, cut) == 0;
    /* a worker's fprintf between rename and freopen still lands in the part just moved, never in a lost file */
    if (freopen(cur, "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 0);
    part++;
    fprintf(stderr, "%s part %d\n", run_head[0] ? run_head : "run start ? version ? pid ?", part + 1);
    fprintf(stderr, "diag: the log passed %ld MB, %s\n", LOG_CAP >> 20, kept ? cut : "the part before is dropped");
}

typedef struct { char name[256]; long long size; time_t mtime; } LogFile;

void tvdiag_trim_logs(const char *home)
{
    char dir[600], path[900];
    snprintf(dir, sizeof dir, "%s/logs", home);
    DIR *d = opendir(dir);
    if (!d) return;
    LogFile files[128];
    int n = 0;
    long long total = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < 128) {
        if (e->d_name[0] == '.') continue;
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(files[n].name, sizeof files[n].name, "%s", e->d_name);
        files[n].size = st.st_size;
        files[n].mtime = st.st_mtime;
        total += st.st_size;
        n++;
    }
    closedir(d);
    while (total > LOGS_BUDGET && n > 0) {
        int old = 0;
        for (int i = 1; i < n; i++)
            if (files[i].mtime < files[old].mtime) old = i;
        snprintf(path, sizeof path, "%s/%s", dir, files[old].name);
        remove(path);
        total -= files[old].size;
        files[old] = files[--n];
    }
}

/* malloc's own view: in use, free inside the arenas, and mmapped blocks. mallinfo2 is looked up
 * at run time (glibc 2.33+, the C3 has 2.39), so a build against an older SDK libc still links. */
struct shrug_mallinfo2 { size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost; };

static int malloc_kb(long *used, long *freed, long *mapped)
{
    static struct shrug_mallinfo2 (*mi2)(void);
    static int looked;
    if (!looked) {
        looked = 1;
        *(void **)&mi2 = dlsym(RTLD_DEFAULT, "mallinfo2");
    }
    if (!mi2) return -1;
    struct shrug_mallinfo2 m = mi2();
    *used = (long)(m.uordblks / 1024);
    *freed = (long)(m.fordblks / 1024);
    *mapped = (long)(m.hblkhd / 1024);
    return 0;
}

static void beat(void *ud)
{
    (void)ud;
    char st[4096], mi[2048], when[32];
    long rss = -1, vsz = -1, threads = -1, avail = -1;
    if (!read_file("/proc/self/status", st, sizeof st)) {
        rss = status_kb(st, "VmRSS:");
        vsz = status_kb(st, "VmSize:");
        threads = status_kb(st, "Threads:");
    }
    long anon = status_kb(st, "RssAnon:"), m_used = -1, m_free = -1, m_map = -1;
    malloc_kb(&m_used, &m_free, &m_map);
    if (!read_file("/proc/meminfo", mi, sizeof mi)) avail = status_kb(mi, "MemAvailable:");
    unsigned long long ticks = cpu_ticks();
    Uint32 now = SDL_GetTicks();
    double cpu = -1;
    long hz = sysconf(_SC_CLK_TCK);
    if (last_at && now > last_at && hz > 0)
        cpu = 100.0 * (double)(ticks - last_ticks) / (double)hz / ((now - last_at) / 1000.0);
    last_ticks = ticks;
    last_at = now;
    Screen *top = nav_top();
    const char *page = top && top->def && top->def->name ? top->def->name : "-";
    utc_now(when, sizeof when);
    const PerfStats *pf = app_perf();
    int texts = 0;
    size_t text_b = 0;
    text_cache_stats(&texts, &text_b);
    EmotesMem em;
    emotes_mem(&em);
    SwStats sw;
    sw_stats(&sw);
    fprintf(stderr, "diag %s up %u s rss %ld kB vsz %ld kB threads %ld fds %d cpu %.1f %% sys %ld kB page %s log %ld kB "
            "anon %ld kB malloc %ld kB free %ld kB mmap %ld kB tex %zu kB img %zu kB text %zu kB layer %zu kB "
            "glyph %zu kB texts %d emo %zu kB pers %d sw %d/%d bridge %zu kB\n",
            when, now / 1000, rss, vsz, threads, count_fds(), cpu, avail, page, ftell(stderr) / 1024,
            anon, m_used, m_free, m_map, pf->tex_bytes >> 10, pf->img_bytes >> 10, pf->text_bytes >> 10,
            pf->layer_bytes >> 10, pf->glyph_bytes >> 10,   /* texture sizes beside malloc */
            texts, em.bytes >> 10, em.personal, sw.users, sw.sets_kept, bridge_mem_bytes() >> 10);
}

static void on_foreground(int ev, int on, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    char when[32];
    utc_now(when, sizeof when);
    fprintf(stderr, "diag fg %d %s\n", on ? 1 : 0, when);
}
#else
void tvdiag_trim_logs(const char *home) { (void)home; }
#endif

REGISTER_INIT(tvdiag_init, INIT_SERVICES + 95);
int tvdiag_init(void)
{
#ifndef SHRUG_DESKTOP
    /* the run's first line, written by app_run before any init */
    {
        char cur[600];
        snprintf(cur, sizeof cur, "%s/shrugtv.log", getenv("HOME") ? getenv("HOME") : "/tmp");
        FILE *f = fopen(cur, "r");
        if (f) {
            if (fgets(run_head, sizeof run_head, f)) run_head[strcspn(run_head, "\n")] = 0;
            fclose(f);
        }
    }
    app_every(CAP_PERIOD_MS, cap_log, NULL);
    char off[600];
    snprintf(off, sizeof off, "%sdiag_off", app_data_dir());
    if (access(off, F_OK) == 0) {
        fprintf(stderr, "diag: off (%s)\n", off);
        return 0;
    }
    last_ticks = cpu_ticks();
    last_at = SDL_GetTicks();
    app_every(DIAG_PERIOD_MS, beat, NULL);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
#endif
    return 0;
}
