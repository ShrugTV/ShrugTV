/*
 * testdrive words of the live player (PC build only; the scripts in tests/drive/P26/):
 *   player_row <login> [<login> ...]              the zapping row for the next player_open (items login0..n)
 *   player_open key=value ...                     opens NAV_PLAYER with one item: login name user_id game game_id
 *                                                 title viewers started (RFC 3339) lang thumb avatar row (top,
 *                                                 followed, category, history, language, search, link, none) index
 *   player_top [index]                            the top streams row from Helix (net replay), opened at index
 *   player_quality <name> [<name> ...]            the master's list without the network ("Auto" first)
 *   player_qselect <index>                        that entry of the list chosen in the quality menu
 *   player_raid <user id> <name>                  a raid of the playing channel
 *   player_notice <title> <text> [seconds]        a hub notice card
 *   player_follow <0|1>                           the follow state of the info corner
 *   player_volume_drag <from> <to>                a left-button drag on the bar's volume slider from one fraction
 *                                                 of its rail to another (0..1), as mouse events
 *   player_is <what> <value>                      overlay (none, controls, switcher, quality, stats, chat), status
 *                                                 (idle, buffering, playing, paused, ended, error), login, bar (index),
 *                                                 more (0/1), bar_visible (buttons in the row, "More" not
 *                                                 counted, #611), hud (text), quality (label), chat (0/1), rest (0/1),
 *                                                 pause_offered (0/1, the bar's Pause button, #623),
 *                                                 qi (row index), qn (row length), qn_min2 (1 = a row to
 *                                                 zap in), fixed (NAVF_ROW_FIXED, #637), open (0/1), cause (none,
 *                                                 network, geo, ...:
 *                                                 the error card's), cap (height cap),
 *                                                 grow (the card's picture: 0 none, 1 grows or stands, 2 goes, #696),
 *                                                 volume (the listener's level), muted (0/1), media_volume (what
 *                                                 the player got), volume_sign (0/1)
 */
#include "player_int.h"
#include "media.h"
#include "playerr.h"
#include "volume.h"

#include "clock.h"
#include "jobs.h"
#include "tapi.h"
#include "reg.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ItemList td_row;

static RowType row_by_name(const char *s)
{
    if (!strcmp(s, "top")) return ROW_TOP_STREAMS;
    if (!strcmp(s, "followed")) return ROW_FOLLOWED_LIVE;
    if (!strcmp(s, "category")) return ROW_CATEGORY;
    if (!strcmp(s, "category_lang")) return ROW_CATEGORY_LANG;
    if (!strcmp(s, "history")) return ROW_LIVE_HISTORY;
    if (!strcmp(s, "language")) return ROW_LANGUAGE_STREAMS;
    if (!strcmp(s, "search")) return ROW_SEARCH;
    if (!strcmp(s, "link")) return ROW_DEEPLINK;
    return ROW_NONE;
}

static void td_item_init(Item *it, const char *login)
{
    memset(it, 0, sizeof *it);
    it->kind = IT_STREAM;
    it->live = 1;
    it->offset_s = it->progress_pct = -1;
    snprintf(it->login, sizeof it->login, "%s", login);
    snprintf(it->name, sizeof it->name, "%s", login);
}

/* player_bar_pause <none|pause|play>: the bar's Pause button */
REGISTER_TD("player_bar_pause", td_player_bar_pause);
int td_player_bar_pause(const char *td_args_)
{
    static const char *names[] = { "none", "pause", "play" };
    int have = pl_bar_pause_button();
    if (strcmp(td_args_, names[have])) { td_fail("player_bar_pause: %s, expected %s", names[have], td_args_); return 1; }
    return 0;
}

REGISTER_TD("player_row", td_player_row);
int td_player_row(const char *td_args_)
{
    char buf[1024], *argv[32];
    int n = td_args(td_args_, argv, 32, buf, sizeof buf);
    items_free(&td_row);
    memset(&td_row, 0, sizeof td_row);
    for (int i = 0; i < n; i++) {
        Item *it = items_add(&td_row);
        if (!it) return 1;
        td_item_init(it, argv[i]);
        snprintf(it->user_id, sizeof it->user_id, "%d", 1000 + i);
        it->viewers = 1000 - i;
    }
    return 0;
}

/* player_multi <login>: the second stream beside the one that plays (the switcher's Menu key) */
REGISTER_TD("player_multi", td_player_multi);
int td_player_multi(const char *td_args_)
{
    Item it;
    td_item_init(&it, td_args_ ? td_args_ : "");
    pl_multi_start(&it);
    return 0;
}

REGISTER_TD("player_open", td_player_open);
int td_player_open(const char *td_args_)
{
    char buf[2048], *argv[32];
    int n = td_args(td_args_, argv, 32, buf, sizeof buf);
    Item it;
    td_item_init(&it, "");
    RowType row = ROW_NONE;
    int index = -1;
    for (int i = 0; i < n; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq) return 1;
        *eq = 0;
        const char *k = argv[i], *v = eq + 1;
        if (!strcmp(k, "login")) snprintf(it.login, sizeof it.login, "%s", v);
        else if (!strcmp(k, "name")) snprintf(it.name, sizeof it.name, "%s", v);
        else if (!strcmp(k, "user_id")) snprintf(it.user_id, sizeof it.user_id, "%s", v);
        else if (!strcmp(k, "game")) snprintf(it.game, sizeof it.game, "%s", v);
        else if (!strcmp(k, "game_id")) snprintf(it.game_id, sizeof it.game_id, "%s", v);
        else if (!strcmp(k, "title")) snprintf(it.title, sizeof it.title, "%s", v);
        else if (!strcmp(k, "viewers")) it.viewers = atoll(v);
        else if (!strcmp(k, "started")) it.started_ms = parse_rfc3339_ms(v);
        else if (!strcmp(k, "lang")) snprintf(it.language, sizeof it.language, "%s", v);
        else if (!strcmp(k, "thumb")) snprintf(it.thumb, sizeof it.thumb, "%s", v);
        else if (!strcmp(k, "avatar")) snprintf(it.avatar, sizeof it.avatar, "%s", v);
        else if (!strcmp(k, "row")) row = row_by_name(v);
        else if (!strcmp(k, "index")) index = atoi(v);
        else return 1;
    }
    if (!it.name[0]) snprintf(it.name, sizeof it.name, "%s", it.login);
    it.row = row;
    NavArg a;
    memset(&a, 0, sizeof a);
    if (td_row.n && index >= 0 && index < td_row.n) {
        for (int i = 0; i < td_row.n; i++) td_row.v[i].row = row;
        if (it.login[0]) {
            Item *q = &td_row.v[index];
            char uid[24];
            snprintf(uid, sizeof uid, "%s", q->user_id);
            *q = it;
            if (!q->user_id[0]) snprintf(q->user_id, sizeof q->user_id, "%s", uid);
        }
        a.item = &td_row.v[index];
        a.queue = &td_row;
        a.index = index;
    } else {
        a.item = &it;
    }
    a.row = row;
    a.start_ms = -1;
    nav_go(NAV_PLAYER, &a);
    return 0;
}

REGISTER_TD("player_quality", td_player_quality);
int td_player_quality(const char *td_args_)
{
    char buf[1024], *argv[PL_QMAX];
    int n = td_args(td_args_, argv, PL_QMAX - 1, buf, sizeof buf);
    char text[2048];
    size_t k = 0;
    for (int i = 0; i < n; i++)
        k += (size_t)snprintf(text + k, sizeof text - k, "#EXT-X-MEDIA:NAME=\"%s\"\nhttp://x/%d.m3u8\n", argv[i], i);
    if (!n) text[0] = 0;
    pl.nq = twp_parse_master(text, pl.q, PL_QMAX);
    pl.q_loaded = 1;
    app_dirty();
    return 0;
}

REGISTER_TD("player_qselect", td_player_qselect);
int td_player_qselect(const char *td_args_)
{
    int i = td_args_ ? atoi(td_args_) : -1;
    if (i < 0 || i >= pl.nq) return 1;
    pl_quality_select(i);
    return 0;
}

REGISTER_TD("player_raid", td_player_raid);
int td_player_raid(const char *td_args_)
{
    char buf[256], *argv[2];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) != 2) return 1;
    pl_raid_offer(argv[0], argv[1]);
    return 0;
}

REGISTER_TD("player_notice", td_player_notice);
int td_player_notice(const char *td_args_)
{
    char buf[1024], *argv[3];
    int n = td_args(td_args_, argv, 3, buf, sizeof buf);
    if (n < 2) return 1;
    pl_notice(argv[0], argv[1], NULL, n > 2 ? atoi(argv[2]) : 8);
    return 0;
}

REGISTER_TD("player_follow", td_player_follow);
int td_player_follow(const char *td_args_)
{
    pl.followed = td_args_ && atoi(td_args_) ? 1 : 0;
    app_dirty();
    return 0;
}

static const char *ov_name(PlOverlay o)
{
    static const char *const n[] = { "none", "controls", "switcher", "quality", "stats", "chat" };
    return o >= 0 && o <= OV_CHAT ? n[o] : "?";
}

static const char *status_name(PlStatus s)
{
    static const char *const n[] = { "idle", "buffering", "playing", "paused", "ended", "error" };
    return s >= 0 && s <= PS_ERROR ? n[s] : "?";
}

REGISTER_TD("player_volume_drag", td_player_volume_drag);
int td_player_volume_drag(const char *td_args_)
{
    char buf[64], *argv[2];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) != 2) { td_fail("player_volume_drag <from> <to>"); return 1; }
    Rectf r;
    if (!pl_bar_volume_hit(-1, -1, &r)) { td_fail("player_volume_drag: no volume slider on the screen"); return 0; }
    float from = (float)atof(argv[0]), to = (float)atof(argv[1]), y = r.y + r.h / 2;
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_MOUSEBUTTONDOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.state = SDL_PRESSED;
    e.button.x = (int)(r.x + r.w * from);
    e.button.y = (int)y;
    keys_feed_sdl(&e);
    for (int i = 1; i <= 4; i++) {
        memset(&e, 0, sizeof e);
        e.type = SDL_MOUSEMOTION;
        e.motion.x = (int)(r.x + r.w * (from + (to - from) * (float)i / 4.0f));
        e.motion.y = (int)y;
        keys_feed_sdl(&e);
    }
    memset(&e, 0, sizeof e);
    e.type = SDL_MOUSEBUTTONUP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.state = SDL_RELEASED;
    e.button.x = (int)(r.x + r.w * to);
    e.button.y = (int)y;
    keys_feed_sdl(&e);
    return 0;
}

REGISTER_TD("player_is", td_player_is);
int td_player_is(const char *td_args_)
{
    char buf[512], *argv[2];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) != 2) return 1;
    const char *w = argv[0], *v = argv[1];
    char have[200], q[64];
    if (!strcmp(w, "overlay")) snprintf(have, sizeof have, "%s", ov_name(pl.ov));
    else if (!strcmp(w, "status")) snprintf(have, sizeof have, "%s", status_name(pl.status));
    else if (!strcmp(w, "login")) snprintf(have, sizeof have, "%s", pl.cur.login);
    else if (!strcmp(w, "name")) snprintf(have, sizeof have, "%s", pl.cur.name);
    else if (!strcmp(w, "game")) snprintf(have, sizeof have, "%s", pl.cur.game);
    else if (!strcmp(w, "title")) snprintf(have, sizeof have, "%.190s", pl.cur.title);
    else if (!strcmp(w, "viewers")) snprintf(have, sizeof have, "%lld", pl.cur.viewers);
    else if (!strcmp(w, "user_id")) snprintf(have, sizeof have, "%s", pl.cur.user_id);
    else if (!strcmp(w, "started")) snprintf(have, sizeof have, "%d", pl.cur.started_ms > 0);
    else if (!strcmp(w, "bar")) snprintf(have, sizeof have, "%d", pl.bar_idx);
    else if (!strcmp(w, "more")) snprintf(have, sizeof have, "%d", pl.more_open);
    else if (!strcmp(w, "bar_visible")) snprintf(have, sizeof have, "%d", pl_bar_visible());
    else if (!strcmp(w, "hud")) snprintf(have, sizeof have, "%s", pl.hud_until ? pl.hud : "");
    else if (!strcmp(w, "quality")) snprintf(have, sizeof have, "%s", pl_quality_label(q, sizeof q));
    else if (!strcmp(w, "chat")) snprintf(have, sizeof have, "%d", pl.chat_on);
    else if (!strcmp(w, "rest")) snprintf(have, sizeof have, "%d", pl.rest);
    else if (!strcmp(w, "pause_offered")) snprintf(have, sizeof have, "%d", pl_pause_offered());
    else if (!strcmp(w, "qi")) snprintf(have, sizeof have, "%d", pl.qi);
    else if (!strcmp(w, "qn")) snprintf(have, sizeof have, "%d", pl.queue.n);
    else if (!strcmp(w, "qn_min2")) snprintf(have, sizeof have, "%d", pl.queue.n >= 2);
    else if (!strcmp(w, "fixed")) snprintf(have, sizeof have, "%d", pl.row_fixed);
    else if (!strcmp(w, "multi")) snprintf(have, sizeof have, "%d", pl_multi_on());
    else if (!strcmp(w, "window1") || !strcmp(w, "window2")) pl_multi_window(w[6] == '2', have, sizeof have);
    else if (!strcmp(w, "heard")) snprintf(have, sizeof have, "%d", media_volume() ? 1 : 2);
    else if (!strcmp(w, "open")) snprintf(have, sizeof have, "%d", pl.open);
    else if (!strcmp(w, "cause")) snprintf(have, sizeof have, "%s", pl.perr ? perr_name((PerrCause)pl.perr) : "none");
    else if (!strcmp(w, "cap")) snprintf(have, sizeof have, "%d", pl_quality_cap());
    else if (!strcmp(w, "grow")) snprintf(have, sizeof have, "%d", pl_grow_state());
    else if (!strcmp(w, "volume")) snprintf(have, sizeof have, "%d", vol_level());
    else if (!strcmp(w, "muted")) snprintf(have, sizeof have, "%d", vol_muted());
    else if (!strcmp(w, "media_volume")) snprintf(have, sizeof have, "%d", media_volume());
    else if (!strcmp(w, "volume_sign")) snprintf(have, sizeof have, "%d", pl_volume_sign_shown());
    else return 1;
    if (strcmp(have, v)) { td_fail("player_is %s: \"%s\", expected \"%s\"", w, have, v); return 0; }
    td_log("player_is %s %s ok", w, v);
    return 0;
}

/* ---- player_top: a real row of top streams (with avatars), as home's "Top streams" would hand it over ---- */

typedef struct { ItemList l; int index, ok; } TopJob;

static void top_run(void *ud)
{
    TopJob *j = ud;
    TwpCtx c;
    memset(&c, 0, sizeof c);
    c.row = ROW_TOP_STREAMS;
    j->ok = twp_row(&c, &j->l) == 0 && j->l.n > j->index;
    if (j->ok) {
        TapiOpts o;
        memset(&o, 0, sizeof o);
        o.prio = NETP_BACKGROUND;
        tapi_users_fill(&o, &j->l);
    }
}

static void top_done(void *ud, int dropped)
{
    TopJob *j = ud;
    if (!dropped && !j->ok) td_fail("player_top: no top streams (network or recording?)");
    if (!dropped && j->ok) {
        NavArg a;
        memset(&a, 0, sizeof a);
        a.item = &j->l.v[j->index];
        a.queue = &j->l;
        a.index = j->index;
        a.row = ROW_TOP_STREAMS;
        a.start_ms = -1;
        td_log("player_top: %s (%d in the row)", j->l.v[j->index].login, j->l.n);
        nav_go(NAV_PLAYER, &a);
    }
    items_free(&j->l);
    free(j);
}

REGISTER_TD("player_top", td_player_top);
int td_player_top(const char *td_args_)
{
    TopJob *j = calloc(1, sizeof *j);
    if (!j) return 1;
    j->index = td_args_ && td_args_[0] ? atoi(td_args_) : 0;
    if (!jobs_submit(JP_BACKGROUND, 0, NULL, top_run, top_done, j)) { free(j); return 1; }
    return 0;
}
