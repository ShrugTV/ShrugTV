/*
 * PC-only testdrive words of the network status service (netstat.h):
 *   net_link <1|0|-1>          the platform's link signal as webOS' connection manager, Android's network callback or
 *                              a Windows address change give it: up, down, changed
 *   net_probe_ms <first> <cap> the probe's first delay and cap (short in tests)
 *   netstat_is <online|offline|unknown> [gen <n>] [kind <name>]   the state, the ways back so far, the failure kind
 *   net_delay <ms>             while replaying, every answer but pictures waits ms (net_replay_delay)
 *   app_fg <0|1>               the app goes to the background / comes back, by the SDL_APP_* events app.c gets for it
 * An outage itself is "net offline" (or "net dns", "net timeout"): a replay folder that does not exist.
 */
#ifdef SHRUG_DESKTOP
#include "netstat.h"

#include "net.h"

#include "app.h"
#include "reg.h"
#include "testdrive.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

REGISTER_TD("net_link", td_net_link);
int td_net_link(const char *td_args_)
{
    netstat_link(atoi(td_args_));
    return 0;
}

REGISTER_TD("net_delay", td_net_delay);
int td_net_delay(const char *td_args_)
{
    net_replay_delay(atoi(td_args_));
    return 0;
}

REGISTER_TD("net_probe_ms", td_net_probe_ms);
int td_net_probe_ms(const char *td_args_)
{
    unsigned a = 0, b = 0;
    if (sscanf(td_args_, "%u %u", &a, &b) != 2) { td_fail("net_probe_ms <first> <cap>"); return 0; }
    netstat_set_probe_ms(a, b);
    return 0;
}

REGISTER_TD("netstat_is", td_netstat_is);
int td_netstat_is(const char *td_args_)
{
    static const char *const S[] = { "unknown", "online", "offline" };
    char buf[256], *av[6];
    int n = td_args(td_args_, av, 6, buf, sizeof buf);
    const char *got = S[netstat_state() % 3];
    if (n < 1 || strcmp(av[0], got)) { td_fail("netstat is %s, expected %s", got, n ? av[0] : "?"); return 0; }
    for (int i = 1; i + 1 < n; i += 2) {
        if (!strcmp(av[i], "gen") && netstat_gen() != (unsigned)atoi(av[i + 1]))
            td_fail("netstat gen is %u, expected %s", netstat_gen(), av[i + 1]);
        if (!strcmp(av[i], "kind") && strcmp(net_err_name(netstat_kind()), av[i + 1]))
            td_fail("netstat kind is %s, expected %s", net_err_name(netstat_kind()), av[i + 1]);
    }
    td_log("netstat: %s gen %u kind %s", got, netstat_gen(), net_err_name(netstat_kind()));
    return 0;
}

REGISTER_TD("app_fg", td_app_fg);
int td_app_fg(const char *td_args_)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = atoi(td_args_) ? SDL_APP_DIDENTERFOREGROUND : SDL_APP_WILLENTERBACKGROUND;
    SDL_PushEvent(&e);
    return 0;
}
#endif
