/*
 * Zapping (player_live.md 9; StreamZapper.kt) and the lookups of a new item (4: avatar, login, follow state).
 *
 * Left/Right and CH+/- step through the row the stream was opened from, without wrap-around: at either end the HUD
 * says player_zap_none; a stream that did not come from a zappable row says player_zap_unavailable (search, links;
 * the category page and the browse grid hand their list over);
 * other rows (clips, recordings) do nothing. Android fetches the row again from Helix on every press and only then
 * starts the neighbour, one network round trip per press. Here the row is fetched again in the background whenever
 * an item starts, and a press plays the neighbour of that fresh copy at once: same neighbours, same order (followed:
 * by viewers, favourites first while pref_favorites_in_front_of_followed is on), no wait - and the neighbour in the
 * direction of the last zap (ahead(); the right one in a new row) is prepared: 3 s after the picture of a first start,
 * 0.3 s after that of a zap (ps_prefetch_neighbour). The other side gets its token and, on the
 * LG, its playlists. Windows buffers the prepared one in the second player (pref_win_zap_warm).
 * The category page and the browse grid hand their loaded list over like home. Signed out the
 * row is never fetched again (Helix: 401) and a list in its own sort order is kept (NAVF_ROW_FIXED): the zaps go
 * through the handed-over list, its neighbours are prepared the same way.
 */
#include "player_int.h"

#include "account.h"
#include "jobs.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "store.h"
#include "strings_ids.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int zappable(RowType r)
{
    switch (r) {
    case ROW_FOLLOWED_LIVE: case ROW_LIVE_HISTORY: case ROW_TOP_STREAMS: case ROW_LANGUAGE_STREAMS:
    case ROW_CATEGORY: case ROW_CATEGORY_LANG:
        return 1;
    default:
        return 0;
    }
}

int pl_same_channel(const Item *a, const Item *b)
{
    if (a->user_id[0] && b->user_id[0]) return !strcmp(a->user_id, b->user_id);
    return a->login[0] && !SDL_strcasecmp(a->login, b->login);
}

/* ---- the row, fetched again ---- */

/* StreamZapper.onFollowedParsed -> UserSession.moveFavoritesToFront: favourites to the front of the followed row, only
 * while pref_favorites_in_front_of_followed is on (default true). Stable: the favourites keep the
 * row's viewer order among themselves, the others too. */
static void favorites_front(ItemList *l)
{
    if (!pref_bool(PREF_pref_favorites_in_front_of_followed)) return;
    ItemList s;
    memset(&s, 0, sizeof s);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < l->n; i++) {
            int fav = fav_has(l->v[i].user_id);
            if (fav == !pass) { Item *d = items_add(&s); if (d) *d = l->v[i]; }
        }
    items_free(l);
    *l = s;
}

typedef struct {
    TwpCtx c;
    ItemList out;
    int ok;
    Item playing;
} RowJob;

static void row_run(void *ud)
{
    RowJob *j = ud;
    j->ok = twp_row(&j->c, &j->out) == 0 && j->out.n > 0;
}

static int zaps_here(void)
{
    return zappable(pl.row) || (pl.row == ROW_NONE && pl.queue.n > 1);
}

static int zap_dir = 1;              /* the direction of the last zap in this row, 1 again for a new row */

void pl_zap_new_row(void)
{
    pl_last_keep_row();
    pl.row_fixed = 0;
    zap_dir = 1;
}

/* The side whose neighbour is prepared: the one the last zap went to (on the TVs too since: they kept
 * the right one, so every zap to the left started cold). At the row's end that side has nobody: then the other one, the
 * only zap left there, so a neighbour is always prepared. */
static int ahead(void)
{
    int j = pl.qi + zap_dir;
    return j >= 0 && j < pl.queue.n ? zap_dir : -zap_dir;
}

/* After the picture: stage 1 (the playback token only) for the neighbour behind and the second one
 * ahead. The one ahead gets token and stream (playstart.c, above); a zap back or a double zap ahead then starts without
 * a token request (229-318 ms on the C3), a zap back also without the master playlist (ps_prepare_lists). playstart runs
 * them one after the other on the ui lane and keeps six tokens. Called when PLAYING comes and when the fresh row arrives
 * while playing. The channel before (pl_last.c) is prepared like the one behind; after a jump to it and back it has the
 * neighbour's place (pl_zap_prefetch), then the one ahead is prepared like the one behind. */
void pl_zap_tokens(void)
{
    ps_prepare_lists(NULL);
    if (!pl_is_live()) return;
    const Item *last = pl_last_item();
    int hop = last && pl_last_jumped();
    if (pl.queue.n >= 2 && zaps_here()) {
        int d = ahead(), back = pl.qi - d, far = pl.qi + (hop ? d : 2 * d);
        if (back >= 0 && back < pl.queue.n) ps_prepare_token(pl.queue.v[back].login);
        if (far >= 0 && far < pl.queue.n) ps_prepare_token(pl.queue.v[far].login);
        if (hop) back = far;
        if (back >= 0 && back < pl.queue.n) ps_prepare_lists(pl.queue.v[back].login);
    }
    if (last && !hop) ps_prepare_lists(last->login);
}

static void row_done(void *ud, int dropped)
{
    RowJob *j = ud;
    if (!dropped && j->ok && pl.open && pl.has_item && pl_same_channel(&pl.cur, &j->playing)) {
        if (j->c.row == ROW_FOLLOWED_LIVE) favorites_front(&j->out);
        int at = -1;
        for (int i = 0; i < j->out.n; i++)
            if (pl_same_channel(&j->out.v[i], &pl.cur)) { at = i; break; }
        if (at >= 0) {
            items_free(&pl.queue);
            pl.queue = j->out;
            memset(&j->out, 0, sizeof j->out);
            pl.qi = at;
            pl_zap_prefetch();   /* the fresh row's neighbour */
            if (pl.status == PS_PLAYING) pl_zap_tokens();
        }
    }
    items_free(&j->out);
    free(j);
}

void pl_zap_refetch(void)
{
    /* signed out Helix answers 401 (every row, the followed one first): the handed-over row stays, as does a fixed
     * one (a category or browse list in its own order) */
    if (!pl.has_item || !zappable(pl.row) || pl.row_fixed || !acc_signed_in()) return;
    RowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    twp_ctx(&j->c, pl.row, &pl.cur);
    j->playing = pl.cur;
    if (!jobs_submit(JP_BACKGROUND, pl.gen, "pl_row", row_run, row_done, j)) free(j);
}

void pl_zap_prefetch(void)
{
    if (pl_switcher_prepares()) return;   /* the switcher's card holds the slot until it closes */
    int j = pl.qi + ahead();
    const Item *next = pl.queue.n > 1 && j >= 0 && j < pl.queue.n ? &pl.queue.v[j] : NULL, *last = pl_last_item();
    ps_prefetch_neighbour(last && (!next || pl_last_jumped()) ? last : next);
}

/* Android shows nothing here; on the TV nobody saw which channel came: the info corner of the
 * bar alone, without the bar's focus, so the next Left/Right zaps on */
void pl_zap_info(void)
{
    pl.zap_info_until = app_now() + PL_ZAP_INFO_MS;
    tween_to(&pl.zap_fade, 1.0f, ANIM_FAST, EASE_COME);
    app_dirty_at(pl.zap_info_until);
}

void pl_zap(int dir)
{
    if (!pl_is_live() || pl_multi_on()) return;
    int legacy_row = pl.row == ROW_NONE && pl.queue.n > 1;   /* a row handed over without its type: zap in it */
    if (!zappable(pl.row) && !legacy_row) {
        if (pl.row == ROW_SEARCH || pl.row == ROW_DEEPLINK || pl.row == ROW_NONE)
            pl_hud(tr(S_player_zap_unavailable), PL_HUD_NOTE_MS);
        return;
    }
    int j = pl.qi + dir;
    if (pl.queue.n < 2 || j < 0 || j >= pl.queue.n) {
        pl_hud(tr(S_player_zap_none), PL_HUD_NOTE_MS);
        return;
    }
    pl.qi = j;
    zap_dir = dir < 0 ? -1 : 1;
    Item it = pl.queue.v[j];
    if (it.row == ROW_NONE) it.row = pl.row;
    pl_play_item(&it, NULL, 0);
    pl_zap_info();
}

/* ---- lookups of a new item: avatar and login (PlayerViewModel.kt:245-257), follow state (FollowStatusChecker) ---- */

/* The display name replaces an empty one or the login a link put in its place (launch.c, the hub's watch:
 * "bonjwa" -> "Bonjwa"). */
static int take_name(Item *cur, const char *name)
{
    if (!name[0] || !strcmp(cur->name, name)) return 0;
    if (cur->name[0] && SDL_strcasecmp(cur->name, cur->login)) return 0;
    snprintf(cur->name, sizeof cur->name, "%s", name);
    return 1;
}

#define FILL(f) do { if (!cur->f[0] && got->f[0]) { snprintf(cur->f, sizeof cur->f, "%s", got->f); ch = 1; } } while (0)

/* What the Helix stream of the channel adds to an item that came without it (Android leaves it
 * empty, PlayerActivity.movieFromDeepLink): the display name as above, everything else only where empty. Never the
 * id or the kind: statstrack keys its session on them, a new id would start a new one. */
int pl_merge_info(Item *cur, const Item *got)
{
    int ch = 0;
    FILL(user_id);
    FILL(login);
    ch |= take_name(cur, got->name);
    FILL(game_id);
    FILL(game);
    FILL(title);
    FILL(language);
    FILL(type);
    FILL(thumb);
    if (!cur->viewers && got->viewers) { cur->viewers = got->viewers; ch = 1; }
    if (!cur->started_ms && got->started_ms) { cur->started_ms = got->started_ms; ch = 1; }
    return ch;
}
#undef FILL

typedef struct {
    Item it;
    int user_ok, follows;
} LookJob;

static void look_run(void *ud)
{
    LookJob *j = ud;
    if (!j->it.avatar[0] || !j->it.login[0] || !j->it.user_id[0]) j->user_ok = twp_user(&j->it) == 0;
    j->follows = twp_follows(j->it.user_id);
}

static void look_done(void *ud, int dropped)
{
    LookJob *j = ud;
    if (!dropped && pl.open && pl.has_item && pl_same_channel(&pl.cur, &j->it)) {
        int ch = 0;
        if (j->user_ok) {
            if (!pl.cur.avatar[0]) snprintf(pl.cur.avatar, sizeof pl.cur.avatar, "%s", j->it.avatar);
            if (!pl.cur.login[0]) { snprintf(pl.cur.login, sizeof pl.cur.login, "%s", j->it.login); ch = 1; }
            if (!pl.cur.user_id[0]) { snprintf(pl.cur.user_id, sizeof pl.cur.user_id, "%s", j->it.user_id); ch = 1; }
            ch |= take_name(&pl.cur, j->it.name);
        }
        if (pl.wait_login) {
            pl.wait_login = 0;
            if (pl.cur.login[0]) pl_retry();
            else pl.forced_error = 1;   /* no login for the user id: ERROR, no next channel offered */
        }
        pl.followed = j->follows;
        pl_publish();
        if (ch) pl_announce_info();     /* a channel by its id gets its name into the statistics */
        app_dirty();
    }
    free(j);
}

/* The stream info of an item that came without it (a link, the hub's watch, a channel by its id, a raid): category,
 * title, viewers, start and display name for the info corner, Home Assistant and the statistics.
 * A job of its own next to pl_look, so a channel known by its id does not wait for it before its picture starts.
 * Decided by where the item came from, not by empty fields: items from the app's rows never ask, even a stream
 * without a category or an offline channel. */
typedef struct {
    Item it, got;
    int ok;
} InfoJob;

static int needs_info(const Item *it)
{
    if (!it->user_id[0] && !it->login[0]) return 0;
    if (it->row != ROW_DEEPLINK && it->login[0]) return 0;   /* a row's item; only a raid comes by its id alone */
    return !it->game[0] || !it->started_ms;
}

static void info_run(void *ud)
{
    InfoJob *j = ud;
    j->ok = twp_stream(&j->it, &j->got) == 0;
}

static void info_done(void *ud, int dropped)
{
    InfoJob *j = ud;
    if (!dropped && j->ok && pl.open && pl.has_item && pl_same_channel(&pl.cur, &j->it) && pl_same_channel(&pl.cur, &j->got)
        && pl_merge_info(&pl.cur, &j->got)) {
        pl_publish();
        pl_announce_info();
        app_dirty();
    }
    free(j);
}

void pl_lookup(void)
{
    if (!pl.has_item || pl.builtin != 1) return;
    LookJob *j = calloc(1, sizeof *j);
    if (j) {
        j->it = pl.cur;
        j->follows = -1;
        if (!jobs_submit(JP_BACKGROUND, pl.gen, "pl_look", look_run, look_done, j)) free(j);
    }
    if (!needs_info(&pl.cur)) return;
    /* a channel by its id waits for its login first, then token and usher: its info follows the picture (or 2 s)
     * instead of competing with them */
    if (pl.wait_login) pl.info_at = app_now() + 2000;
    else pl_info_lookup();
}

/* The stream info job (above); player.c starts it once the picture of a channel by its id runs. */
void pl_info_lookup(void)
{
    if (!pl.open || !pl.has_item || pl.builtin != 1 || (pl.cur.game[0] && pl.cur.started_ms)) return;
    InfoJob *k = calloc(1, sizeof *k);
    if (!k) return;
    k->it = pl.cur;
    if (!jobs_submit(JP_BACKGROUND, pl.gen, "pl_info", info_run, info_done, k)) free(k);
}

#ifdef SHRUG_DESKTOP
#include "reg.h"
#include "testdrive.h"
/* "zap_fav_order <favourite ids> <row ids> <expected ids>" (comma lists, "-" = none): marks the favourites, orders the
 * row like a fetched followed row and fails unless the result is the expected order */
static int split_ids(char *s, char ids[][24], int max)
{
    int n = 0;
    if (!strcmp(s, "-")) return 0;
    for (char *t = strtok(s, ","); t && n < max; t = strtok(NULL, ",")) snprintf(ids[n++], 24, "%s", t);
    return n;
}

REGISTER_TD("zap_fav_order", td_zap_fav_order);
int td_zap_fav_order(const char *td_args_)
{
    char buf[600], *argv[3], fav[16][24], row[16][24], want[16][24];
    if (td_args(td_args_, argv, 3, buf, sizeof buf) != 3) return 1;
    int nf = split_ids(argv[0], fav, 16), nr = split_ids(argv[1], row, 16), nw = split_ids(argv[2], want, 16);
    for (int i = 0; i < nr; i++) fav_set(row[i], 0);
    for (int i = 0; i < nf; i++) fav_set(fav[i], 1);
    ItemList l;
    memset(&l, 0, sizeof l);
    for (int i = 0; i < nr; i++) {
        Item *it = items_add(&l);
        if (it) snprintf(it->user_id, sizeof it->user_id, "%s", row[i]);
    }
    favorites_front(&l);
    char have[400] = "";
    int bad = l.n != nw;
    for (int i = 0; i < l.n; i++) {
        size_t k = strlen(have);
        snprintf(have + k, sizeof have - k, "%s%s", i ? "," : "", l.v[i].user_id);
        if (i < nw && strcmp(l.v[i].user_id, want[i])) bad = 1;
    }
    for (int i = 0; i < nf; i++) fav_set(fav[i], 0);
    items_free(&l);
    if (bad) td_fail("zap_fav_order: %s", have);
    else td_log("zap_fav_order %s ok", have);
    return 0;
}
#endif
