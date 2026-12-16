/*
 * Helix endpoints of the category, channel and search pages (P23; browse.md 1.4, 2.3, 3.3) on the request core of
 * tapi.h, and the card destinations they share. Android: api/helix/HelixApi.kt (getStreamsByGame[AndLanguage],
 * getClipsByGame, getVideos, getClipsByBroadcaster, getStreamByUserId, searchChannels, searchCategories,
 * getStreamsByQuery), api/helix/HelixParser.kt (parseStreams, parseClips, parseVideos, parseChannelSearchResults,
 * parseCategories), ui/tv/components/Destinations.kt.
 *
 * Request rules kept from Android: Helix timeout 3000 ms (HelixApi.kt:21-27); page sizes first=100 (streams) and
 * first=50 (videos, clips); the cursor is appended as "&after=<cursor>" unencoded; the search text is encoded like
 * URLEncoder. One deliberate difference: the clips window "now - 7 days" is cut to the full minute instead of the
 * second (invisible: a window at most 59 s wider), so replayed recordings of the PC tests have stable request URLs.
 */
#include "tw_browse.h"
#include "account.h"
#include "clock.h"
#include "filter.h"
#include "jobs.h"
#include "scr.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "twitch.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* NETP_VISIBLE, or NETP_BACKGROUND inside a JP_BACKGROUND job (channel.c's prefetch): then the
 * gate keeps its slot for the page on screen, and the prefetch the user now waits for asks at NETP_VISIBLE again once
 * jobs_set_group_prio raised it */
static TapiOpts opts(void)
{
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = jobs_current_prio() >= JP_BACKGROUND ? NETP_BACKGROUND : NETP_VISIBLE;
    o.timeout_ms = 3000;
    return o;
}

static void cp(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

/* HelixParser.getPaginationCursor, empty -> no further page */
static void take_cursor(const Sj *root, ItemList *out)
{
    const Sj *p = sj_get(root, "pagination");
    cp(out->cursor, sizeof out->cursor, p ? sj_str(p, "cursor") : "");
}

static int get(const char *path, Sj **root)
{
    TapiOpts o = opts();
    *root = NULL;
    int st = tapi_helix(&o, path, root);
    if (st < 200 || st > 299 || !*root) { sj_free(*root); *root = NULL; return -1; }
    return 0;
}

static void after(char *q, size_t n, const char *cursor)
{
    if (cursor && *cursor) {
        size_t l = strlen(q);
        snprintf(q + l, n - l, "&after=%s", cursor);
    }
}

void twb_started_at(int64_t now_ms, char out[32])
{
    int64_t t = now_ms - 7LL * 24 * 3600 * 1000;
    t -= t % 60000;
    fmt_rfc3339_ms(t, 0, out);
}

/* parseStreams: entries without a display name dropped (tapi_item_stream), the channel filter, then the avatars */
static int parse_streams(const Sj *data, ItemList *out, RowType row)
{
    int from = out->n;
    if (tapi_items(out, data, tapi_item_stream, row) < 0) return -1;
    for (int i = from; i < out->n; ) {
        if (filter_hides_item(&out->v[i])) {
            memmove(&out->v[i], &out->v[i + 1], sizeof out->v[0] * (size_t)(out->n - i - 1));
            out->n--;
        } else {
            i++;
        }
    }
    if (out->n > from) {
        ItemList part = { out->v + from, out->n - from, out->n - from, "", 0 };
        TapiOpts o = opts();
        tapi_users_fill(&o, &part);
    }
    return 0;
}

/* parseClips: no slug -> skipped, login = broadcaster name lower-cased, duration rounded and at least 1 s; avatar
 * from the caller, or loaded (ChannelAvatarLoader) when the caller has none */
static int parse_clips(const Sj *data, ItemList *out, RowType row, const char *avatar)
{
    int from = out->n;
    if (tapi_items(out, data, tapi_item_clip, row) < 0) return -1;
    for (int i = from; i < out->n; ) {
        Item *it = &out->v[i];
        if (!it->id[0]) {
            memmove(it, it + 1, sizeof *it * (size_t)(out->n - i - 1));
            out->n--;
            continue;
        }
        size_t k = 0;
        for (; it->name[k] && k + 1 < sizeof it->login; k++) it->login[k] = (char)tolower((unsigned char)it->name[k]);
        it->login[k] = 0;
        if (it->duration_s < 1) it->duration_s = 1;
        cp(it->avatar, sizeof it->avatar, avatar);
        i++;
    }
    if ((!avatar || !*avatar) && out->n > from) {
        ItemList part = { out->v + from, out->n - from, out->n - from, "", 0 };
        TapiOpts o = opts();
        tapi_users_fill(&o, &part);
    }
    return 0;
}

int twb_category_streams(const char *game_id, const char *language, const char *cursor, ItemList *out)
{
    char q[512];
    if (language && *language) snprintf(q, sizeof q, "streams?&first=100&game_id=%s&language=%s", game_id, language);
    else snprintf(q, sizeof q, "streams?&first=100&game_id=%s", game_id);
    after(q, sizeof q, cursor);
    Sj *root;
    if (get(q, &root)) { out->cursor[0] = 0; return -1; }
    const Sj *data = sj_get(root, "data");
    int rc = data && data->type == SJ_ARR
        ? parse_streams(data, out, language && *language ? ROW_CATEGORY_LANG : ROW_CATEGORY) : 0;
    take_cursor(root, out);
    sj_free(root);
    return rc < 0 ? -1 : 0;
}

/* ---- GQL directory ---- */

static const char *const SORT_GQL[TWB_SORT__N] = { "VIEWER_COUNT", "VIEWER_COUNT_ASC", "RECENT", "RELEVANCE" };

static int gql(const char *body, Sj **root)
{
    TapiOpts o = opts();
    *root = NULL;
    int st = tapi_gql(&o, body, root);
    if (st < 200 || st > 299 || !*root || sj_get(*root, "errors")) { sj_free(*root); *root = NULL; return -1; }
    return 0;
}

/* the cursor of the last edge when there is a next page, else "" */
static void gql_cursor(const Sj *conn, ItemList *out)
{
    const Sj *edges = sj_get(conn, "edges");
    int more = sj_bool(sj_get(conn, "pageInfo"), "hasNextPage", 0);
    const char *c = more && sj_len(edges) > 0 ? sj_str(sj_at(edges, sj_len(edges) - 1), "cursor") : NULL;
    snprintf(out->cursor, sizeof out->cursor, "%s", c ? c : "");
}

static void lower_cp(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < n; i++) dst[i] = (char)(src[i] >= 'A' && src[i] <= 'Z' ? src[i] + 32 : src[i]);
    dst[i] = 0;
}

/* a GQL stream node as tapi_item_stream would have made it from Helix (the preview as Helix's template) */
static int gql_stream(Item *it, const Sj *n)
{
    const Sj *b = sj_get(n, "broadcaster"), *g = sj_get(n, "game");
    if (!b || !sj_str(b, "login")) return -1;
    it->kind = IT_STREAM;
    snprintf(it->id, sizeof it->id, "%s", sj_str(n, "id") ? sj_str(n, "id") : "");
    snprintf(it->user_id, sizeof it->user_id, "%s", sj_str(b, "id") ? sj_str(b, "id") : "");
    snprintf(it->login, sizeof it->login, "%s", sj_str(b, "login"));
    snprintf(it->name, sizeof it->name, "%s", sj_str(b, "displayName") ? sj_str(b, "displayName") : it->login);
    snprintf(it->title, sizeof it->title, "%s", sj_str(n, "title") ? sj_str(n, "title") : "");
    snprintf(it->game_id, sizeof it->game_id, "%s", g && sj_str(g, "id") ? sj_str(g, "id") : "");
    snprintf(it->game, sizeof it->game, "%s", g && sj_str(g, "displayName") ? sj_str(g, "displayName") : "");
    lower_cp(it->language, sizeof it->language, sj_str(sj_get(b, "broadcastSettings"), "language"));
    snprintf(it->type, sizeof it->type, "%s", sj_str(n, "type") ? sj_str(n, "type") : "live");
    snprintf(it->thumb, sizeof it->thumb, "https://static-cdn.jtvnw.net/previews-ttv/live_user_%s-{width}x{height}.jpg",
             it->login);
    snprintf(it->avatar, sizeof it->avatar, "%s", sj_str(b, "profileImageURL") ? sj_str(b, "profileImageURL") : "");
    it->viewers = (long long)sj_dbl(n, "viewersCount", 0);
    it->started_ms = parse_rfc3339_ms(sj_str(n, "createdAt"));
    if (it->started_ms < 0) it->started_ms = 0;
    it->live = 1;
    return 0;
}

#define GQL_STREAM_FIELDS \
    "pageInfo{hasNextPage} edges{cursor node{id title viewersCount createdAt type broadcaster{id login displayName " \
    "profileImageURL(width:70) broadcastSettings{language}} game{id displayName}}}"

int twb_streams_sorted(const char *game_id, const char *language, int sort, const char *cursor, ItemList *out)
{
    if (sort < 0 || sort >= TWB_SORT__N) sort = TWB_SORT_VIEWERS;
    /* a category in its default order stays on Helix (as before), signed in only: Helix answers 401 without a token,
     * so signed out it asks GQL like the other orders; all of Twitch always asks GQL */
    if (sort == TWB_SORT_VIEWERS && game_id && *game_id && acc_signed_in())
        return twb_category_streams(game_id, language, cursor, out);
    char opt[96], body[1400];
    if (language && *language) snprintf(opt, sizeof opt, "sort:%s, languages:[\\\"%s\\\"]", SORT_GQL[sort], language);
    else snprintf(opt, sizeof opt, "sort:%s", SORT_GQL[sort]);
    if (game_id && *game_id)
        snprintf(body, sizeof body, "{\"query\":\"query{game(id:\\\"%s\\\"){streams(first:30, after:\\\"%s\\\", options:{%s}){"
                 GQL_STREAM_FIELDS "}}}\"}", game_id, cursor ? cursor : "", opt);
    else
        snprintf(body, sizeof body, "{\"query\":\"query{streams(first:30, after:\\\"%s\\\", options:{%s}){"
                 GQL_STREAM_FIELDS "}}\"}", cursor ? cursor : "", opt);
    Sj *root;
    if (gql(body, &root)) { out->cursor[0] = 0; return -1; }
    const Sj *d = sj_get(root, "data");
    const Sj *conn = game_id && *game_id ? sj_get(sj_get(d, "game"), "streams") : sj_get(d, "streams");
    const Sj *edges = sj_get(conn, "edges");
    for (int i = 0; i < sj_len(edges); i++) {
        Item *it = items_add(out);
        if (!it) break;
        RowType row = game_id && *game_id ? (language && *language ? ROW_CATEGORY_LANG : ROW_CATEGORY) : ROW_TOP_STREAMS;
        if (gql_stream(it, sj_get(sj_at(edges, i), "node")) < 0 || filter_hides_item(it)) { out->n--; continue; }
        it->row = row;
    }
    gql_cursor(conn, out);
    sj_free(root);
    return 0;
}

int twb_top_games(const char *cursor, ItemList *out)
{
    char body[600];
    snprintf(body, sizeof body, "{\"query\":\"query{games(first:100, after:\\\"%s\\\"){pageInfo{hasNextPage} "
             "edges{cursor node{id displayName viewersCount boxArtURL(width:285, height:380)}}}}\"}", cursor ? cursor : "");
    Sj *root;
    if (gql(body, &root)) { out->cursor[0] = 0; return -1; }
    const Sj *conn = sj_get(sj_get(root, "data"), "games");
    const Sj *edges = sj_get(conn, "edges");
    for (int i = 0; i < sj_len(edges); i++) {
        const Sj *n = sj_get(sj_at(edges, i), "node");
        if (!sj_str(n, "id")) continue;
        Item *it = items_add(out);
        if (!it) break;
        it->kind = IT_GAME;
        it->row = ROW_TOP_CATEGORIES;
        snprintf(it->id, sizeof it->id, "%s", sj_str(n, "id"));
        snprintf(it->game_id, sizeof it->game_id, "%s", it->id);
        snprintf(it->name, sizeof it->name, "%s", sj_str(n, "displayName") ? sj_str(n, "displayName") : "");
        snprintf(it->game, sizeof it->game, "%s", it->name);
        snprintf(it->box_art, sizeof it->box_art, "%s", sj_str(n, "boxArtURL") ? sj_str(n, "boxArtURL") : "");
        it->viewers = (long long)sj_dbl(n, "viewersCount", 0);
        if (filter_hides_item(it)) out->n--;
    }
    gql_cursor(conn, out);
    sj_free(root);
    return 0;
}

int twb_category_clips(const char *game_id, const char *cursor, ItemList *out)
{
    char q[512], since[32];
    twb_started_at(wall_ms(), since);
    snprintf(q, sizeof q, "clips?game_id=%s&first=50&started_at=%s", game_id, since);
    after(q, sizeof q, cursor);
    Sj *root;
    if (get(q, &root)) { out->cursor[0] = 0; return -1; }
    const Sj *data = sj_get(root, "data");
    int rc = data && data->type == SJ_ARR ? parse_clips(data, out, ROW_CATEGORY, "") : 0;
    take_cursor(root, out);
    sj_free(root);
    return rc < 0 ? -1 : 0;
}

int twb_channel_videos(const char *user_id, const char *type, const char *cursor, const char *avatar, ItemList *out)
{
    char q[512];
    snprintf(q, sizeof q, "videos?user_id=%s&first=50&type=%s", user_id, type);
    after(q, sizeof q, cursor);
    Sj *root;
    if (get(q, &root)) { out->cursor[0] = 0; return -1; }
    const Sj *data = sj_get(root, "data");
    int from = out->n;
    int rc = data && data->type == SJ_ARR ? tapi_items(out, data, tapi_item_video, ROW_CHANNEL_VIDEOS) : 0;
    for (int i = from; i < out->n; ) {
        /* parseVideos: an unparsable duration is -1 and the entry is still listed; the avatar is the channel's */
        cp(out->v[i].avatar, sizeof out->v[i].avatar, avatar);
        i++;
    }
    take_cursor(root, out);
    sj_free(root);
    return rc < 0 ? -1 : 0;
}

int twb_channel_clips(const char *user_id, const char *cursor, const char *avatar, ItemList *out)
{
    char q[512], since[32];
    twb_started_at(wall_ms(), since);
    snprintf(q, sizeof q, "clips?broadcaster_id=%s&first=50&started_at=%s", user_id, since);
    after(q, sizeof q, cursor);
    Sj *root;
    if (get(q, &root)) { out->cursor[0] = 0; return -1; }
    const Sj *data = sj_get(root, "data");
    int rc = data && data->type == SJ_ARR ? parse_clips(data, out, ROW_CHANNEL_CLIPS, avatar) : 0;
    take_cursor(root, out);
    sj_free(root);
    return rc < 0 ? -1 : 0;
}

int twb_live_stream(const char *user_id, Item *out)
{
    char q[96];
    snprintf(q, sizeof q, "streams?user_id=%s", user_id);
    Sj *root;
    if (get(q, &root)) return -1;
    const Sj *data = sj_get(root, "data");
    int live = 0;
    if (data && data->type == SJ_ARR && sj_len(data) > 0) {
        memset(out, 0, sizeof *out);
        out->offset_s = -1;
        out->progress_pct = -1;
        /* runCatching { parseStream(...) }: Android keeps a stream without a display name here */
        tapi_item_stream(out, sj_at(data, 0));
        out->row = ROW_CHANNEL_VIDEOS;
        live = out->user_id[0] != 0;
    }
    sj_free(root);
    return live;
}

/* ---- search (SearchActivity.kt:99-134) ---- */

void twb_url_encode(const char *in, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t k = 0;
    if (!n) return;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p && k + 4 < n; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '.' || c == '-' || c == '*' || c == '_') out[k++] = (char)c;
        else if (c == ' ') out[k++] = '+';
        else { out[k++] = '%'; out[k++] = hex[c >> 4]; out[k++] = hex[c & 15]; }
    }
    out[k] = 0;
}

/* dataOf: no answer or an "error" member = failed; no data array = empty */
static int data_of(const char *path, Sj **root, const Sj **data)
{
    TapiOpts o = opts();
    *root = NULL;
    *data = NULL;
    int st = tapi_helix(&o, path, root);
    if (st < 200 || st > 299 || !*root || sj_has(*root, "error")) { sj_free(*root); *root = NULL; return -1; }
    const Sj *d = sj_get(*root, "data");
    *data = d && d->type == SJ_ARR ? d : NULL;
    return 0;
}

/* parseChannelSearchResults (HelixParser.kt:119-151); streamType "rerun" as Android sets it, so the rerun filter
 * hides channel hits exactly as it does there */
static int item_channel_hit(Item *it, const Sj *o)
{
    if (!o || o->type != SJ_OBJ) return -1;
    it->kind = IT_CHANNEL;
    cp(it->id, sizeof it->id, sj_str(o, "id"));
    cp(it->user_id, sizeof it->user_id, sj_str(o, "id"));
    cp(it->title, sizeof it->title, sj_str(o, "title"));
    cp(it->name, sizeof it->name, sj_str(o, "display_name"));
    cp(it->login, sizeof it->login, sj_str(o, "broadcaster_login"));
    it->live = sj_bool(o, "is_live", 0) ? 1 : 0;
    cp(it->game, sizeof it->game, sj_str(o, "game_name"));
    cp(it->game_id, sizeof it->game_id, sj_str(o, "game_id"));
    cp(it->type, sizeof it->type, "rerun");
    cp(it->avatar, sizeof it->avatar, sj_str(o, "thumbnail_url"));
    cp(it->thumb, sizeof it->thumb, it->avatar);
    cp(it->language, sizeof it->language, sj_str(o, "broadcaster_language"));
    return 0;
}

static void drop_filtered(ItemList *l, int from)
{
    for (int i = from; i < l->n; ) {
        if (filter_hides_item(&l->v[i])) {
            memmove(&l->v[i], &l->v[i + 1], sizeof l->v[0] * (size_t)(l->n - i - 1));
            l->n--;
        } else {
            i++;
        }
    }
}

int twb_search_section(const char *text, int sec, TwbStop stop, void *ud, ItemList *out)
{
    char q[1600], path[2000];
    twb_url_encode(text, q, sizeof q);
    Sj *root;
    const Sj *data;
    if (stop && stop(ud)) return 1;                  /* a newer text came while this one waited for a worker */
    if (sec == 0) {
        /* live: ids of the live channel hits, then their streams */
        snprintf(path, sizeof path, "search/channels?query=%s&first=5&live_only=true", q);
        if (data_of(path, &root, &data)) return -1;
        char sq[1200] = "streams?";
        int k = 0;
        for (const Sj *e = data ? data->child : NULL; e; e = e->next) {
            const char *id = sj_str(e, "id");
            if (!*id) continue;
            size_t l = strlen(sq);
            snprintf(sq + l, sizeof sq - l, "%suser_id=%s", k++ ? "&" : "", id);
            /* the hit's thumbnail_url is the channel's profile picture: parse_streams' avatar lookup finds it cached
             * and sends no users request (the third request in a row before) */
            tapi__cache_user(id, sj_str(e, "thumbnail_url"), sj_str(e, "broadcaster_login"));
        }
        sj_free(root);
        if (!k) return 0;
        if (stop && stop(ud)) return 1;
        if (data_of(sq, &root, &data)) return -1;
        if (data && sj_len(data) > 0) parse_streams(data, out, ROW_SEARCH);
        sj_free(root);
        return 0;
    }
    if (sec == 1) snprintf(path, sizeof path, "search/channels?query=%s&first=5&live_only=false", q);
    else if (sec == 2) snprintf(path, sizeof path, "search/categories?query=%s&first=5", q);
    else return -1;
    if (data_of(path, &root, &data)) return -1;
    /* parseCategories: box art 52x72 -> 272x380 is item_pic_url's job at draw time */
    if (data) { tapi_items(out, data, sec == 1 ? item_channel_hit : tapi_item_game, ROW_SEARCH); drop_filtered(out, 0); }
    sj_free(root);
    return 0;
}

int twb_search(const char *text, ItemList out[3])
{
    int failed = 0;
    for (int sec = 0; sec < 3; sec++) failed |= twb_search_section(text, sec, NULL, NULL, &out[sec]) != 0;
    return failed ? -1 : 0;
}

/* ---- AppState.buildLanguageNames (AppState.kt:132-163): proper names, the same in every UI language ---- */

const char *twb_language_name(const char *code)
{
    static const char *const map[][2] = {
        { "en", "English" }, { "da", "Dansk" }, { "de", "Deutsch" }, { "es", "Espa\xc3\xb1ol" },
        { "fr", "Fran\xc3\xa7" "ais" }, { "it", "Italiano" }, { "hu", "Magyar" }, { "nl", "Netherlands" },
        { "no", "Norsk" }, { "pl", "Polski" }, { "pt", "Portugu\xc3\xaas" }, { "ro", "Rom\xc3\xa2n\xc4\x83" },
        { "sk", "Sloven\xc4\x8dina" }, { "fi", "Suomi" }, { "sv", "Svenska" },
        { "vi", "Ti\xe1\xba\xbfng Vi\xe1\xbb\x87t" }, { "tr", "T\xc3\xbcrk\xc3\xa7" "e" },
        { "cs", "\xc4\x8c" "e\xc5\xa1tina" }, { "el", "\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac" },
        { "bg", "\xd0\x91\xd1\x8a\xd0\xbb\xd0\xb3\xd0\xb0\xd1\x80\xd1\x81\xd0\xba\xd0\xb8" },
        { "ru", "\xd0\xa0\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0\xb9" },
        { "ar", "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9" },
        { "th", "\xe0\xb8\xa0\xe0\xb8\xb2\xe0\xb8\xa9\xe0\xb8\xb2\xe0\xb9\x84\xe0\xb8\x97\xe0\xb8\xa2" },
        { "zh", "\xe4\xb8\xad\xe6\x96\x87" }, { "zh-hk", "\xe4\xb8\xad\xe6\x96\x87(\xe7\xb2\xb5\xe8\xaa\x9e)" },
        { "ja", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e" }, { "ko", "\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4" },
        { "asl", "American Sign Language" }, { "other", "Other" },
    };
    for (int i = 0; code && i < (int)(sizeof map / sizeof map[0]); i++)
        if (!strcmp(map[i][0], code)) return map[i][1];
    return "";
}

/* ---- destinations (Destinations.kt:24-50) ---- */

void browse_open(const Item *it)
{
    if (!it) return;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.row = it->row;
    a.start_ms = -1;
    switch (it->kind) {
    case IT_CHANNEL: nav_go(NAV_CHANNEL, &a); break;
    case IT_GAME: nav_go(NAV_CATEGORY, &a); break;
    case IT_STREAM: nav_go(NAV_PLAYER, &a); break;
    default:
        if (it->kind == IT_CLIP) clipsseen_mark(it->id);
        nav_go(NAV_PLAYER, &a);
        break;
    }
}

void browse_context_menu(const Item *it)
{
    if (!it) return;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.row = it->row;
    a.start_ms = -1;
    nav_go(NAV_CTXMENU, &a);
}
