/*
 * HTTP(S) through the TV's own libcurl (net.h, P07). Three things on top of a plain curl_easy_perform:
 *  - a priority gate with slots: up to NET_SLOTS requests run at once, a freed slot goes to the waiting request with
 *    the best NetPrio (FIFO within a priority), and images and background requests together hold at most all slots
 *    but one, so the page on screen finds a slot at once; playback (NETP_PLAY, NETP_PREFETCH) runs on top of the
 *    slots and never waits, and it has its own counter, so a running stream no longer takes a
 *    slot from the page. The LG C3 ships
 *    libcurl 8.7.1 with OpenSSL 3.2.3 ("threadsafe", measured over SSH 2026-12-08): OpenSSL
 *    1.1+ locks itself, libcurl only needs an easy handle that no two threads use at once (below) and
 *    CURLOPT_NOSIGNAL. A TLS library older than OpenSSL 1.1 needs locking callbacks the app does not install, so
 *    there the gate keeps one slot. SHRUG_NET_SLOTS=<n> sets the slots (1 = one request at a time),
 *    SHRUG_NET_PARALLEL=1 switches the gate off;
 *  - warm handles for every thread: a request takes a parked CURL easy handle from one
 *    process-wide pool and parks it again afterwards, preferring a handle that talked to the same host recently
 *    (curl_easy_reset keeps a handle's connection cache, its TLS sessions and its CA store, so that request skips the
 *    TCP and TLS handshakes). A handle keeps up to five connections (libcurl's default cache), so the pool remembers
 *    its last POOL_HOSTS hosts, not just the last one (with only the last host, 108 of 250 gql
 *    and 61 of 205 usher requests opened a new connection). Before, each thread had its own handle, and the
 *    short-lived threads (the bridge producer of every stream start, the past-broadcast and clip threads of home, the
 *    emote thread of every chat) began cold and threw the handle away at their end. A handle is owned by exactly one request between take and
 *    park, so no two threads ever use one at the same time (libcurl's only rule for easy handles across threads);
 *  - one CURLSH share for the DNS cache and the TLS sessions, so a new connection on any handle
 *    resumes the TLS session of an earlier one instead of a full handshake. libcurl takes the share's lock callbacks
 *    (a pthread mutex per lock_data) around every access, which is what makes the share thread-safe. Deliberately NOT
 *    shared: CURL_LOCK_DATA_CONNECT (a connection cache used by several threads is the risky part of libcurl and
 *    brings nothing over the pool) - connections stay owned by one handle as before. SHRUG_NET_SHARE=0 switches the
 *    share off; a libcurl without curl_share_* (resolved at run time) simply runs without it;
 *  - the record/replay hooks of the PC test build (netreplay.c, P00a);
 *  - a log line per request with its time: "net <ms> ms (gate <ms>) p<prio> <status>
 *    <host/path>[ +conn] ttfb <ms> <bytes> B" (time to the first byte and body size since), the
 *    URL shortened by net_log_url (query and signed paths stay out of the log). Pictures and
 *    background requests only when they took 1 s or more: they come by the hundred (one cold start, 2026-12-09: 144
 *    clip feed pages); playback from 3 s (a live segment of 2 s takes 2 s), on an HTTP error
 *    and when it opened a new connection (" +conn", the start segments and a lost warm handle);
 *  - net_request_cancel: a halted bridge aborts its downloads instead of letting them run into
 *    their 20 s timeout; an aborted one logs "curl 42" (progress callback) or "curl 23" (write callback);
 *  - HTTP/1.1 only: the TV's libcurl 8.7.1 crashed with SIGSEGV in Curl_multi_connchanged
 *    (libcurl.so.4+0x32fe0, last_crash.txt 2026-12-09). All six callers of that function hand it data->multi
 *    unchecked, and every one of them sits on an HTTP/2 path (SETTINGS/GOAWAY in on_frame_recv, the h2 switch and
 *    upgrade, the h2c upgrade in http.c); left alone, libcurl negotiates h2 by ALPN. HTTP/1.1 never reaches them.
 *    It costs nothing here: each handle has its own connection cache and runs one transfer at a time, so h2
 *    multiplexing never happened; keep-alive and TLS session reuse stay. The pool and the share do not change that:
 *    every request still sets CURLOPT_HTTP_VERSION 1.1 after the reset. sevenws.c does the same since
 * (a crash in the h2 path of curl_easy_recv);
 *  - the kind of every failure: net_classify turns the CURLcode and the status into a NetErr,
 *    kept per thread for net_last_error() and handed to the network status service (netstat.c), which tells offline
 *    from a slow server and announces the way back (EV_NET).
 */
#include "net.h"
#include "app.h"
#include "log.h"
#include "netstat.h"

#include <curl/curl.h>
#include <pthread.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The few libcurl functions the app needs, resolved at run time: the TV ships libcurl.so.4 (or .5 on newer models),
 * built against its own TLS library, so linking the SDK's libcurl could pick a version the TV does not have. The PC
 * test build takes the libcurl of Git for Windows the same way. */
#ifdef _WIN32
#include <windows.h>
static void *open_lib(const char *name) { return (void *)LoadLibraryA(name); }
static void *find(void *h, const char *name) { return (void *)GetProcAddress((HMODULE)h, name); }
static const char *open_error(void) { return "LoadLibrary failed (Git for Windows installed? else set SHRUG_CURL_DIR)"; }
#else
#include <dlfcn.h>
static void *open_lib(const char *name) { return dlopen(name, RTLD_NOW | RTLD_GLOBAL); }
static void *find(void *h, const char *name) { return dlsym(h, name); }
static const char *open_error(void) { return dlerror(); }
#endif

static struct {
    CURLcode (*global_init)(long);
    curl_version_info_data *(*version_info)(CURLversion);   /* optional */
    CURL *(*easy_init)(void);
    CURLcode (*easy_setopt)(CURL *, CURLoption, ...);
    CURLcode (*easy_perform)(CURL *);
    CURLcode (*easy_getinfo)(CURL *, CURLINFO, ...);
    void (*easy_cleanup)(CURL *);
    void (*easy_reset)(CURL *);
    struct curl_slist *(*slist_append)(struct curl_slist *, const char *);
    void (*slist_free_all)(struct curl_slist *);
    CURLSH *(*share_init)(void);                             /* optional, the share below */
    CURLSHcode (*share_setopt)(CURLSH *, CURLSHoption, ...);
} C;

static char ca_path[512];
static int ready;
static void *curl_lib;           /* the opened libcurl */

/* ---- the priority gate ---- */

/* Waiting requests form a list ordered by (prio, ticket); the first one that may run goes next. Tickets give FIFO
 * within a priority. */
typedef struct Waiter { struct Waiter *next; int prio; unsigned long ticket; int go; } Waiter;

/* What net_gate_enter handed out; net_gate_leave gives exactly that back (no thread-local state, so one thread may hold
 * several turns, and a change of the slot count in between cannot unbalance the counters). */
enum { TURN_NONE = 0, TURN_SLOT = 1, TURN_LOW = 2, TURN_PLAY = 3 };

#define NET_SLOTS 6                 /* like Android's 6 clip coroutines; 72 helix requests: 12.9 s -> 2.3 s on the TV */
#define LOW(prio) ((prio) >= NETP_IMAGE)

static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static Waiter *gate_queue;
static int gate_busy, gate_low;     /* requests in flight on the slots, of them images/background */
static int gate_play;               /* playback in flight on top of the slots */
static int gate_slots = 1;          /* until net_init has seen the library */
static unsigned long gate_tickets;
static int parallel = -1;           /* -1 = not read yet */

static int gate_parallel(void)
{
    if (parallel < 0) {
        const char *p = getenv("SHRUG_NET_PARALLEL");
        parallel = p && *p == '1';
    }
    return parallel;
}

static int may_run(int prio)        /* gate_lock held */
{
    if (gate_busy >= gate_slots) return 0;
    return !LOW(prio) || gate_slots == 1 || gate_low < gate_slots - 1;
}

/* Hands free slots to the waiters in order (gate_lock held). A low waiter that may not run (the last slot is kept for
 * the others) is skipped, so a VISIBLE request behind it still goes. The turn is
 * handed over directly: nobody arriving meanwhile can overtake a waiter. */
static void admit(void)
{
    int woke = 0;
    for (Waiter **pp = &gate_queue; *pp && gate_busy < gate_slots;) {
        Waiter *w = *pp;
        if (!may_run(w->prio)) { pp = &w->next; continue; }
        *pp = w->next;
        gate_busy++;
        gate_low += LOW(w->prio);
        w->go = 1;
        woke = 1;
    }
    if (woke) pthread_cond_broadcast(&gate_cond);
}

/* Test hooks (tests/test_net.c) and the internal pair around every real request. Not part of net.h. Returns the turn
 * that net_gate_leave must get back. */
int net_gate_enter(NetPrio prio)
{
    if (gate_parallel()) return TURN_NONE;
    int low = LOW((int)prio);
    pthread_mutex_lock(&gate_lock);
    /* Playback never waits: two start segments of a prepared stream waited 133 ms behind the
     * page's requests on the C3. Bridge requests are few (START_SEGMENTS per slot at a start, one at a time after),
     * so they run on top of the slots. They count in gate_play, not gate_busy: before, a
     * segment in flight took a slot from the page although it never waited for one. Not with one slot: there the
     * gate is what keeps an old TLS library to one request at a time */
    if ((int)prio <= NETP_PREFETCH && gate_slots > 1) {
        gate_play++;
        pthread_mutex_unlock(&gate_lock);
        return TURN_PLAY;
    }
    if (!gate_queue && may_run((int)prio)) {
        gate_busy++;
        gate_low += low;
        pthread_mutex_unlock(&gate_lock);
        return low ? TURN_LOW : TURN_SLOT;
    }
    Waiter me;
    memset(&me, 0, sizeof me);
    me.prio = (int)prio;
    me.ticket = gate_tickets++;
    Waiter **pp = &gate_queue;
    while (*pp && ((*pp)->prio < me.prio || ((*pp)->prio == me.prio && (*pp)->ticket < me.ticket))) pp = &(*pp)->next;
    me.next = *pp;
    *pp = &me;
    admit();                        /* a free slot behind a waiter that may not run (a full low share) */
    while (!me.go) pthread_cond_wait(&gate_cond, &gate_lock);
    pthread_mutex_unlock(&gate_lock);
    return low ? TURN_LOW : TURN_SLOT;
}

void net_gate_leave(int turn)
{
    if (turn == TURN_NONE) return;
    pthread_mutex_lock(&gate_lock);
    if (turn == TURN_PLAY) {
        if (gate_play > 0) gate_play--;
    } else {
        if (gate_busy > 0) gate_busy--;
        if (turn == TURN_LOW && gate_low > 0) gate_low--;
        admit();
    }
    pthread_mutex_unlock(&gate_lock);
}

/* Test hook: requests in flight on the slots and on top of them (playback). */
void net_gate_counts(int *busy, int *play)
{
    pthread_mutex_lock(&gate_lock);
    if (busy) *busy = gate_busy;
    if (play) *play = gate_play;
    pthread_mutex_unlock(&gate_lock);
}

/* Test hook: the number of slots (net_init sets it from the library). */
void net_gate_slots(int n)
{
    pthread_mutex_lock(&gate_lock);
    gate_slots = n < 1 ? 1 : n > 32 ? 32 : n;
    admit();
    pthread_mutex_unlock(&gate_lock);
}

/* Parallel TLS is safe unless the TLS library is OpenSSL older than 1.1 (needs locking callbacks; libcurl does not set
 * them, the app does not either). ssl e.g. "OpenSSL/3.2.3", "OpenSSL/1.0.2k", "Schannel", "OpenSSL/3.1.4 (Schannel)". */
int net_tls_parallel_ok(const char *ssl)
{
    if (!ssl) return 1;
    if (strncmp(ssl, "OpenSSL/", 8)) return 1;
    int major = atoi(ssl + 8);
    const char *dot = strchr(ssl + 8, '.');
    int minor = dot ? atoi(dot + 1) : 0;
    return major > 1 || (major == 1 && minor >= 1);
}

int net_gate_waiting(void)
{
    pthread_mutex_lock(&gate_lock);
    int n = 0;
    for (Waiter *w = gate_queue; w; w = w->next) n++;
    pthread_mutex_unlock(&gate_lock);
    return n;
}

/* ---- warm handles: one pool for all threads ---- */

/* Parked handles, oldest first. A handle in here belongs to nobody; net_pool_take hands it to exactly one caller, who
 * parks it again with net_pool_put when its request is over. With the gate at most gate_slots requests run plus the
 * playback on top, so the pool rarely holds more handles than that; POOL_MAX caps it (SHRUG_NET_PARALLEL=1, and the
 * ~15 hosts of a session: 10 was fewer than that).
 * Each handle remembers the last POOL_HOSTS hosts it talked to, newest first: libcurl keeps up to
 * five connections per handle, so a handle that went from gql to an image host still holds its gql connection. While a
 * handle is out, its host list waits in `lent` and goes back with it.
 * Playback handles are kept (review): a handle parked by a NETP_PLAY/NETP_PREFETCH request less than
 * POOL_KEEP_MS ago (the bridge fetches a playlist or a segment every 1-2 s) is never taken for another host and never
 * evicted while another handle can go. Without that, the image and emote threads park their handles every few
 * milliseconds, so the stream's handle was always the oldest, the first request to cdn.7tv.app or betterttv took it,
 * and the next segment opened a new connection to the edge. */
enum { POOL_MAX = 16, POOL_HOSTS = 4, LENT_MAX = 48, HOST_MAX = 96, POOL_KEEP_MS = 10000 };
typedef struct { void *h; char host[POOL_HOSTS][HOST_MAX]; int play; unsigned long long at; } Parked;
typedef struct { void *h; char host[POOL_HOSTS][HOST_MAX]; } Lent;
static unsigned long long mono_us(void);
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static Parked pool[POOL_MAX];
static int pool_n;
static Lent lent[LENT_MAX];         /* host lists of the handles out on a request; h NULL = free */

/* "scheme://host[:port]" of url, lower-cased (the key of a handle's warm connection); "" when there is none. Test hook
 * (tests/test_net.c), not in net.h. */
void net_host_key(const char *url, char *out, size_t n)
{
    if (!n) return;
    out[0] = 0;
    const char *s = url ? strstr(url, "://") : NULL;
    if (!s) return;
    size_t len = (size_t)(s - url) + 3 + strcspn(s + 3, "/?#");
    if (len >= n) len = n - 1;
    for (size_t i = 0; i < len; i++) {
        char ch = url[i];
        out[i] = ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
    }
    out[len] = 0;
}

static int pool_kept(const Parked *p, unsigned long long now)    /* pool_lock held */
{
    return p->play && now - p->at < (unsigned long long)POOL_KEEP_MS * 1000ULL;
}

/* How recently p talked to host: 0 = its last request, POOL_HOSTS-1 = the oldest one remembered; -1 = not at all. */
static int host_rank(const Parked *p, const char *host)       /* pool_lock held */
{
    for (int k = 0; k < POOL_HOSTS && p->host[k][0]; k++)
        if (!strcmp(p->host[k], host)) return k;
    return -1;
}

/* The parked handle for host: the one that talked to host most recently (rank, then the newest parked), else the
 * oldest one that is not a kept playback handle (its connections are the coldest, the newer ones stay for their hosts;
 * a handle with a warm CA store still beats a new one); NULL = none may be taken, the caller makes a new handle. A kept
 * playback handle only goes to the host of its last request. host NULL takes any, oldest first. Test hook, not in
 * net.h. */
void *net_pool_take(const char *host)
{
    unsigned long long now = mono_us();
    pthread_mutex_lock(&pool_lock);
    int pick = -1, best = POOL_HOSTS;
    for (int i = pool_n - 1; host && host[0] && i >= 0; i--) {
        int r = host_rank(&pool[i], host);
        if (r < 0 || r >= best || (r > 0 && pool_kept(&pool[i], now))) continue;
        pick = i;
        best = r;
    }
    for (int i = 0; i < pool_n && pick < 0; i++)
        if (!host || !pool_kept(&pool[i], now)) pick = i;
    void *h = NULL;
    if (pick >= 0) {
        h = pool[pick].h;
        int l = 0, free_l = -1;     /* an entry the handle left behind (never parked again), else a free one */
        for (; l < LENT_MAX && lent[l].h != h; l++)
            if (!lent[l].h && free_l < 0) free_l = l;
        if (l == LENT_MAX) l = free_l;
        if (l >= 0) {               /* none free: the handle starts a new list when it is parked */
            lent[l].h = h;
            memcpy(lent[l].host, pool[pick].host, sizeof lent[l].host);
        }
        memmove(&pool[pick], &pool[pick + 1], sizeof pool[0] * (size_t)(pool_n - pick - 1));
        pool_n--;
    }
    pthread_mutex_unlock(&pool_lock);
    return h;
}

/* Parks h as the newest handle, host first in its list; play = its request was NETP_PLAY or NETP_PREFETCH. Returns the
 * handle the caller must clean up when the pool is full (the oldest one that is not a kept playback handle, else the
 * oldest), else NULL. Test hook, not in net.h. */
void *net_pool_put(void *h, const char *host, int play)
{
    if (!h) return NULL;
    void *evict = NULL;
    unsigned long long now = mono_us();
    pthread_mutex_lock(&pool_lock);
    if (pool_n == POOL_MAX) {
        int e = 0;
        while (e < pool_n && pool_kept(&pool[e], now)) e++;
        if (e == pool_n) e = 0;
        evict = pool[e].h;
        memmove(&pool[e], &pool[e + 1], sizeof pool[0] * (size_t)(pool_n - e - 1));
        pool_n--;
    }
    Parked *p = &pool[pool_n];
    memset(p->host, 0, sizeof p->host);
    for (int l = 0; l < LENT_MAX; l++)
        if (lent[l].h == h) {
            memcpy(p->host, lent[l].host, sizeof p->host);
            lent[l].h = NULL;
            break;
        }
    /* host to the front: drop it where it stood (or the oldest), shift the newer ones down */
    const char *key = host ? host : "";
    int at = POOL_HOSTS - 1;
    for (int k = 0; k < POOL_HOSTS; k++)
        if (!strcmp(p->host[k], key) || !p->host[k][0]) { at = k; break; }
    memmove(p->host[1], p->host[0], sizeof p->host[0] * (size_t)at);
    snprintf(p->host[0], sizeof p->host[0], "%s", key);
    p->h = h;
    p->play = play;
    p->at = now;
    pool_n++;
    pthread_mutex_unlock(&pool_lock);
    return evict;
}

int net_pool_size(void)             /* test hook */
{
    pthread_mutex_lock(&pool_lock);
    int n = pool_n;
    pthread_mutex_unlock(&pool_lock);
    return n;
}

/* ---- the share: DNS cache and TLS sessions ---- */

static CURLSH *share;               /* set once in net_init before the first request, never freed */
static pthread_mutex_t share_locks[16] = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
};

/* libcurl locks one lock_data at a time and never the same one twice (non-recursive mutexes are enough); the access
 * mode is ignored, a plain mutex serialises readers too. lock_data outside the table shares mutex 0. */
static pthread_mutex_t *share_mutex(curl_lock_data d)
{
    unsigned i = (unsigned)d;
    return &share_locks[i < 16 ? i : 0];
}

static void share_lock(CURL *h, curl_lock_data d, curl_lock_access a, void *u)
{
    (void)h; (void)a; (void)u;
    pthread_mutex_lock(share_mutex(d));
}

static void share_unlock(CURL *h, curl_lock_data d, void *u)
{
    (void)h; (void)u;
    pthread_mutex_unlock(share_mutex(d));
}

static void share_make(void)
{
    const char *env = getenv("SHRUG_NET_SHARE");
    if (env && *env == '0') { fprintf(stderr, "net: SHRUG_NET_SHARE=0, no shared DNS/TLS cache\n"); return; }
    if (!C.share_init || !C.share_setopt) return;
    CURLSH *sh = C.share_init();
    if (!sh) return;
    /* the lock callbacks first: libcurl uses them from the first shared item on */
    if (C.share_setopt(sh, CURLSHOPT_LOCKFUNC, share_lock) != CURLSHE_OK ||
        C.share_setopt(sh, CURLSHOPT_UNLOCKFUNC, share_unlock) != CURLSHE_OK ||
        C.share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS) != CURLSHE_OK) {
        fprintf(stderr, "net: share refused, running without it\n");
        return;                     /* leaks one empty share once; never attached to a handle */
    }
    int ssl = C.share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION) == CURLSHE_OK;
    /* no CURL_LOCK_DATA_CONNECT: connections stay per handle (see the top) */
    share = sh;
    fprintf(stderr, "net: shared DNS cache%s\n", ssl ? " and TLS sessions" : " (TLS sessions refused)");
}

/* Windows: where the DLLs lie, libcurl and all it needs as well as mpv's */
static void dll_dir(void)
{
#ifdef _WIN32
    const char *dir = getenv("SHRUG_CURL_DIR");
#ifdef SHRUG_WINDOWS
    /* shipped beside the program, with everything it needs */
    char own[700];
    DWORD k = GetModuleFileNameA(NULL, own, sizeof own - 8);
    while (k && own[k - 1] != '\\') k--;
    strcpy(own + k, "lib");
    if (!dir) dir = own;
#endif
    SetDllDirectoryA(dir ? dir : "C:\\Program Files\\Git\\mingw64\\bin");
#endif
}

int net_init(const char *ca_file)
{
    dll_dir();
#ifdef _WIN32
    static const char *names[] = { "libcurl-4.dll", "libcurl.dll", NULL };
#else
    static const char *names[] = { "libcurl.so.4", "libcurl.so.5", "libcurl.so", NULL };
#endif
    void *h = NULL;
    for (int i = 0; names[i] && !h; i++) h = open_lib(names[i]);
    if (!h) {
        fprintf(stderr, "net: no libcurl: %s\n", open_error());
        return -1;
    }
#define SYM(field, name) if (!(*(void **)&C.field = find(h, name))) { fprintf(stderr, "net: %s missing\n", name); return -1; }
    SYM(global_init, "curl_global_init");
    SYM(easy_init, "curl_easy_init");
    SYM(easy_setopt, "curl_easy_setopt");
    SYM(easy_perform, "curl_easy_perform");
    SYM(easy_getinfo, "curl_easy_getinfo");
    SYM(easy_cleanup, "curl_easy_cleanup");
    SYM(easy_reset, "curl_easy_reset");
    SYM(slist_append, "curl_slist_append");
    SYM(slist_free_all, "curl_slist_free_all");
#undef SYM
    *(void **)&C.version_info = find(h, "curl_version_info");
    *(void **)&C.share_init = find(h, "curl_share_init");
    *(void **)&C.share_setopt = find(h, "curl_share_setopt");
    curl_lib = h;
    C.global_init(CURL_GLOBAL_ALL);
    if (ca_file) snprintf(ca_path, sizeof ca_path, "%s", ca_file);
    share_make();
    const curl_version_info_data *v = C.version_info ? C.version_info(CURLVERSION_NOW) : NULL;
    const char *ssl = v ? v->ssl_version : NULL;
    int slots = net_tls_parallel_ok(ssl) ? NET_SLOTS : 1;
    const char *env = getenv("SHRUG_NET_SLOTS");
    if (env && atoi(env) > 0) slots = atoi(env);
    net_gate_slots(slots);
    if (gate_parallel()) fprintf(stderr, "net: SHRUG_NET_PARALLEL=1, requests run in parallel (experiment)\n");
    fprintf(stderr, "net: libcurl %s, %s%s, %d request(s) at a time\n", v ? v->version : "?", ssl ? ssl : "no TLS",
            v && (v->features & CURL_VERSION_THREADSAFE) ? ", threadsafe" : "", gate_slots);
    ready = 1;
    return 0;
}

/* Opening libcurl reads a dozen DLLs, OpenSSL among them: up to 0.2 s of a cold start on Windows during which no window
 * could come up. starting is under start_lock. */
static pthread_mutex_t start_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t start_cond = PTHREAD_COND_INITIALIZER;
static int starting;

static unsigned ms_since(unsigned long long t0);

static void *start_thread(void *ca)
{
    unsigned long long t0 = mono_us();
    net_init(ca);
    fprintf(stderr, "net: ready in %u ms\n", ms_since(t0));
    free(ca);
    pthread_mutex_lock(&start_lock);
    starting = 0;
    pthread_cond_broadcast(&start_cond);
    pthread_mutex_unlock(&start_lock);
    return NULL;
}

void net_start(const char *ca_file)
{
    dll_dir();                      /* before anybody else looks for a DLL (mpv) */
    char *ca = strdup(ca_file ? ca_file : "");
    pthread_t t;
    starting = 1;
    if (ca && !pthread_create(&t, NULL, start_thread, ca)) { pthread_detach(t); return; }
    starting = 0;
    free(ca);
    net_init(ca_file);
}

static void started(void)
{
    pthread_mutex_lock(&start_lock);
    while (starting) pthread_cond_wait(&start_cond, &start_lock);
    pthread_mutex_unlock(&start_lock);
}

typedef int (*Take)(void *ud, const char *p, size_t n);
typedef struct {
    Buf *b;
    long max;
    int over;
    const volatile int *cancel;
    size_t cap;
    Take take;              /* net_request_stream */
    void *ud;
    CURL *c;
    size_t taken;
} Sink;

static size_t on_data(char *p, size_t size, size_t n, void *user)
{
    Sink *s = user;
    Buf *b = s->b;
    size_t add = size * n;
    if (s->cancel && *s->cancel) return 0;   /* net_request_cancel: ends with CURLE_WRITE_ERROR */
    if (s->take) {
        long status = 0;
        C.easy_getinfo(s->c, CURLINFO_RESPONSE_CODE, &status);
        if (status == 200) {
            s->over = s->taken + add > (size_t)s->max;
            if (s->over || s->take(s->ud, p, add)) return 0;
            s->taken += add;
            return add;
        }
    }
    if (b->len + add > (size_t)s->max) {
        s->over = 1;
        return 0;                   /* curl ends the transfer with CURLE_WRITE_ERROR */
    }
    if (b->len + add >= s->cap) {
        /* half as much again: grown by every block of 16 KB, an answer of 16 MB was copied for 2 s on Windows */
        size_t cap = b->len + add + (b->len + add) / 2 + 1;
        char *grown = realloc(b->data, cap);
        if (!grown) return 0;
        b->data = grown;
        s->cap = cap;
    }
    memcpy(b->data + b->len, p, add);
    b->len += add;
    b->data[b->len] = 0;
    return add;
}

/* How long a 429 asks to wait, in seconds from now: "Ratelimit-Reset: <unix time>" (Helix) or
 * "Retry-After: <seconds>"; 0 = any other header line. Test hook, not in net.h. */
long net_wait_header(const char *line, size_t n, long long now_s)
{
    static const char *const names[] = { "ratelimit-reset:", "retry-after:" };
    for (int i = 0; i < 2; i++) {
        size_t l = strlen(names[i]), k = 0;
        while (k < l && k < n && (line[k] | (line[k] >= 'A' && line[k] <= 'Z' ? 32 : 0)) == names[i][k]) k++;
        if (k < l) continue;
        while (k < n && line[k] == ' ') k++;
        long long v = -1;
        for (; k < n && line[k] >= '0' && line[k] <= '9' && v < 100000000000LL; k++) v = (v < 0 ? 0 : v) * 10 + (line[k] - '0');
        if (v < 0) return 0;
        if (i == 0) v -= now_s;
        return v < 1 ? 1 : v > 3600 ? 3600 : (long)v;
    }
    return 0;
}

static size_t on_header(char *p, size_t size, size_t n, void *user)
{
    if (size * n > 12 && (*p | 32) == 'r') {
        long s = net_wait_header(p, size * n, (long long)time(NULL));
        if (s) ((Sink *)user)->b->wait_s = s;
    }
    return size * n;
}

/* net_request_cancel: libcurl asks about once a second while it waits, and on every block;
 * nonzero ends the transfer (CURLE_ABORTED_BY_CALLBACK). libcurl 7.32 and later (the older PROGRESSFUNCTION is
 * deprecated); without it the write callback still ends the transfer at the next block. */
static int on_progress(void *user, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    const Sink *s = user;
    return s->cancel && *s->cancel;
}

/* connect_s / total_ms: the legacy form keeps 0.6.x's 10 s connect + 20 s total (the frozen bridge path depends on
 * it); net_request_ex uses timeout_ms for both. */
enum { NET_LOG_SLOW_MS = 1000, NET_LOG_SLOW_PLAY_MS = 3000 };   /* a live segment of 2 s takes 2 s: normal */

/* a monotonic clock of its own: net.c also runs in tests that link no SDL */
static unsigned long long mono_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (unsigned long long)(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ULL + (unsigned long long)ts.tv_nsec / 1000ULL;
#endif
}

static unsigned ms_since(unsigned long long t0) { return (unsigned)((mono_us() - t0) / 1000); }

void net_log_url(const char *url, char *out, size_t n)
{
    if (!n) return;
    const char *s = url ? strstr(url, "://") : NULL;
    s = s ? s + 3 : url ? url : "";
    size_t len = strcspn(s, "?#");
    if (len > 60) len = 60;
    if (len >= n) len = n - 1;
    memcpy(out, s, len);
    out[len] = 0;
}

/* " +conn" at the end: the request opened a new connection (TCP, and TLS unless the share resumed a session); without
 * it a warm connection of the pooled handle carried it. tvdiag.py's pattern ends at the URL.
 * Playback requests that opened a connection are always logged, however fast: the stream start and a handle lost
 * from the pool show up only there (a start opens two or three, a running stream none). */
/* " ttfb <ms> <bytes> B" at the very end: the time to the first byte of the answer (connect, TLS
 * and the server's think time; the rest of total_ms is the transfer) and the body size, so a slow request shows whether
 * it waited for the server or for the bytes. Test hook net_format_request, not in net.h. */
void net_format_request(char *out, size_t n, const char *url, int prio, unsigned gate_ms, unsigned total_ms,
                        long status, int rc, long conns, unsigned ttfb_ms, size_t bytes)
{
    char u[64];
    net_log_url(url, u, sizeof u);
    const char *c = conns > 0 ? " +conn" : "";
    if (rc) snprintf(out, n, "net %u ms (gate %u) p%d curl %d %s%s ttfb %u %lu B", total_ms, gate_ms, prio, rc, u, c,
                     ttfb_ms, (unsigned long)bytes);
    else snprintf(out, n, "net %u ms (gate %u) p%d %ld %s%s ttfb %u %lu B", total_ms, gate_ms, prio, status, u, c,
                  ttfb_ms, (unsigned long)bytes);
}

static void log_request(const char *url, int prio, unsigned gate_ms, unsigned total_ms, long status, int rc,
                        long conns, unsigned ttfb_ms, size_t bytes)
{
    int quiet = prio == NETP_IMAGE || prio == NETP_BACKGROUND || (prio == NETP_PLAY && conns <= 0);
    if (prio == NETP_PLAY && status >= 400) quiet = 0;
    if (quiet && total_ms < (prio == NETP_PLAY ? NET_LOG_SLOW_PLAY_MS : NET_LOG_SLOW_MS)) {
        /* the diagnostic log: a failed quiet request (picture, background) at debug, every
         * request at trace; the same line, the URL shortened as always */
        int failed = rc != 0 || status >= 400 || status == 0;
        int lv = failed ? LOG_DEBUG : LOG_TRACE;
        if (!LOG_ON(LA_NET, lv)) return;
        char line[200];
        net_format_request(line, sizeof line, url, prio, gate_ms, total_ms, status, rc, conns, ttfb_ms, bytes);
        log_area(LA_NET, lv, "%s", line);
        return;
    }
    char line[200];
    net_format_request(line, sizeof line, url, prio, gate_ms, total_ms, status, rc, conns, ttfb_ms, bytes);
    fprintf(stderr, "%s\n", line);
}

/* CURLINFO_STARTTRANSFER_TIME_T (libcurl 7.61, microseconds), else the older double in seconds; 0 = unknown. */
static unsigned ttfb_of(CURL *c)
{
    curl_off_t us = 0;
    if (C.easy_getinfo(c, CURLINFO_STARTTRANSFER_TIME_T, &us) == CURLE_OK && us > 0) return (unsigned)(us / 1000);
    double s = 0;
    if (C.easy_getinfo(c, CURLINFO_STARTTRANSFER_TIME, &s) == CURLE_OK && s > 0) return (unsigned)(s * 1000.0);
    return 0;
}

/* CURLcode values (curl.h names in the comments) instead of the enum names: older headers lack a few of them */
NetErr net_classify(int rc, long status)
{
    switch (rc) {
    case 0:
        return status >= 500 ? NETE_SERVER : status >= 400 ? NETE_HTTP : status > 0 ? NETE_OK : NETE_OTHER;
    case 5: case 6: return NETE_DNS;                        /* COULDNT_RESOLVE_PROXY, COULDNT_RESOLVE_HOST */
    case 7: return NETE_OFFLINE;                            /* COULDNT_CONNECT */
    case 28: return NETE_TIMEOUT;                           /* OPERATION_TIMEDOUT */
    case 16: case 18: case 52: case 55: case 56: return NETE_UNSTABLE;   /* HTTP2, PARTIAL_FILE, GOT_NOTHING, SEND/RECV */
    case 35: case 51: case 58: case 59: case 60: case 77: case 83: return NETE_TLS;   /* SSL_*, PEER_FAILED_VERIFICATION */
    case 42: return NETE_CANCEL;                            /* ABORTED_BY_CALLBACK */
    default: return NETE_OTHER;
    }
}

const char *net_err_name(NetErr e)
{
    static const char *const n[] = { "ok", "offline", "dns", "timeout", "unstable", "tls", "http", "server", "cancel",
                                     "other" };
    return (unsigned)e < sizeof n / sizeof n[0] ? n[e] : "?";
}

static _Thread_local NetErr t_last;
NetErr net_last_error(void) { return t_last; }
void net_clear_error(void) { t_last = NETE_OK; }

/* netreplay.c: the kind a request without a recording stands for (a scenario folder that does not exist simulates a
 * network outage: "offline", "dns", "timeout" by its name; a miss in a real recording is NETE_OTHER) */
NetErr netreplay_miss_kind(void);

/* every way out of perform: remember the kind and tell the status service (epoch: netstat_epoch() at the start) */
static int ended(int ret, NetErr k, unsigned epoch)
{
    t_last = k;
    netstat_report(k, epoch);
    return ret;
}

/* Where a redirect may lead: a request that began on https stays there; one on http (a playlist proxy in the home
 * network, proxy.c) may go to either, never to ftp, which libcurl would allow. Test hook, not in
 * net.h. */
const char *net_redirects(const char *url) { return strncmp(url, "http:", 5) ? "https" : "http,https"; }

static int perform(const char *url, const NetOpts *o, long connect_ms, long total_ms, const volatile int *cancel,
                   Take take, void *ud, Buf *out)
{
    memset(out, 0, sizeof *out);
    unsigned epoch = netstat_epoch();
    /* PC test mode (netreplay.c): answer from a recording without touching the network or the gate */
    if (netreplay_lookup(url, o, out)) {
        if (take && out->status == 200) {
            take(ud, out->data, out->len);
            out->len = 0;
        }
        return out->status ? ended(0, net_classify(0, out->status), epoch) : ended(-1, netreplay_miss_kind(), epoch);
    }
    started();
    if (!ready) {
        out->data = calloc(1, 1);
        t_last = NETE_OTHER;
        return -1;
    }
    if (cancel && *cancel) {
        out->data = calloc(1, 1);
        t_last = NETE_CANCEL;
        return -1;
    }
    unsigned long long t_gate = mono_us();
    int turn = net_gate_enter(o->prio);
    unsigned gate_ms = ms_since(t_gate);
    if (cancel && *cancel) {        /* aborted while it waited for its turn: the slot goes on at once */
        net_gate_leave(turn);
        out->data = calloc(1, 1);
        t_last = NETE_CANCEL;
        return -1;
    }
    unsigned long long t_req = mono_us();
    char host[HOST_MAX];
    net_host_key(url, host, sizeof host);
    CURL *c = net_pool_take(host);  /* parked handles are reset; a new one is clean */
    if (!c) c = C.easy_init();
    if (!c) {
        net_gate_leave(turn);
        out->data = calloc(1, 1);
        t_last = NETE_OTHER;
        return -1;
    }
    struct curl_slist *list = NULL;
    for (int i = 0; o->headers && o->headers[i]; i++) list = C.slist_append(list, o->headers[i]);
    Sink sink = { out, o->max_bytes > 0 ? o->max_bytes : NET_MAX_BYTES, 0, cancel, 0, take, ud, c, 0 };
    /* again on every request: attaching restores the share's TLS session count that the reset set back */
    if (share) C.easy_setopt(c, CURLOPT_SHARE, share);
    C.easy_setopt(c, CURLOPT_URL, url);
    C.easy_setopt(c, CURLOPT_USERAGENT, "ShrugTV-webOS/0.3");
    C.easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    C.easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    C.easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    C.easy_setopt(c, CURLOPT_HEADERDATA, &sink);
    C.easy_setopt(c, CURLOPT_FOLLOWLOCATION, o->no_redirect ? 0L : 1L);
    /* by number, older headers lack the first: CURLOPT_REDIR_PROTOCOLS_STR (libcurl 7.85), else the bit mask
     * CURLOPT_REDIR_PROTOCOLS (http 1, https 2) */
    const char *redir = net_redirects(url);
    if (C.easy_setopt(c, (CURLoption)10319, redir) != CURLE_OK)
        C.easy_setopt(c, (CURLoption)182, redir[4] == 's' ? 2L : 3L);
    C.easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, connect_ms);
    C.easy_setopt(c, CURLOPT_TIMEOUT_MS, total_ms);
    C.easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    C.easy_setopt(c, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);   /* no h2 path of 8.7.1, see the top */
    C.easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    if (ca_path[0]) C.easy_setopt(c, CURLOPT_CAINFO, ca_path);
    if (cancel) {
        /* the reset of the next request switches the callback off again */
        if (C.easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress) == CURLE_OK) {
            C.easy_setopt(c, CURLOPT_XFERINFODATA, &sink);
            C.easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        }
    }
    if (list) C.easy_setopt(c, CURLOPT_HTTPHEADER, list);
    if (o->body) C.easy_setopt(c, CURLOPT_POSTFIELDS, o->body);
    else if (o->method && !strcmp(o->method, "POST")) C.easy_setopt(c, CURLOPT_POSTFIELDS, "");
    if (o->method && strcmp(o->method, "GET") && strcmp(o->method, "POST"))
        C.easy_setopt(c, CURLOPT_CUSTOMREQUEST, o->method);
    else if (o->method && !strcmp(o->method, "GET") && o->body)
        C.easy_setopt(c, CURLOPT_CUSTOMREQUEST, "GET");
    CURLcode rc = C.easy_perform(c);
    long conns = 0;
    C.easy_getinfo(c, CURLINFO_RESPONSE_CODE, &out->status);
    C.easy_getinfo(c, CURLINFO_NUM_CONNECTS, &conns);
    unsigned ttfb_ms = ttfb_of(c);
    /* The parked handle must not keep pointers into this call: the header list, the sink on this stack (write and
     * progress data) and o->body. curl_easy_reset drops every option but keeps the connection cache and the TLS
     * sessions, so the next request still reuses its connection. The share stays attached
     * (it is no option). Parked before the gate opens, so the next request already finds it. */
    C.easy_reset(c);
    void *evict = net_pool_put(c, host, o->prio == NETP_PLAY || o->prio == NETP_PREFETCH);
    net_gate_leave(turn);
    if (evict) C.easy_cleanup((CURL *)evict);
    log_request(url, (int)o->prio, gate_ms, ms_since(t_req), out->status, (int)rc, conns, ttfb_ms, out->len + sink.taken);
    if (list) C.slist_free_all(list);
    app_perf_add(&app_perf_mut()->net_requests, 1);
    char *fit = out->data ? realloc(out->data, out->len + 1) : calloc(1, 1);
    if (fit) out->data = fit;
    if (sink.over) {
        char u[64];
        net_log_url(url, u, sizeof u);
        fprintf(stderr, "net: %s -> more than %ld bytes\n", u, sink.max);
        netstat_report(NETE_OK, epoch);   /* an answer came: the network works */
        t_last = NETE_OTHER;
        return -1;
    }
    if (rc != CURLE_OK) {
        if (cancel && *cancel) {    /* aborted: no answer counts, and it says nothing about the network */
            out->status = 0;
            t_last = NETE_CANCEL;
            return -1;
        }
        return ended(-1, net_classify((int)rc, 0), epoch);   /* log_request wrote it */
    }
    if (!sink.taken) netreplay_store(url, o, out);
    return ended(0, net_classify(0, out->status), epoch);
}

int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    NetOpts d;
    memset(&d, 0, sizeof d);
    d.prio = NETP_VISIBLE;
    if (!o) o = &d;
    long t = o->timeout_ms > 0 ? o->timeout_ms : 10000;
    return perform(url, o, t, t, NULL, NULL, NULL, out);
}

int net_request_cancel(const char *url, const NetOpts *o, const volatile int *cancel, Buf *out)
{
    return net_request_stream(url, o, cancel, NULL, NULL, out);
}

int net_request_stream(const char *url, const NetOpts *o, const volatile int *cancel, Take take, void *ud, Buf *out)
{
    NetOpts d;
    memset(&d, 0, sizeof d);
    d.prio = NETP_VISIBLE;
    if (!o) o = &d;
    long t = o->timeout_ms > 0 ? o->timeout_ms : 10000;
    return perform(url, o, t, t, cancel, take, ud, out);
}

int net_request(const char *url, const char *const *headers, const char *body, Buf *out)
{
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    o.headers = headers;
    o.body = body;
    return perform(url, &o, 10000, 20000, NULL, NULL, NULL, out);
}

/* Raw connections over the same libcurl (sevenws.c, P36; not part of net.h): a libcurl function by name, NULL
 * before net_init or when the library lacks it; and the CA bundle of net_init. */
void *net_curl_fn(const char *name) { started(); return curl_lib && name ? find(curl_lib, name) : NULL; }
const char *net_ca_path(void) { started(); return ca_path; }

void buf_free(Buf *b)
{
    free(b->data);
    memset(b, 0, sizeof *b);
}

void net_escape(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *s && o + 4 < n; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch)) {
            out[o++] = (char)ch;
        } else {
            out[o++] = '%';
            out[o++] = hex[ch >> 4];
            out[o++] = hex[ch & 15];
        }
    }
    out[o] = 0;
}
