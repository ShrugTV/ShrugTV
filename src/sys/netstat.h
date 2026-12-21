/* The network status service. Destination: src/sys/netstat.h.
 * Every request reports its NetErr (net.c); the platform reports its link where it can (webOS connection manager,
 * Android's default-network callback, Windows address changes). Offline (no route, no DNS) is set at once; a timeout
 * or a broken line only wakes a reachability probe, which then decides. While offline the probe asks again after 2, 4,
 * 8, 15, 15 ... s, and at once when the link comes back. Offline -> online emits EV_NET a = 1 (netstat_gen() counts
 * these), online -> offline EV_NET a = 0 (the page on screen decides what to show). Nothing runs while the network
 * works: no timer, no thread wakes (the probe thread sleeps on a condition). Any thread unless noted. */
#ifndef SHRUG_NETSTAT_H
#define SHRUG_NETSTAT_H

#include "net.h"

typedef enum { NS_UNKNOWN = 0, NS_ONLINE, NS_OFFLINE } NetState;

/* net.c, after every request; epoch = netstat_epoch() when the request started: an answer to a request that began
 * before the last way into offline proves nothing about the network now and is ignored */
void     netstat_report(NetErr kind, unsigned epoch);
unsigned netstat_epoch(void);           /* +1 at every way into offline */
/* platform link: 1 up (connected), 0 down (no network at all: offline at once), -1 changed (probe now) */
void     netstat_link(int up);
NetState netstat_state(void);
NetErr   netstat_kind(void);            /* the kind that made it offline; NETE_OK while not offline */
unsigned netstat_gen(void);             /* +1 at every way back (offline -> online); backoff loops compare it */
/* The visible text of a failure kind ("No internet connection", ...); NULL for NETE_OK/NETE_CANCEL. Main thread. */
const char *netstat_text(NetErr kind);

/* test hooks (dev_netstat.c, tests): the probe's first delay and cap in ms; and forget everything */
void netstat_set_probe_ms(unsigned first, unsigned cap);
void netstat_reset(void);

#endif
