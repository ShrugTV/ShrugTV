/*
 * The search page (P23; browse.md 3, browse-7, browse-8 PC part; Android ui/tv/search/SearchActivity.kt).
 *
 * NAV_SEARCH opens it. Look in px: page background, padding start 160 / top 80 / end 96. The field: 60 % of 1664 =
 * 998 px wide, dark glass with a 1.5 dp edge, focused a lighter ground and a stronger edge instead of Android's
 * focus-coloured 4 px border, radius 24 dp (a pill at 72 px), padding 32 x 20; search icon 32 px
 * textMuted, then 20 px on the text 13 sp Inter with a text-coloured caret, or the hint in textMuted. Below the field
 * only for a trimmed text of >= 2 characters and no hits: a StatusNote 20 px down ("No results", "Loading ..."), or
 * for an error the pages' empty/error state with "Try again" (emptystate.h) when it fits above the keyboard, else the
 * one-line note. The results below the field (clipped there, open to the screen's right edge):
 * sections Live (StreamCards), Channels (ChannelCards), Categories (GameCards), 44 px apart, empty ones left out, each a
 * titled card row (cardrow.c), content padding 12 top / 96 bottom; TV bring-into-view at 0.3 of that viewport.
 *
 * Input: Android opens the system keyboard with the focus in the field; webOS gives a native app none (browse-8), so
 * the page shows the keyboard of osk.h (in the app's look, P12) at the bottom centre while it is open. Keys go to
 * it; its search key hides it and focuses the first result row (only when there are hits), Back hides it. Down from
 * the keyboard's bottom row (the first press, not a held key's repeat) hides it as well and goes on as Down from the
 * field does: to the first result row or to "Try again" (H7: the open keyboard covered the
 * Channels and Categories rows; a keyboard column with the results beside it would have moved every row and the
 * page's focus geometry, this keeps both). With the keyboard hidden: OK in the field opens it again, Down goes to the results (or to "Try again"), Up from the first
 * section back to the field. A PC keyboard and the phone type into the field (ScreenDef.text).
 * With the keyboard profile (the Windows app) the on-screen keyboard never opens: Enter and Down in
 * the field go to the first hit, a text still waiting is searched at once and its answer awaited (jump); Ctrl+V pastes.
 * Pointer: the keys and, with the keyboard hidden, the field are hits; a click beside the open
 * keyboard hides it and goes on to what it hit, a click in the field only gives it the focus on the PC.
 *
 * The search runs 600 ms after the last change of the text, trimmed, for >= 2 characters (< 2 clears the hits at
 * once); the old rows stay during the wait; a newer text or Retry drops the running one (whose "loading" stays set
 * until the next run ends, as Android's cancelled LaunchedEffect leaves it).
 * A run is three jobs on the ui lane at once, one per section (SearchActivity.kt's async blocks;:
 * before, one job asked 4-5 requests one after another, and the dedupe tag made the next run wait for all of it). The
 * page takes the three answers together when the last is in, like Android's awaits; one failed section fails the run
 * (Android: SearchFailed). A newer text never waits for an older run: the old jobs see the changed sequence number
 * (SrchLive, shared with the jobs so it outlives the page) before each request and stop.
 * Home's icon rail stays on the page (siderail.h,; Search marked): with the keyboard hidden, Left
 * with the caret at the field's start, from "Try again" or from a section's first card enters it, Right comes back.
 * Suggestions (suggest.h), two sections of the page's own above Twitch's three. Empty field: the
 * last eight searches as pills with "Clear history" behind them, and the followed channels, favourites first. From the
 * first letter on: the followed channels that fit, at once and without a request; Twitch is asked from two on as
 * before. OK on a pill runs that search at once and puts the focus on its hits. A search is remembered when one of
 * Twitch's hits is opened or the keyboard's search key (PC: Enter) leads to them, not for every text typed on the way. Up from the
 * keyboard's top row goes to the rows, which lie above it. "Loading ..." and an error stand below them.
 */
#include "account.h"
#include "app.h"
#include "cards.h"
#include "category.h"
#include "channel.h"
#include "emptystate.h"
#include "filter.h"
#include "focus.h"
#include "events.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "jobs.h"
#include "keys.h"
#include "osk.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "siderail.h"
#include "scroll.h"
#include "strings_ids.h"
#include "suggest.h"
#include "tapi.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "tw_browse.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the list's sections: the page's own suggestions, then Twitch's (twb_search_section 0..2) */
enum { SEC_RECENT, SEC_FOLLOW, SEC_WEB, WEB_N = 3, SECTIONS = SEC_WEB + WEB_N };
#define FOLLOW_SHOWN 100          /* followed channels in the row; the text finds the others */
#define DEBOUNCE_MS 600
enum { FA_FIELD, FA_RESULTS, FA_RETRY };

/* The page's current sequence number for its jobs; refcounted (the page and every run hold one), so a job can still
 * read it after the page is gone. */
typedef struct { SDL_atomic_t seq, refs; } SrchLive;

static void live_unref(SrchLive *l)
{
    if (l && SDL_AtomicAdd(&l->refs, -1) == 1) free(l);
}

typedef struct {
    Osk osk;
    SrchLive *live;
    int kb;                       /* the keyboard is shown (the field has the focus) */
    int jump;                     /* a pill, or on the PC Enter or Down, came before the answer: the focus goes to the
                                   * hits with it; 2 = Enter: the search is remembered then */
    ItemList hits[SECTIONS];
    int loading, failed;
    NetMark net;                  /* the network when the last run started (EV_NET 1 retries) */
    unsigned seq;                 /* the run whose answer counts */
    AppTimer timer;
    char pending[OSK_TEXT_MAX];   /* trimmed text of the waiting run */
    int area, sec;                /* sec: index into hits[] (a non-empty section) */
    int col[SECTIONS];
    Scroller sc[SECTIONS];
    Scroller vert;
    CardOpts opts;
    int runs, done;               /* searches sent / answered (testdrive) */
    SideRail rail;                /* home's icon rail, "Search" marked */
    ItemList follow;              /* all followed channels, favourites first; hits[SEC_FOLLOW] = those that fit */
} Srch;

typedef struct {
    Screen *s;
    unsigned gen, seq;
    SrchLive *live;
    char text[OSK_TEXT_MAX];
    ItemList got[WEB_N];          /* got[i] and rc[i] are written by section i's job only */
    int rc[WEB_N];
    int left, dropped;            /* main thread */
} SrchRun;

typedef struct {
    SrchRun *run;
    int sec;
} SrchJob;

extern const ScreenDef search_def;

static const StrId TITLES[SECTIONS] = { S_webos_search_recent, S_home_row_followed_channels,
                                        S_search_live, S_search_channels, S_search_categories };

#define PAD_L 160.0f
#define PAD_T 80.0f

static TextStyle st_field(void) { return text_style(13, FW_REGULAR); }

static float field_h(void)
{
    TextStyle fs = st_field();
    float lh = text_line_height(&fs);
    return dp(10) * 2 + (lh > dp(16) ? lh : dp(16));
}

static float results_top(void) { return PAD_T + field_h(); }

static void trimmed(const char *in, char *out, size_t n)
{
    const char *a = in;
    while (*a && (unsigned char)*a <= ' ') a++;
    size_t len = strlen(a);
    while (len && (unsigned char)a[len - 1] <= ' ') len--;
    if (len >= n) len = n - 1;
    memcpy(out, a, len);
    out[len] = 0;
}

/* String.length of the trimmed text in UTF-16 units: >= 2 runs a search */
static int u16_len(const char *s)
{
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;
        n += *p >= 0xF0 ? 2 : 1;
    }
    return n;
}

/* sections with something in them, from section `from` on */
static int n_rows(const Srch *c, int from)
{
    int n = 0;
    for (int i = from; i < SECTIONS; i++) n += c->hits[i].n > 0;
    return n;
}

static int n_hits(const Srch *c) { return n_rows(c, 0); }

static int first_sec(const Srch *c)
{
    for (int i = 0; i < SECTIONS; i++) if (c->hits[i].n) return i;
    return 0;
}

#ifdef SHRUG_DESKTOP
static int web_hits(const Srch *c) { return c->hits[SEC_WEB].n + c->hits[SEC_WEB + 1].n + c->hits[SEC_WEB + 2].n; }
#endif

static int note_kind(const Srch *c, int *kind)
{
    char t[OSK_TEXT_MAX];
    trimmed(c->osk.text, t, sizeof t);
    if (u16_len(t) < 2 || n_rows(c, SEC_WEB)) return 0;
    *kind = c->loading ? NOTE_LOADING : c->failed ? NOTE_ERROR : NOTE_EMPTY;
    return *kind != NOTE_EMPTY || !n_hits(c);        /* no "No results" below a followed channel that fits */
}

static void section_row(const Srch *c, int i, CardRow *cr)
{
    memset(cr, 0, sizeof *cr);
    cr->title = tr(TITLES[i]);
    cr->items = c->hits[i].v;
    cr->n = c->hits[i].n;
    cr->focus = c->col[i];
    cr->sc = (Scroller *)&c->sc[i];
    cr->opts = c->opts;
}

/* ---- the last searches: pills in a strip like a card row's ---- */

#define PILL_H dp(40)             /* w_button's least height, more than a 12 sp line needs */
#define PILL_GAP dp(10)
#define STRIP_X (PAD_L - dp(12))  /* the strip's left edge, with room for a grown first pill (cardrow.c) */

static float title_h(void)
{
    TextStyle ts = text_style(14, FW_BOLD);
    return text_line_height(&ts) + dp(10);
}

static ButtonSpec pill(const Item *it)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = it->title;
    b.icon = it->id[0] ? IC_trashcan : IC_NONE;      /* "Clear History" */
    b.sp = 12;
    b.pad_h_dp = 12;
    b.pad_v_dp = 5;
    return b;
}

static void draw_pills(Srch *c, float y, int focused, int pressed)
{
    const ItemList *h = &c->hits[SEC_RECENT];
    TextStyle ts = text_style(14, FW_BOLD);
    text_draw(tr(TITLES[SEC_RECENT]), &ts, NULL, PAD_L, y, T.c.text);
    y += title_h();
    gfx_push_clip(rectf(STRIP_X, -SCREEN_H, SCREEN_W - STRIP_X, 3 * SCREEN_H));  /* sideways only, like cardrow.c */
    int f = focused ? c->col[SEC_RECENT] : -1;
    float x0 = PAD_L - scroller_offset(&c->sc[SEC_RECENT]);
    for (int last = 0; last < 2; last++) {           /* the focused pill last: it grows over its neighbours */
        float x = x0;
        for (int i = 0; i < h->n; i++) {
            ButtonSpec b = pill(&h->v[i]);
            float w = w_button_width(&b), cut = STRIP_X - x;
            if ((i == f) == last && cut < w && x < SCREEN_W) {
                if (cut > 0) gfx_push_alpha(1 - cut / w);     /* scrolling: it fades out beside the rail */
                w_button(fid(c, 3, i), &b, x, y, i == f, i == f && pressed);
                if (cut > 0) gfx_pop_alpha();
            }
            x += w + PILL_GAP;
        }
    }
    gfx_pop_clip();
}

/* the focused card or pill into view along its row */
static void row_focus(Srch *c)
{
    if (c->sec != SEC_RECENT) {
        CardRow cr;
        section_row(c, c->sec, &cr);
        w_cardrow_focus(&cr, c->col[c->sec]);
        return;
    }
    const ItemList *h = &c->hits[SEC_RECENT];
    Scroller *sc = &c->sc[SEC_RECENT];
    int f = c->col[SEC_RECENT], first = 0;
    float at[SUGGEST_MAX + 2] = { 0 };                   /* where the pills start, from the first one's place */
    for (int i = 0; i < h->n; i++) {
        ButtonSpec b = pill(&h->v[i]);
        at[i + 1] = at[i] + w_button_width(&b) + PILL_GAP;
    }
    sc->viewport = SCREEN_W - STRIP_X;
    sc->content = dp(12) + at[h->n] - PILL_GAP + dp(48);
    /* the strip stops with a whole pill at its start: none is cut beside the rail */
    float w = at[f + 1] - at[f] - PILL_GAP;
    float to = scroll_pivot_target(dp(12) + at[f], w, sc->viewport, sc->content, PIVOT_DEFAULT);
    while (first < f && at[first] < to - 0.5f) first++;
    if (sc->content < at[first] + sc->viewport) sc->content = at[first] + sc->viewport;
    scroller_focus(sc, at[first], 0, 0);
}

/* content y (in the results list, 0 = its top) of section i */
static float section_y(const Srch *c, int i)
{
    float y = dp(20);                     /* below the field about as much as between two rows (dp(22)) */
    for (int k = 0; k < i; k++) {
        if (!c->hits[k].n) continue;
        CardRow cr;
        section_row(c, k, &cr);
        y += (k == SEC_RECENT ? title_h() + PILL_H : w_cardrow_height(&cr)) + dp(22);
    }
    return y;
}

static void scroll_to_focus(Srch *c, int animate)
{
    c->vert.viewport = SCREEN_H - results_top();
    c->vert.content = section_y(c, SECTIONS) - dp(22) + dp(48);
    if (c->area != FA_RESULTS) { if (animate) scroller_focus(&c->vert, 0, 1, PIVOT_DEFAULT); else scroller_snap(&c->vert, 0); return; }
    float hc = PILL_H;
    if (c->sec != SEC_RECENT) w_card_size(&c->hits[c->sec].v[0], &c->opts, &hc, NULL);
    float pos = section_y(c, c->sec) + title_h();
    if (animate) scroller_focus(&c->vert, pos, hc, PIVOT_DEFAULT);
    else scroller_snap(&c->vert, scroll_pivot_target(pos, hc, c->vert.viewport, c->vert.content, PIVOT_DEFAULT));
}

static void dwell(Srch *c)
{
    if (c->area == FA_RESULTS && c->hits[c->sec].n && c->hits[c->sec].v[c->col[c->sec]].kind == IT_STREAM)
        ps_dwell(&c->hits[c->sec].v[c->col[c->sec]]);
    else ps_dwell_clear();
    /* a channel hit: its page loads while the focus rests on it */
    const Item *hit = c->area == FA_RESULTS && c->hits[c->sec].n ? &c->hits[c->sec].v[c->col[c->sec]] : NULL;
    channel_prefetch(hit && hit->kind == IT_CHANNEL ? hit : NULL);
    /* a category hit: page 1 of its list the same way */
    category_prefetch(hit && hit->kind == IT_GAME ? hit : NULL);
}

/* ---- the page's own suggestions ---- */

/* fills the two own sections for the text in the field; the caller scrolls and redraws */
static void suggest(Srch *c)
{
    char t[OSK_TEXT_MAX], one[SUGGEST_LEN];
    trimmed(c->osk.text, t, sizeof t);
    ItemList *rec = &c->hits[SEC_RECENT], *fol = &c->hits[SEC_FOLLOW];
    items_free(rec);
    items_free(fol);
    const char *saved = t[0] ? "" : pref_str(PREF_pref_search_recent);
    for (int i = 0; suggest_recent(saved, i, one, sizeof one); i++) {
        Item *it = items_add(rec);
        if (!it) break;
        it->kind = IT_ACTION;
        snprintf(it->title, sizeof it->title, "%s", one);
    }
    Item *clear = rec->n ? items_add(rec) : NULL;
    if (clear) {
        clear->kind = IT_ACTION;
        snprintf(clear->id, sizeof clear->id, "clear");
        snprintf(clear->title, sizeof clear->title, "%s", tr(S_webos_search_clear));
    }
    /* those that begin with the text, then those that contain it; each part in the list's order: favourites first */
    for (int fit = 2; fit > 0; fit--)
        for (int i = 0; i < c->follow.n && fol->n < FOLLOW_SHOWN; i++) {
            const Item *f = &c->follow.v[i];
            if (suggest_match(t, f->login, f->name) != fit) continue;
            Item *it = items_add(fol);
            if (!it) break;
            *it = *f;
        }
    for (int i = 0; i < SEC_WEB; i++) {
        if (c->area == FA_RESULTS && c->col[i] < c->hits[i].n) continue;
        c->col[i] = 0;
        scroller_snap(&c->sc[i], 0);
    }
}

typedef struct { Screen *s; unsigned gen; ItemList got; } FollowJob;

static void follow_run(void *ud)
{
    FollowJob *j = ud;
    TapiOpts o = { NETP_VISIBLE, 0, 0 };
    if (tw_followed_channels(&o, &j->got)) items_free(&j->got);      /* no row then, like signed out */
    filter_apply(&j->got);
}

static void follow_done(void *ud, int dropped)
{
    FollowJob *j = ud;
    if (!dropped && nav_alive(j->gen) && j->got.n) {
        Srch *c = j->s->st;
        c->follow = j->got;
        memset(&j->got, 0, sizeof j->got);
        suggest(c);
        scroll_to_focus(c, 0);
        app_dirty();
#ifdef SHRUG_DESKTOP
        td_metric("search_followed", c->follow.n);
#endif
    }
    items_free(&j->got);
    free(j);
}

/* once per visit; tw_follow.c keeps the list for 10 minutes, home's row has usually loaded it already */
static void follow_load(Screen *s)
{
    if (!acc_signed_in()) return;
    FollowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->s = s;
    j->gen = s->gen;
    if (!jobs_submit(JP_VISIBLE, s->gen, NULL, follow_run, follow_done, j)) free(j);
}

/* the search led to one of Twitch's hits */
static void remember(const Srch *c)
{
    char t[OSK_TEXT_MAX], v[SUGGEST_MAX * SUGGEST_LEN];
    trimmed(c->osk.text, t, sizeof t);
    if (u16_len(t) < 2 || !n_rows(c, SEC_WEB)) return;
    suggest_remember(pref_str(PREF_pref_search_recent), t, v, sizeof v);
    pref_set_str(PREF_pref_search_recent, v);
}

/* ---- the search run ---- */

/* worker: the run is over for this job when the page left or a newer text came */
static int run_stale(void *ud)
{
    SrchRun *r = ud;
    return jobs_cancelled() || (unsigned)SDL_AtomicGet(&r->live->seq) != r->seq;
}

static void job_run(void *ud)
{
    SrchJob *j = ud;
    SrchRun *r = j->run;
    r->rc[j->sec] = twb_search_section(r->text, j->sec, run_stale, r, &r->got[j->sec]);
}

static void run_free(SrchRun *r)
{
    for (int i = 0; i < WEB_N; i++) items_free(&r->got[i]);
    live_unref(r->live);
    free(r);
}

static void leave_kb_down(Srch *c);

/* all three sections are in: the page takes them if this is still its run */
static void run_finish(SrchRun *r)
{
    if (!r->dropped && nav_alive(r->gen)) {
        Srch *c = r->s->st;
        int rc = 0;
        for (int i = 0; i < WEB_N; i++) if (r->rc[i]) rc = -1;
        if (r->seq == c->seq) {
            for (int i = 0; i < WEB_N; i++) {
                ItemList *h = &c->hits[SEC_WEB + i];
                items_free(h);
                if (rc == 0) { *h = r->got[i]; memset(&r->got[i], 0, sizeof r->got[i]); }
                c->col[SEC_WEB + i] = 0;
                scroller_snap(&c->sc[SEC_WEB + i], 0);
            }
            c->failed = rc != 0;
            c->loading = 0;
            if (c->area == FA_RESULTS && !n_hits(c)) c->area = FA_FIELD;
            if (c->area == FA_RETRY && !c->failed) c->area = FA_FIELD;
            if (c->area == FA_RESULTS && c->sec >= SEC_WEB) {      /* on a followed channel the focus stays */
                for (c->sec = SEC_WEB; c->sec < SECTIONS && !c->hits[c->sec].n; c->sec++) {}
                if (c->sec >= SECTIONS) c->sec = first_sec(c);
            }
            scroll_to_focus(c, 0);
            if (c->jump == 2) remember(c);
            if (c->jump && c->area == FA_FIELD && !c->rail.on && nav_top() == r->s) leave_kb_down(c);
            c->jump = 0;
            app_dirty();
#ifdef SHRUG_DESKTOP
            td_metric("search_hits", web_hits(c));
#endif
        }
#ifdef SHRUG_DESKTOP
        td_metric("search_done", ++c->done);
#endif
    }
    run_free(r);
}

static void job_done(void *ud, int dropped)
{
    SrchJob *j = ud;
    SrchRun *r = j->run;
    free(j);
    r->dropped |= dropped;
    if (--r->left == 0) run_finish(r);
}

static void fire(void *ud)
{
    Screen *s = ud;
    Srch *c = s->st;
    c->timer = 0;
    if (!c->live) return;
    c->loading = 1;
    w_net_mark(&c->net);
    SrchRun *r = calloc(1, sizeof *r);
    if (!r) return;
    r->s = s;
    r->gen = s->gen;
    r->seq = c->seq;
    r->live = c->live;
    SDL_AtomicAdd(&c->live->refs, 1);
    snprintf(r->text, sizeof r->text, "%s", c->pending);
    c->runs++;
#ifdef SHRUG_DESKTOP
    td_metric("search_runs", c->runs);
#endif
    /* no dedupe tag: a tag would make the next run wait until this one is through; the group (the page) and the
     * sequence number end it instead */
    r->left = WEB_N + 1;                             /* + 1: this loop's own hold until all are submitted */
    for (int i = 0; i < WEB_N; i++) {
        SrchJob *j = calloc(1, sizeof *j);
        if (j) { j->run = r; j->sec = i; }
        if (!j || !jobs_submit(JP_VISIBLE, s->gen, NULL, job_run, job_done, j)) {
            free(j);
            r->rc[i] = -1;
            r->left--;
        }
    }
    if (--r->left == 0) run_finish(r);
    app_dirty();
}

/* LaunchedEffect(text, attempt) */
static void text_changed(Screen *s)
{
    Srch *c = s->st;
    c->seq++;                     /* the running one is cancelled; its loading flag stays */
    if (c->live) SDL_AtomicSet(&c->live->seq, (int)c->seq);
    if (c->timer) { app_timer_cancel(c->timer); c->timer = 0; }
    c->failed = 0;
    c->jump = 0;
    char t[OSK_TEXT_MAX];
    trimmed(c->osk.text, t, sizeof t);
    suggest(c);
    if (u16_len(t) < 2) {
        for (int i = SEC_WEB; i < SECTIONS; i++) items_free(&c->hits[i]);
        if (c->area == FA_RESULTS || c->area == FA_RETRY) c->area = FA_FIELD;
        scroll_to_focus(c, 0);
        app_dirty();
        return;
    }
    snprintf(c->pending, sizeof c->pending, "%s", t);
    c->timer = app_timer(DEBOUNCE_MS, fire, s);
    app_dirty();
}

/* ---- screen ---- */

static void sr_enter(Screen *s, const void *arg)
{
    (void)arg;
    Srch *c = s->st;
    c->live = calloc(1, sizeof *c->live);   /* NULL (out of memory): no search runs */
    if (c->live) { SDL_AtomicSet(&c->live->refs, 1); SDL_AtomicSet(&c->live->seq, (int)c->seq); }
    osk_init(&c->osk, OSK_SEARCH, "", 0);
    c->kb = keys_profile() != KP_KEYBOARD;
    c->area = FA_FIELD;
    c->opts.w_dp = 160;
    c->opts.show_info = 1;
    c->opts.img_group = s->gen;
    keys_text_mode(1);
    suggest(c);
    follow_load(s);
}

static void sr_leave(Screen *s)
{
    Srch *c = s->st;
    if (c->timer) app_timer_cancel(c->timer);
    if (c->live) SDL_AtomicSet(&c->live->seq, (int)(c->seq + 1));   /* running jobs stop before their next request */
    live_unref(c->live);
    c->live = NULL;
    ps_dwell_clear();
    keys_text_mode(0);
    for (int i = 0; i < SECTIONS; i++) items_free(&c->hits[i]);
    items_free(&c->follow);
}

static void sr_pause(Screen *s) { (void)s; ps_dwell_clear(); keys_text_mode(0); }
static void sr_resume(Screen *s) { Srch *c = s->st; if (!c->rail.on) dwell(c); keys_text_mode(c->area == FA_FIELD && !c->rail.on); }

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

static void to_results(Srch *c)
{
    c->kb = 0;
    if (!n_hits(c)) return;
    c->area = FA_RESULTS;
    c->sec = first_sec(c);
    row_focus(c);
    scroll_to_focus(c, 1);
    keys_text_mode(0);
    dwell(c);
}

/* Down out of the keyboard's bottom row (H7): the keyboard closes, the focus goes where Down from the field goes */
static void leave_kb_down(Srch *c)
{
    int kind;
    if (n_hits(c)) to_results(c);
    else if (note_kind(c, &kind) && kind == NOTE_ERROR) { c->kb = 0; c->area = FA_RETRY; keys_text_mode(0); }
}

/* PC: Enter or Down in the field. A text still waiting is searched now, a running search is awaited unless a followed
 * channel that fits stands there already */
static void to_hits(Screen *s, int enter)
{
    Srch *c = s->st;
    char t[OSK_TEXT_MAX];
    trimmed(c->osk.text, t, sizeof t);
    if (c->timer) { app_timer_cancel(c->timer); fire(s); }
    /* a cancelled run leaves "loading" behind: only with a text */
    c->jump = c->loading && u16_len(t) >= 2 ? 1 + enter : 0;
    if (enter && !c->jump) remember(c);
    if (!c->jump || c->hits[SEC_FOLLOW].n) leave_kb_down(c);
    app_dirty();
}

/* Left at the page's left edge: home's icon rail */
static void to_rail(Srch *c)
{
    keys_text_mode(0);
    ps_dwell_clear();
    rail_focus(&c->rail, RAIL_SEARCH);
}

/* OK on a pill: that search again, at once, and the focus goes to its hits with the answer; or the list is cleared */
static void pill_ok(Screen *s, const Item *it)
{
    Srch *c = s->st;
    c->area = FA_FIELD;
    keys_text_mode(1);
    if (it->id[0]) {
        pref_remove(PREF_pref_search_recent);
        suggest(c);
        scroll_to_focus(c, 0);
        if (n_hits(c)) to_results(c);
    } else {
        char t[SUGGEST_LEN];
        snprintf(t, sizeof t, "%s", it->title);       /* text_changed frees the pill */
        osk_init(&c->osk, OSK_SEARCH, t, 0);
        text_changed(s);
        if (c->timer) { app_timer_cancel(c->timer); fire(s); }
        c->jump = 1;
    }
    app_dirty();
}

static int sr_key(Screen *s, const KeyEv *k)
{
    Srch *c = s->st;
    if (k->act == KA_DOWN) c->jump = 0;              /* the user went on before the answer */
    int ok_click = (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK;
    int ptr = keys_from_pointer(NULL, NULL);
    if (c->area == FA_FIELD && !c->rail.on && osk_paste(&c->osk, k) == OSK_CHANGED) { text_changed(s); return 1; }
    if (c->area == FA_FIELD && c->kb) {
        if (k->code == K_BACK) { if (k->act == KA_DOWN) { c->kb = 0; app_dirty(); } return 1; }
        if (osk_click_beside(&c->osk, k)) { c->kb = 0; app_dirty(); return 1; }
        int r = osk_key(&c->osk, k);
        if (r == OSK_LEAVE_DOWN && ptr) r = OSK_NONE;   /* the pointer below the keys does not close the keyboard */
        if (r == OSK_CHANGED) text_changed(s);
        else if (r == OSK_SUBMIT) { remember(c); to_results(c); }
        else if (r == OSK_LEAVE_DOWN && k->act == KA_DOWN) leave_kb_down(c);
        else if (r == OSK_LEAVE_UP && k->act == KA_DOWN && n_hits(c)) to_results(c);
        if (r != OSK_NONE) app_dirty();
        return 1;
    }
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    }
    if (c->rail.on) {
        int r = rail_key(&c->rail, k, RAIL_SEARCH);
        if (r == RAIL_KEY_CLICK) { rail_go(c->rail.sel, NAV_SEARCH, acc_signed_in()); return 1; }
        if (r == RAIL_KEY_RIGHT) {
            c->rail.on = 0;
            if (c->area == FA_FIELD) keys_text_mode(1);
            else dwell(c);
            app_dirty();
        }
        return 1;
    }
    if (c->area == FA_FIELD) {
        int pc = keys_profile() == KP_KEYBOARD;
        if (ok_click && pc) { if (!ptr) to_hits(s, 1); return 1; }
        if (ok_click) { c->kb = 1; app_dirty(); return 1; }
        /* the pointer's arrows do not move the caret: left of the field is the rail, everything else below it */
        if (ptr && arrow(k) && k->code == K_LEFT) { to_rail(c); return 1; }
        if (arrow(k) && (k->code == K_DOWN || (ptr && k->code == K_RIGHT))) {
            if (pc && !ptr) { to_hits(s, 0); return 1; }
            int kind;
            if (n_hits(c)) to_results(c);
            else if (note_kind(c, &kind) && kind == NOTE_ERROR) { c->area = FA_RETRY; keys_text_mode(0); }
            app_dirty();
            return 1;
        }
        if (k->code == K_DEL && arrow(k)) {
            if (osk_key(&c->osk, k) == OSK_CHANGED) text_changed(s);
            app_dirty();
            return 1;
        }
        if ((k->code == K_LEFT || k->code == K_RIGHT) && arrow(k)) {
            Osk *o = &c->osk;
            int p = o->cursor, n = (int)strlen(o->text);
            if (k->code == K_LEFT && p == 0) { to_rail(c); return 1; }   /* the caret at the start: the rail */
            if (k->code == K_LEFT && p > 0) { p--; while (p > 0 && ((unsigned char)o->text[p] & 0xC0) == 0x80) p--; }
            if (k->code == K_RIGHT && p < n) { p++; while (p < n && ((unsigned char)o->text[p] & 0xC0) == 0x80) p++; }
            if (p != o->cursor) { o->cursor = p; app_dirty(); }
        }
        return 1;
    }
    if (c->area == FA_RETRY) {
        if (arrow(k) && k->code == K_LEFT) to_rail(c);
        else if (arrow(k) && k->code == K_UP) {
            if (c->hits[SEC_FOLLOW].n) { c->area = FA_RESULTS; c->sec = SEC_FOLLOW; dwell(c); }
            else { c->area = FA_FIELD; keys_text_mode(1); }
            app_dirty();
        }
        else if (ok_click) text_changed(s);              /* attempt++: the same text again, after the wait */
        return 1;
    }
    /* results */
    ItemList *h = &c->hits[c->sec];
    if (!h->n) { c->area = FA_FIELD; app_dirty(); return 1; }
    int *col = &c->col[c->sec];
    if (*col >= h->n) *col = h->n - 1;
    const Item *it = &h->v[*col];
    if (ok_click && c->sec == SEC_RECENT) { pill_ok(s, it); return 1; }
    if (ok_click) {
        if (c->sec >= SEC_WEB) remember(c);
        browse_open(it);
        return 1;
    }
    if ((k->code == K_OK && k->act == KA_LONG) || (k->code == K_MENU && k->act == KA_CLICK)) {
        if (c->sec != SEC_RECENT) browse_context_menu(it);
        return 1;
    }
    if (!arrow(k)) return 1;
    if (k->code == K_LEFT) { if (*col > 0) (*col)--; else { to_rail(c); return 1; } }
    else if (k->code == K_RIGHT) { if (*col < h->n - 1) (*col)++; else return 1; }
    else if (k->code == K_DOWN || k->code == K_UP) {
        int step = k->code == K_UP ? -1 : 1, r = c->sec + step;
        while (r >= 0 && r < SECTIONS && !c->hits[r].n) r += step;
        if (r < 0) {
            c->area = FA_FIELD;
            keys_text_mode(1);
            scroll_to_focus(c, 1);
            dwell(c);
            app_dirty();
            return 1;
        }
        if (r >= SECTIONS) {
            int kind;                                    /* below the followed channels that fit: "Try again" */
            if (note_kind(c, &kind) && kind == NOTE_ERROR) { c->area = FA_RETRY; dwell(c); app_dirty(); }
            return 1;
        }
        c->sec = r;
    } else return 1;
    row_focus(c);
    scroll_to_focus(c, 1);
    dwell(c);
    app_dirty();
    return 1;
}

static void sr_text(Screen *s, const char *utf8)
{
    Srch *c = s->st;
    if (c->area != FA_FIELD || c->rail.on) return;
    if (osk_text(&c->osk, utf8) == OSK_CHANGED) text_changed(s);
}

static void draw_field(Srch *c)
{
    float h = field_h(), w = 0.6f * 1664.0f;
    Rectf r = rectf(PAD_L, PAD_T, w, h);
    float radius = rad(24) < h / 2 ? rad(24) : h / 2;
    int focused = c->area == FA_FIELD && !c->rail.on;
    if (!(c->kb && c->area == FA_FIELD)) focus_hit_rect(fid_str(c, "field"), r, focused);   /* else its keys have it */
    /* buttons B: dark glass at rest; focused a lighter ground and a stronger glass edge, no
     * focus-coloured ring */
    if (focused) {
        gfx_rrect(r, radius, argb_fade(T.c.ink, 0.12f));
        gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(T.c.ink, 0.5f));
    } else {
        w_glass(r, radius, 0);
    }
    float ix = PAD_L + dp(16);
    icon_draw(IC_home_search, ix, PAD_T + (h - dp(16)) / 2, dp(16), T.c.textMuted);
    TextStyle fs = st_field();
    float tx = ix + dp(16) + dp(10), ty = PAD_T + (h - text_line_height(&fs)) / 2;
    float tw = PAD_L + w - dp(16) - tx;
    if (!c->osk.text[0]) {
        TextBox b = { tw, 1, TXT_LEFT };
        text_draw(tr(S_search_hint), &fs, &b, tx, ty, T.c.textMuted);
    }
    /* the text, scrolled so the caret stays inside; the caret only while the field has the focus */
    float cx = text_caret_x(c->osk.text, c->osk.cursor, &fs), lh = text_line_height(&fs);
    float off = cx > tw - dp(2) ? cx - (tw - dp(2)) : 0;
    gfx_push_clip(rectf(tx, ty - dp(2), tw, lh + dp(4)));
    if (c->osk.text[0]) text_draw(c->osk.text, &fs, NULL, tx - off, ty, T.c.text);
    if (focused) gfx_fill(rectf(tx - off + cx, ty, dp(1), lh), T.c.text);
    gfx_pop_clip();
}

static void draw_rows(Srch *c)
{
    float top = results_top(), off = scroller_offset(&c->vert);
    int pressed = keys_down(K_OK);
    /* the rows run to the screen edge like the home page's (the end padding is the strip's
     * content padding, cardrow.c) */
    gfx_push_clip(rectf(0, top, SCREEN_W, SCREEN_H - top));
    for (int i = 0; i < SECTIONS; i++) {
        if (!c->hits[i].n) continue;
        float y = top + section_y(c, i) - off;
        if (y > SCREEN_H) break;
        int focused = c->area == FA_RESULTS && c->sec == i && !c->rail.on;
        if (i == SEC_RECENT) { draw_pills(c, y, focused, pressed); continue; }
        CardRow cr;
        section_row(c, i, &cr);
        if (y + w_cardrow_height(&cr) < top - dp(40)) continue;
        cr.pressed = focused && pressed;
        w_cardrow(c, &cr, y, focused);
    }
    gfx_pop_clip();
}

static void sr_draw(Screen *s)
{
    Srch *c = s->st;
    gfx_tag("search");
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    draw_field(c);
    int kind;
    if (n_hits(c)) draw_rows(c);
    if (note_kind(c, &kind)) {
        int retry_f = c->area == FA_RETRY && !c->rail.on;
        /* an error gets the pages' empty/error state (symbol, heading, line, "Try again"; emptystate.h) in the room
         * between the field and the keyboard or the screen's foot, the one-line note where it does not fit
         * */
        EmptyState e = { NOTE_ERROR, IC_NONE, NULL, NULL, NULL, 0 };
        int own = n_hits(c);                             /* the followed channels that fit stand above it (#699) */
        float top = results_top() + (own ? section_y(c, SECTIONS) - dp(10) : dp(10)), w = SCREEN_W - PAD_L - dp(48);
        float bottom = c->kb && c->area == FA_FIELD ? SCREEN_H - osk_height(&c->osk) - dp(10) : SCREEN_H - dp(60);
        if (kind == NOTE_ERROR && !own && bottom - top >= w_empty_state_height(&e, w))
            w_empty_state(fid(c, 2, 0), &e, rectf(PAD_L, top, w, bottom - top), retry_f, 0, NULL);
        else
            w_status_note(fid(c, 2, 0), (NoteKind)kind, tr(S_search_no_results), PAD_L, top, retry_f);
    }
    rail_draw_st(&c->rail, &c->rail, RAIL_SEARCH);
    if (c->kb && c->area == FA_FIELD) osk_draw(&c->osk, (SCREEN_W - 840) / 2.0f, SCREEN_H - osk_height(&c->osk), 1);
    gfx_tag(NULL);
}

static void sr_event(Screen *s, int ev, int a, void *data)
{
    if (ev == EV_IMAGE && (unsigned)a == s->gen) app_dirty();
    /* the network is back after a run failed on it: the same text again, as "Try again" does (after the wait) */
    int kind;
    Srch *c = s->st;
    if (ev == EV_PREFS && filter_pref(data)) {     /* hidden in the card menu: the hit goes at once (#670) */
        filter_apply(&c->follow);
        for (int i = 0; i < SECTIONS; i++)
            if (filter_apply(&c->hits[i]) && c->col[i] >= c->hits[i].n) c->col[i] = c->hits[i].n ? c->hits[i].n - 1 : 0;
        for (int i = 0; i < SECTIONS && c->area == FA_RESULTS && !c->hits[c->sec].n; i++) c->sec = i;
        app_dirty();
    }
    if (w_net_retry(&c->net, s, ev, a, note_kind(c, &kind) && kind == NOTE_ERROR)) text_changed(s);
}

const ScreenDef search_def = {
    "search", sizeof(Srch), SCR_OPAQUE, TRANS_FADE, TRANS_FADE,
    sr_enter, sr_leave, sr_pause, sr_resume, sr_key, sr_text, NULL, sr_draw, sr_event, NULL
};
REGISTER_SCREEN(search_def);

REGISTER_ROUTE(NAV_SEARCH, search_route, 10);
void search_route(const struct NavArg *a)
{
    (void)a;
    nav_push(&search_def, NULL);
}

#ifdef SHRUG_DESKTOP
/* testdrive: search_is <what> <value> - focus (field|kb|results:<sec>:<col>|retry), note (none|loading|empty|error),
 * runs, hits (Twitch's, total), sections (Twitch's, non-empty), text, waiting (a run is due), avatars (live hits with
 * an avatar); the page's own rows: focus recent:<col> / follow:<col>, recent "<text>|<text>",
 * follow <n>:<login of the first> */
REGISTER_TD("search_is", td_search_is);
int td_search_is(const char *args)
{
    char *av[3], buf[600], got[OSK_TEXT_MAX];
    Screen *s = nav_find(&search_def);
    if (!s || td_args(args, av, 3, buf, sizeof buf) < 2) { td_fail("search_is: no search page / usage"); return 1; }
    Srch *c = s->st;
    int kind;
    if (!strcmp(av[0], "focus")) {
        if (c->rail.on) snprintf(got, sizeof got, "rail:%d", c->rail.sel);
        else if (c->area == FA_FIELD) snprintf(got, sizeof got, "%s", c->kb ? "kb" : "field");
        else if (c->area == FA_RETRY) snprintf(got, sizeof got, "retry");
        else if (c->sec == SEC_RECENT) snprintf(got, sizeof got, "recent:%d", c->col[c->sec]);
        else if (c->sec == SEC_FOLLOW) snprintf(got, sizeof got, "follow:%d", c->col[c->sec]);
        else snprintf(got, sizeof got, "results:%d:%d", c->sec - SEC_WEB, c->col[c->sec]);
    } else if (!strcmp(av[0], "note")) {
        if (!note_kind(c, &kind)) snprintf(got, sizeof got, "none");
        else snprintf(got, sizeof got, "%s", kind == NOTE_LOADING ? "loading" : kind == NOTE_ERROR ? "error" : "empty");
    } else if (!strcmp(av[0], "runs")) snprintf(got, sizeof got, "%d", c->runs);
    else if (!strcmp(av[0], "hits")) snprintf(got, sizeof got, "%d", web_hits(c));
    else if (!strcmp(av[0], "sections")) snprintf(got, sizeof got, "%d", n_rows(c, SEC_WEB));
    else if (!strcmp(av[0], "follow")) {
        const ItemList *h = &c->hits[SEC_FOLLOW];
        snprintf(got, sizeof got, "%d:%s", h->n, h->n ? h->v[0].login : "");
    } else if (!strcmp(av[0], "recent")) {
        got[0] = 0;
        for (int i = 0; i < c->hits[SEC_RECENT].n - 1; i++)        /* without the last one, "Clear History" */
            snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s", i ? "|" : "", c->hits[SEC_RECENT].v[i].title);
    }
    else if (!strcmp(av[0], "text")) snprintf(got, sizeof got, "%s", c->osk.text);
    else if (!strcmp(av[0], "waiting")) snprintf(got, sizeof got, "%d", c->timer != 0);
    else if (!strcmp(av[0], "avatars")) {         /* live hits with an avatar */
        int n = 0;
        for (int i = 0; i < c->hits[SEC_WEB].n; i++) n += c->hits[SEC_WEB].v[i].avatar[0] != 0;
        snprintf(got, sizeof got, "%d", n);
    }
    else { td_fail("search_is: unknown %s", av[0]); return 1; }
    if (strcmp(got, av[1])) { td_fail("search_is %s: \"%s\", expected \"%s\"", av[0], got, av[1]); return 1; }
    return 0;
}
#endif
