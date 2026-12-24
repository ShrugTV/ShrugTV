/* Twitch: the playback URLs (tw_playback.c) and the internal seam between account.c, tapi.c and tw_follow.c. Requests
 * and the sign-in are in tapi.h and account.h. All calls block; the app runs them on its worker threads. */
#ifndef SHRUG_TWITCH_H
#define SHRUG_TWITCH_H

#include <stddef.h>
#include <stdint.h>

#include "net.h"

typedef struct {
    char device_code[128];
    char user_code[32];
    char verification_uri[160];
    int interval;                 /* seconds; 5 when Twitch sends none (TwitchDeviceAuth.DeviceCode) */
    int expires_in;               /* seconds as sent; 0 when missing (login_misc-v3: no invented 1800) */
    int64_t expires_at_ms;        /* wall_ms() + expires_in * 1000 */
} DeviceCode;

/* HLS master playlist of a live channel into url (size n); 0 = ok. Token parameters as Android (login_misc-21).
 * These three return -2 when the GQL request got no answer at all (no network), -1 for any other failure
 * (the error card tells them apart). */
int tw_playback_url(const char *login, char *url, int n);
/* HLS master playlist of a video, the best MP4 of a clip; 0 = ok, -1 also when url is too small */
int tw_vod_url(const char *vod_id, char *url, size_t n);
int tw_clip_url(const char *slug, char *url, size_t n);
int tw__parse_vod_token(const char *json, const char *vod_id, char *url, size_t n);   /* tests/test_tw_playback.c */
int tw__parse_clip_url(const char *json, char *url, size_t n);

/* ---- internal seam of P13 (not for other packages) ---- */

/* The web client id of the GQL calls (GqlApi.WEB_CLIENT_ID). */
#define TW_GQL_CLIENT_ID "kd1unb4b3q4t58fwlpcbzcbnm76a8fp"

typedef enum { ACC_POLL_OK, ACC_POLL_PENDING, ACC_POLL_SLOW_DOWN, ACC_POLL_DENIED, ACC_POLL_EXPIRED, ACC_POLL_ERROR } AccPoll;

const char *acc__client_id(void);             /* SHRUG_CLIENT_ID */
int  acc__device_request(DeviceCode *dc);     /* POST /oauth2/device; 0 = a device_code came */
AccPoll acc__device_poll(const DeviceCode *dc);   /* POST /oauth2/token; saves the tokens on OK */
/* Http.kt's authenticator: if the stored token differs from the failed one, that one; else refresh now (single
 * flight). 0 = *fresh holds a token to retry with. A refused refresh ends the sign-in (acc_login_dead). */
int  acc__refresh_on_401(const char *failed_token, char *fresh, size_t n);
/* The raw exchange of tapi.c (headers, 401 retry); opts is a const TapiOpts * or NULL; *out always initialised, caller buf_free()s. */
int  tapi__helix_raw(const void *opts, const char *method, const char *path_query, const char *json_body, Buf *out);
int  tapi__gql_raw(const void *opts, const char *json_body, Buf *out);
/* Helix answers with status 401 so far, any thread (testdrive tapi_401) */
int  tapi__helix_401(void);
int  tapi__helix_no_token(void);
/* ChannelAvatarLoader.cacheUsers: a Helix users "data" array into the avatar cache of tapi_users_fill. */
struct Sj;
void tapi__cache_users(const struct Sj *data);
/* One user into the same cache, from an answer that carries the profile picture under another name (search/channels
 * "thumbnail_url" is the users "profile_image_url"): a later tapi_users_fill of these ids then
 * needs no users request. Empty id or avatar: ignored. Any thread. */
void tapi__cache_user(const char *id, const char *avatar, const char *login);

/* application/x-www-form-urlencoded value exactly as java.net.URLEncoder (space = '+', [A-Za-z0-9.*_-] kept). */
void tw__form_enc(const char *s, char *out, size_t n);
/* priv/auth.json obfuscation (login_misc-24): malloc'd text; deobfuscate gives NULL for text that is not ours. */
char *acc__obfuscate(const char *plain);
char *acc__deobfuscate(const char *text);

/* ---- requested appends to account.h and tapi.h (cr_P13.md 1, 2): declared here until the integrator moves them;
 * then this block goes. Other packages may include twitch.h for them meanwhile. ---- */
/* Worker: the profile request of UserSession/HomeData (GET helix/users, 3000 ms, login_misc.md 3.1, home.md 4.2).
 * 1 = signed in (id, login, display name, avatar and the kept display name stored, EV_ACCOUNT), 0 = signed out (no
 * token, HTTP 401, or an error answer with status 401; tokens are never deleted), -1 = error (err: the "message" of
 * the answer or "HTTP <n>"), -2 = Twitch not reachable, also when the token had expired and the refresh got no usable
 * answer (net_last_error() names the kind). A 200 answer with an empty data array changes nothing and counts as signed
 * in only when a profile came earlier in this process. */
int  acc_load_profile(char *err, size_t n);
int  acc_profile_loaded(void);                /* any thread: AppState.userProfileLoaded */
void tw_followed_invalidate(void);            /* FollowedChannels.invalidate: after following or unfollowing */
/* "Does the signed-in user follow broadcaster_id?": the followed list tw_followed_channels keeps
 * (10 min, same user and token) answers first, a list cut off at its page limit only with "yes".
 * tw_follows_peek: that cache only, any thread, no request: 1 / 0, -1 = not known from it (no list, other account, not
 * in a cut-off list). tw_follows_cached: worker; on -1 it asks Helix (tapi_follows_channel with prio and timeout_ms,
 * 0 = 10 000): 1 / 0, -1 error. */
int  tw_follows_peek(const char *broadcaster_id);
int  tw_follows_cached(const char *broadcaster_id, NetPrio prio, long timeout_ms);

#endif
