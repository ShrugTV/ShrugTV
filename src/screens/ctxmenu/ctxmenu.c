/*
 * Context menu of a card (P22; home.md 3.10, 4.8, 5.10; browse.md 0.4 "Menu key rule", "Long press OK"; Android
 * ui/tv/dialogs/ContextMenuActivity.kt).
 *
 * NAV_CTXMENU with NavArg.item = the card. Card pages open it on KA_LONG of K_OK and on KA_CLICK of K_MENU while a
 * card has the focus (docs/arch/P22.md). Android starts a translucent activity, so the page below stays visible and
 * keeps running: here an SCR_OVERLAY | SCR_MODAL screen that draws its own black 50 % scrim and the 800 px panel on
 * the right (surface, padding top 80 / sides 48): title (ExtraBold 20 sp), subtitle (stream title and the
 * GQL info line "n followers · description", 11 sp, max 4 lines), the message line after a history action (11 sp
 * accentLight; both 17 sp line height instead of 24), then the list (48/64 dp, no scale -
 * Android's 1.05 moved the text; 14 sp Medium with a 10 sp second line and a trailing Switch). Font and focus are the
 * design's: ink fill with background-coloured content (Android: Inter and the frame colour in
 * every design). "Remove from live history" is red (W_DANGER text, focused a red fill with white content,
 *).
 *
 * Entries: first, only on a recording with a saved position, "Play from the beginning" (webOS only,:
 * opens the player with start_ms 0 instead of the resume rule); then in Android's order: Follow (loading / Follow / Unfollow; opens NAV_FOLLOW_QR, whose Back result 36797
 * re-reads the follow state; a change invalidates the followed-channel cache and emits EV_FOLLOW), Channel profile,
 * favourite (only while follows == 1), the live history, Hide channel, Hide category. The live history fills itself
 *, so a channel in it has one entry, "remove"; once pressed it says "add" and takes the channel
 * back. Other channels have "add" only while pref_live_history_auto is off (Android always shows both).
 * Hiding switches the filter on with it and says where to undo it: before, the switch lit up and nothing was hidden
 * while "Use filters" was off; that switch and "Hide reruns" are not about the card and stand in
 * the settings alone. The follow state of a channel is only asked once the user profile is loaded (AppState.userProfileLoaded);
 * a failed Helix answer leaves "Follow …" (FollowStatusChecker reports nothing). A category's state comes from the
 * GQL followedGames list (an error counts as "not followed", FollowedGames.getList; like there, a followed category
 * with 0 viewers or hidden by the active filter counts as "not followed" too).
 * Keys: Up/Down move (pivot scrolling), OK (click) runs the entry, Back closes. Nothing else reaches the page below.
 */
#include "account.h"
#include "app.h"
#include "events.h"
#include "filter.h"
#include "category.h"
#include "channel.h"
#include "focus.h"
#include "gfx.h"
#include "jobs.h"
#include "keys.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "rise.h"
#include "scale.h"
#include "scr.h"
#include "scroll.h"
#include "settings_model.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "twitch.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* QrDialogs.kt FollowQrActivity.response: the follow state may have changed */
#define FOLLOW_RESULT 36797

typedef enum { E_FROM_START, E_FOLLOW, E_PROFILE, E_FAVORITE, E_HIST_ADD, E_HIST_REMOVE, E_HIDE_CHANNEL,
               E_HIDE_CATEGORY, E__N } EntryKind;

typedef struct {
    Item it;
    int game;                     /* Enums.ContentType.GAME */
    char game_name[96];           /* Movie.gameName: a category's name, else the stream's category */
    int follows;                  /* -1 = not known yet ("Follow …"), 0, 1 */
    int favorite;
    char info[720];               /* "n followers · description" */
    int ch_filtered, cat_filtered;   /* hidden now: in the list, and the filter is on */
    StrId message;                /* 0 = none */
    char note[300];               /* in its place after hiding: where to undo it, "" = none */
    EntryKind e[E__N];
    int n;
    ListNav nav;
    float list_top;               /* y of the list viewport (below the header) */
    int follow_reads;             /* loadFollow calls (testdrive) */
    int resumable;                /* a recording with a saved position: "Play from the beginning" */
    int hist_entry, in_hist;      /* there is an entry of the live history; the channel is in it */
} Ctx;

extern const ScreenDef ctxmenu_def;

#ifdef SHRUG_DESKTOP
/* testdrive: no network; ctxmenu_fake sets the answers */
static int fake_on, fake_follow = -1;
#endif

/* ---- entries ---- */

static void scroll_to_focus(Ctx *c);

static void build_entries(Ctx *c)
{
    /* the focused entry, kept by kind below */
    EntryKind had = c->n > 0 && c->nav.idx >= 0 && c->nav.idx < c->n ? c->e[c->nav.idx] : E__N;
    int n = 0;
    if (c->resumable) c->e[n++] = E_FROM_START;
    c->e[n++] = E_FOLLOW;
    if (!c->game) {
        c->e[n++] = E_PROFILE;
        if (c->follows == 1) c->e[n++] = E_FAVORITE;
        if (c->hist_entry) c->e[n++] = c->in_hist ? E_HIST_REMOVE : E_HIST_ADD;
    }
    if (!c->game) c->e[n++] = E_HIDE_CHANNEL;
    int stream_or_vod = c->it.kind == IT_STREAM || c->it.kind == IT_VOD;
    if ((c->game || stream_or_vod) && c->game_name[0]) c->e[n++] = E_HIDE_CATEGORY;
    c->n = n;
    c->nav.n = n;
    /* The focus stays on its entry when one appears or goes above it. Android's LazyColumn keys
     * the items by index, so there the focus stays on the position: "Favorite" arriving with the follow state under a
     * quick "Down, Down, OK" toggled the favourite instead of the history entry the user had reached. */
    int was = c->nav.idx;
    for (int i = 0; had != E__N && i < n; i++)
        if (c->e[i] == had) { c->nav.idx = i; break; }
    if (c->nav.idx >= n) c->nav.idx = n - 1;
    if (c->nav.idx < 0) c->nav.idx = 0;
    if (c->nav.idx != was && c->list_top > 0) scroll_to_focus(c);
}

static const char *entry_title(const Ctx *c, EntryKind k)
{
    switch (k) {
    case E_FROM_START: return tr(S_webos_ctx_from_beginning);
    case E_FOLLOW:
        return tr(c->follows == 1 ? S_dialog_menu_unfollow : c->follows == 0 ? S_dialog_menu_follow
                                                                               : S_dialog_menu_follow_loading);
    case E_PROFILE: return tr(S_dialog_menu_channel_profile);
    case E_FAVORITE: return tr(c->favorite ? S_dialog_menu_favorite_remove : S_dialog_menu_favorite_add);
    case E_HIST_ADD: return tr(S_dialog_menu_history_add);
    case E_HIST_REMOVE: return tr(S_dialog_menu_history_remove);
    case E_HIDE_CHANNEL: return tr(S_dialog_menu_hide_channel);
    case E_HIDE_CATEGORY: return tr(S_dialog_menu_hide_category);
    default: return "";
    }
}

static const char *entry_sub(const Ctx *c, EntryKind k)
{
    if (k == E_HIDE_CHANNEL) return c->it.name;
    if (k == E_HIDE_CATEGORY) return c->game_name;
    return NULL;
}

/* switch state, -1 = no switch */
static int entry_switch(const Ctx *c, EntryKind k)
{
    switch (k) {
    case E_FAVORITE: return c->favorite;
    case E_HIDE_CHANNEL: return c->ch_filtered;
    case E_HIDE_CATEGORY: return c->cat_filtered;
    default: return -1;
    }
}

/* ---- follow state and info line (worker jobs) ---- */

typedef struct {
    Screen *s;
    unsigned gen;
    int game, after_dialog, before;
    char id[48], login[64];
    int result;                   /* follow: -1 = no answer */
    char info[720];
} Job_;

static void follow_run(void *ud)
{
    Job_ *j = ud;
    TapiOpts o = { NETP_VISIBLE, 3000, 0 };
    j->result = -1;
    if (!j->game) {
        /* -1: FollowStatusChecker reports nothing. On open the followed list answers first;
         * after the QR dialog the follow may have changed elsewhere, so Helix is asked */
        j->result = j->after_dialog ? tapi_follows_channel(&o, j->id) : tw_follows_cached(j->id, o.prio, o.timeout_ms);
        return;
    }
    /* FollowedGames.isFollowed: GQL user(login).followedGames(first: 100); any error = an empty list = false.
     * GqlParser.parseFollowedGames keeps only categories with viewers that FilterSettings.addIfNotFiltered lets
     * through, so a followed category with 0 viewers, or hidden while "Use filters" is on, reads as "not followed"
     * (Android's effective behaviour, kept; docs/arch/P22.md "Open") */
    j->result = 0;
    if (!j->login[0]) return;
    char body[640];
    snprintf(body, sizeof body,
             "{\"query\":\"query {\\r\\n  user(login: \\\"%s\\\") {\\r\\n    followedGames(first: 100)\\r\\n    {\\r\\n"
             "        nodes\\r\\n        {\\r\\n            id\\r\\n            displayName\\r\\n            boxArtURL\\r\\n"
             "            viewersCount \\r\\n        }\\r\\n    }\\r\\n  }\\r\\n}\"}", j->login);
    o.no_auth = 1;
    Sj *root = NULL;
    if (tapi_gql(&o, body, &root) != 200 || !root) { sj_free(root); return; }
    Sj *nodes = sj_get(sj_get(sj_get(sj_get(root, "data"), "user"), "followedGames"), "nodes");
    for (int i = 0; i < sj_len(nodes); i++) {
        Sj *g = sj_at(nodes, i);
        char gid[48];
        long long v = sj_ll(g, "id", -1);
        if (v >= 0) snprintf(gid, sizeof gid, "%lld", v);
        else snprintf(gid, sizeof gid, "%s", sj_str(g, "id"));
        if (!gid[0] || strcmp(gid, j->id)) continue;
        Item node;
        memset(&node, 0, sizeof node);
        node.kind = IT_GAME;
        snprintf(node.name, sizeof node.name, "%s", sj_str(g, "displayName"));
        snprintf(node.game, sizeof node.game, "%s", node.name);
        if (sj_ll(g, "viewersCount", 0) > 0 && !filter_hides_item(&node)) j->result = 1;
        break;
    }
    sj_free(root);
}

static void free_str(void *p) { free(p); }

static void report_follow(Screen *s, int updated, int after_dialog, int before)
{
    Ctx *c = s->st;
    c->follows = updated;
    if (after_dialog && before != updated) {
        if (!c->game) tw_followed_invalidate();
        /* FOLLOW_CHANNEL_CHANGED / FOLLOW_GAME_CHANGED: the next home reload is a full one */
        char *id = strdup(c->game ? (c->it.game_id[0] ? c->it.game_id : c->it.id) : c->it.user_id);
        app_emit(EV_FOLLOW, c->game, id, free_str);
    }
    build_entries(c);
    app_dirty();
}

static void follow_done(void *ud, int dropped)
{
    Job_ *j = ud;
    if (!dropped && nav_alive(j->gen) && j->result >= 0) report_follow(j->s, j->result, j->after_dialog, j->before);
    free(j);
}

static void load_follow(Screen *s, int after_dialog)
{
    Ctx *c = s->st;
    c->follow_reads++;
    int before = c->follows;
#ifdef SHRUG_DESKTOP
    if (fake_on) {
        if (fake_follow >= 0) report_follow(s, fake_follow, after_dialog, before);
        return;
    }
#endif
    if (!c->game && !acc_profile_loaded()) return;     /* stays "Follow …" for the life of the menu */
    if (!c->game && !after_dialog) {
        /* the followed list in memory answers in the first frame: no request, no "Favorite" appearing later */
        int f = tw_follows_peek(c->it.user_id);
        if (f >= 0) { report_follow(s, f, 0, before); return; }
    }
    Job_ *j = calloc(1, sizeof *j);
    if (!j) return;
    j->s = s;
    j->gen = s->gen;
    j->game = c->game;
    j->after_dialog = after_dialog;
    j->before = before;
    snprintf(j->id, sizeof j->id, "%s", c->game ? (c->it.game_id[0] ? c->it.game_id : c->it.id) : c->it.user_id);
    if (c->game) {
        Account a;
        acc_copy(&a);
        snprintf(j->login, sizeof j->login, "%s", a.login);
    }
    if (!jobs_submit(JP_VISIBLE, s->gen, NULL, follow_run, follow_done, j)) free(j);
}

static int numeric(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

/* GqlApi.getUserProfile: followers.totalCount and description -> "n followers · description" */
static void info_run(void *ud)
{
    Job_ *j = ud;
    char body[512];
    snprintf(body, sizeof body,
             "{\"query\":\"query {\\r\\n  user(id: %s) {\\r\\n    description\\r\\n    profileImageURL(width:300)\\r\\n"
             "    bannerImageURL\\r\\n    followers {\\r\\n      totalCount\\r\\n    }\\r\\n  }\\r\\n}\",\"variables\":{}}",
             j->id);
    TapiOpts o = { NETP_VISIBLE, 3000, 1 };
    Sj *root = NULL;
    if (tapi_gql(&o, body, &root) != 200 || !root) { sj_free(root); return; }
    Sj *u = sj_get(sj_get(root, "data"), "user");
    if (u && u->type == SJ_OBJ) {
        Sj *f = sj_get(u, "followers");
        long long n = f ? sj_ll(f, "totalCount", -1) : -1;
        const char *desc = sj_str_or_null(u, "description");
        char a[96] = "";
        if (n >= 0) TRP(a, sizeof a, P_dialog_menu_followers, n, TA_D(n));
        int blank = 1;
        for (const char *p = desc; p && *p; p++)
            if (!isspace((unsigned char)*p)) { blank = 0; break; }
        if (a[0] && !blank) snprintf(j->info, sizeof j->info, "%s \xC2\xB7 %s", a, desc);
        else snprintf(j->info, sizeof j->info, "%s", a[0] ? a : blank ? "" : desc);
    }
    sj_free(root);
}

static void info_done(void *ud, int dropped)
{
    Job_ *j = ud;
    if (!dropped && nav_alive(j->gen) && j->info[0]) {
        Ctx *c = j->s->st;
        snprintf(c->info, sizeof c->info, "%s", j->info);
        app_dirty();
    }
    free(j);
}

static void load_info(Screen *s)
{
    Ctx *c = s->st;
#ifdef SHRUG_DESKTOP
    if (fake_on) return;
#endif
    if (!numeric(c->it.user_id)) return;
    Job_ *j = calloc(1, sizeof *j);
    if (!j) return;
    j->s = s;
    j->gen = s->gen;
    snprintf(j->id, sizeof j->id, "%s", c->it.user_id);
    if (!jobs_submit(JP_VISIBLE, s->gen, NULL, info_run, info_done, j)) free(j);
}

/* ---- screen ---- */

/* no focus under this overlay (like dialog.c since): while it is on top the
 * page beneath draws no focus and no hover. focus.c keeps one probe; a dialog above replaces it, so tick (runs before
 * every draw) names ours again while we are on top: two stores, no draw. */
static int cm_covers(void)
{
    Screen *t = nav_top();
    return t && (t->def == &ctxmenu_def);
}

/* "Guzu hidden. Undo: Settings -> Start & home screen -> Hide channels & categories": the page's titles come from the
 * settings tree, so the way stays right when the tree changes */
static void hidden_note(Ctx *c, const char *name)
{
    int page = sm_find("pref_filtering_main"), up = page < 0 ? -1 : sm_node(page)->parent;
    while (up >= 0 && sm_node(up)->kind != SN_SCREEN) up = sm_node(up)->parent;
    if (up < 0) return;
    TRF(c->note, sizeof c->note, S_webos_ctx_hidden, TA_S(name), TA_S(tr(sm_node(up)->title)),
        TA_S(tr(sm_node(page)->title)));
}

/* the switches "Hide channel" and "Hide category": the name into the list and the filter on, one EV_PREFS for both */
static void set_hidden(Ctx *c, int channel, int on)
{
    const char *name = channel ? c->it.name : c->game_name;
    c->message = 0;
    prefs_batch_begin();
    if (on) {
        if (channel) filter_add_channel(name); else filter_add_category(name);
        pref_set_bool(PREF_pref_filtering_use_filtering, 1);
        hidden_note(c, name);
    } else {
        if (channel) filter_remove_channel(name); else filter_remove_category(name);
    }
    prefs_batch_end();
}

static int cm_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(cm_covers);
    return 0;
}

static int in_live_history(const char *user_id)
{
    char ids[100][24];
    int n = livehist_list(ids, COUNT_OF(ids));
    for (int i = 0; i < n; i++)
        if (!strcmp(ids[i], user_id)) return 1;
    return 0;
}

static void cm_enter(Screen *s, const void *arg)
{
    Ctx *c = s->st;
    c->it = *(const Item *)arg;
    c->game = c->it.kind == IT_GAME;
    snprintf(c->game_name, sizeof c->game_name, "%s",
             c->game ? (c->it.game[0] ? c->it.game : c->it.name) : c->it.game);
    c->follows = -1;
    c->ch_filtered = c->it.name[0] && filter_hides_channel(c->it.name);
    c->cat_filtered = c->game_name[0] && filter_hides_category(c->game_name);
    if (!c->game) {
        c->favorite = c->it.user_id[0] && fav_has(c->it.user_id);
        c->in_hist = in_live_history(c->it.user_id);
        c->hist_entry = c->in_hist || !pref_bool(PREF_pref_live_history_auto);
    }
    /* a recording the user has watched part of (clips have no saved position) */
    if (c->it.kind == IT_VOD) {
        long long vid = c->it.vod_id > 0 ? c->it.vod_id : atoll(c->it.id);
        c->resumable = vid > 0 && progress_position_ms(vid) > 0;
    }
    if (!pref_bool(PREF_pref_filtering_use_filtering)) c->ch_filtered = c->cat_filtered = 0;   /* listed, not hidden */
    c->nav.idx = 0;
    build_entries(c);
    load_follow(s, 0);
    if (!c->game) load_info(s);
    /* "Channel profile" is one press away: its page loads while the menu stays open, at once:
     * opening the menu is the decision, there is nothing to scroll past (it waited 400 ms) */
    if (!c->game) channel_prefetch_now(&c->it);
    else category_prefetch_now(&c->it);   /* "open category" is one press away */
    focus_cover(cm_covers);
}

static void run_entry(Screen *s, EntryKind k)
{
    Ctx *c = s->st;
    c->note[0] = 0;
    switch (k) {
    case E_FROM_START: {
        Item it = c->it;          /* the menu's state goes with nav_pop */
        NavArg a = { 0 };
        a.item = &it;
        a.row = it.row;
        a.start_ms = 0;           /* not the resume rule: from 0 */
        nav_pop();
        nav_go(NAV_PLAYER, &a);
        return;
    }
    case E_FOLLOW: {
        NavArg a = { 0 };
        a.item = &c->it;
        a.row = c->it.row;
        nav_go(NAV_FOLLOW_QR, &a);
        return;
    }
    case E_PROFILE: {
        Item it = c->it;          /* the menu's state goes with nav_pop */
        NavArg a = { 0 };
        a.item = &it;
        a.row = it.row;
        a.start_ms = -1;
        nav_pop();
        nav_go(NAV_CHANNEL, &a);
        return;
    }
    case E_FAVORITE:
        /* written at once (Android: undispatched, NonCancellable); fav_set emits EV_STORE ST_FAVORITES */
        c->favorite = !c->favorite;
        fav_set(c->it.user_id, c->favorite);
        break;
    case E_HIST_ADD:
        livehist_add(c->it.user_id);
        c->in_hist = 1;
        c->message = S_dialog_menu_history_added;
        break;
    case E_HIST_REMOVE:
        livehist_remove(c->it.user_id);     /* LiveHistoryChannelRemovedEvent: EV_STORE ST_LIVE_HISTORY */
        c->in_hist = 0;
        c->message = S_dialog_menu_history_removed;
        break;
    case E_HIDE_CHANNEL:
        set_hidden(c, 1, c->ch_filtered = !c->ch_filtered);
        break;
    case E_HIDE_CATEGORY:
        set_hidden(c, 0, c->cat_filtered = !c->cat_filtered);
        break;
    default: break;
    }
    build_entries(c);
    app_dirty();
}

/* list geometry: item heights and the scroll content (used by key and draw) */
#define PANEL_X (SCREEN_W - dp(400))
#define PAD_TOP dp(40)
#define PAD_SIDE dp(24)
#define LIST_PAD_TOP dp(16)
#define LIST_PAD_BOTTOM dp(40)
#define LIST_GAP dp(4)
#define ITEM_PAD_H dp(16)
#define ITEM_PAD_V dp(12)
#define TRAIL_GAP dp(8)
#define SWITCH_W dp(40)
#define SWITCH_H dp(24)

static TextStyle spaced(float sp, int weight, float tracking_sp)
{
    TextStyle t = text_style(sp, weight);
    t.tracking = tracking_sp * 2.0f * T.s.textScale;
    return t;
}

/* the theme's font (Android set Inter in every design); the entries like every list to pick from
 * (picklist.h) */
static TextStyle st_title(void) { return spaced(FS_TITLE, FW_EXTRABOLD, 0.5f); }
static TextStyle st_sub(void) { return spaced(FS_NOTE, FW_REGULAR, 0.5f); }
static TextStyle st_head(void) { return text_style(FS_SECTION, FW_MEDIUM); }
static TextStyle st_supp(void) { return spaced(FS_SUB, FW_REGULAR, 0.4f); }

/* A Compose text block (LineHeightStyle Trim.Both): one line = the natural box, n lines (n - 1) * lh + natural */
static float block(const char *s, const TextStyle *st0, float line_h_sp, float max_w, int max_lines, float x, float y,
                   Argb col, int draw)
{
    if (!s || !*s) return 0;
    TextStyle st = *st0;
    TextBox box = { max_w, max_lines, TXT_LEFT };
    TextMetrics m = text_measure(s, &st, &box);
    float nat = text_line_height(&st);
    if (m.lines <= 1) {
        if (draw) text_draw(s, &st, &box, x, y, col);
        return nat;
    }
    float lh = line_h_sp * 2.0f * T.s.textScale;
    float top = nat > 0 ? (lh - nat) * m.ascent / nat : 0;
    st.line_h = lh;
    if (draw) text_draw(s, &st, &box, x, y - top, col);
    return (m.lines - 1) * lh + nat;
}

static float item_h(const Ctx *c, int i)
{
    TextStyle h = st_head(), sp = st_supp();
    const char *sub = entry_sub(c, c->e[i]);
    int has_sub = sub && *sub;
    float content = text_line_height(&h) + (has_sub ? text_line_height(&sp) : 0);
    if (entry_switch(c, c->e[i]) >= 0 && content < SWITCH_H) content = SWITCH_H;
    float min = dp(has_sub ? 64 : 48);
    float hh = content + 2 * ITEM_PAD_V;
    return hh < min ? min : hh;
}

/* The header's info lines (11 sp) at 17 sp apart instead of bodyLarge's 24 sp: with 24 sp every
 * line stood as far from the next as the entries below and read like one of them */
#define HEAD_LINE_SP 17

/* header height (title, subtitle, message) = the list's top */
static float header(const Ctx *c, int draw, const char *subtitle)
{
    const float x = PANEL_X + PAD_SIDE, w = dp(400) - 2 * PAD_SIDE;
    float y = PAD_TOP;
    TextStyle ts = st_title(), ss = st_sub();
    const char *title = c->game ? c->game_name : c->it.name;
    if (c->game && !*title) title = c->it.title;
    /* Text("") still takes one line */
    if (draw) block(*title ? title : " ", &ts, 24, w, 1, x, y, T.c.text, 1);
    y += text_line_height(&ts);
    if (*subtitle) {
        y += dp(6);
        y += block(subtitle, &ss, HEAD_LINE_SP, w, 4, x, y, T.c.textMuted, draw);
    }
    if (c->note[0] || c->message) {
        y += dp(6);
        y += block(c->note[0] ? c->note : tr(c->message), &ss, HEAD_LINE_SP, w, 0, x, y, T.c.accentLight, draw);
    }
    return y;
}

static void make_subtitle(const Ctx *c, char *out, size_t n)
{
    int has_title = 0;
    if (!c->game)
        for (const char *p = c->it.title; *p; p++)
            if (!isspace((unsigned char)*p)) { has_title = 1; break; }
    int has_info = 0;
    for (const char *p = c->info; *p; p++)
        if (!isspace((unsigned char)*p)) { has_info = 1; break; }
    snprintf(out, n, "%s%s%s", has_title ? c->it.title : "", has_title && has_info ? "\n" : "", has_info ? c->info : "");
}

static float content_h(const Ctx *c)
{
    float h = LIST_PAD_TOP + LIST_PAD_BOTTOM;
    for (int i = 0; i < c->n; i++) h += item_h(c, i) + (i ? LIST_GAP : 0);
    return h;
}

static float item_pos(const Ctx *c, int idx)
{
    float y = LIST_PAD_TOP;
    for (int i = 0; i < idx; i++) y += item_h(c, i) + LIST_GAP;
    return y;
}

static void scroll_to_focus(Ctx *c)
{
    c->nav.vert.content = content_h(c);
    c->nav.vert.viewport = SCREEN_H - c->list_top;
    scroller_focus(&c->nav.vert, item_pos(c, c->nav.idx), item_h(c, c->nav.idx), PIVOT_DEFAULT);
}

static int cm_key(Screen *s, const KeyEv *k)
{
    Ctx *c = s->st;
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        if (c->nav.idx >= 0 && c->nav.idx < c->n) run_entry(s, c->e[c->nav.idx]);
        return 1;
    }
    if (listnav_key(&c->nav, k) == NAVR_MOVED) {
        scroll_to_focus(c);
        app_dirty();
    }
    return 1;                     /* modal: nothing reaches the page below */
}

static void cm_result(Screen *s, int code, const void *data)
{
    (void)data;
    if (code == FOLLOW_RESULT) load_follow(s, 1);
}

static void draw_item(const Ctx *c, int i, float x, float y, float w, int focused)
{
    EntryKind k = c->e[i];
    float h = item_h(c, i);
    (void)focus_fx(fid(c, 22, i), FX_LIST, focused, 0);
    Rectf r = rectf(x, y, w, h);
    focus_hit_rect(fid(c, 22, i), r, focused);   /* no ring: pointer hits (#476) */
    focused = focus_lit(fid(c, 22, i), focused);  /* mouse mode: the entry under the pointer */
    /* no scale: ListItem's 1.05 moved the text 16 px sideways and the fill past the panel's
     * padding; the fill alone shows the focus */
    /* an entry that removes something is red (like BTN_DANGER): red text, focused a red fill
     * with white content */
    int danger = k == E_HIST_REMOVE;
    /* the fill and its content like every focus (buttons B), not the design's frame colour */
    if (focused) gfx_rrect(r, rad(RAD_S), danger ? W_DANGER : T.c.ink);
    Argb fg = danger ? (focused ? 0xFFFFFFFFu : w_danger_text()) : focused ? T.c.background : T.c.text;
    Argb sub_c = danger ? fg : argb_fade(fg, 0.8f);   /* measured in ref 14: #C3C3C7 = text at 0.8 on the surface */
    TextStyle hs = st_head(), ss = st_supp();
    int sw = entry_switch(c, k);
    float tx = x + ITEM_PAD_H, tw = w - 2 * ITEM_PAD_H - (sw >= 0 ? SWITCH_W + TRAIL_GAP : 0);
    const char *sub = entry_sub(c, k);
    int has_sub = sub && *sub;
    float th = text_line_height(&hs) + (has_sub ? text_line_height(&ss) : 0);
    float ty = y + (h - th) / 2;
    TextBox one = { tw, 1, TXT_LEFT };
    text_draw(entry_title(c, k), &hs, &one, tx, ty, fg);
    if (has_sub) text_draw(sub, &ss, &one, tx, ty + text_line_height(&hs), sub_c);
    if (sw >= 0) w_switch(x + w - ITEM_PAD_H - SWITCH_W, y + (h - SWITCH_H) / 2, sw, focused, 0);
}

static void cm_draw(Screen *s)
{
    Ctx *c = s->st;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    gfx_tag("ctxmenu");
    /* the scrim stops at the opaque panel: same picture, one 800 x 1080 blend less per frame. Both start above the screen:
     * the menu rises while it comes in (rise.h) and must not uncover the page's first rows */
    gfx_fill(rectf(0, -RISE_PX, PANEL_X, SCREEN_H + RISE_PX), 0x80000000u);
    gfx_fill(rectf(PANEL_X, -RISE_PX, dp(400), SCREEN_H + RISE_PX), T.c.surface);
    static char subtitle[1400];
    make_subtitle(c, subtitle, sizeof subtitle);
    c->list_top = header(c, 1, subtitle);
    c->nav.vert.content = content_h(c);
    c->nav.vert.viewport = SCREEN_H - c->list_top;
    float off = scroller_offset(&c->nav.vert);
    const float x = PANEL_X + PAD_SIDE, w = dp(400) - 2 * PAD_SIDE;
    /* LazyColumn clips in the scroll direction only: the scaled focus fill may reach past the side padding */
    gfx_push_clip(rectf(0, c->list_top, SCREEN_W, SCREEN_H - c->list_top));
    for (int o = 0; o < c->n; o++) {
        int i = focus_draw_order(o, c->nav.idx, c->n);
        float y = c->list_top + item_pos(c, i) - off;
        float h = item_h(c, i);
        if (y > SCREEN_H + dp(8) || y + h < c->list_top - dp(8)) continue;
        draw_item(c, i, x, y, w, i == c->nav.idx);
    }
    gfx_pop_clip();
    gfx_tag(NULL);
}

const ScreenDef ctxmenu_def = {
    "ctxmenu", sizeof(Ctx), SCR_OVERLAY | SCR_MODAL, TRANS_SLIDE_UP, TRANS_NONE,
    cm_enter, NULL, NULL, NULL, cm_key, NULL, cm_tick, cm_draw, NULL, cm_result
};
REGISTER_SCREEN(ctxmenu_def);

REGISTER_ROUTE(NAV_CTXMENU, ctxmenu_route, 10);
void ctxmenu_route(const struct NavArg *a)
{
    /* ContextMenuActivity finishes at once without an item */
    if (!a || !a->item || a->item->kind == IT_ACTION) return;
    nav_push(&ctxmenu_def, a->item);
}

#ifdef SHRUG_DESKTOP
/* ---- testdrive (PC build) ---- */

static Ctx *top_ctx(void)
{
    Screen *s = nav_find(&ctxmenu_def);
    return s ? s->st : NULL;
}

static int kind_of(const char *s)
{
    static const char *names[] = { "stream", "channel", "game", "vod", "clip" };
    for (int i = 0; i < 5; i++)
        if (!strcmp(s, names[i])) return i;
    return -1;
}

/* ctxmenu_open <stream|channel|game|vod|clip> <user_id|game_id> <login> "<name>" "<game>" "<title>" ["<avatar>"]
 * [<vod id>]: opens NAV_CTXMENU (and NAV_FOLLOW_QR from it) for a made-up card; a recording's id (its saved position
 * decides "Play from the beginning") */
REGISTER_TD("ctxmenu_open", td_ctxmenu_open);
int td_ctxmenu_open(const char *args)
{
    char *av[8], buf[1200];
    int n = td_args(args, av, 8, buf, sizeof buf);
    int k = n > 0 ? kind_of(av[0]) : -1;
    if (n < 6 || k < 0) { td_fail("ctxmenu_open: usage ctxmenu_open <kind> <id> <login> <name> <game> <title>"); return 1; }
    static const ItemKind kinds[] = { IT_STREAM, IT_CHANNEL, IT_GAME, IT_VOD, IT_CLIP };
    static Item it;
    memset(&it, 0, sizeof it);
    it.kind = kinds[k];
    it.offset_s = it.progress_pct = -1;
    if (it.kind == IT_GAME) {
        snprintf(it.id, sizeof it.id, "%s", av[1]);
        snprintf(it.game_id, sizeof it.game_id, "%s", av[1]);
        snprintf(it.name, sizeof it.name, "%s", av[4]);
        snprintf(it.game, sizeof it.game, "%s", av[4]);
    } else {
        snprintf(it.user_id, sizeof it.user_id, "%s", av[1]);
        snprintf(it.login, sizeof it.login, "%s", av[2]);
        snprintf(it.name, sizeof it.name, "%s", av[3]);
        snprintf(it.game, sizeof it.game, "%s", av[4]);
        snprintf(it.title, sizeof it.title, "%s", av[5]);
        if (n > 6) snprintf(it.avatar, sizeof it.avatar, "%s", av[6]);
        if (n > 7 && it.kind == IT_VOD) {
            snprintf(it.id, sizeof it.id, "%s", av[7]);
            it.vod_id = atoll(av[7]);
        }
        if (it.kind == IT_STREAM) { snprintf(it.type, sizeof it.type, "live"); it.live = 1; }
    }
    NavArg a = { 0 };
    a.item = &it;
    nav_go(NAV_CTXMENU, &a);
    return 0;
}

/* ctxmenu_fake <on|off> [follows -1|0|1] ["info line"]: no network; follows = what every follow read answers */
REGISTER_TD("ctxmenu_fake", td_ctxmenu_fake);
int td_ctxmenu_fake(const char *args)
{
    char *av[3], buf[900];
    int n = td_args(args, av, 3, buf, sizeof buf);
    if (n < 1) { td_fail("ctxmenu_fake: usage ctxmenu_fake <on|off> [follows] [info]"); return 1; }
    fake_on = !strcmp(av[0], "on");
    fake_follow = n > 1 ? atoi(av[1]) : -1;
    Ctx *c = top_ctx();
    if (c && n > 2) { snprintf(c->info, sizeof c->info, "%s", av[2]); app_dirty(); }
    return 0;
}

/* ctxmenu_entries_are "<title>|<title>|...": the entries now, with switch states as "=0"/"=1" after a title */
REGISTER_TD("ctxmenu_entries_are", td_ctxmenu_entries_are);
int td_ctxmenu_entries_are(const char *args)
{
    char *av[1], buf[1200], got[1200];
    Ctx *c = top_ctx();
    if (!c || td_args(args, av, 1, buf, sizeof buf) < 1) { td_fail("ctxmenu_entries_are: no context menu"); return 1; }
    got[0] = 0;
    size_t len = 0;
    for (int i = 0; i < c->n; i++) {
        int sw = entry_switch(c, c->e[i]);
        char one[160];
        if (sw >= 0) snprintf(one, sizeof one, "%s%s=%d", i ? "|" : "", entry_title(c, c->e[i]), sw);
        else snprintf(one, sizeof one, "%s%s", i ? "|" : "", entry_title(c, c->e[i]));
        len += (size_t)snprintf(got + len, sizeof got - len, "%s", one);
        if (len >= sizeof got) break;
    }
    if (strcmp(got, av[0])) { td_fail("ctxmenu_entries_are: \"%s\", expected \"%s\"", got, av[0]); return 1; }
    return 0;
}

/* ctxmenu_follow_reads_is <n>: how often the follow state was read (1 on open, +1 per QR dialog Back) */
REGISTER_TD("ctxmenu_follow_reads_is", td_ctxmenu_follow_reads_is);
int td_ctxmenu_follow_reads_is(const char *args)
{
    Ctx *c = top_ctx();
    int want = args ? atoi(args) : 0;
    if (!c || c->follow_reads != want) {
        td_fail("ctxmenu_follow_reads_is: %d, expected %d", c ? c->follow_reads : -1, want);
        return 1;
    }
    return 0;
}

/* ctxmenu_follow_arrives <0|1>: the follow answer of the open menu comes now (a late network answer) */
REGISTER_TD("ctxmenu_follow_arrives", td_ctxmenu_follow_arrives);
int td_ctxmenu_follow_arrives(const char *args)
{
    Screen *s = nav_find(&ctxmenu_def);
    if (!s || !args) { td_fail("ctxmenu_follow_arrives: no context menu"); return 1; }
    report_follow(s, atoi(args), 0, ((Ctx *)s->st)->follows);
    return 0;
}

/* ctxmenu_focus_is <index> */
REGISTER_TD("ctxmenu_focus_is", td_ctxmenu_focus_is);
int td_ctxmenu_focus_is(const char *args)
{
    Ctx *c = top_ctx();
    int want = args ? atoi(args) : 0;
    if (!c || c->nav.idx != want) { td_fail("ctxmenu_focus_is: %d, expected %d", c ? c->nav.idx : -1, want); return 1; }
    return 0;
}

/* fav_is <user_id> <0|1> / livehist_has <user_id> <0|1>: the stores after a menu action */
REGISTER_TD("ctxmenu_fav_is", td_ctxmenu_fav_is);
int td_ctxmenu_fav_is(const char *args)
{
    char *av[2], buf[120];
    if (td_args(args, av, 2, buf, sizeof buf) < 2) { td_fail("ctxmenu_fav_is: usage <user_id> <0|1>"); return 1; }
    int got = fav_has(av[0]) ? 1 : 0;
    if (got != atoi(av[1])) { td_fail("ctxmenu_fav_is: %d, expected %s", got, av[1]); return 1; }
    return 0;
}

REGISTER_TD("ctxmenu_hist_has", td_ctxmenu_hist_has);
int td_ctxmenu_hist_has(const char *args)
{
    char *av[2], buf[120], ids[64][24];
    if (td_args(args, av, 2, buf, sizeof buf) < 2) { td_fail("ctxmenu_hist_has: usage <user_id> <0|1>"); return 1; }
    int n = livehist_list(ids, 64), got = 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(ids[i], av[0])) got = 1;
    if (got != atoi(av[1])) { td_fail("ctxmenu_hist_has: %d, expected %s", got, av[1]); return 1; }
    return 0;
}
/* ctxmenu_pref_empty <key>: a string preference is empty (the filter lists after switching an entry back off) */
REGISTER_TD("ctxmenu_pref_empty", td_ctxmenu_pref_empty);
int td_ctxmenu_pref_empty(const char *args)
{
    const char *v = NULL;
    prefs_raw_get(args ? args : "", NULL, NULL, &v);
    if (v && *v) { td_fail("ctxmenu_pref_empty: %s is \"%s\"", args, v); return 1; }
    return 0;
}
/* ctxmenu_message_has "<text>": the message line below the subtitle holds this text */
REGISTER_TD("ctxmenu_message_has", td_ctxmenu_message_has);
int td_ctxmenu_message_has(const char *args)
{
    char *av[1], buf[300];
    Ctx *c = top_ctx();
    const char *m = !c ? "no context menu" : c->note[0] ? c->note : c->message ? tr(c->message) : "";
    if (td_args(args, av, 1, buf, sizeof buf) < 1 || !c || !strstr(m, av[0])) {
        td_fail("ctxmenu_message_has: \"%s\", expected %s", m, args ? args : "");
        return 1;
    }
    return 0;
}
/* ctxmenu_follow_known: the follow state arrived (the first entry is no longer "Follow …") */
REGISTER_TD("ctxmenu_follow_known", td_ctxmenu_follow_known);
int td_ctxmenu_follow_known(const char *args)
{
    (void)args;
    Ctx *c = top_ctx();
    if (!c || c->follows < 0) { td_fail("ctxmenu_follow_known: follow state %d", c ? c->follows : -2); return 1; }
    td_log("ctxmenu_follow_known: follows %d", c->follows);
    return 0;
}
/* ctxmenu_info_known: the GQL info line arrived */
REGISTER_TD("ctxmenu_info_known", td_ctxmenu_info_known);
int td_ctxmenu_info_known(const char *args)
{
    (void)args;
    Ctx *c = top_ctx();
    if (!c || !c->info[0]) { td_fail("ctxmenu_info_known: no info line"); return 1; }
    td_log("ctxmenu_info_known: %s", c->info);
    return 0;
}
#endif
