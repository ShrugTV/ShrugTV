/* P23 package-local (only category.c, channel.c, search.c, dev_browse.c, home_rows.c and the player's tw_player.c include
 * it): the Helix endpoints of the browse pages on top of tapi.h, and the two destinations every card of these pages
 * shares (browse.md 0.4). Signed out, or once a request found the sign-in expired (account.h acc_login_dead), the same
 * comes over GQL, which needs no account.
 * The request functions block: worker threads only (jobs.h). */
#ifndef SHRUG_TW_BROWSE_H
#define SHRUG_TW_BROWSE_H

#include "model.h"

/* Each list function appends to out, sets out->cursor ("" = no further page) and returns 0, or -1 when the request got
 * no answer or an error status (Android: the ResultCallback's JsonObject is null, "failed"). An answer without a data
 * array is an empty page, not a failure (CategoryActivity.kt load()). */
int twb_category_streams(const char *game_id, const char *language, const char *cursor, ItemList *out);
int twb_category_clips(const char *game_id, const char *cursor, ItemList *out);
/* The browse page and the sort button (the author 2026-12-15): Twitch's directory sorts through GQL
 * (gql.twitch.tv, the same client as the home rows); a category in TWB_SORT_VIEWERS stays on Helix as before. */
enum { TWB_SORT_VIEWERS, TWB_SORT_VIEWERS_ASC, TWB_SORT_RECENT, TWB_SORT_RELEVANCE, TWB_SORT__N };
/* live streams of a category (game_id) or of all Twitch (game_id NULL/""), language "" = all, in that order */
int twb_streams_sorted(const char *game_id, const char *language, int sort, const char *cursor, ItemList *out);
/* Twitch's top categories (GQL games, viewers desc), 100 a page */
int twb_top_games(const char *cursor, ItemList *out);
int twb_channel_videos(const char *user_id, const char *type, const char *cursor, const char *avatar, ItemList *out);
int twb_channel_clips(const char *user_id, const char *cursor, const char *avatar, ItemList *out);
/* helix/streams?user_id=: 1 = live (out filled), 0 = not live, -1 = no answer (counts as offline once checked) */
int twb_live_stream(const char *user_id, Item *out);
/* Signed out (Helix answers 401 without a user token): a channel by user id, else login, over GQL
 * as Helix users and streams would give it. user (NULL = not wanted): id, user_id, login, name, avatar; stream (NULL =
 * not wanted): the live stream like twb_streams_sorted's items. 1 = live, 0 = found and offline, -1 = not found or no
 * answer. */
int twb_gql_channel(const char *user_id, const char *login, Item *user, Item *stream);
/* One result row of the search page (at most 5 entries): sec 0 = live (search/channels live_only=true, then the
 * streams of those ids; their avatars come from the search answer, no users request), 1 =
 * channels, 2 = categories. The page runs the three at once like SearchActivity.kt's async blocks. stop (NULL = never)
 * is asked before every request; non-zero ends the row early. 0 = ok, -1 = a request got no answer or an "error"
 * object (dataOf), 1 = stopped. */
typedef int (*TwbStop)(void *ud);
int twb_search_section(const char *text, int sec, TwbStop stop, void *ud, ItemList *out);
/* The three rows one after another (tests); 0 = ok, -1 = any section failed. */

/* Pure helpers (tests, dev words) */
void twb_url_encode(const char *in, char *out, size_t n);     /* java.net.URLEncoder.encode(s, "utf-8") */
void twb_started_at(int64_t now_ms, char out[32]);           /* clips window start: now - 7 days, RFC 3339 */
const char *twb_language_name(const char *code);             /* AppState.buildLanguageNames(); "" when unknown */

/* Destinations.open (browse.md 0.4): stream -> player, channel -> channel page, game -> category, else the VOD/clip
 * player (a clip is marked seen first). Main thread. */
void browse_open(const Item *it);
/* The same from a page's list (category and browse grid): a stream takes the list along as its
 * zapping row (index = its position), like home's rows; fixed = the player keeps that list as it is (NAVF_ROW_FIXED). */
void browse_open_in(const ItemList *list, int index, int fixed);
/* Long OK / Menu on a card: the context menu (NAV_CTXMENU, P22). */
void browse_context_menu(const Item *it);

#endif
