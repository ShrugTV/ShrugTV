/* CONTRACT v1 - owner: P00b, implemented by P13. Destination: src/twitch/tapi.h.
 * The Twitch request core shared by every area: Helix and GQL calls with the client id, the user token, one 401
 * retry after a refresh (login_misc-8), timeouts, pagination, and the parsers of the shared types into Item.
 * Area-specific endpoints live in the area's own file (tw_home.c, tw_browse.c, tw_clips.c, tw_player.c, ...) on top
 * of this core, so no package is blocked on one owner of all endpoints, and request behaviour cannot drift.
 * All calls block: worker threads only (jobs.h). */
#ifndef SHRUG_TAPI_H
#define SHRUG_TAPI_H

#include "model.h"
#include "net.h"
#include "sj.h"

typedef struct {
    NetPrio prio;
    long timeout_ms;              /* 0 = 10 000 (companion requests: 8 000) */
    int no_auth;                  /* app token / anonymous */
} TapiOpts;

/* GET https://api.twitch.tv/helix/<path_query>; *root = the parsed answer of a 2xx status, else NULL (caller
 * sj_free). Returns the HTTP status, 0 = no answer, -1 = JSON error. */
int  tapi_helix(const TapiOpts *o, const char *path_query, Sj **root);
int  tapi_helix_send(const TapiOpts *o, const char *method, const char *path_query, const char *json_body, Sj **root);
/* Pages through "pagination.cursor" until max_pages or the callback returns non-zero. */
typedef int (*TapiPage)(const Sj *root, void *ud);
int  tapi_helix_paged(const TapiOpts *o, const char *path_query, int first, int max_pages, TapiPage cb, void *ud);
/* POST https://gql.twitch.tv/gql with a body (persisted query or query text). */
int  tapi_gql(const TapiOpts *o, const char *json_body, Sj **root);

/* Parsers into Item (fields per model.h; templates kept). Return 0 = ok. */
int  tapi_item_stream(Item *it, const Sj *helix_stream);
int  tapi_item_user(Item *it, const Sj *helix_user);
int  tapi_item_game(Item *it, const Sj *helix_game);
int  tapi_item_video(Item *it, const Sj *helix_video);
int  tapi_item_clip(Item *it, const Sj *helix_clip);
int  tapi_items(ItemList *out, const Sj *data_array, int (*parse)(Item *, const Sj *), RowType row);

/* Shared lookups used by several areas */
int  tapi_users_fill(const TapiOpts *o, ItemList *l);     /* avatars/display names for items by user_id (100 per call) */
int  tapi_follows_channel(const TapiOpts *o, const char *broadcaster_id);   /* 1 / 0, -1 error */
/* Followed channels, up to 11 pages of 100, users lookup per page, cached 60 s per user+token, favourites first then
 * by login (browse-v1, home-14). */
int  tw_followed_channels(const TapiOpts *o, ItemList *out);
int  tw_followed_live(const TapiOpts *o, ItemList *out);   /* sorted by viewers (home-15) */
/* v1 append: marks favourites and moves them to the front, both parts keeping their order;
 * any thread (the favourites are read on the main thread) */
void tw_favourites_front(ItemList *l);

/* v1 append (P13, cr_P13.md 2) */
void tw_followed_invalidate(void);            /* FollowedChannels.invalidate: after following or unfollowing */

#endif
