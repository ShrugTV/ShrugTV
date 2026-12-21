/* NEEDS-CONTRACT: net.h app.h */
/*
 * Unit test of the network status service (src/sys/netstat.c): answers set online, no route and
 * no DNS set offline at once (EV_NET 0), a timeout only wakes the probe, which decides; the way back emits
 * EV_NET 1 and counts netstat_gen; a late answer to a request from before the outage is ignored; the platform link
 * (down = offline at once, up = probe now). The probe's request is faked here.
 */
#define SDL_MAIN_HANDLED
#include "netstat.h"
#include "app.h"
#include "events.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static void sleep_ms(int ms) { Sleep(ms); }
#else
#include <unistd.h>
static void sleep_ms(int ms) { usleep(ms * 1000); }
#endif
#include "log_stub.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- fakes ---- */
static pthread_mutex_t fl = PTHREAD_MUTEX_INITIALIZER;
static int ev_on, ev_off, probes;
static volatile NetErr probe_answer = NETE_OFFLINE;
static _Thread_local NetErr last;

void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    (void)data; (void)free_fn;
    pthread_mutex_lock(&fl);
    if (ev == EV_NET) { if (a) ev_on++; else ev_off++; }
    pthread_mutex_unlock(&fl);
}
const char *tr(int id) { (void)id; return "text"; }
int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    (void)url; (void)o;
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&fl);
    probes++;
    pthread_mutex_unlock(&fl);
    last = probe_answer;
    netstat_report(last, netstat_epoch());
    return last == NETE_OK ? 0 : -1;
}
NetErr net_last_error(void) { return last; }
void buf_free(Buf *b) { (void)b; }
const char *net_err_name(NetErr e) { (void)e; return "kind"; }

static int count(int *v) { pthread_mutex_lock(&fl); int n = *v; pthread_mutex_unlock(&fl); return n; }

static int wait_state(NetState s, int ms)
{
    for (int i = 0; i < ms / 10 && netstat_state() != s; i++) sleep_ms(10);
    return netstat_state() == s;
}

int main(void)
{
    netstat_set_probe_ms(30, 60);
    CHECK(netstat_state() == NS_UNKNOWN);

    /* an answer: online, no event (that is no way back) */
    netstat_report(NETE_OK, netstat_epoch());
    CHECK(netstat_state() == NS_ONLINE && count(&ev_on) == 0 && netstat_gen() == 0);
    netstat_report(NETE_HTTP, netstat_epoch());
    netstat_report(NETE_OTHER, netstat_epoch());
    netstat_report(NETE_CANCEL, netstat_epoch());
    CHECK(netstat_state() == NS_ONLINE);

    /* one host without a route or a name (a third party, the picture CDN): only a doubt; the probe answers, so the
     * state stays online with no event (before, one failing host put the whole app offline for ~2 s) */
    probe_answer = NETE_OK;
    netstat_report(NETE_DNS, netstat_epoch());
    CHECK(netstat_state() == NS_ONLINE && count(&ev_off) == 0);
    sleep_ms(100);
    CHECK(count(&probes) == 1 && netstat_state() == NS_ONLINE && count(&ev_off) == 0 && count(&ev_on) == 0);
    netstat_report(NETE_OFFLINE, netstat_epoch());
    sleep_ms(100);
    CHECK(count(&probes) == 2 && netstat_state() == NS_ONLINE && count(&ev_off) == 0);

    /* a request starts, then the network goes: no route -> the probe at once confirms it -> offline, one event */
    probe_answer = NETE_OFFLINE;
    unsigned before = netstat_epoch();
    netstat_report(NETE_OFFLINE, netstat_epoch());
    CHECK(wait_state(NS_OFFLINE, 2000) && netstat_kind() == NETE_OFFLINE);
    CHECK(count(&ev_off) == 1);
    netstat_report(NETE_DNS, netstat_epoch());                /* still offline: no second event, the kind follows */
    CHECK(count(&ev_off) == 1 && netstat_kind() == NETE_DNS);

    /* the late answer of the request from before the outage proves nothing */
    netstat_report(NETE_OK, before);
    CHECK(netstat_state() == NS_OFFLINE && netstat_gen() == 0);

    /* the probe keeps asking while the network stays away */
    CHECK(wait_state(NS_OFFLINE, 50));
    sleep_ms(200);
    int p = count(&probes);
    CHECK(p >= 2);
    CHECK(netstat_state() == NS_OFFLINE && count(&ev_on) == 0);

    /* the network comes back: the next probe finds it, EV_NET 1, gen 1, then the probe sleeps */
    probe_answer = NETE_OK;
    CHECK(wait_state(NS_ONLINE, 2000));
    CHECK(count(&ev_on) == 1 && netstat_gen() == 1 && netstat_kind() == NETE_OK);
    sleep_ms(200);
    p = count(&probes);
    sleep_ms(200);
    CHECK(count(&probes) == p);                               /* online: nothing runs */

    /* a timeout while online: only the probe decides; it answers, so the state stays online with no event */
    netstat_report(NETE_TIMEOUT, netstat_epoch());
    sleep_ms(100);
    CHECK(count(&probes) == p + 1);
    CHECK(netstat_state() == NS_ONLINE && count(&ev_off) == 1);

    /* a timeout the probe repeats: offline (kind timeout) */
    probe_answer = NETE_TIMEOUT;
    netstat_report(NETE_TIMEOUT, netstat_epoch());
    CHECK(wait_state(NS_OFFLINE, 2000));
    CHECK(netstat_kind() == NETE_TIMEOUT && count(&ev_off) == 2);

    /* the platform link: up -> probe at once (no waiting for the backoff) */
    netstat_set_probe_ms(5000, 5000);
    probe_answer = NETE_OK;
    sleep_ms(100);                                            /* a running wait of the old delay may end first */
    netstat_link(1);
    CHECK(wait_state(NS_ONLINE, 2000));
    CHECK(netstat_gen() == 2 && count(&ev_on) == 2);
    /* link down -> offline at once without a request */
    probe_answer = NETE_OFFLINE;
    netstat_link(0);
    CHECK(netstat_state() == NS_OFFLINE && netstat_kind() == NETE_OFFLINE && count(&ev_off) == 3);

    printf("test_netstat: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
