/*
 * Twitch requests of the VOD and clip player (P27; player_vod.md 2.4-2.7). Worker threads only (jobs.h): chapters
 * (GQL video.moments), the clip's source recording (GQL clip.video), the clip channel's live check (GQL
 * user.stream), the next-recording candidates (Helix videos), the channel avatar of an item opened by id and the
 * storyboards of the seek previews (GQL video.seekPreviewsURL, then the info file).
 * The GQL calls are anonymous with a 3000 ms timeout and raw query strings like GqlApi.postQuery.
 */
#include "pv_int.h"

#include "net.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static TapiOpts gql_opts(void)
{
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = 3000;
    o.no_auth = 1;
    return o;
}

static TapiOpts helix_opts(void)
{
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = 10000;
    return o;
}

static int digits_only(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++) if (*s < '0' || *s > '9') return 0;
    return 1;
}

int twv_chapters(const char *video_id, VodChapter *out, int max)
{
    if (!digits_only(video_id)) return 0;
    char body[1400];
    snprintf(body, sizeof body,
             "{\"query\":\"query {\\r\\n  video(id: \\\"%s\\\"){\\r\\n    moments(first: 100, after: \\\"\\\", sort: ASC, "
             "types: GAME_CHANGE,  momentRequestType: VIDEO_CHAPTER_MARKERS){\\r\\n      edges {\\r\\n        node {\\r\\n"
             "          description \\r\\n          type\\r\\n          positionMilliseconds\\r\\n"
             "          durationMilliseconds\\r\\n          details{\\r\\n            ... on GameChangeMomentDetails {\\r\\n"
             "              game {\\r\\n                boxArtURL(width:245, height:342)\\r\\n              }\\r\\n"
             "            }\\r\\n          }\\r\\n        }\\r\\n      }\\r\\n    }\\r\\n  }\\r\\n}\",\"variables\":{}}",
             video_id);
    TapiOpts o = gql_opts();
    Sj *root = NULL;
    tapi_gql(&o, body, &root);
    int n = root ? vod_parse_chapters(root, out, max) : 0;
    sj_free(root);
    return n;
}

int twv_clip_source(const char *slug, ClipSourceInfo *out)
{
    char s[128], body[512];
    vod_slug_filter(slug, s, sizeof s);
    memset(out, 0, sizeof *out);
    snprintf(body, sizeof body,
             "{\"query\":\"{ clip(slug: \\\"%s\\\") { title videoOffsetSeconds video { id } broadcaster { id login "
             "displayName } } }\"}",
             s);
    TapiOpts o = gql_opts();
    Sj *root = NULL;
    tapi_gql(&o, body, &root);
    int r = root ? vod_parse_clip_source(root, out) : -1;
    sj_free(root);
    return r;
}

int twv_user_live(const char *login)
{
    char l[80], body[256];
    vod_login_filter(login, l, sizeof l);
    if (!l[0]) return 0;
    snprintf(body, sizeof body, "{\"query\":\"{ user(login: \\\"%s\\\") { stream { id } } }\"}", l);
    TapiOpts o = gql_opts();
    Sj *root = NULL;
    tapi_gql(&o, body, &root);
    int r = root ? vod_parse_user_live(root) : 0;
    sj_free(root);
    return r;
}

int twv_video(const char *video_id, Item *out)
{
    if (!digits_only(video_id)) return -1;
    TapiOpts o = helix_opts();
    char q[80];
    snprintf(q, sizeof q, "videos?id=%s", video_id);
    Sj *root = NULL;
    int st = tapi_helix(&o, q, &root);
    ItemList l;
    memset(&l, 0, sizeof l);
    if (st >= 200 && st < 300 && root) tapi_items(&l, sj_get(root, "data"), tapi_item_video, ROW_NONE);
    sj_free(root);
    int r = l.n > 0 ? 0 : -1;
    if (!r) *out = l.v[0];
    items_free(&l);
    return r;
}

/* PlayerLookups.nextRecordingCandidates: the recording's channel and publish time (looked up by id when it was opened
 * by link), then one page of the channel's archive. progress is read on the main thread (done callback). */
int twv_next_candidates(const char *video_id, char user_id[24], long long *pub_ms, ItemList *out)
{
    TapiOpts o = helix_opts();
    char q[160];
    if (!user_id[0] || *pub_ms <= 0) {
        Item *v = calloc(1, sizeof *v);
        if (v && twv_video(video_id, v) == 0) {
            if (!user_id[0]) snprintf(user_id, 24, "%s", v->user_id);
            if (*pub_ms <= 0) *pub_ms = v->published_ms;
        }
        free(v);
    }
    if (!user_id[0]) return -1;
    snprintf(q, sizeof q, "videos?user_id=%s&first=50&type=archive", user_id);
    Sj *root = NULL;
    int st = tapi_helix(&o, q, &root);
    int r = -1;
    if (st >= 200 && st < 300 && root) r = tapi_items(out, sj_get(root, "data"), tapi_item_video, ROW_NONE) < 0 ? -1 : 0;
    sj_free(root);
    return r;
}

/* The channel's picture for the info corner of an item that came without it (clip, link) */
int twv_avatar(const char *user_id, char *avatar, size_t n)
{
    if (!digits_only(user_id)) return -1;
    ItemList l;
    memset(&l, 0, sizeof l);
    Item *it = items_add(&l);
    if (!it) return -1;
    snprintf(it->user_id, sizeof it->user_id, "%s", user_id);
    TapiOpts o = helix_opts();
    tapi_users_fill(&o, &l);
    int r = l.v[0].avatar[0] ? 0 : -1;
    if (!r) snprintf(avatar, n, "%s", l.v[0].avatar);
    items_free(&l);
    return r;
}

/* The seek previews of a recording: GQL video.seekPreviewsURL names the info file of its
 * storyboards, which is fetched and parsed here. 0 = sb is usable; info_url holds the file's URL (the sheets lie
 * beside it). */
int twv_storyboard(const char *video_id, char *info_url, size_t n, VodStoryboard *sb)
{
    memset(sb, 0, sizeof *sb);
    if (n) info_url[0] = 0;
    if (!digits_only(video_id) || strlen(video_id) > 20) return -1;
    char body[160];
    snprintf(body, sizeof body, "{\"query\":\"{ video(id: \\\"%s\\\") { seekPreviewsURL } }\"}", video_id);
    TapiOpts o = gql_opts();
    o.prio = NETP_VISIBLE;            /* the user is seeking and waits for the picture */
    Sj *root = NULL;
    tapi_gql(&o, body, &root);
    const Sj *data = root ? sj_get(root, "data") : NULL;
    const Sj *video = data && data->type == SJ_OBJ ? sj_get(data, "video") : NULL;
    const char *url = video && video->type == SJ_OBJ ? sj_str(video, "seekPreviewsURL") : "";
    int ok = !strncmp(url, "https://", 8) && strlen(url) < n;
    if (ok) snprintf(info_url, n, "%s", url);
    sj_free(root);
    if (!ok) return -1;
    NetOpts no;
    memset(&no, 0, sizeof no);
    no.prio = NETP_VISIBLE;
    no.timeout_ms = 5000;
    no.max_bytes = 64 * 1024;
    Buf b;
    memset(&b, 0, sizeof b);
    int r = -1;
    if (net_request_ex(info_url, &no, &b) == 0 && b.status == 200 && b.data) {
        Sj *j = sj_parse(b.data);
        r = vod_parse_storyboard(j, sb);
        sj_free(j);
    }
    buf_free(&b);
    return r;
}
