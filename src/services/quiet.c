/*
 * Quiet hours for "X is live" notices (P31; login_misc.md 6.2, login_misc-13; Android notification/QuietHours.kt).
 * Between from and to (full hours, 0..23) nothing pops up: no toast and no player live card. Hub/MQTT events still go
 * out (notify.c). A window over midnight (22 to 7) works; from == to means the whole day is quiet. Pure: the caller
 * passes the local hour (tests/test_quiet.c ports QuietHoursTest).
 */
#include "livecard.h"
#include "utf.h"

#include <stdio.h>
#include <string.h>

static int clamp_hour(long long h) { return h < 0 ? 0 : h > 23 ? 23 : (int)h; }

int quiet_is_quiet(int enabled, long long from, long long to, int hour)
{
    if (!enabled) return 0;
    int f = clamp_hour(from), t = clamp_hour(to);
    if (f == t) return 1;
    if (f < t) return hour >= f && hour < t;
    return hour >= f || hour < t;
}

/* LiveCardGate.shouldShow (kt/ui/tv/player/LiveCardGate.kt): not while another card is up, not without a channel id or
 * for the channel that plays, at most one card per LIVECARD_GAP_MS on the monotonic clock (last_ms 0 = none yet). */
int livecard_gate(long long now_ms, long long last_ms, long long channel_id, long long current_id, int other_card_up)
{
    return !other_card_up && channel_id > 0 && channel_id != current_id &&
           (last_ms <= 0 || now_ms - last_ms >= LIVECARD_GAP_MS);
}

int category_wanted(const char *list, const char *name)
{
    int entries = 0;
    for (const char *p = list ? list : ""; *p;) {
        size_t n = strcspn(p, ",;");
        const char *a = p, *e = p + n;
        p = *e ? e + 1 : e;
        while (a < e && *a == ' ') a++;
        while (e > a && e[-1] == ' ') e--;
        char want[200];
        if (a == e || (size_t)(e - a) >= sizeof want) continue;
        memcpy(want, a, (size_t)(e - a));
        want[e - a] = 0;
        entries++;
        int before = ' ';
        for (const char *s = name; s && *s;) {
            if ((!uni_is_alnum((uint32_t)before) || uni_is_cjk((uint32_t)before)) &&
                utf8_literal_fold(name, (int)(s - name), want) >= 0) return 1;
            before = utf8_next(&s);
        }
    }
    return !entries;
}
