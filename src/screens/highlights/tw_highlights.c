/*
 * Helix request of the highlights strip (P34; player_live.md 13; Android PlayerHighlights.load,
 * HelixApi.getClipsOfBroadcasterSync). Worker threads only (jobs.h).
 */
#include "hl_int.h"

#include "clock.h"
#include "sj.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int twh_clips(const char *user_id, int64_t since_ms, Item *out, int max, int *n)
{
    *n = 0;
    if (!user_id || !*user_id) return 0;          /* a channel without user id: an empty list, not an error */
    for (const char *p = user_id; *p; p++) if (*p < '0' || *p > '9') return 0;
    char iso[32], q[200];
    fmt_rfc3339_ms(since_ms, 0, iso);
    snprintf(q, sizeof q, "clips?broadcaster_id=%s&first=%d&started_at=%s", user_id, HL_FETCH, iso);
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;                        /* the strip waits for it */
    Sj *root = NULL;
    tapi_helix(&o, q, &root);
    Sj *data = root ? sj_get(root, "data") : NULL;
    if (!data || data->type != SJ_ARR) { sj_free(root); return -1; }
    ItemList l;
    memset(&l, 0, sizeof l);
    tapi_items(&l, data, tapi_item_clip, ROW_HIGHLIGHTS);
    sj_free(root);
    *n = hl_pick(l.v, l.n, out, max);
    items_free(&l);
    return 0;
}
