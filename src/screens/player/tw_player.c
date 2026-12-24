/*
 * Twitch requests of the live player (player_live.md 6.1, 9, 4, 7.2): the zapping rows fetched again by row type
 * (StreamZapper.kt), the six lists of the channel switcher (SwitcherLists.kt), the user lookup of the info corner and
 * the quality list of the master playlist (PlaybackUrlResolver.qualitiesFromMaster). Worker threads only (jobs.h);
 * everything that needs main-thread state (prefs, live history, favourites) is copied into a TwpCtx first.
 * Signed out Helix answers every request with 401 (no user token): the top, language and category
 * lists and the channel lookups then ask GQL like the browse page (tw_browse.c), the followed and recently watched
 * lists are not asked at all (no GQL way in the app; the switcher leaves them out, pl_switcher.c). The same when a
 * request finds the sign-in expired while the player runs (account.h acc_login_dead): that very
 * request goes on over GQL.
 */
#include "player_int.h"

#include "account.h"
#include "net.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "tw_browse.h"
#include "twitch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void twp_ctx(TwpCtx *c, RowType row, const Item *playing)
{
    memset(c, 0, sizeof *c);
    c->row = row;
    if (playing) {
        snprintf(c->game_id, sizeof c->game_id, "%s", playing->game_id);
        snprintf(c->login, sizeof c->login, "%s", playing->login);
        snprintf(c->user_id, sizeof c->user_id, "%s", playing->user_id);
    }
    pref_str_copy(PREF_prefs_languagerow, c->lang, sizeof c->lang);
    if (!c->lang[0]) snprintf(c->lang, sizeof c->lang, "en");
    c->nids = livehist_list(c->ids, TWP_MAX_IDS);
}

static TapiOpts opts(void)
{
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = 10000;
    return o;
}

/* GET helix/streams?<q> into out (Helix order); 0 = ok */
static int streams(const char *q, RowType row, ItemList *out)
{
    TapiOpts o = opts();
    Sj *root = NULL;
    int st = tapi_helix(&o, q, &root);
    if (st < 200 || st > 299 || !root) { sj_free(root); return -1; }
    Sj *data = sj_get(root, "data");
    int r = data ? (tapi_items(out, data, tapi_item_stream, row) < 0 ? -1 : 0) : -1;
    sj_free(root);
    return r;
}

/* the playing item's category, else looked up by its login (HomeData.kt:84-92) */
static void game_of(const TwpCtx *c, char *gid, size_t n)
{
    snprintf(gid, n, "%s", c->game_id);
    if (gid[0] && strcmp(gid, "0")) return;
    gid[0] = 0;
    if (!c->login[0] && !c->user_id[0]) return;
    if (!acc_signed_in()) {
        Item st;
        if (twb_gql_channel(c->user_id, c->login, NULL, &st) > 0) snprintf(gid, n, "%s", st.game_id);
        return;
    }
    char q[160];
    if (c->user_id[0]) snprintf(q, sizeof q, "streams?user_id=%s", c->user_id);
    else snprintf(q, sizeof q, "streams?user_login=%s", c->login);
    ItemList l;
    memset(&l, 0, sizeof l);
    if (streams(q, ROW_NONE, &l) == 0 && l.n > 0) snprintf(gid, n, "%s", l.v[0].game_id);
    items_free(&l);
}

static int by_viewers(const void *a, const void *b)
{
    long long va = ((const Item *)a)->viewers, vb = ((const Item *)b)->viewers;
    return va < vb ? 1 : va > vb ? -1 : 0;
}

static void sort_viewers(ItemList *l)
{
    /* stable: insertion sort keeps Helix's order between equal counts */
    for (int i = 1; i < l->n; i++) {
        Item t = l->v[i];
        int j = i;
        while (j > 0 && by_viewers(&l->v[j - 1], &t) > 0) { l->v[j] = l->v[j - 1]; j--; }
        l->v[j] = t;
    }
}

/* the history's own order: the channel watched last comes first */
static void sort_history(const TwpCtx *c, ItemList *l)
{
    int at = 0;
    for (int i = 0; i < c->nids && at < l->n; i++)
        for (int j = at; j < l->n; j++)
            if (!strcmp(l->v[j].user_id, c->ids[i])) {
                Item t = l->v[j];
                l->v[j] = l->v[at];
                l->v[at++] = t;
                break;
            }
}

static int history(const TwpCtx *c, RowType row, ItemList *out)
{
    if (c->nids <= 0) return 0;
    char q[2600];
    size_t k = (size_t)snprintf(q, sizeof q, "streams?first=100");
    for (int i = 0; i < c->nids && k < sizeof q - 40; i++)
        k += (size_t)snprintf(q + k, sizeof q - k, "&user_id=%s", c->ids[i]);
    return streams(q, row, out);
}

/* signed out: the GQL directory in viewer order (30 streams), rows set to the asked one */
static int gql_row(const char *game_id, const char *lang, RowType row, ItemList *out)
{
    int r = twb_streams_sorted(game_id, lang, TWB_SORT_VIEWERS, "", out);
    for (int i = 0; i < out->n; i++) out->v[i].row = row;
    out->cursor[0] = 0;
    return r;
}

static int row_signed_out(const TwpCtx *c, ItemList *out)
{
    char gid[24];
    switch (c->row) {
    case ROW_TOP_STREAMS: return gql_row(NULL, NULL, ROW_TOP_STREAMS, out);
    case ROW_LANGUAGE_STREAMS: return gql_row(NULL, c->lang, ROW_LANGUAGE_STREAMS, out);
    case ROW_CATEGORY:
    case ROW_CATEGORY_LANG:
        game_of(c, gid, sizeof gid);
        if (!gid[0]) return -1;
        return gql_row(gid, c->row == ROW_CATEGORY_LANG ? c->lang : NULL, c->row, out);
    default:
        return -1;   /* followed, recently watched: need the user token */
    }
}

static int row_helix(const TwpCtx *c, ItemList *out)
{
    char q[256], gid[24];
    TapiOpts o = opts();
    switch (c->row) {
    case ROW_FOLLOWED_LIVE: {
        int r = tw_followed_live(&o, out);
        for (int i = 0; i < out->n; i++) out->v[i].row = ROW_FOLLOWED_LIVE;
        return r < 0 ? -1 : 0;
    }
    case ROW_TOP_STREAMS:
        return streams("streams?first=100", ROW_TOP_STREAMS, out);
    case ROW_LANGUAGE_STREAMS:
        snprintf(q, sizeof q, "streams?first=100&language=%s", c->lang);
        return streams(q, ROW_LANGUAGE_STREAMS, out);
    case ROW_CATEGORY:
        game_of(c, gid, sizeof gid);
        if (!gid[0]) return -1;
        snprintf(q, sizeof q, "streams?first=100&game_id=%s", gid);
        return streams(q, ROW_CATEGORY, out);
    case ROW_CATEGORY_LANG:
        game_of(c, gid, sizeof gid);
        if (!gid[0]) return -1;
        snprintf(q, sizeof q, "streams?first=100&game_id=%s&language=%s", gid, c->lang);
        return streams(q, ROW_CATEGORY_LANG, out);
    case ROW_LIVE_HISTORY:
        return history(c, ROW_LIVE_HISTORY, out);
    default:
        return -1;
    }
}

int twp_row(const TwpCtx *c, ItemList *out)
{
    int r = acc_signed_in() ? row_helix(c, out) : -1;
    return r < 0 && !acc_signed_in() ? row_signed_out(c, out) : r;
}

/* SwitcherLists.kt: 0 followed, 1 same category, 2 category in your language, 3 recently watched, 4 top streams,
 * 5 top in your language; each sorted by viewers (HomeData.kt:64-69), followed with the favourites in front, recently
 * watched in its own order: the previous channel is next to the playing one (Android: by viewers) */
int twp_switcher_list(int list, const TwpCtx *c, ItemList *out)
{
    static const RowType rows[TWP_LISTS] = {
        ROW_FOLLOWED_LIVE, ROW_CATEGORY, ROW_CATEGORY_LANG, ROW_LIVE_HISTORY, ROW_TOP_STREAMS, ROW_LANGUAGE_STREAMS
    };
    if (list < 0 || list >= TWP_LISTS) return -1;
    TwpCtx cc = *c;
    cc.row = rows[list];
    int r = twp_row(&cc, out);
    if (r == 0) {
        if (list == 3) sort_history(&cc, out);
        else sort_viewers(out);
        /* followed: favourites first while the pref is on, as in the zapping row and on Home */
        if (list == 0 && pref_bool(PREF_pref_favorites_in_front_of_followed)) tw_favourites_front(out);
        if (out->n && acc_signed_in()) {   /* GQL's items come with their avatars */
            TapiOpts o = opts();
            tapi_users_fill(&o, out);   /* avatars of the info row */
        }
    }
    return r;
}

static int user_helix(const Item *it, Item *t)
{
    TapiOpts o = opts();
    Sj *root = NULL;
    char q[160];
    if (it->user_id[0]) snprintf(q, sizeof q, "users?id=%s", it->user_id);
    else if (it->login[0]) snprintf(q, sizeof q, "users?login=%s", it->login);
    else return -1;
    int st = tapi_helix(&o, q, &root);
    Sj *u = root ? sj_at(sj_get(root, "data"), 0) : NULL;
    if (st < 200 || st > 299 || !u) { sj_free(root); return -1; }
    memset(t, 0, sizeof *t);
    tapi_item_user(t, u);
    sj_free(root);
    return 0;
}

int twp_user(Item *it)
{
    Item t;
    int r = acc_signed_in() ? user_helix(it, &t) : -1;
    if (r < 0 && !acc_signed_in()) r = twb_gql_channel(it->user_id, it->login, &t, NULL);
    if (r < 0) return -1;
    if (!it->user_id[0]) snprintf(it->user_id, sizeof it->user_id, "%s", t.user_id);
    if (!it->login[0]) snprintf(it->login, sizeof it->login, "%s", t.login);
    /* the display name also replaces the login a link put in its place ("bonjwa" -> "Bonjwa") */
    if (t.name[0] && (!it->name[0] || !SDL_strcasecmp(it->name, it->login)))
        snprintf(it->name, sizeof it->name, "%s", t.name);
    if (!it->avatar[0]) snprintf(it->avatar, sizeof it->avatar, "%s", t.avatar);
    return 0;
}

/* The live stream of a channel by user id, else login (Helix streams): display name, category, title, viewers and start
 * of an item that came without them (a link, the hub's watch, a channel by its id). */
int twp_stream(const Item *it, Item *out)
{
    if (acc_signed_in()) {
        char q[160];
        if (it->user_id[0]) snprintf(q, sizeof q, "streams?user_id=%s", it->user_id);
        else if (it->login[0]) snprintf(q, sizeof q, "streams?user_login=%s", it->login);
        else return -1;
        ItemList l;
        memset(&l, 0, sizeof l);
        int r = streams(q, ROW_NONE, &l) == 0 && l.n > 0 ? 0 : -1;
        if (!r) *out = l.v[0];
        items_free(&l);
        if (!r || acc_signed_in()) return r;
    }
    return twb_gql_channel(it->user_id, it->login, NULL, out) > 0 ? 0 : -1;
}

/* the followed list in memory first, Helix only when it does not know */
int twp_follows(const char *user_id)
{
    if (!user_id || !user_id[0] || !acc_signed_in()) return -1;
    TapiOpts o = opts();
    return tw_follows_cached(user_id, o.prio, o.timeout_ms);
}

/* ---- qualities of the master playlist (PlaybackUrlResolver.kt:79-101) ---- */

static int height_of(const char *name)
{
    /* QualityMatch.parse: (\d{3,4})p */
    for (const char *p = name; *p; p++) {
        int d = 0;
        while (p[d] >= '0' && p[d] <= '9') d++;
        if ((d == 3 || d == 4) && p[d] == 'p' && (p == name || p[-1] < '0' || p[-1] > '9')) return atoi(p);
        if (d) p += d - 1;
    }
    return 0;
}

int twp_parse_master(const char *text, PlQuality *out, int max)
{
    int n = 0;
    if (max < 1) return 0;
    snprintf(out[n].name, sizeof out[n].name, "Auto");
    out[n++].height = 0;
    int audio = -1;
    PlQuality aq;
    memset(&aq, 0, sizeof aq);
    for (const char *p = text ? strstr(text, "NAME=\"") : NULL; p && n < max; p = strstr(p, "NAME=\"")) {
        p += 6;
        const char *e = strchr(p, '"');
        if (!e) break;
        char name[48];
        size_t len = (size_t)(e - p) < sizeof name - 1 ? (size_t)(e - p) : sizeof name - 1;
        memcpy(name, p, len);
        name[len] = 0;
        /* the next http...m3u8 after the name */
        const char *u = strstr(e, "http");
        if (!u) break;
        const char *ue = strstr(u, ".m3u8");
        if (!ue) break;
        /* PREMIUM_CONTENT variants are skipped (the line between the name and the URL) */
        const char *premium = strstr(e, "PREMIUM_CONTENT");
        p = ue;
        if (premium && premium < u) continue;
        int dup = 0;
        for (int i = 1; i < n; i++) if (!strcmp(out[i].name, name)) dup = 1;
        if (dup) continue;
        if (!SDL_strcasecmp(name, "audio_only") || !SDL_strcasecmp(name, "Audio Only")) {
            snprintf(aq.name, sizeof aq.name, "%s", name);
            aq.height = -1;
            audio = 1;
            continue;
        }
        snprintf(out[n].name, sizeof out[n].name, "%s", name);
        out[n].height = height_of(name);
        n++;
    }
    if (audio > 0 && n < max) out[n++] = aq;
    return n;
}

int twp_master_qualities(const char *login, PlQuality *out, int max)
{
    /* the master with the start path's token: no second token request per channel */
    char *text = ps_live_master(login);
    int n = text ? twp_parse_master(text, out, max) : 0;
    free(text);
    return n;
}

int twp_last_archive(const Item *channel, Item *out)
{
    if (!acc_signed_in()) return 1;   /* helix/videos needs the user token: no offer */
    Item ch = *channel;
    if (!ch.user_id[0] && twp_user(&ch) != 0) return -1;
    if (!ch.user_id[0]) return -1;
    TapiOpts o = opts();
    Sj *root = NULL;
    char q[96];
    snprintf(q, sizeof q, "videos?user_id=%s&first=1&type=archive", ch.user_id);
    int st = tapi_helix(&o, q, &root);
    Sj *v = root ? sj_at(sj_get(root, "data"), 0) : NULL;
    if (st < 200 || st > 299 || !v) { sj_free(root); return st >= 200 && st <= 299 ? 1 : -1; }
    memset(out, 0, sizeof *out);
    tapi_item_video(out, v);
    sj_free(root);
    if (!out->id[0]) return 1;
    out->row = ROW_CHANNEL_VIDEOS;
    out->offset_s = -1;
    out->progress_pct = -1;
    if (!out->login[0]) snprintf(out->login, sizeof out->login, "%s", ch.login);
    if (!out->name[0]) snprintf(out->name, sizeof out->name, "%s", ch.name);
    if (!out->avatar[0]) snprintf(out->avatar, sizeof out->avatar, "%s", ch.avatar);
    return 0;
}
