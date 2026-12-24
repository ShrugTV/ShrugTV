/*
 * The clips page (P24; browse-10; Android ui/tv/clips/ClipsActivity.kt + ClipsState.kt; browse.md 4.1-4.3).
 *
 * NAV_CLIPS opens it (nav rail "Clips"). One state for four layouts (FINE, STAGE, CHARTS, CLIP TV; pref_clips_layout):
 * the choices are the pref_clips_* settings, read when the page opens and written back when changed here; a change
 * clears the list at once and loads the pool again (the 10 min cache of clipsfeed.c answers a choice seen before).
 * Every layout has the same header (cu_head_draw): the four choices as menus with their value; what
 * is chosen ("Time frame") is the title of the open menu.
 * Opening the page shows a pool kept in memory at once, an old one is loaded again behind it;
 * without one in memory the pool the last app run left on disk is shown and loaded again behind it. Loading again
 * behind a shown list runs as JP_BACKGROUND (the page counts as there, page_watch's "content"); the first load with
 * nothing to show is JP_VISIBLE and does not wait behind a home row's run of another pool.
 * After one "Try again" every later load of this visit bypasses the cache (Android's retryTick stays > 0).
 * The focus goes to the layout's first card once, when the first list arrives; after a choice change it stays on the
 * button. Menu (on release): a focused clip opens its context menu, anywhere else the next layout (saved). OK plays a
 * clip and hands the queue over (NavArg.queue); opening marks it seen (Destinations.open). Coming back from the player
 * re-reads the seen marks (dim / hide at once).
 * The muted clip preview (pref_clips_live_preview, browse-15): the hero of Stage, Charts and Clip TV plays under its
 * picture (cu_video, preview.h); not while the choice popup is open.
 * Home's icon rail stays on the page (siderail.h,; Clips marked): a Left that changes nothing in the
 * page state (each layout's left edge) enters it, Right comes back; the layouts start at x 160.
 */
#include "clips_page.h"

#include "account.h"
#include "anim.h"
#include "app.h"
#include "events.h"
#include "gfx.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "playstart.h"
#include "preview.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "siderail.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const ScreenDef clips_def;

static const ClipsLayoutOps *ops_of(int layout)
{
    switch (layout) {
    case CL_STAGE: return &clips_stage_ops;
    case CL_CHARTS: return &clips_charts_ops;
    case CL_TV: return &clips_tv_ops;
    default: return &clips_fine_ops;
    }
}
#define OPS(P) ops_of((P)->layout)
#define NOTE_HOLD_MS 3000u           /* the layout note (layout_note) */
#define NOTE_FADE_MS ((Uint32)ANIM_NORMAL)

#ifdef SHRUG_DESKTOP
static void report(const ClipsPage *P)
{
    td_metric("clips_loaded", P->loading ? 0 : 1);
    td_metric("clips_shown", P->n_shown);
    td_metric("clips_visible", cp_visible(P));
}
#else
#define report(P) ((void)0)
#endif

/* ---- the list as shown ---- */

int cp_visible(const ClipsPage *P) { return P->visible < P->n_shown ? P->visible : P->n_shown; }
int cp_ranked(const ClipsPage *P) { return clips_ranked(&P->set); }

int cp_rank_of(const ClipsPage *P, const char *slug)
{
    for (int i = 0; i < P->n_shown; i++)
        if (!strcmp(cp_shown(P, i)->id, slug)) return i + 1;
    return 0;
}

/* shown = pool in the category, minus the seen ones with "hide"; the seen marks read again (ClipsState shown) */
static void rebuild_shown(ClipsPage *P)
{
    clips_mark_seen_flags(&P->clips, P->set.seen);
    int found = !P->game_filter[0];
    for (int i = 0; !found && i < P->n_cats; i++) found = !strcmp(P->cats[i].id, P->game_filter);
    if (!found) P->game_filter[0] = 0;                               /* its category vanished: all */
    if (P->cap_shown < P->clips.n) {
        int *ns = realloc(P->shown, sizeof *ns * (size_t)(P->clips.n + 16));
        if (!ns) { P->n_shown = 0; return; }
        P->shown = ns;
        P->cap_shown = P->clips.n + 16;
    }
    P->n_shown = 0;
    for (int i = 0; i < P->clips.n; i++) {
        const Item *it = &P->clips.v[i];
        if (P->game_filter[0] && strcmp(it->game_id, P->game_filter)) continue;
        if (P->set.seen == CSEEN_HIDE && it->seen) continue;
        P->shown[P->n_shown++] = i;
    }
    OPS(P)->list_changed(P);
    report(P);
    app_dirty();
}

static void new_clips(ClipsPage *P)
{
    P->n_cats = clips_categories(&P->clips, P->cats, CLIPS_MAX_CATS);
    rebuild_shown(P);
}

/* ---- loading ---- */

typedef struct {
    Screen *scr;
    unsigned gen, seq;
    int more, force, failed, refresh, disk, found;
    ClipsSettings s;
    ItemList pool;
} LoadJob;

static void load_run(void *ud)
{
    LoadJob *j = ud;
    if (j->disk) j->found = clips_pool_disk(&j->s, &j->pool);
    else if (j->more) clips_pool_more(&j->s, &j->pool);
    else clips_pool_load(&j->s, j->force, &j->pool, &j->failed);
}

static void start_load_ex(ClipsPage *P, int more, int refresh);

/* the pool from disk (start_disk): shown like one from memory and loaded again behind it; none: the first load */
static void disk_done(LoadJob *j)
{
    ClipsPage *P = j->scr->st;
    if (j->seq != P->load_seq) return;                               /* a choice changed meanwhile: reload() loads */
    if (!j->found || j->pool.n <= 0) {
        start_load_ex(P, 0, 0);
        return;
    }
    items_free(&P->clips);
    P->clips = j->pool;
    memset(&j->pool, 0, sizeof j->pool);
    P->loading = 0;
    P->failed = 0;
    new_clips(P);
    if (P->n_shown > 0 && !P->focused_first) { P->focused_first = 1; OPS(P)->focus_first(P); }
    LOGI("clips", "page: %d clips from disk, loading again behind them", P->clips.n);
    start_load_ex(P, 0, 1);
    report(P);
}

static void load_done(void *ud, int dropped)
{
    LoadJob *j = ud;
    if (!dropped && nav_alive(j->gen) && j->disk) {
        disk_done(j);
    } else if (!dropped && nav_alive(j->gen)) {
        ClipsPage *P = j->scr->st;
        if (!j->more && j->seq == P->load_seq && j->refresh) {
            /* the pool from memory was old: the new one replaces it only while nobody moved the focus (the list
             * would change under it); else it waits in the cache for the next visit */
            P->refreshing = 0;
            if (!P->user_moved && j->pool.n > 0) {
                items_free(&P->clips);
                P->clips = j->pool;
                memset(&j->pool, 0, sizeof j->pool);
                new_clips(P);
                if (P->n_shown > 0) OPS(P)->focus_first(P);
            } else {
                P->more_seq++;          /* a "more" started before must not take the replaced pool either */
                P->loading_more = 0;
            }
            report(P);
        } else if (!j->more && j->seq == P->load_seq) {
            items_free(&P->clips);
            P->clips = j->pool;
            memset(&j->pool, 0, sizeof j->pool);
            P->failed = j->failed || cp_no_sign_in(P);
            P->loading = 0;
            P->visible = P->set.count;                               /* remember(clips, settings) */
            new_clips(P);
            if (P->clips.n > 0 && !P->focused_first) {                /* once per visit */
                P->focused_first = 1;
                OPS(P)->focus_first(P);
            }
        } else if (j->more && j->seq == P->more_seq) {
            P->loading_more = 0;
            if (j->pool.n > P->clips.n) {                            /* the pool grew: replace it */
                items_free(&P->clips);
                P->clips = j->pool;
                memset(&j->pool, 0, sizeof j->pool);
                new_clips(P);
            }
        }
    }
    items_free(&j->pool);
    free(j);
}

static void start_load_ex(ClipsPage *P, int more, int refresh)
{
    LoadJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->scr = P->scr;
    j->gen = P->gen;
    j->more = more;
    j->refresh = refresh;
    j->force = P->retry_tick > 0;                                   /* sticky after one "Try again" */
    j->s = P->set;
    /* loading again behind a shown list is background work; the page waits for the rest */
    j->s.net_prio = refresh ? NETP_BACKGROUND : NETP_VISIBLE;
    j->s.no_wait = !more && !refresh;
    if (more) { j->seq = ++P->more_seq; P->loading_more = 1; }
    else if (refresh) { j->seq = ++P->load_seq; P->refreshing = 1; }
    else {
        j->seq = ++P->load_seq;
        P->loading = 1;
        P->failed = P->refreshing = 0;
        P->sign_in = !acc_signed_in();
        w_net_mark(&P->net);
    }
    /* refresh: its own tag, so a load after a choice change does not wait behind it (same tag = one at a time) */
    char tag[48];
    snprintf(tag, sizeof tag, "clips_%s_%u", more ? "more" : refresh ? "refresh" : "load", P->gen);
    if (!jobs_submit(refresh ? JP_BACKGROUND : JP_VISIBLE, P->gen, tag, load_run, load_done, j)) {
        free(j);
        if (more) P->loading_more = 0;
        else if (refresh) P->refreshing = 0;
        else P->loading = 0;
    }
}

static void start_load(ClipsPage *P, int more) { start_load_ex(P, more, 0); }

/* nothing in memory: the pool on disk first (a few ms), the network after it (disk_done) */
static void start_disk(ClipsPage *P)
{
    LoadJob *j = calloc(1, sizeof *j);
    if (!j) { start_load(P, 0); return; }
    j->scr = P->scr;
    j->gen = P->gen;
    j->disk = 1;
    j->s = P->set;
    j->seq = ++P->load_seq;
    P->loading = 1;
    P->failed = 0;
    P->refreshing = 0;
    char tag[48];
    snprintf(tag, sizeof tag, "clips_disk_%u", P->gen);
    if (!jobs_submit(JP_VISIBLE, P->gen, tag, load_run, load_done, j)) {
        free(j);
        start_load(P, 0);
    }
}

/* a choice changed: the old list goes away at once, loading shows, the pool loads again (LaunchedEffect(settings)) */
static void reload(ClipsPage *P)
{
    items_free(&P->clips);
    memset(&P->clips, 0, sizeof P->clips);
    P->n_cats = 0;
    /* a "load more" still under way belongs to the old choice: its answer is dropped */
    P->more_seq++;
    P->loading_more = 0;
    start_load(P, 0);
    rebuild_shown(P);
}

/* Signed out there is no followed list to take clips from: the page's note is about the sign-in then, and its button
 * opens it */
int cp_no_sign_in(const ClipsPage *P) { return P->clips.n == 0 && !acc_signed_in(); }

void cp_retry(ClipsPage *P)
{
    if (cp_no_sign_in(P)) { nav_go(NAV_LOGIN, NULL); return; }
    P->retry_tick++;
    reload(P);
}

/* ClipsSettings is a data class: the same choice again gives an equal object and no new load */
static int same_choices(const ClipsSettings *a, const ClipsSettings *b)
{
    return a->source == b->source && a->period == b->period && a->sort == b->sort && a->count == b->count
        && a->seen == b->seen && a->autoplay == b->autoplay && a->queue_skips_seen == b->queue_skips_seen
        && a->only_app_lang == b->only_app_lang;
}

static void change(ClipsPage *P, PrefId id, const char *value)
{
    ClipsSettings before = P->set;
    pref_set_str(id, value);
    clips_settings_load(&P->set);
    if (same_choices(&before, &P->set)) return;
    reload(P);
}

void cp_watch(ClipsPage *P, int i)
{
    int vis = cp_visible(P);
    if (i >= vis - 10 && vis < P->n_shown) {                       /* two rows before the end: grow */
        P->visible = clips_grow(vis, P->set.count, P->n_shown);
        OPS(P)->list_changed(P);
        report(P);
        app_dirty();
        return;
    }
    /* all of the pool is on screen: ask the channels for their next page (not with a category chosen) */
    if (i >= vis - 10 && vis >= P->n_shown && !P->game_filter[0] && !P->loading_more && !P->loading && !P->refreshing
        && clips_pool_can_more(&P->set))
        start_load(P, 1);
}

/* ---- opening ---- */

void cp_play(ClipsPage *P, const Item *it, const Item *const *queue, int n_queue)
{
    ItemList q = { 0 };
    int at = -1;
    for (int i = 0; i < n_queue; i++) {
        if (queue[i]->kind != IT_CLIP) continue;                     /* ClipQueue.set keeps clips only */
        Item *c = items_add(&q);
        if (!c) break;
        *c = *queue[i];
        if (at < 0 && !strcmp(queue[i]->id, it->id)) at = q.n - 1;
    }
    if (at < 0) at = 0;
    Item one = *it;
    clips_open_mark(it);                                             /* Destinations.open: ClipsSeen.mark */
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &one;
    a.queue = q.n ? &q : NULL;
    a.index = at;
    a.row = ROW_CLIPS_PAGE;
    a.start_ms = -1;
    if (P->set.autoplay) a.flags |= NAVF_AUTOPLAY;
    nav_go(NAV_PLAYER, &a);
    items_free(&q);
}

void cp_play_shown_from(ClipsPage *P, int i, int queue_whole)
{
    if (i < 0 || i >= P->n_shown) return;
    int from = queue_whole ? 0 : i, n = P->n_shown - from;
    const Item **q = malloc(sizeof *q * (size_t)(n > 0 ? n : 1));
    if (!q) return;
    for (int k = 0; k < n; k++) q[k] = cp_shown(P, from + k);
    cp_play(P, cp_shown(P, i), q, n);
    free(q);
}

void cp_context(ClipsPage *P, const Item *it)
{
    (void)P;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.row = ROW_CLIPS_PAGE;
    a.start_ms = -1;
    nav_go(NAV_CTXMENU, &a);
}

/* ---- the choice popup ---- */

void cp_open_menu(ClipsPage *P, int kind, float bx)
{
    int n = 0, sel = -1;
    switch (kind) {
    case MK_PERIOD:
        for (int i = 0; i < CP__N; i++) snprintf(P->menu_text[n++], 96, "%s", cu_period_name(i));
        sel = P->set.period;
        break;
    case MK_SOURCE:
        snprintf(P->menu_text[n++], 96, "%s", tr(S_clips_source_followed));
        snprintf(P->menu_text[n++], 96, "%s", tr(S_clips_source_favorites));
        sel = P->set.source;
        break;
    case MK_CATEGORY:
        snprintf(P->menu_text[n++], 96, "%s", tr(S_clips_category_all));
        sel = 0;
        for (int i = 0; i < P->n_cats && n < MENU_MAX; i++) {
            snprintf(P->menu_text[n++], 96, "%s", P->cats[i].name);
            if (!strcmp(P->cats[i].id, P->game_filter)) sel = n - 1;
        }
        break;
    default: {
        static const StrId ids[CO__N] = { S_clips_sort_views, S_clips_sort_relative, S_clips_sort_newest,
                                          S_clips_sort_shortest };
        for (int i = 0; i < CO__N; i++) snprintf(P->menu_text[n++], 96, "%s", tr(ids[i]));
        sel = P->set.sort;
        break;
    }
    }
    menu_init(&P->menu, cu_menu_label(kind), sel);
    for (int i = 0; i < n; i++) menu_add(&P->menu, P->menu_text[i], IC_NONE);
    P->menu.glass = P->layout == CL_TV;                              /* over Clip TV's picture the player's look */
    P->menu_open = 1;
    P->menu_kind = kind;
    float right = CU_RIGHT - menu_width(&P->menu);                   /* never past the last button's edge */
    P->menu_x = bx < right ? bx : right;
    P->menu_y = cu_body_y() - SPACE(3);                              /* 8 px under the buttons */
    app_dirty();
}

static void menu_picked(ClipsPage *P, int i)
{
    P->menu_open = 0;
    switch (P->menu_kind) {
    case MK_PERIOD: change(P, PREF_pref_clips_period, CLIPS_PERIOD_KEYS[i]); break;
    case MK_SOURCE: change(P, PREF_pref_clips_source, CLIPS_SOURCE_KEYS[i]); break;
    case MK_SORT: change(P, PREF_pref_clips_sort, CLIPS_SORT_KEYS[i]); break;
    default: {
        const char *id = i <= 0 || i - 1 >= P->n_cats ? "" : P->cats[i - 1].id;
        if (strcmp(id, P->game_filter)) {
            snprintf(P->game_filter, sizeof P->game_filter, "%s", id);
            rebuild_shown(P);
        }
        break;
    }
    }
    app_dirty();
}

/* ---- screen ---- */

/* A switch removes the focused element of the old layout and nothing requests the focus again (focusedFirst ran
 * once): the reference shots 41, 43 and 44 (each right after Menu) show no focus at all. So the new layout starts
 * without focus; the next arrow key focuses its first target (Z_NONE in clips_key). */
static void set_layout(ClipsPage *P, int layout)
{
    P->layout = layout;
    P->note_at = app_now();
    memset(&P->video, 0, sizeof P->video);
    OPS(P)->reset(P);
    OPS(P)->list_changed(P);
    P->zone = Z_NONE;
    app_dirty();
}

static void clips_enter(Screen *s, const void *arg)
{
    (void)arg;
    ClipsPage *P = s->st;
    P->scr = s;
    P->gen = s->gen;
    clips_settings_load(&P->set);
    P->visible = P->set.count;
    P->zone = Z_NONE;
    P->layout = clips_key_index(CLIPS_LAYOUT_KEYS, CL__N, pref_str(PREF_pref_clips_layout), CL_FINE);
    set_layout(P, P->layout);
    /* The pool of these choices may be in memory (another visit, the home rows): shown and focused at once, before
     * the first frame, instead of "Loading" until the worker answers; an old one (CLIPS_CACHE_MS) is loaded again
     * behind it (Android's cachedPool). The page marks the seen clips itself. */
    ItemList pool = { 0 };
    int fresh = 0;
    Uint32 t0 = SDL_GetTicks();
    if (clips_pool_cached(&P->set, &pool, &fresh) && pool.n > 0) {
        P->clips = pool;
        P->loading = 0;
        P->failed = 0;
        new_clips(P);
        if (P->n_shown > 0) { P->focused_first = 1; OPS(P)->focus_first(P); }
        LOGI("clips", "page: %d clips from memory in %u ms%s", P->clips.n, SDL_GetTicks() - t0,
             fresh ? "" : ", older than 10 min: loading again behind them");
        if (!fresh) start_load_ex(P, 0, 1);
    } else {
        items_free(&pool);
        start_disk(P);
    }
    report(P);
}

static void clips_leave(Screen *s)
{
    ClipsPage *P = s->st;
    ps_dwell_clear();
    preview_want(s->gen, NULL, rectf(0, 0, 0, 0), 0);
    items_free(&P->clips);
    free(P->shown);
    free(P->fine.row_y);
    free(P->fine.row_h);
    free(P->tv.st_idx);
}

static void clips_pause(Screen *s) { preview_want(s->gen, NULL, rectf(0, 0, 0, 0), 0); }

static void clips_resume(Screen *s)
{
    ClipsPage *P = s->st;
    P->resumes++;                                                    /* seen marks again (dim / hide at once) */
    if (P->sign_in && acc_signed_in() && !P->loading) reload(P);     /* back from the sign-in its note offered */
    else rebuild_shown(P);
}

static void next_layout(ClipsPage *P)
{
    int l = (P->layout + 1) % CL__N;
    pref_set_str(PREF_pref_clips_layout, CLIPS_LAYOUT_KEYS[l]);
    set_layout(P, l);
}

static int clips_key(Screen *s, const KeyEv *k)
{
    ClipsPage *P = s->st;
    if (P->menu_open) {                                              /* the popup has the keys (its own window) */
        int r = menu_key(&P->menu, k);
        if (r == MENU_PICKED) menu_picked(P, P->menu.selected);
        else if (r == MENU_BACK) P->menu_open = 0;
        app_dirty();
        return 1;
    }
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    }
    if (P->rail.on) {                                                /* home's icon rail */
        int r = rail_key(&P->rail, k, RAIL_CLIPS);
        if (r == RAIL_KEY_CLICK) { rail_go(P->rail.sel, NAV_CLIPS, acc_signed_in()); return 1; }
        if (r == RAIL_KEY_RIGHT) {
            P->rail.on = 0;
            if (P->zone == Z_NONE) {
                if (P->n_shown > 0) OPS(P)->focus_first(P);
                else P->zone = P->failed && !P->loading ? Z_RETRY : Z_HEAD;
            }
            app_dirty();
        }
        return 1;
    }
    if (k->code == K_MENU) {                                         /* once per press, on release */
        if (k->act == KA_UP) {
            const Item *it = OPS(P)->focused_item(P);
            if (it) cp_context(P, it);
            else next_layout(P);
        }
        return 1;
    }
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act == KA_DOWN) { P->pressed = 1; app_dirty(); }
        if (k->act == KA_UP || k->act == KA_CLICK || k->act == KA_LONG) { P->pressed = 0; app_dirty(); }
        if (k->act == KA_LONG) {                                     /* long OK on a clip: its context menu */
            const Item *it = OPS(P)->focused_item(P);
            if (it) cp_context(P, it);
            return 1;
        }
        if (k->act != KA_CLICK) return 1;
        if (P->zone == Z_RETRY) { cp_retry(P); return 1; }
    }
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (moving && (k->code == K_UP || k->code == K_DOWN || k->code == K_LEFT || k->code == K_RIGHT)) P->user_moved = 1;
    if (P->zone == Z_NONE && moving && (k->code == K_UP || k->code == K_DOWN || k->code == K_LEFT || k->code == K_RIGHT)) {
        /* nothing has the focus yet (the list is loading): the first key focuses the first element */
        if (P->n_shown > 0) OPS(P)->focus_first(P);
        else P->zone = P->failed && !P->loading ? Z_RETRY : Z_HEAD;
        app_dirty();
        return 1;
    }
    /* Left that changes nothing (the layout's left edge, wherever that is in each of the four): the rail. The whole
     * page state is compared: a layout keeps its focus there, so an unchanged state means the key went nowhere. */
    static ClipsPage before;
    int left = moving && k->code == K_LEFT;
    if (left) memcpy(&before, P, sizeof before);
    int used = OPS(P)->key(P, k);
    if (left && !memcmp(&before, P, sizeof before)) { rail_focus(&P->rail, RAIL_CLIPS); return 1; }
    if (used) app_dirty();
    return 1;
}

/* The focused clip prepares its start like a focused live card (ps_dwell): its URL after the
 * dwell, so OK skips the clip GQL. Nothing focused (header, menu): the dwell ends. */
static int clips_tick(Screen *s, Uint32 now)
{
    (void)now;
    ClipsPage *P = s->st;
    const Item *it = !P->menu_open && !P->rail.on && (P->zone == Z_BODY || P->zone == Z_SIDE) ? OPS(P)->focused_item(P)
                                                                                                : NULL;
    if (it && it->kind == IT_CLIP) ps_dwell(it);
    else ps_dwell_clear();
    int video = P->video.kind == IT_CLIP && P->n_shown > 0 && nav_top() == s;
    preview_want(P->gen, video ? &P->video : NULL, P->video_r, P->layout != CL_TV || P->zone == Z_BODY);
    if (P->layout == CL_TV && preview_ended(P->gen)) { clips_tv_next(P); return 1; }
    return (Uint32)(app_now() - P->note_at) < NOTE_HOLD_MS + NOTE_FADE_MS;   /* the layout note fades out */
}

/* "≡ Layout: ..." after entering the page and after each Menu switch, for 3 s, then it fades: shown for good it
 * covered the last card at the bottom right (H3). Dark glass of the skin with its text colour, so
 * it reads in the light skin too. */
static void layout_note(const ClipsPage *P)
{
    Uint32 age = app_now() - P->note_at;
    if (age >= NOTE_HOLD_MS + NOTE_FADE_MS) return;
    float a = age <= NOTE_HOLD_MS ? 1.0f : 1.0f - ease(EASE_GO, (float)(age - NOTE_HOLD_MS) / NOTE_FADE_MS);
    char t[160];
    const char *name = tr_arr(A_display_clips_layout, P->layout);
    TRF(t, sizeof t, S_clips_layout_switch, TA_S(name ? name : CLIPS_LAYOUT_KEYS[P->layout]));
    TextStyle ts = text_style(FS_NOTE, FW_SEMIBOLD);
    float tw = text_measure(t, &ts, NULL).w, lh = text_line_height(&ts);
    float w = tw + 2 * dp(10), h = lh + 2 * dp(5);
    float x = SCREEN_W - dp(14) - w, y = SCREEN_H - dp(14) - h;
    int video = P->layout == CL_TV;                       /* Clip TV: always over the dark picture */
    gfx_push_alpha(a);
    w_glass(rectf(x, y, w, h), h / 2, video);
    text_draw(t, &ts, NULL, x + dp(10), y + dp(5), video ? TV.c.text : T.c.text);
    gfx_pop_alpha();
}

static void clips_draw(Screen *s)
{
    ClipsPage *P = s->st;
    /* the rail has the focus: the layout draws without one (its zone is back as soon as the drawing is done) */
    int zone = P->zone;
    if (P->rail.on) P->zone = Z_NONE;
    OPS(P)->draw(P);
    P->zone = zone;
    rail_draw_st(&P->rail, &P->rail, RAIL_CLIPS);
    layout_note(P);
    if (P->menu_open) menu_draw(&P->menu, P->menu_x, P->menu_y, SCREEN_H - P->menu_y - SPACE(4));
}

static void clips_event(Screen *s, int ev, int a, void *data)
{
    (void)a;
    (void)data;
    ClipsPage *P = s->st;
    if (ev == EV_IMAGE || ev == EV_THEME || ev == EV_STORE) app_dirty();
    if (ev == EV_UI_RESIZE) {                                         /* the Windows app's frame (#630): new rows */
        OPS(P)->list_changed(P);
        app_dirty();
    }
    /* signed in or out: another followed list; an expired sign-in keeps the clips on screen (they need no account) */
    if (ev == EV_ACCOUNT && nav_top() == s && !(acc_login_dead() && P->n_shown > 0)) reload(P);
    /* the network is back after the load failed on it: once more, as "Try again" but without its sticky cache bypass */
    if (w_net_retry(&P->net, s, ev, a, P->failed && !P->loading)) reload(P);
}

const ScreenDef clips_def = {
    "clips", sizeof(ClipsPage), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    clips_enter, clips_leave, clips_pause, clips_resume, clips_key, NULL, clips_tick, clips_draw, clips_event, NULL
};
REGISTER_SCREEN(clips_def);

REGISTER_ROUTE(NAV_CLIPS, clips_route, 10);
void clips_route(const NavArg *a)
{
    nav_push(&clips_def, a);
}

#ifdef SHRUG_DESKTOP
/* ---- testdrive words (PC) ---- */
static ClipsPage *page(void)
{
    Screen *s = nav_find(&clips_def);
    return s ? s->st : NULL;
}

REGISTER_TD("clips_layout_is", td_clips_layout_is);
int td_clips_layout_is(const char *args)
{
    ClipsPage *P = page();
    if (!P) { td_fail("clips_layout_is: page not open"); return 1; }
    if (!args || strcmp(CLIPS_LAYOUT_KEYS[P->layout], args)) {
        td_fail("clips_layout_is: %s, expected %s", CLIPS_LAYOUT_KEYS[P->layout], args ? args : "");
        return 1;
    }
    return 0;
}

/* clips_focus_is <zone> [index]: none head body retry side; head index = the menu (MenuKind) as "m3" */
REGISTER_TD("clips_focus_is", td_clips_focus_is);
int td_clips_focus_is(const char *args)
{
    static const char *const zones[] = { "none", "head", "body", "retry", "side" };
    ClipsPage *P = page();
    char *av[3], buf[128];
    int n = td_args(args, av, 3, buf, sizeof buf);
    if (!P || n < 1) { td_fail("clips_focus_is: no page or no zone"); return 1; }
    if (P->rail.on) {
        if (strcmp(av[0], "rail") || (n > 1 && atoi(av[1]) != P->rail.sel)) {
            td_fail("clips_focus_is: rail %d, expected %s", P->rail.sel, args);
            return 1;
        }
        return 0;
    }
    if (strcmp(zones[P->zone], av[0])) { td_fail("clips_focus_is: zone %s, expected %s", zones[P->zone], av[0]); return 1; }
    if (n > 1 && P->zone == Z_HEAD) {
        char is[16];
        snprintf(is, sizeof is, "m%d", P->head);
        if (strcmp(is, av[1])) { td_fail("clips_focus_is: head %s, expected %s", is, av[1]); return 1; }
    }
    return 0;
}

/* clips_state: logs the state (choices, counts, focus) */
REGISTER_TD("clips_state", td_clips_state);
int td_clips_state(const char *args)
{
    (void)args;
    ClipsPage *P = page();
    if (!P) { td_fail("clips_state: page not open"); return 1; }
    td_log("clips: layout %s period %s source %s sort %s seen %d | pool %d shown %d visible %d cats %d | loading %d "
           "failed %d more %d | zone %d head %d", CLIPS_LAYOUT_KEYS[P->layout], CLIPS_PERIOD_KEYS[P->set.period],
           CLIPS_SOURCE_KEYS[P->set.source], CLIPS_SORT_KEYS[P->set.sort], P->set.seen, P->clips.n, P->n_shown,
           cp_visible(P), P->n_cats, P->loading, P->failed, P->loading_more, P->zone, P->head);
    return 0;
}

/* clips_shown_is <n> */
REGISTER_TD("clips_shown_is", td_clips_shown_is);
int td_clips_shown_is(const char *args)
{
    ClipsPage *P = page();
    int want = args ? atoi(args) : 0;
    if (!P || P->n_shown != want) { td_fail("clips_shown_is: %d, expected %d", P ? P->n_shown : -1, want); return 1; }
    return 0;
}

/* clips_dimmed_is <index> <0|1>: shown[index] is drawn dimmed (seen and pref_clips_seen = dim) */
REGISTER_TD("clips_dimmed_is", td_clips_dimmed_is);
int td_clips_dimmed_is(const char *args)
{
    ClipsPage *P = page();
    int i = -1, want = -1;
    if (!P || !args || sscanf(args, "%d %d", &i, &want) != 2 || i < 0 || i >= P->n_shown) {
        td_fail("clips_dimmed_is: bad index or no page (%s)", args ? args : "");
        return 1;
    }
    if ((int)cp_shown(P, i)->dimmed != want) {
        td_fail("clips_dimmed_is: %s is %d, expected %d", cp_shown(P, i)->id, cp_shown(P, i)->dimmed, want);
        return 1;
    }
    return 0;
}

/* clips_close_top: closes the screen over the page (the player), as its Back will once the real player (P26) pops
 * itself; the 0.6.x player keeps its own page stack instead */
REGISTER_TD("clips_close_top", td_clips_close_top);
int td_clips_close_top(const char *args)
{
    (void)args;
    Screen *t = nav_top();
    if (!t || t->def == &clips_def || !nav_find(&clips_def)) { td_fail("clips_close_top: nothing over the page"); return 1; }
    nav_pop();
    return 0;
}

/* clips_first_is <slug>: the first clip as shown */
REGISTER_TD("clips_first_is", td_clips_first_is);
int td_clips_first_is(const char *args)
{
    ClipsPage *P = page();
    if (!P || P->n_shown <= 0 || !args || strcmp(cp_shown(P, 0)->id, args)) {
        td_fail("clips_first_is: %s, expected %s", P && P->n_shown ? cp_shown(P, 0)->id : "-", args ? args : "");
        return 1;
    }
    return 0;
}
#endif
