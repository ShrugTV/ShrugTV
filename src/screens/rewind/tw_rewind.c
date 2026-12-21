/*
 * Helix requests of live rewind (P34; player_live.md 10.3, Android ui/tv/player/PlayerLookups.kt liveArchive and
 * HelixApi.getRecentArchives). Worker threads only (jobs.h). Errors count as "not found" (next try in a minute).
 */
#include "rw_int.h"

#include "account.h"
#include "sj.h"
#include "tapi.h"

#include <stdio.h>
#include <string.h>

static int digits_only(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++) if (*s < '0' || *s > '9') return 0;
    return 1;
}

static int login_ok(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
    return 1;
}

int twr_live_archive(const char *user_id, const char *login, RwArchive *out)
{
    memset(out, 0, sizeof *out);
    /* Helix streams and videos need the user token: signed out live rewind finds nothing, without asking
     * (before, both answered 401 once a minute) */
    if (!acc_signed_in()) return -1;
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    char q[160];
    /* user_id=<id> (or user_login=) -> the stream's id and start */
    if (digits_only(user_id)) snprintf(q, sizeof q, "streams?user_id=%s", user_id);
    else if (login_ok(login)) snprintf(q, sizeof q, "streams?user_login=%s", login);
    else return -1;
    Sj *root = NULL;
    tapi_helix(&o, q, &root);
    char uid[24], sid[32];
    int64_t start = 0;
    int r = root ? rw_parse_stream(root, uid, sid, &start) : -1;
    sj_free(root);
    if (r) return -1;
    /* the channel's newest five recordings (getRecentArchives) */
    snprintf(q, sizeof q, "videos?user_id=%s&first=5&type=archive", uid);
    root = NULL;
    tapi_helix(&o, q, &root);
    RwCandidate c[5];
    int n = root ? rw_parse_videos(root, c, 5) : 0;
    sj_free(root);
    int m = rw_match(sid, start, c, n);
    if (m < 0) return -1;
    int64_t s = start > 0 ? start : c[m].created_ms;
    if (s <= 0) return -1;
    snprintf(out->user_id, sizeof out->user_id, "%s", uid);
    snprintf(out->stream_id, sizeof out->stream_id, "%s", sid);
    out->video_id = c[m].video_id;
    out->stream_start_ms = s;
    return 0;
}
