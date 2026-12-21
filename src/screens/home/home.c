/*
 * The home screen (home.md 1-6, 8.2-8.5; P20): HomeActivity.kt (state, loading, refresh, actions), HomeScreen.kt
 * (layout L145-L181, CardRow L341-L360, NavBar/NavButton L363-L395), HomeCache.kt, HomeRowOrder.kt.
 *
 * Layout at 1920 x 1080: the hero (P21's screen "hero", hosted here) paints 0..680 and its info block; the row
 * list starts at y 524 and is clipped there (rows scrolled up fade out on their way under that edge, row_alpha),
 * content padding 12 / 240 px, 44 px between rows; the icon bar (6 round buttons of 64 px, 20 px apart, x 32,
 * centred: y 298..782) and the monthly statistics card lie on top. Below the hero the page background.
 *
 * Focus zones: icon bar, hero, rows. Left anywhere that has nothing on its left goes to the bar's "Home"; Down from the
 * hero goes to the first row (its remembered card), Up from the first row to the hero; Right at a row's end stays;
 * rows remember their card (focusRestorer), a row never visited takes the card nearest in x; the bar moves Up/Down
 * without wrapping and Right finds the nearest element on its right (hero or a row).
 *
 * Loading (HomeActivity.load): the saved home screen first, then the profile and every enabled row in parallel jobs
 * (ui lane); each row replaces its saved version when it arrives; a 60 s cooldown after a full load refreshes only the
 * two local rows; follow/favourite/history changes and "Try again" force the next full load. Reloads happen when an
 * opaque screen above home closes (onRestart), when the app comes back to the front with data older than the cooldown
 * (a short switch away reloads nothing), and when the network comes back after a load that failed
 * on it (EV_NET); there is no timer. A failed profile names its kind (offline, DNS, timeout ...).
 */
#include "home.h"

#include "account.h"
#include "app.h"
#include "cards.h"
#include "category.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "jobs.h"
#include "keys.h"
#include "log.h"
#include "net.h"
#include "netstat.h"
#include "player.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scroll.h"
#include "siderail.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "toast.h"
#include "tr.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIST_TOP 524.0f                   /* RowStart 262 dp */
#define LIST_PAD_TOP 12.0f                /* contentPadding(top = 6.dp) */
#define LIST_PAD_BOTTOM 240.0f            /* contentPadding(bottom = 120.dp) */
#define ROW_GAP 44.0f                     /* spacedBy(22.dp) */
#define NET_COOLDOWN_MS 60000u            /* NETWORK_COOLDOWN_MS */
#define BACK_GUARD_MS 1500u               /* PlayerExit.justLeft */
#define EXIT_AGAIN_MS 2000u               /*: Back, Back leaves the app */
#define STATS_SHOW_MS 15000u              /* StatsCardGate.SHOW_MS */
#define NAV_N RAIL_N
/* the hero's still picture as hero.c asks for it (HERO_W x HERO_H, no tick: the time key by URL); the preload must ask
 * the same, or img.c's cache key (size and time key) never matches and the hero fetches it again */
#define HERO_PIC_W SCREEN_W                /* hero.c's request: the frame's width */
#define HERO_PIC_H 680
#define NAV_HOME_I RAIL_HOME

enum { Z_NONE, Z_HERO, Z_ROWS, Z_NAV };
enum { SEEN_SHOW, SEEN_DIM, SEEN_HIDE };

typedef struct {
    ItemList items;
    int fresh;                    /* came from this load's network answer (not the saved screen) */
    int visited;                  /* had the focus once (focusRestorer) */
    Scroller sc;
} HRow;

typedef struct {
    Screen *self;
    HRow rows[RK__N];
    int vis[RK__N], n_vis;
    int login;                    /* HL_* */
    char err[200];
    int loading;
    /* loads */
    unsigned load_id;
    int rows_pending, profile_pending, rows_started, cache_tried, force;
    JobPrio job_prio;             /* JP_VISIBLE; JP_BACKGROUND for a reload behind rows already on screen */
    Uint32 last_load_at;
    int load_partial;             /* a row or the profile failed in this load: the next resume loads again */
    int load_failed;              /* a row or the profile of this load failed on the network: EV_NET 1 loads again */
    char keep_fid[ITEM_ID_MAX];            /* the focused item of a row set_row replaced, for rebuild */
    char last_token[160], load_token[160];
    char user_id[24];
    /* focus */
    int zone, nav, fkind, pressed;
    int col[RK__N];
    Scroller vert;
    int scrolling;
    int vods_seen, clips_seen;
    /* hero host */
    Screen hero;
    int hero_focusable;
    /* misc */
    int active;
    Uint32 player_left_at;
    Uint32 exit_armed;                    /* Back in the icon bar: a second one within EXIT_AGAIN_MS quits */
    HomeStatsCard stats;
    AppTimer stats_timer;
} HomeSt;

static const ScreenDef *hero_def(const HomeSt *st) { return st->hero.def; }

#ifdef SHRUG_DESKTOP
int home_dbg_no_hero;                     /* testdrive "home_hero_draw 0": measure home's own frame time */
float home_dbg_row_alpha[RK__N];          /* testdrive "home_row_alpha": each row's alpha last frame, -1 not drawn */
int home_dbg_net_loads;                   /* testdrive "home_loads_is": full loads that went to the network */
static Uint32 home_dbg_extra_age;         /* testdrive "home_age": added to the data's age, reset by a load */
#endif

static void hero_ev(HomeSt *st, int ev, int a, const void *data)
{
    if (hero_def(st) && hero_def(st)->event) hero_def(st)->event(&st->hero, ev, a, (void *)data);
}

/* ---- rows and layout ---- */

static int seen_mode(int pref)
{
    const char *v = pref_str(pref);
    if (!strcmp(v, "show")) return SEEN_SHOW;
    if (!strcmp(v, "hide")) return SEEN_HIDE;
    return SEEN_DIM;              /* VodSeen.mode: an unknown value counts as dim */
}

static int is_recording_row(int k) { return k == RK_CONTINUE || k == RK_PAST_BROADCASTS; }
static int is_clip_row(int k) { return k == RK_CLIPS || k == RK_CLIPS_SURPRISE; }

static void make_row(const HomeSt *st, int k, CardRow *cr)
{
    memset(cr, 0, sizeof *cr);
    cr->title = tr(home_row_kind(k)->title);
    cr->items = st->rows[k].items.v;
    cr->n = st->rows[k].items.n;
    cr->focus = st->col[k];
    cr->sc = (Scroller *)&st->rows[k].sc;
    cr->opts.show_info = 1;
    cr->opts.img_group = st->self->gen;
    cr->opts.show_progress = 1;
    cr->opts.hide_badge = k == RK_FOLLOWED_CHANNELS;
    cr->opts.dim = is_recording_row(k) ? st->vods_seen == SEEN_DIM : is_clip_row(k) ? st->clips_seen == SEEN_DIM : 0;
    cr->pressed = st->pressed && keys_ok_down() && st->zone == Z_ROWS && st->fkind == k;
}

static float title_block(void)
{
    TextStyle ts = text_style(14, FW_BOLD);
    return text_line_height(&ts) + dp(10);
}

/* y of each visible row in list content coordinates (0 = top of the content padding) and the content height */
static float layout(const HomeSt *st, float *ys, float *hs)
{
    float y = LIST_PAD_TOP;
    for (int i = 0; i < st->n_vis; i++) {
        CardRow cr;
        make_row(st, st->vis[i], &cr);
        float h = w_cardrow_height(&cr);
        if (ys) ys[i] = y;
        if (hs) hs[i] = h;
        y += h + (i + 1 < st->n_vis ? ROW_GAP : 0);
    }
    return y + LIST_PAD_BOTTOM;
}

static int vis_index(const HomeSt *st, int k)
{
    for (int i = 0; i < st->n_vis; i++)
        if (st->vis[i] == k) return i;
    return -1;
}

static float card_h(const HomeSt *st, int k)
{
    CardRow cr;
    make_row(st, k, &cr);
    float h = 0;
    for (int i = 0; i < cr.n; i++) {
        float hc;
        w_card_size(&cr.items[i], &cr.opts, &hc, NULL);
        if (hc > h) h = hc;
    }
    return h;
}

/* card i's left edge on the screen, with the row's scroll target */
static float card_screen_x(const HomeSt *st, int k, int i, float *w)
{
    CardRow cr;
    make_row(st, k, &cr);
    float x = w_cardrow_item_x(&cr, i, w);
    return dp(80) + x - st->rows[k].sc.s.target;
}

/* the vertical list: the focused card's picture to the pivot (bring-into-view rect = the card, home.md 5.2) */
static void scroll_rows(HomeSt *st, int snap)
{
    float ys[RK__N];
    st->vert.content = layout(st, ys, NULL);
    st->vert.viewport = SCREEN_H - LIST_TOP;
    int vi = vis_index(st, st->fkind);
    if (st->zone != Z_ROWS || vi < 0) return;
    float pos = ys[vi] + title_block(), size = card_h(st, st->fkind);
    if (snap) scroller_snap(&st->vert, scroll_pivot_target(pos, size, st->vert.viewport, st->vert.content,
                                                           PIVOT_DEFAULT));
    else scroller_focus(&st->vert, pos, size, PIVOT_DEFAULT);
}

static void preload(HomeSt *st, int k, int i)
{
    /* HomeScreen.preload: the next 4 stream/VOD cards (picture, avatar) and the focused stream's hero picture */
    const ItemList *l = &st->rows[k].items;
    char url[400];
    ImgReq rq;
    for (int j = i + 1, got = 0; j < l->n && got < 4; j++) {
        const Item *it = &l->v[j];
        if (it->kind != IT_STREAM && it->kind != IT_VOD) continue;
        got++;
        memset(&rq, 0, sizeof rq);
        rq.w = (int)dp(160);
        rq.h = (int)dp(90);
        rq.radius = rad(10);
        rq.group = st->self->gen;
        item_card_pic_url(it->thumb, rq.w, rq.h, url, sizeof url);
        img_preload(url, &rq);
        memset(&rq, 0, sizeof rq);
        rq.w = rq.h = (int)dp(20);
        rq.circle = 1;
        rq.group = st->self->gen;
        if (it->avatar[0]) img_preload(it->avatar, &rq);
    }
    const Item *m = &l->v[i];
    if (m->kind == IT_STREAM) {
        memset(&rq, 0, sizeof rq);
        rq.w = HERO_PIC_W;
        rq.h = HERO_PIC_H;
        rq.group = st->self->gen;
        item_pic_url(m->thumb, 800, 450, url, sizeof url);
        img_preload(url, &rq);
    }
}

/* the focused card's strip and the list scroll to their pivots */
static int card_scroll(HomeSt *st, int snap)
{
    int k = st->fkind;
    if (k < 0 || k >= RK__N || st->rows[k].items.n <= 0) return -1;
    int i = st->col[k];
    if (i >= st->rows[k].items.n) i = st->col[k] = st->rows[k].items.n - 1;
    if (i < 0) i = st->col[k] = 0;
    st->rows[k].visited = 1;
    CardRow cr;
    make_row(st, k, &cr);
    w_cardrow_focus(&cr, i);
    scroll_rows(st, snap);
    return i;
}

/* a card got the focus: scrolling, hero dwell (stream cards only, Widgets.kt L96-L104), start-path dwell, preloads */
static void card_focused(HomeSt *st, int snap)
{
    int i = card_scroll(st, snap), k = st->fkind;
    if (i < 0) return;
    const Item *it = &st->rows[k].items.v[i];
    if (it->kind == IT_STREAM) hero_ev(st, HERO_EV_CARD, st->scrolling || !spring_done(&st->vert.s), it);
    ps_dwell(it);
    category_prefetch(it);        /* a category card: its page 1 on a dwell; anything else drops a waiting one (#574) */
    preload(st, k, i);
    app_dirty();
}

static void set_zone(HomeSt *st, int z)
{
    if (st->zone == Z_HERO && z != Z_HERO) hero_ev(st, HERO_EV_FOCUS, 0, NULL);
    int was = st->zone;
    st->zone = z;
    st->pressed = 0;
    if (z == Z_HERO && was != Z_HERO) hero_ev(st, HERO_EV_FOCUS, 1, NULL);
    if (z != Z_ROWS && z != Z_HERO) ps_dwell_clear();
    if (z != Z_ROWS) category_prefetch(NULL);
    app_dirty();
}

static void focus_row(HomeSt *st, int k, int col)
{
    st->fkind = k;
    st->col[k] = col;
    set_zone(st, Z_ROWS);
    card_focused(st, 0);
}

/* the card of row k nearest in x to screen x cx (a row never visited); a visited row restores its card */
static int entry_col(const HomeSt *st, int k, float cx)
{
    if (st->rows[k].visited) return st->col[k];
    int best = 0;
    float bd = 1e9f;
    for (int i = 0; i < st->rows[k].items.n; i++) {
        float w, x = card_screen_x(st, k, i, &w);
        float d = x + w / 2 - cx;
        if (d < 0) d = -d;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

/* the leftmost card of row k that starts inside the strip (geometric entry from the icon bar) */
static int leftmost_col(const HomeSt *st, int k)
{
    if (st->rows[k].visited) return st->col[k];
    for (int i = 0; i < st->rows[k].items.n; i++) {
        float w, x = card_screen_x(st, k, i, &w);
        if (x >= dp(80) - dp(12) - 1) return i;
    }
    return 0;
}

static void rebuild(HomeSt *st);

/* ---- hero rows: every visible item, flattened in row order ---- */

static void hero_rows(HomeSt *st)
{
    ItemList flat = { 0 };
    for (int i = 0; i < st->n_vis; i++) {
        const ItemList *l = &st->rows[st->vis[i]].items;
        for (int j = 0; j < l->n; j++) {
            Item *it = items_add(&flat);
            if (!it) break;
            *it = l->v[j];
        }
    }
    hero_ev(st, HERO_EV_ROWS, st->loading, &flat);
    items_free(&flat);
}

static void home_ready(void)
{
    static int sent;
    if (sent) return;
    sent = 1;
    app_emit(EV_HOME_READY, 0, NULL, NULL);       /* the splash may go (cr_P19.md 1) */
}

/* visible rows in the order of pref_row_order: switched on and not empty; focus stays on the same item */
static void rebuild(HomeSt *st)
{
    int fk = st->zone == Z_ROWS ? st->fkind : -1;
    char fid_[ITEM_ID_MAX] = "";
    int fkind_vi = vis_index(st, fk);
    /* the focused row was just replaced: its item is the one set_row kept, not what now lies at the same index
     * */
    if (fk >= 0 && st->keep_fid[0]) snprintf(fid_, sizeof fid_, "%s", st->keep_fid);
    else if (fk >= 0 && st->col[fk] < st->rows[fk].items.n) snprintf(fid_, sizeof fid_, "%s", st->rows[fk].items.v[st->col[fk]].id);
    st->keep_fid[0] = 0;
    int order[RK__N];
    home_row_order(order);
    st->n_vis = 0;
    for (int i = 0; i < RK__N; i++) {
        int k = order[i];
        if (home_row_on(k) && st->rows[k].items.n > 0) st->vis[st->n_vis++] = k;
    }
    for (int k = 0; k < RK__N; k++) {
        if (st->col[k] >= st->rows[k].items.n) st->col[k] = st->rows[k].items.n > 0 ? st->rows[k].items.n - 1 : 0;
        if (st->rows[k].items.n > 0) {    /* the strip's geometry (w_cardrow_focus without moving it) */
            CardRow cr;
            make_row(st, k, &cr);
            float lw, last = w_cardrow_item_x(&cr, cr.n - 1, &lw);
            st->rows[k].sc.viewport = SCREEN_W - (dp(80) - dp(12));
            st->rows[k].sc.content = dp(12) + last + lw + dp(48);
        }
    }
    if (fk >= 0) {
        if (vis_index(st, fk) >= 0) {
            int j = items_find(&st->rows[fk].items, fid_);
            if (j >= 0) st->col[fk] = j;
            int i = card_scroll(st, 0);
            /* the focused card may be another item now (its row was replaced): the start path prepares that one;
             * the same item keeps its dwell */
            if (i >= 0 && st->active) ps_dwell(&st->rows[fk].items.v[i]);
        } else if (st->n_vis > 0) {
            int vi = fkind_vi < st->n_vis ? fkind_vi : st->n_vis - 1;
            if (vi < 0) vi = 0;
            focus_row(st, st->vis[vi], st->col[st->vis[vi]]);
        } else {
            set_zone(st, st->hero_focusable ? Z_HERO : Z_NONE);
        }
    }
    scroll_rows(st, 0);
    hero_rows(st);
    if (st->n_vis > 0) home_ready();
    app_dirty();
}

/* main-thread post-processing of a row (stores are main-thread API): resume positions, seen clips, hiding */
static void postprocess(HomeSt *st, int k, ItemList *l)
{
    int w = 0;
    for (int i = 0; i < l->n; i++) {
        Item *it = &l->v[i];
        if (k == RK_PAST_BROADCASTS && it->vod_id) it->progress_pct = progress_percent(it->vod_id, it->duration_s);
        if (is_clip_row(k)) {
            if (clipsseen_has(it->id)) it->seen = 1;
            if (st->clips_seen == SEEN_HIDE && it->seen) continue;      /* home-v2 */
        }
        if (is_recording_row(k) && st->vods_seen == SEEN_HIDE && card_vod_watched(it)) continue;   /* VodSeen.filter */
        if (w != i) l->v[w] = *it;
        w++;
    }
    l->n = w;
}

static void set_row(HomeSt *st, int k, ItemList *l, int fresh)
{
    if (st->zone == Z_ROWS && st->fkind == k && st->col[k] < st->rows[k].items.n)
        snprintf(st->keep_fid, sizeof st->keep_fid, "%s", st->rows[k].items.v[st->col[k]].id);
    items_free(&st->rows[k].items);
    st->rows[k].items = *l;
    memset(l, 0, sizeof *l);
    postprocess(st, k, &st->rows[k].items);
    st->rows[k].fresh = fresh;
}

/* ---- loading ---- */

typedef struct {
    Screen *s;
    unsigned gen, load_id;
    int kind;
    HomeLoadCtx c;
    ItemList out;
    NetErr net;                   /* net_last_error() after the row's requests */
} RowJob;

typedef struct {
    Screen *s;
    unsigned gen, load_id;
    int rc;
    NetErr kind;                  /* net_last_error() of the profile request */
    char err[200];
} ProfileJob;

static void finish(HomeSt *st);

static void row_run(void *ud)
{
    RowJob *j = ud;
    home_load_row(j->kind, &j->c, &j->out);
    j->net = j->out.failed ? net_last_error() : NETE_OK;
}

/* the failure was the network's (not an HTTP error or a missing answer in a recording): EV_NET 1 and the return to the
 * front load again */
static int net_failure(NetErr k) { return k == NETE_OFFLINE || k == NETE_DNS || k == NETE_TIMEOUT || k == NETE_UNSTABLE; }

static void row_done(void *ud, int dropped)
{
    RowJob *j = ud;
    if (!dropped && nav_alive(j->gen)) {
        HomeSt *st = j->s->st;
        if (j->load_id == st->load_id) {
            if (j->out.failed && net_failure(j->net)) st->load_failed = 1;
            if (j->out.failed && st->rows[j->kind].items.n > 0) {
                /* a reload that failed keeps the row on screen (and in the saved home screen) instead of hiding
                 * it; the next resume loads again */
                st->rows[j->kind].fresh = 1;
                st->load_partial = 1;
                fprintf(stderr, "home: row %d failed, the shown one stays\n", j->kind);
            } else if (j->kind == RK_CLIPS_SURPRISE && st->zone == Z_ROWS && st->fkind == j->kind &&
                       st->rows[j->kind].items.n > 0) {
                /* the surprise row is drawn at random from the clips pool, so a fresh pool would reshuffle the cards
                 * under the focus: while the focus is in the row the shown draw stays; the
                 * next load (resume, refresh) takes the new pool */
                st->rows[j->kind].fresh = 1;
                fprintf(stderr, "home: surprise row kept under the focus\n");
            } else {
                set_row(st, j->kind, &j->out, 1);
            }
            if (st->rows_pending > 0) st->rows_pending--;
            rebuild(st);
            if (!st->rows_pending && !st->profile_pending && st->login == HL_IN && st->loading) finish(st);
        }
    }
    items_free(&j->out);
    free(j->c.ids);
    free(j);
}

/* The clip rows ("Top clips", "Surprise hits") wait for the clips pool: every followed channel is asked for its clips,
 * live 72 channels in about 17 s. On the ui lane that job held up every page opened meanwhile (channel, category,
 * search: all JP_VISIBLE on what was then the one ui worker). So the clip rows run on a thread of
 * their own and hand their result to the main thread like a job: the ui lane stays free, and on the network the pool's
 * requests are NETP_BACKGROUND, so net.c's gate lets a page's NETP_VISIBLE request go next, behind at most the one in
 * flight. The pool has its own lock (clipsfeed.c), so a second clip row or a reload waits there and then takes the
 * cached pool. Not cancellable through jobs_drop_group: a stale result is dropped by load_id and nav_alive like a
 * job's. */
static void row_done_main(void *ud) { row_done(ud, 0); }

static int clip_row_thread(void *ud)
{
    row_run(ud);
    app_post(row_done_main, ud);
    return 0;
}

static int submit_clip_row(RowJob *j)
{
    SDL_Thread *t = SDL_CreateThread(clip_row_thread, "home-clips", j);
    if (!t) return 0;
    SDL_DetachThread(t);
    return 1;
}

static int snapshot_ids(int k, char (**ids)[24])
{
    *ids = NULL;
    if (k != RK_LIVE_HISTORY && k != RK_PAST_BROADCASTS) return 0;
    int max = k == RK_LIVE_HISTORY ? 100 : 200;
    char (*v)[24] = calloc((size_t)max, sizeof *v);
    if (!v) return 0;
    int n = k == RK_LIVE_HISTORY ? livehist_list(v, max) : fav_list(v, max);
    *ids = v;
    return n;
}

static void submit_row(HomeSt *st, int k)
{
    if (k == RK_CONTINUE) {               /* local: HomeData.continueWatching (Room) */
        ItemList l = { 0 };
        home_continue_items(&l);
        set_row(st, k, &l, 1);
        items_free(&l);
        return;
    }
    RowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    const Account *a = acc_get();
    j->s = st->self;
    j->gen = st->self->gen;
    j->load_id = st->load_id;
    j->kind = k;
    snprintf(j->c.user_id, sizeof j->c.user_id, "%s", a->user_id);
    snprintf(j->c.login, sizeof j->c.login, "%s", a->login);
    pref_str_copy(PREF_prefs_languagerow, j->c.lang, sizeof j->c.lang);
    j->c.n_ids = snapshot_ids(k, &j->c.ids);
    int ok = is_clip_row(k) ? submit_clip_row(j)
                            : jobs_submit(st->job_prio, st->self->gen, NULL, row_run, row_done, j) != NULL;
    if (!ok) { free(j->c.ids); free(j); return; }
    st->rows_pending++;
}

static void start_rows(HomeSt *st)
{
    int order[RK__N];
    home_row_order(order);
    st->rows_started = 1;
    for (int i = 0; i < RK__N; i++)
        if (home_row_on(order[i])) submit_row(st, order[i]);
    rebuild(st);
}

static void profile_run(void *ud)
{
    ProfileJob *j = ud;
    j->rc = acc_load_profile(j->err, sizeof j->err);
    j->kind = j->rc < 0 ? net_last_error() : NETE_OK;
}

/* the error text of an unreachable profile: the kind of failure, else Android's text */
static const char *unreachable_text(NetErr k)
{
    const char *t = k == NETE_HTTP || k == NETE_OTHER || k == NETE_OK ? NULL : netstat_text(k);
    return t ? t : tr(S_home_twitch_unreachable);
}

static void clear_rows(HomeSt *st)
{
    for (int k = 0; k < RK__N; k++) {
        items_free(&st->rows[k].items);
        st->rows[k].fresh = 0;
        st->rows[k].visited = 0;
        st->col[k] = 0;
        scroller_snap(&st->rows[k].sc, 0);
    }
    st->n_vis = 0;
}

static void apply_profile(HomeSt *st, const ProfileJob *j)
{
    {
        {
            st->profile_pending = 0;
            if (j->rc < 0 && net_failure(j->kind)) st->load_failed = 1;
            if (j->rc < 0 && st->login == HL_IN && st->n_vis > 0) {
                /* Twitch unreachable or an error while rows are on screen (a reload on return): they stay, the
                 * rows of this load still come in, and the next resume loads again. Android clears the screen
                 * here; only "not signed in" (rc 0) does that now */
                st->load_partial = 1;
                fprintf(stderr, "home: profile failed (%d, %s), the rows on screen stay\n", j->rc, net_err_name(j->kind));
                if (!st->rows_pending && st->loading) finish(st);
            } else if (j->rc != 1) {
                /* not signed in: rows cancelled, saved screen deleted (LoggedOut), the hero shows the state */
                st->load_id++;
                jobs_drop_group(st->self->gen);
                st->rows_pending = 0;
                st->login = j->rc == 0 ? HL_OUT : HL_ERROR;
                snprintf(st->err, sizeof st->err, "%s", j->rc == -2 ? unreachable_text(j->kind) : j->err);
                LOGAI(LA_NAV, "home: profile failed (%d, %s)", j->rc, net_err_name(j->kind));
                if (j->rc == 0) homecache_clear();
                clear_rows(st);
                st->loading = 0;
                if (st->zone == Z_ROWS) set_zone(st, Z_NONE);
                hero_ev(st, HERO_EV_STATE, st->login, st->err);
                rebuild(st);
                home_ready();
            } else {
                st->login = HL_IN;
                st->err[0] = 0;
                hero_ev(st, HERO_EV_STATE, HL_IN, "");
                if (!st->rows_started) start_rows(st);     /* the user id came with the profile */
                if (!st->rows_pending && st->loading) finish(st);
            }
        }
    }
}

static void profile_done(void *ud, int dropped)
{
    ProfileJob *j = ud;
    if (!dropped && nav_alive(j->gen)) {
        HomeSt *st = j->s->st;
        if (j->load_id == st->load_id) apply_profile(st, j);
    }
    free(j);
}

typedef struct { char user[24]; HomeCacheRow rows[RK__N]; int n; char *blob; size_t len; } CacheSave;

static void cache_saved(void *ud)
{
    CacheSave *c = ud;
    if (c->blob) homecache_save(c->user, c->blob, c->len);
    free(c->blob);
    free(c);
}

static void cache_pack(void *ud)
{
    CacheSave *c = ud;
    c->blob = home_cache_pack(c->rows, c->n, &c->len);
    for (int i = 0; i < c->n; i++) items_free(&c->rows[i].items);
    app_post(cache_saved, c);
}

/* all rows are in: final state, remember time and token, save the non-empty rows (HomeCache.save) */
static void finish(HomeSt *st)
{
    for (int k = 0; k < RK__N; k++)
        if (!st->rows[k].fresh) items_free(&st->rows[k].items);   /* visible(emptyMap(), fresh) */
    st->loading = 0;
    st->last_load_at = st->load_partial ? 0 : app_now() ? app_now() : 1;
    snprintf(st->last_token, sizeof st->last_token, "%s", st->load_token);
    st->force = 0;
    rebuild(st);
    home_ready();
    CacheSave *c = calloc(1, sizeof *c);
    if (!c) return;
    snprintf(c->user, sizeof c->user, "%s", acc_get()->user_id[0] ? acc_get()->user_id : st->user_id);
    int order[RK__N];
    home_row_order(order);
    for (int i = 0; i < RK__N; i++) {
        int k = order[i];
        if (st->rows[k].items.n <= 0) continue;
        c->rows[c->n].kind = k;
        items_copy(&c->rows[c->n].items, &st->rows[k].items);
        c->n++;
    }
    io_submit(cache_pack, c);
}

/* local refresh within the cooldown: live history (needs Helix for the live state) and continue watching.
 * prio: JP_VISIBLE, or JP_BACKGROUND for a reload while the rows are on screen already (onRestart), so a page opened
 * right after it goes first on the ui lane */
static void load(HomeSt *st, int force, JobPrio prio)
{
    st->job_prio = prio;
    st->force |= force;
    st->load_id++;
    jobs_drop_group(st->self->gen);
    st->rows_pending = 0;
    st->profile_pending = 0;
    st->rows_started = 0;
    st->load_partial = 0;
    st->load_failed = 0;
    st->vods_seen = seen_mode(PREF_pref_vods_seen);
    st->clips_seen = seen_mode(PREF_pref_clips_seen);
    const Account *a = acc_get();
    char tok[160] = "";
    int has_token = acc_token(tok, sizeof tok) == 0 && tok[0];
    snprintf(st->user_id, sizeof st->user_id, "%s", a->user_id);
    int probably = has_token && a->user_id[0];

    /* 1. the saved home screen at once */
    if (probably && st->n_vis == 0 && !st->cache_tried) {
        st->cache_tried = 1;
        size_t n = 0;
        char *blob = homecache_load(a->user_id, &n);
        if (blob) {
            HomeCacheRow rows[RK__N];
            int nr = home_cache_unpack(blob, n, rows, RK__N);
            for (int i = 0; i < nr; i++) {
                set_row(st, rows[i].kind, &rows[i].items, 0);
                items_free(&rows[i].items);
            }
            free(blob);
            if (nr) {
                st->loading = 1;
                rebuild(st);
            }
        }
    }

    /* 2. the cooldown: only the local rows */
    int all = 1, order[RK__N];
    home_row_order(order);
    for (int i = 0; i < RK__N; i++) {
        int k = order[i];
        if (home_row_on(k) && k != RK_LIVE_HISTORY && k != RK_CONTINUE && st->rows[k].items.n <= 0) all = 0;
    }
    Uint32 now = app_now();
    if (!st->force && probably && st->login == HL_IN && !strcmp(tok, st->last_token) && st->last_load_at &&
        now - st->last_load_at < NET_COOLDOWN_MS && all) {
        if (home_row_on(RK_CONTINUE)) submit_row(st, RK_CONTINUE);
        if (home_row_on(RK_LIVE_HISTORY)) submit_row(st, RK_LIVE_HISTORY);
        st->loading = 0;
        rebuild(st);
        return;
    }

    /* 3. profile and rows in parallel; each row appears as it arrives */
#ifdef SHRUG_DESKTOP
    home_dbg_net_loads++;
    home_dbg_extra_age = 0;
#endif
    snprintf(st->load_token, sizeof st->load_token, "%s", tok);
    st->loading = 1;
    if (!has_token) {
        /* AppState.accessToken empty: LoggedOut without a request (HomeData.loadProfile) */
        ProfileJob j;
        memset(&j, 0, sizeof j);
        apply_profile(st, &j);
        return;
    }
    ProfileJob *j = calloc(1, sizeof *j);
    if (j) {
        j->s = st->self;
        j->gen = st->self->gen;
        j->load_id = st->load_id;
        if (jobs_submit(st->job_prio, st->self->gen, NULL, profile_run, profile_done, j)) st->profile_pending = 1;
        else free(j);
    }
    if (probably) start_rows(st);
    hero_rows(st);
}

/* ---- the icon bar ---- */

/* the rail itself is shared with the other pages (src/ui/siderail.c) */
static float bar_cy(int i) { return rail_cy(i); }

static void bar_draw(HomeSt *st) { rail_draw(st, st->zone == Z_NAV ? st->nav : -1, st->pressed, RAIL_HOME); }

static void bar_action(HomeSt *st, int i) { rail_go(i, NAV_HOME, st->login == HL_IN); }

/* Right from the bar: the nearest element on the right by the centres' vertical distance (hero or a row) */
static void bar_right(HomeSt *st)
{
    float cy = bar_cy(st->nav), best = 1e9f;
    int target = -1;                      /* -1 none, RK__N hero, else a row kind */
    if (st->hero_focusable) { best = cy - 308; if (best < 0) best = -best; target = RK__N; }
    float ys[RK__N], hs[RK__N];
    layout(st, ys, hs);
    float top = LIST_TOP + 0 - st->vert.s.target;
    for (int i = 0; i < st->n_vis; i++) {
        int k = st->vis[i];
        float y0 = top + ys[i] + title_block(), h = card_h(st, k);
        if (y0 + h <= LIST_TOP || y0 >= SCREEN_H) continue;
        float d = y0 + h / 2 - cy;
        if (d < 0) d = -d;
        if (d < best) { best = d; target = k; }
    }
    if (target == RK__N) set_zone(st, Z_HERO);
    else if (target >= 0) focus_row(st, target, leftmost_col(st, target));
}

/* ---- keys ---- */

static int moving(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

static void open_card(HomeSt *st, int k, int i)
{
    if (k < 0 || i < 0 || i >= st->rows[k].items.n) return;
    const Item *it = &st->rows[k].items.v[i];
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.row = it->row;
    a.index = i;
    a.start_ms = -1;
    switch (it->kind) {
    case IT_STREAM: a.queue = &st->rows[k].items; nav_go(NAV_PLAYER, &a); break;
    case IT_VOD: nav_go(NAV_PLAYER, &a); break;
    case IT_CLIP:
        clipsseen_mark(it->id);           /* Destinations.kt:143: seen the moment it is opened */
        a.queue = &st->rows[k].items;     /* the row is the queue (the feed's pool: cr_P20.md 2) */
        nav_go(NAV_PLAYER, &a);
        break;
    case IT_CHANNEL: nav_go(NAV_CHANNEL, &a); break;
    case IT_GAME: nav_go(NAV_CATEGORY, &a); break;
    default: break;
    }
}

static void context_menu(HomeSt *st)
{
    int k = st->fkind;
    if (k < 0 || st->col[k] >= st->rows[k].items.n) return;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &st->rows[k].items.v[st->col[k]];
    a.row = a.item->row;
    a.index = st->col[k];
    a.start_ms = -1;
    st->pressed = 0;
    nav_go(NAV_CTXMENU, &a);
}

static void rows_key(HomeSt *st, const KeyEv *k)
{
    int vi = vis_index(st, st->fkind);
    if (vi < 0) { set_zone(st, Z_NONE); return; }
    int kind = st->fkind, n = st->rows[kind].items.n;
    if (moving(k)) {
        float w, x = card_screen_x(st, kind, st->col[kind], &w);
        switch (k->code) {
        case K_LEFT:
            if (st->col[kind] > 0) { st->col[kind]--; card_focused(st, 0); }
            else { st->nav = NAV_HOME_I; set_zone(st, Z_NAV); }
            break;
        case K_RIGHT:
            if (st->col[kind] < n - 1) { st->col[kind]++; card_focused(st, 0); }   /* rowKeepsRight */
            break;
        case K_UP:
            if (vi > 0) focus_row(st, st->vis[vi - 1], entry_col(st, st->vis[vi - 1], x + w / 2));
            else if (st->hero_focusable) set_zone(st, Z_HERO);
            break;
        case K_DOWN:
            if (vi + 1 < st->n_vis) focus_row(st, st->vis[vi + 1], entry_col(st, st->vis[vi + 1], x + w / 2));
            break;
        default: break;
        }
        return;
    }
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act == KA_DOWN) { st->pressed = 1; app_dirty(); }
        else if (k->act == KA_UP) { if (st->pressed) app_dirty(); st->pressed = 0; }
        else if (k->act == KA_LONG) context_menu(st);              /* long press: context menu, no click */
        else if (k->act == KA_CLICK) { st->pressed = 0; open_card(st, kind, st->col[kind]); }
    } else if (k->code == K_MENU && k->act == KA_UP) {
        context_menu(st);                 /* MenuKey.kt: on release, once per press (theme-14) */
    }
}

static void bar_key(HomeSt *st, const KeyEv *k)
{
    if (moving(k)) {
        switch (k->code) {
        case K_UP: if (st->nav > 0) { st->nav--; app_dirty(); } break;
        case K_DOWN: if (st->nav < NAV_N - 1) { st->nav++; app_dirty(); } break;
        case K_LEFT: if (st->nav != NAV_HOME_I) { st->nav = NAV_HOME_I; app_dirty(); } break;
        case K_RIGHT: bar_right(st); break;
        default: break;
        }
        return;
    }
    if (k->code == K_OK || k->code == K_ENTER) {
        /* the bar has no long press: it acts on the press (nav_ok_on_down) */
        if (k->act == KA_DOWN) { st->pressed = 1; app_dirty(); nav_ok_on_down(); }
        else if (k->act == KA_UP || k->act == KA_LONG) { if (st->pressed) app_dirty(); st->pressed = 0; }
        else if (k->act == KA_CLICK) { st->pressed = 0; bar_action(st, st->nav); }
    }
}

/* nothing focused yet (no hero): the first press focuses the first element in its direction */
static void none_key(HomeSt *st, const KeyEv *k)
{
    if (!moving(k) && !(k->code == K_OK && k->act == KA_CLICK)) return;
    if (k->code == K_LEFT) { st->nav = NAV_HOME_I; set_zone(st, Z_NAV); return; }
    if (k->code == K_DOWN && st->n_vis > 0) { focus_row(st, st->vis[0], st->col[st->vis[0]]); return; }
    if (st->hero_focusable) set_zone(st, Z_HERO);
    else if (st->n_vis > 0) focus_row(st, st->vis[0], st->col[st->vis[0]]);
    else { st->nav = NAV_HOME_I; set_zone(st, Z_NAV); }
}

/* Back walks up before it leaves: a lower row -> the first row -> the hero -> the icon bar;
 * there it arms the exit with a hint, and a second Back within EXIT_AGAIN_MS quits */
static void back_step(HomeSt *st)
{
    Uint32 now = app_now();
    if (st->zone == Z_ROWS && st->n_vis > 0 && st->fkind != st->vis[0]) {
        int k0 = st->vis[0];
        focus_row(st, k0, st->col[k0]);
        return;
    }
    if (st->zone == Z_ROWS && st->hero_focusable) { set_zone(st, Z_HERO); return; }
    if (st->zone != Z_NAV) {
        st->nav = NAV_HOME_I;
        set_zone(st, Z_NAV);
        return;
    }
    if (st->exit_armed && now - st->exit_armed < EXIT_AGAIN_MS) { app_quit(); return; }
    st->exit_armed = now ? now : 1;
    toast_hint(tr(S_webos_home_exit_again), (int)EXIT_AGAIN_MS);
}

static int hm_key(Screen *s, const KeyEv *k)
{
    HomeSt *st = s->st;
    if (k->code == K_BACK) {
        /* right after the player it was meant for the player (PlayerExit) */
        if (k->act == KA_DOWN && !(st->player_left_at && app_now() - st->player_left_at < BACK_GUARD_MS)) back_step(st);
        return 1;
    }
    switch (st->zone) {
    case Z_HERO:
        if (hero_def(st) && hero_def(st)->key && hero_def(st)->key(&st->hero, k)) return 1;
        if (moving(k) && k->code == K_DOWN && st->n_vis > 0) {
            int k0 = st->vis[0];
            focus_row(st, k0, st->col[k0]);   /* focusProperties { down = rowFocus }: its remembered card */
        } else if (moving(k) && k->code == K_LEFT) {
            st->nav = NAV_HOME_I;
            set_zone(st, Z_NAV);
        }
        return 1;
    case Z_ROWS: rows_key(st, k); return 1;
    case Z_NAV:
        bar_key(st, k);
        /* "Browse" focused: its first tab loads on a dwell */
        category_prefetch_browse(st->zone == Z_NAV && st->nav == RAIL_BROWSE);
        return 1;
    default: none_key(st, k); return 1;
    }
}

/* ---- ScreenDef ---- */

static void stats_hide(void *ud)
{
    HomeSt *st = ud;
    st->stats_timer = 0;
    st->stats.shown = 0;
    app_dirty();
}

static void hm_enter(Screen *s, const void *arg)
{
    (void)arg;
    HomeSt *st = s->st;
    st->self = s;
    st->fkind = -1;
    st->nav = NAV_HOME_I;
    st->active = 1;
    st->login = HL_UNKNOWN;
    st->force = 1;
    /* the hero (P21) is embedded, never pushed: docs/arch/P20.md "Hero plug-in"; a build without it has no hero */
    const ScreenDef *h = reg_screen_by_name("hero");
    if (h) {
        st->hero.def = h;
        st->hero.st = h->state_size ? calloc(1, h->state_size) : NULL;
        st->hero.gen = s->gen;
        st->hero.depth = s->depth;
        st->hero.entered_at = s->entered_at;
        if (h->enter) h->enter(&st->hero, NULL);
    }
    load(st, 1, JP_VISIBLE);
    if (home_stats_card_due(&st->stats)) st->stats_timer = app_timer(STATS_SHOW_MS, stats_hide, st);
}

static void hm_leave(Screen *s)
{
    HomeSt *st = s->st;
    if (st->stats_timer) app_timer_cancel(st->stats_timer);
    if (hero_def(st) && hero_def(st)->leave) hero_def(st)->leave(&st->hero);
    free(st->hero.st);
    st->hero.st = NULL;
    st->hero.def = NULL;
    for (int k = 0; k < RK__N; k++) items_free(&st->rows[k].items);
    ps_dwell_clear();
}

static void hm_pause(Screen *s)
{
    HomeSt *st = s->st;
    st->active = 0;
    st->pressed = 0;
    ps_dwell_clear();
    if (hero_def(st) && hero_def(st)->pause) hero_def(st)->pause(&st->hero);
    hero_ev(st, HERO_EV_ACTIVE, 0, NULL);
}

static void hm_resume(Screen *s)
{
    HomeSt *st = s->st;
    st->active = 1;
    if (hero_def(st) && hero_def(st)->resume) hero_def(st)->resume(&st->hero);
    hero_ev(st, HERO_EV_ACTIVE, 1, NULL);
    /* hm_pause cleared the dwell: the card that still has the focus is prepared again, so OK right after Back starts
     * prepared (0.3 s instead of 1.9 s on the C3). The hero does the same in its resume. */
    if (st->zone == Z_ROWS) {
        int k = st->fkind;
        if (k >= 0 && k < RK__N && st->col[k] >= 0 && st->col[k] < st->rows[k].items.n)
            ps_dwell(&st->rows[k].items.v[st->col[k]]);
    }
    load(st, 0, st->n_vis > 0 ? JP_BACKGROUND : JP_VISIBLE);   /* onRestart: loadCounter++ */
    app_dirty();
}

static int hm_tick(Screen *s, Uint32 now)
{
    HomeSt *st = s->st;
    int r = 0;
    if (hero_def(st) && hero_def(st)->tick) r |= hero_def(st)->tick(&st->hero, now);
    int sc = !spring_done(&st->vert.s);
    if (sc != st->scrolling) {
        st->scrolling = sc;
        hero_ev(st, HERO_EV_SCROLL, sc, NULL);   /* listScrolls: the hero waits for the list to rest */
    }
    return r;
}

/* A row scrolled up under the list's top edge: at rest only its picture edges and name lines
 * stuck out over the hero (the 76 px left of the row above the focused one), which looked like a drawing error. It
 * fades out over the whole way up, by the height still showing: whole while its top is at the edge, gone at
 * ROW_FADE_GONE px (above that rest), so it goes and comes with the scroll and never pops. Per primitive alpha
 * (gfx_push_alpha): no layer, no target switch; a row that is gone costs nothing. */
#define ROW_FADE_GONE 110.0f

static float row_alpha(float y, float h)
{
    if (y >= LIST_TOP || h <= ROW_FADE_GONE) return 1;
    float shown = y + h - LIST_TOP;
    if (shown <= ROW_FADE_GONE) return 0;
    return (shown - ROW_FADE_GONE) / (h - ROW_FADE_GONE);
}

static void hm_draw(Screen *s)
{
    HomeSt *st = s->st;
    /* below the hero the page background; gfx_begin_frame already cleared to the solid one (one pass fewer) */
    if (T.s.background != BG_SOLID) gfx_page_background(rectf(0, 680, SCREEN_W, SCREEN_H - 680));
#ifdef SHRUG_DESKTOP
    if (hero_def(st) && hero_def(st)->draw && !home_dbg_no_hero) hero_def(st)->draw(&st->hero);
#else
    if (hero_def(st) && hero_def(st)->draw) hero_def(st)->draw(&st->hero);
#endif
    float ys[RK__N], hs[RK__N];
    layout(st, ys, hs);
    float top = LIST_TOP - scroller_offset(&st->vert);
#ifdef SHRUG_DESKTOP
    for (int k = 0; k < RK__N; k++) home_dbg_row_alpha[k] = -1;
#endif
    gfx_push_clip(rectf(0, LIST_TOP, SCREEN_W, SCREEN_H - LIST_TOP));
    for (int i = 0; i < st->n_vis; i++) {
        float y = top + ys[i];
        if (y >= SCREEN_H) {
            /* the row below the page in a warm pass: its texts are ready before it scrolls in */
            CardRow cr;
            make_row(st, st->vis[i], &cr);
            gfx_warm_begin();
            w_cardrow(st, &cr, y, 0);
            gfx_warm_end();
            break;
        }
        if (y + hs[i] < LIST_TOP - dp(30)) continue;
        float a = row_alpha(y, hs[i]);
        int k = st->vis[i];
#ifdef SHRUG_DESKTOP
        home_dbg_row_alpha[k] = a;
#endif
        if (a <= 0) continue;
        CardRow cr;
        make_row(st, k, &cr);
        if (a < 1) gfx_push_alpha(a);
        w_cardrow(st, &cr, y, st->zone == Z_ROWS && st->fkind == k);
        if (a < 1) gfx_pop_alpha();
    }
    gfx_pop_clip();
    bar_draw(st);
    home_stats_card_draw(&st->stats);
}

static void hm_event(Screen *s, int ev, int a, void *data)
{
    HomeSt *st = s->st;
    switch (ev) {
    case HERO_EV_RETRY:
        load(st, 1, JP_VISIBLE);          /* "Try again": forced network reload */
        return;
    case HERO_EV_FOCUSABLE:
        st->hero_focusable = a != 0;
        if (a == 1) set_zone(st, Z_HERO);                 /* heroFocus.requestFocus() */
        /* signed out or an error, no rows: the only button gets the focus at once, not with the first key */
        else if (a && st->zone == Z_NONE && !st->n_vis) set_zone(st, Z_HERO);
        else if (!a && st->zone == Z_HERO) set_zone(st, Z_NONE);
        app_dirty();
        return;
    case EV_ACCOUNT:
        st->force = 1;
        /* a sign-in while home is in front (phone, deep link); a profile refresh also says 1: only from signed out */
        if (a == 1 && st->login != HL_IN && !st->profile_pending && nav_top() == s) load(st, 1, JP_VISIBLE);
        break;
    case EV_FOLLOW:
        st->force = 1;                    /* AppEvent: forceNetworkReload at the next trigger */
        break;
    case EV_STORE:
        if (a == ST_FAVORITES || a == ST_LIVE_HISTORY) st->force = 1;
        break;
    case EV_FOREGROUND:
        /* (Android's onRestart): back in front with home on top. Data older than the cooldown, a
         * failed load or the error state load again in the background (the rows stay until the answers replace them,
         * the focus stays as on any reload); a short switch away loads nothing, not even the local rows. */
        if (a == 1 && nav_top() == s && !(st->loading && (st->profile_pending || st->rows_pending))) {
            Uint32 now = app_now();
#ifdef SHRUG_DESKTOP
            now += home_dbg_extra_age;
#endif
            int stale = !st->last_load_at || now - st->last_load_at >= NET_COOLDOWN_MS;
            if (stale || st->load_failed || st->login == HL_ERROR) {
                LOGAI(LA_NAV, "home: back in front, reloading (age %u ms%s)",
                      st->last_load_at ? (unsigned)(now - st->last_load_at) : 0u, st->load_failed ? ", failed" : "");
                load(st, st->load_failed, st->n_vis > 0 ? JP_BACKGROUND : JP_VISIBLE);
            } else {
                LOGAD(LA_NAV, "home: back in front, data %u ms old: no reload", (unsigned)(now - st->last_load_at));
            }
        }
        break;
    case EV_NET:
        /*: the network went with rows on screen: they stay, a toast names the kind (the error
         * state says it on the hero; other pages and the player show their own) */
        if (a == 0 && nav_top() == s && app_foreground() && st->n_vis > 0) {
            const char *t = netstat_text(netstat_kind());
            if (t) toast_system(t);
        }
        /* the network is back. A load that failed on it (the error state, a failed row or the
         * profile) loads again at once, past the cooldown; in the background or under another screen the next
         * foreground or resume does it. */
        if (a == 1 && nav_top() == s && app_foreground() && (st->load_failed || st->login == HL_ERROR)) {
            LOGAI(LA_NAV, "home: network back, reloading");
            load(st, 1, st->n_vis > 0 ? JP_BACKGROUND : JP_VISIBLE);
        }
        break;
    case EV_PLAYER:
        if (a == PEV_CLOSED) st->player_left_at = app_now() ? app_now() : 1;
        break;
    case EV_IMAGE:
        if ((unsigned)a == s->gen) app_dirty();
        break;
    case EV_THEME:
    case EV_LANG:
        app_dirty();
        break;
    case EV_UI_RESIZE:                    /* the Windows app's frame changed: row viewports */
        rebuild(st);
        break;
    default:
        break;
    }
    if (ev < EV_PKG(20, 0) || ev > EV_PKG(20, 99)) hero_ev(st, ev, a, data);   /* the hosted hero sees the bus */
}

const ScreenDef home_def = {
    "home", sizeof(HomeSt), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    hm_enter, hm_leave, hm_pause, hm_resume, hm_key, NULL, hm_tick, hm_draw, hm_event, NULL
};
REGISTER_SCREEN(home_def);

/* NAV_HOME: home is the root; an open home is brought back to the top (everything above it closes) */
REGISTER_ROUTE(NAV_HOME, home_route, 10);
void home_route(const struct NavArg *a)
{
    (void)a;
    Screen *h = nav_find(&home_def);
    if (!h) { nav_push(&home_def, NULL); return; }
    while (nav_top() && nav_top() != h) nav_pop();
}

#ifdef SHRUG_DESKTOP
/* testdrive (dev_home.c): the focus and the visible rows as text */
int home_dbg_focus(char *out, size_t n)
{
    Screen *s = nav_find(&home_def);
    if (!s) return -1;
    HomeSt *st = s->st;
    switch (st->zone) {
    case Z_HERO: snprintf(out, n, "hero"); break;
    case Z_NAV: snprintf(out, n, "nav %d", st->nav); break;
    case Z_ROWS: snprintf(out, n, "rows %s %d", home_row_kind(st->fkind)->id, st->col[st->fkind]); break;
    default: snprintf(out, n, "none"); break;
    }
    return 0;
}

int home_dbg_rows(char *out, size_t n)
{
    Screen *s = nav_find(&home_def);
    if (!s) return -1;
    HomeSt *st = s->st;
    size_t o = 0;
    out[0] = 0;
    for (int i = 0; i < st->n_vis && o < n; i++)
        o += (size_t)snprintf(out + o, n - o, "%s%s:%d", i ? "," : "", home_row_kind(st->vis[i])->id,
                              st->rows[st->vis[i]].items.n);
    return 0;
}

/* testdrive "home_age <ms>": the data on screen are that much older (app_now is the real tick count, which the fake
 * clock does not move) */
int home_dbg_age(Uint32 ms)
{
    if (!nav_find(&home_def)) return -1;
    home_dbg_extra_age += ms;
    return 0;
}

int home_dbg_state(char *out, size_t n)
{
    Screen *s = nav_find(&home_def);
    if (!s) return -1;
    HomeSt *st = s->st;
    static const char *L[] = { "unknown", "in", "out", "error" };
    snprintf(out, n, "login=%s loading=%d pending=%d force=%d hero=%s", L[st->login & 3], st->loading,
             st->rows_pending, st->force, st->hero.def ? st->hero.def->name : "-");
    return 0;
}
#endif
