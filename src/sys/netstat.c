/*
 * The network status service (netstat.h). Before, a failed request was just -1: a page said
 * "Twitch is not reachable" for a missing network, a dead DNS and a slow server alike, and nothing noticed when the
 * network came back, so the page stayed on its error until the user pressed "Try again" (home) or went away and back.
 *
 * Inputs: netstat_report() from every request (net.c) and netstat_link() from the platform. The decision:
 *  - an answer (any status), a TLS failure: the network works -> online;
 *  - the platform says the link is down -> offline at once;
 *  - no route / connection refused (curl 7), no DNS (curl 5, 6), a timeout or a broken line: maybe one host (a third
 *    party, the picture CDN, the user's proxy), maybe the network; the probe asks Twitch at once and decides.
 * The probe is one small GET (id.twitch.tv/oauth2/validate without a token: a 401 of a few bytes, no secret sent) on
 * its own thread, only while offline or in doubt: after 2, 4, 8, 15, 15 ... s, at once when the link comes back.
 * The thread sleeps on a condition otherwise, so a working network costs one atomic load per request.
 *
 * Platform links: webOS subscribes to the connection manager (media_webos.c, it owns the luna handle), Android to the
 * default network (ShrugActivity.java -> nativeNetwork in android_main.c), Windows waits for address changes here
 * (NotifyAddrChange, iphlpapi opened at run time). The PC test build has none: the probe and the requests decide, and
 * a replay folder that does not exist simulates an outage (netreplay.c).
 */
#include "netstat.h"

#include "app.h"
#include "events.h"
#include "log.h"
#include "reg.h"
#include "strings_ids.h"
#include "tr.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#if defined(SHRUG_WINDOWS)
#include <windows.h>
#endif

#define PROBE_URL "https://id.twitch.tv/oauth2/validate"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static volatile int state = NS_UNKNOWN;    /* NetState; read without the lock on the fast path */
static volatile int off_kind = NETE_OK;
static volatile unsigned gen;
static volatile unsigned epoch;            /* ways into offline */
static int doubt;                          /* the probe should run (offline, or a timeout) */
static int probe_now;                      /* skip the wait once (link came back) */
static int thread_up;
static unsigned probe_first = 2000, probe_cap = 15000;

static int is_offline_kind(NetErr k) { return k == NETE_OFFLINE || k == NETE_DNS; }
static int is_doubt_kind(NetErr k) { return k == NETE_TIMEOUT || k == NETE_UNSTABLE; }
static int is_online_kind(NetErr k) { return k == NETE_OK || k == NETE_HTTP || k == NETE_SERVER || k == NETE_TLS; }

/* lock held */
static void set_offline(NetErr k)
{
    off_kind = k;
    if (state == NS_OFFLINE) return;
    state = NS_OFFLINE;
    epoch++;
    LOGAI(LA_NET, "netstat offline (%s)", net_err_name(k));
    app_emit(EV_NET, 0, NULL, NULL);
}

/* lock held */
static void set_online(void)
{
    int was = state;
    state = NS_ONLINE;
    off_kind = NETE_OK;
    doubt = 0;
    if (was == NS_OFFLINE) {
        gen++;
        LOGAI(LA_NET, "netstat online again (gen %u)", gen);
        app_emit(EV_NET, 1, NULL, NULL);
    } else if (was == NS_UNKNOWN) {
        LOGAD(LA_NET, "netstat online");
    }
}

static void *probe_main(void *ud)
{
    (void)ud;
    unsigned delay = probe_first;
    pthread_mutex_lock(&lock);
    for (;;) {
        while (!doubt) {
            delay = probe_first;
            pthread_cond_wait(&cond, &lock);
        }
        if (!probe_now) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += delay / 1000;
            ts.tv_nsec += (long)(delay % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            while (doubt && !probe_now)
                if (pthread_cond_timedwait(&cond, &lock, &ts)) break;   /* timed out */
            if (!doubt) continue;
        }
        probe_now = 0;
        pthread_mutex_unlock(&lock);
        NetOpts o;
        memset(&o, 0, sizeof o);
        o.prio = NETP_BACKGROUND;
        o.timeout_ms = 5000;
        o.max_bytes = 4096;
        Buf b;
        net_request_ex(PROBE_URL, &o, &b);    /* reports itself too */
        NetErr k = net_last_error();
        buf_free(&b);
        pthread_mutex_lock(&lock);
        LOGAD(LA_NET, "netstat probe %s (next in %u ms)", net_err_name(k), delay);
        if (is_online_kind(k) || k == NETE_OTHER) set_online();
        else if (k != NETE_CANCEL) set_offline(is_offline_kind(k) ? k : k == NETE_TIMEOUT ? NETE_TIMEOUT : NETE_OFFLINE);
        delay = delay * 2 > probe_cap ? probe_cap : delay * 2;
    }
    return NULL;
}

/* lock held */
static void wake_probe(int now)
{
    doubt = 1;
    if (now) probe_now = 1;
    if (!thread_up) {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&a, 256 * 1024);
        if (pthread_create(&t, &a, probe_main, NULL) == 0) thread_up = 1;
        pthread_attr_destroy(&a);
    }
    pthread_cond_signal(&cond);
}

void netstat_report(NetErr k, unsigned ep)
{
    /* the fast path: online and an answer, no lock */
    if (state == NS_ONLINE && is_online_kind(k)) return;
    if (k == NETE_CANCEL || k == NETE_OTHER) return;
    pthread_mutex_lock(&lock);
    if (is_online_kind(k)) {
        /* a late answer to a request from before the outage (it may have waited on a dead connection) says nothing */
        if (ep == epoch) set_online();
    }
    else if (is_offline_kind(k)) {
        /* One request without a route or a name is only a doubt: it may be one host (a third party, the picture
         * CDN, a proxy the user typed) and not the network. The probe asks Twitch at once and decides; already
         * offline, the kind just follows. Only the platform's link (netstat_link(0)) goes offline at once. */
        if (state == NS_OFFLINE) set_offline(k);
        else if (!doubt) {
            LOGAD(LA_NET, "netstat in doubt (%s): probing", net_err_name(k));
            wake_probe(1);
        }
    } else if (is_doubt_kind(k) && !doubt) {
        LOGAD(LA_NET, "netstat in doubt (%s): probing", net_err_name(k));
        wake_probe(state == NS_OFFLINE ? 0 : 1);
    }
    pthread_mutex_unlock(&lock);
}

void netstat_link(int up)
{
    pthread_mutex_lock(&lock);
    LOGAI(LA_NET, "netstat link %s", up > 0 ? "up" : up == 0 ? "down" : "changed");
    if (up == 0) {
        set_offline(NETE_OFFLINE);
        wake_probe(0);
    } else if (state != NS_ONLINE || up < 0) {
        wake_probe(1);      /* the link is there again (or changed): one probe at once confirms it */
    }
    pthread_mutex_unlock(&lock);
}

NetState netstat_state(void) { return (NetState)state; }
unsigned netstat_epoch(void) { return epoch; }
NetErr   netstat_kind(void) { return state == NS_OFFLINE ? (NetErr)off_kind : NETE_OK; }
unsigned netstat_gen(void) { return gen; }

const char *netstat_text(NetErr k)
{
    switch (k) {
    case NETE_OFFLINE: return tr(S_webos_net_offline);
    case NETE_DNS: return tr(S_webos_net_dns);
    case NETE_TIMEOUT: return tr(S_webos_net_timeout);
    case NETE_UNSTABLE: return tr(S_webos_net_unstable);
    case NETE_TLS: return tr(S_webos_net_tls);
    case NETE_SERVER: return tr(S_webos_net_server);
    case NETE_HTTP:
    case NETE_OTHER: return tr(S_home_twitch_unreachable);
    default: return NULL;
    }
}

void netstat_set_probe_ms(unsigned first, unsigned cap)
{
    pthread_mutex_lock(&lock);
    probe_first = first ? first : 2000;
    probe_cap = cap ? cap : 15000;
    pthread_mutex_unlock(&lock);
}

void netstat_reset(void)
{
    pthread_mutex_lock(&lock);
    state = NS_UNKNOWN;
    off_kind = NETE_OK;
    doubt = 0;
    pthread_mutex_unlock(&lock);
}

/* Registered in every build (gen_registry.py does not evaluate #ifdef); only Windows has work here. */
int netstat_init(void);
REGISTER_INIT(netstat_init, INIT_SERVICES);

#if defined(SHRUG_WINDOWS)
/* Windows: NotifyAddrChange blocks until an IP address of the machine changes (cable, Wi-Fi, VPN); each change makes
 * the probe look once. iphlpapi is opened at run time, so the build needs no new library. */
typedef DWORD (WINAPI *NotifyAddrChangeFn)(PHANDLE, LPOVERLAPPED);

static void *addr_watch(void *ud)
{
    NotifyAddrChangeFn fn = (NotifyAddrChangeFn)ud;
    while (fn(NULL, NULL) == NO_ERROR) netstat_link(-1);
    return NULL;
}
#endif

int netstat_init(void)
{
#if defined(SHRUG_WINDOWS)
    HMODULE h = LoadLibraryA("iphlpapi.dll");
    NotifyAddrChangeFn fn = h ? (NotifyAddrChangeFn)(void *)GetProcAddress(h, "NotifyAddrChange") : NULL;
    if (!fn) return 0;
    pthread_t t;
    if (pthread_create(&t, NULL, addr_watch, (void *)fn) == 0) pthread_detach(t);
#endif
    return 0;
}
