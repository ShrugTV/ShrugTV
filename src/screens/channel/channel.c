/*
 * The channel page (P23; browse.md 2, browse-3, browse-4, browse-22; Android ui/tv/channel/ChannelActivity.kt).
 *
 * NAV_CHANNEL opens it with the channel as the opener knows it (login, user id, display name, avatar, description);
 * like Android it does not load helix/users itself. Look in px (LazyColumn padding start 160, top 120, end 96,
 * bottom 96, items 48 apart): header Row (centred, 40 apart) of the 192 px avatar circle and a column 0.75 x 1432 =
 * 1074 px wide (12 apart): name 28 sp ExtraBold + LIVE badge 20 px right of it; sub-line 12 sp textMedium ("<game> ·
 * <n viewers>" live, "Offline" once checked, nothing before; behind "Offline" the next planned stream, tw_schedule.h,
 *); stream title (live) or description, 12 sp textMuted, 3 lines.
 * 32 px below: Watch live / Open channel (primary, play icon, Bold, initial focus), Follow / Unfollow (only
 * signed in, opens the Follow QR dialog), ★/☆ Favorite (selected while a favourite), 20 px apart. Then the video rows
 * past broadcasts, highlights, uploads, popular clips (7 days) as card rows (VodCard 320 px), each only with entries
 * left after the VodSeen filter; the shared empty/error state (emptystate.h) under the header when all four are empty.
 * Banner (browse-22): Android draws it only when Movie.bannerUrl is set, which nothing in the app fills, so it never
 * shows; Item has no banner field either. Instead the page has a picture backdrop like the home hero
 *: the top 1920 x 680 px (scrolling with the header) show the live stream's preview picture,
 * offline the newest recording's, under the hero's baked gradient (backdrop.c, heroDim); it fades in once loaded.
 * While the Watch row has the focus the muted live preview plays there (preview.h; not under the mini player,
 * ps_preview refuses then).
 *
 * Behaviour as Android: live check, follow check (signed in), favourite, and the four rows load at once; a row pages
 * when a card within its last 4 is on screen and it has a cursor; a failed later page ends that row's paging. Watch:
 * the live stream (or an offline stream item) in the player, and the page closes. Follow: the dialog's result 36797
 * re-reads the follow state; a change invalidates the followed-channels cache and emits EV_FOLLOW. Favourite: toggles
 * at once (store.h). Cards: OK opens (VOD/clip player, the page stays), long OK / Menu the context menu. Back closes.
 * Scrolling: TV bring-into-view, the focused element at 0.3 of the screen.
 * Home's icon rail stays on the page (siderail.h,; nothing marked): Left from the first button or
 * the first card of a row enters it, Right comes back; the muted preview stops while it has the focus.
 */
#include "account.h"
#include "accent.h"
#include "anim.h"
#include "app.h"
#include "backdrop.h"
#include "cards.h"
#include "channel.h"
#include "emptystate.h"
#include "events.h"
#include "fmt.h"
#include "focus.h"
#include "gfx.h"
#include "icons_ids.h"
#include "img.h"
#include "jobs.h"
#include "keys.h"
#include "playstart.h"
#include "prefs.h"
#include "preview.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scale.h"
#include "scr.h"
#include "scroll.h"
#include "siderail.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "clock.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "tw_browse.h"
#include "tw_schedule.h"
#include "twitch.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* nav_pop_result code of the Follow QR dialog when the follow state may have changed (ChannelActivity FOLLOW_RESULT) */
#define FOLLOW_RESULT 36797

enum { ROWS = 4 };
enum { FA_BUTTONS, FA_ROW, FA_RETRY };
enum { B_WATCH, B_FOLLOW, B_FAV, B__N };
enum { VS_SHOW, VS_DIM, VS_HIDE };

typedef struct {
    ItemList videos;              /* everything loaded (the "all empty" test uses this, ChannelActivity.kt:301) */
    ItemList shown;               /* VodSeen.filter(videos) */
    int has_cursor, loading, done, failed;
    unsigned seq;
    Scroller sc;
} ChRow;

typedef struct {
    Item ch;
    char desc[576];
    Item stream;
    int live, live_checked;
    unsigned live_ask;            /* the live answer shown: its request's number (later answers of older ones lose) */
    int plan_asked;
    char plan[256];               /* offline: "Next stream: Today, 20:00 · Just Chatting", "" = none planned */
    int follows;                  /* -1 unknown */
    int favorite;
    int vod_mode;
    ChRow rows[ROWS];
    int area, btn, row;
    int col[ROWS];
    Scroller vert;
    CardOpts opts;
    SideRail rail;                /* home's icon rail; no item of its own is marked */
    NetMark net;                  /* the network when the last row load started (EV_NET 1 retries) */
} Ch;

typedef struct {
    Screen *s;
    unsigned gen, seq;
    int what;                     /* 0..3 rows, 4 live check, 5 follow check, 6 next planned stream */
    char uid[24], cursor[160], avatar[320];
    ItemList got;
    Item stream;
    SchedNext plan;
    int rc;
    int follows_before;
    unsigned ask;                 /* live check: the request's number, live_asks at its start */
} ChJob;

extern const ScreenDef channel_def;

static const char *const KINDS[ROWS] = { "archive", "highlight", "upload", "clips" };
static const StrId TITLES[ROWS] = { S_channel_past_broadcasts, S_channel_highlights, S_channel_uploads, S_channel_clips };

#define PAD_L 160.0f
#define PAD_T 120.0f
#define GAP 48.0f

static TextStyle st_name(void) { return text_style(FS_HEADLINE, FW_EXTRABOLD); }
static TextStyle st_small(void) { return text_style(FS_TEXT, FW_REGULAR); }

#ifdef SHRUG_DESKTOP
static int channel_td_signed_in = -1;   /* testdrive: replays run signed out */
static int channel_td_backdrop = 1;     /* testdrive: channel_backdrop_draw 0 leaves it out (A/B frame time) */
#endif

static int signed_in(void)
{
#ifdef SHRUG_DESKTOP
    if (channel_td_signed_in >= 0) return channel_td_signed_in;
#endif
    return acc_profile_loaded();
}

/* ---- geometry ---- */

static float col_w(void) { return 0.75f * (1664.0f - dp(96) - dp(20)); }

static void subline(const Ch *c, char *out, size_t n)
{
    out[0] = 0;
    if (c->live) {
        char v[96];
        TRP(v, sizeof v, P_channel_viewers, c->stream.viewers, TA_D(c->stream.viewers));
        if (c->stream.game[0]) snprintf(out, n, "%s \xC2\xB7 %s", c->stream.game, v);
        else snprintf(out, n, "%s", v);
    } else if (c->live_checked) {
        snprintf(out, n, "%s%s%s", tr(S_channel_offline), c->plan[0] ? " \xC2\xB7 " : "", c->plan);
    }
}

static const char *body_text(const Ch *c)
{
    const char *t = c->live ? c->stream.title : "";
    int blank = 1;
    for (const char *p = t; *p; p++) if (*p != ' ' && *p != '\t' && *p != '\n') { blank = 0; break; }
    return blank ? c->desc : t;
}

typedef struct { float row_h, col_h, name_y, sub_y, text_y, avatar_y, btn_y, h; } HeadGeo;

static void head_geo(const Ch *c, HeadGeo *g)
{
    TextStyle ns = st_name(), ss = st_small();
    char sub[320];
    subline(c, sub, sizeof sub);
    float y = 0;
    g->name_y = y;
    y += text_line_height(&ns);
    g->sub_y = g->text_y = 0;
    if (sub[0]) { y += dp(6); g->sub_y = y; y += text_line_height(&ss); }
    const char *t = body_text(c);
    int blank = 1;
    for (const char *p = t; *p; p++) if (*p != ' ' && *p != '\t' && *p != '\n') { blank = 0; break; }
    if (!blank) {
        TextBox b = { col_w(), 3, TXT_LEFT };
        y += dp(6);
        g->text_y = y;
        y += text_measure(t, &ss, &b).h;
    }
    g->col_h = y;
    g->row_h = g->col_h > dp(96) ? g->col_h : dp(96);
    float off = (g->row_h - g->col_h) / 2;
    g->name_y += off;
    g->sub_y += off;
    g->text_y += off;
    g->avatar_y = (g->row_h - dp(96)) / 2;
    g->btn_y = g->row_h + dp(16);
    g->h = g->btn_y + dp(40);
}

static int button_shown(int b) { return b != B_FOLLOW || signed_in(); }

static ButtonSpec button_spec(const Ch *c, int b)
{
    ButtonSpec bs;
    memset(&bs, 0, sizeof bs);
    bs.icon = IC_NONE;
    bs.kind = BTN_PLAIN;
    switch (b) {
    case B_WATCH:
        bs.kind = BTN_PRIMARY;
        bs.icon = c->live ? IC_home_play : IC_NONE;   /* "Open channel" plays nothing: no triangle (#644) */
        bs.bold = 1;
        bs.label = tr(c->live ? S_channel_watch_live : S_channel_open);
        break;
    case B_FOLLOW:
        bs.label = tr(c->follows == 1 ? S_channel_unfollow : S_channel_follow);
        break;
    default:
        bs.kind = c->favorite ? BTN_SELECTED : BTN_PLAIN;
        bs.label = tr(c->favorite ? S_channel_favorite_on : S_channel_favorite_off);
        break;
    }
    return bs;
}

static float button_x(const Ch *c, int b)
{
    float x = PAD_L;
    for (int i = 0; i < b; i++) {
        if (!button_shown(i)) continue;
        ButtonSpec bs = button_spec(c, i);
        x += w_button_width(&bs) + dp(14);   /* a lit button grows 5 % a side (buttons B) */
    }
    return x;
}

static int row_visible(const Ch *c, int r) { return c->rows[r].shown.n > 0; }

static int all_empty(const Ch *c)
{
    for (int r = 0; r < ROWS; r++) if (c->rows[r].videos.n) return 0;
    return 1;
}

static int note_kind(const Ch *c, int *kind)
{
    if (!all_empty(c)) return 0;
    int loading = 0, failed = 0;
    for (int r = 0; r < ROWS; r++) { loading |= !c->rows[r].done; failed |= c->rows[r].failed; }
    *kind = loading ? NOTE_LOADING : failed ? NOTE_ERROR : NOTE_EMPTY;
    return 1;
}

static void row_cardrow(const Ch *c, int r, CardRow *cr)
{
    memset(cr, 0, sizeof *cr);
    cr->title = tr(TITLES[r]);
    cr->items = c->rows[r].shown.v;
    cr->n = c->rows[r].shown.n;
    cr->focus = c->col[r];
    cr->sc = (Scroller *)&c->rows[r].sc;
    cr->opts = c->opts;
}

/* content y of every item: header at 0 (+ PAD_T), then the visible rows, then the note */
static float row_y(const Ch *c, int r)
{
    HeadGeo g;
    head_geo(c, &g);
    float y = PAD_T + g.h + GAP;
    for (int i = 0; i < r; i++) {
        if (!row_visible(c, i)) continue;
        CardRow cr;
        row_cardrow(c, i, &cr);
        y += w_cardrow_height(&cr) + GAP;
    }
    return y;
}

/* No row to show: the shared state (symbol, heading, line, "Try again") in the middle of what the header leaves, as on
 * the category page */
static float note_state(const Ch *c, int kind, EmptyState *e)
{
    *e = (EmptyState){ (NoteKind)kind, IC_home_clips, tr(S_channel_no_videos), NULL, NULL, 0 };
    float need = w_empty_state_height(e, SCREEN_W - PAD_L - dp(48)), room = SCREEN_H - dp(60) - row_y(c, ROWS);
    return room > need ? room : need;
}

static float content_h(const Ch *c)
{
    float y = row_y(c, ROWS);
    int k;
    EmptyState e;
    if (note_kind(c, &k)) y += note_state(c, k, &e);
    return y - GAP + dp(48);
}

static float strip_y(const Ch *c, int r)
{
    TextStyle ts = text_style(FS_SECTION, FW_BOLD);
    return row_y(c, r) + text_line_height(&ts) + dp(10);
}

static void scroll_to_focus(Ch *c, int animate)
{
    c->vert.viewport = SCREEN_H;
    c->vert.content = content_h(c);
    float pos, size;
    if (c->area == FA_ROW) {
        float hc;
        w_card_size(&c->rows[c->row].shown.v[0], &c->opts, &hc, NULL);
        pos = strip_y(c, c->row);
        size = hc;
    } else if (c->area == FA_RETRY) {
        EmptyState e;
        pos = row_y(c, ROWS);
        size = note_state(c, NOTE_ERROR, &e);
    } else {
        HeadGeo g;
        head_geo(c, &g);
        pos = PAD_T + g.btn_y;
        size = dp(40);
    }
    if (animate) scroller_focus(&c->vert, pos, size, PIVOT_DEFAULT);
    else scroller_snap(&c->vert, scroll_pivot_target(pos, size, c->vert.viewport, c->vert.content, PIVOT_DEFAULT));
}

static void dwell(Ch *c)
{
    if (c->area == FA_BUTTONS && c->btn == B_WATCH && c->live && !c->rail.on) ps_dwell(&c->stream);
    else ps_dwell_clear();
}

/* ---- backdrop ---- */

/* The picture behind the header: the live stream's preview; before the live check the opener's stream card (the same
 * picture, often in the cache from home already); offline the newest past broadcast, highlight or upload with a
 * picture of its own (the broadcast still running has Twitch's "processing" placeholder under /_404/; clips are left
 * out: their thumbnails turn into Twitch's grey 404 picture at 800x450). NULL = none (yet). src: BD_* */
enum { BD_NONE, BD_LIVE, BD_OPENER, BD_VOD };
static const char *backdrop_thumb(const Ch *c, int *src)
{
    *src = BD_NONE;
    if (c->live) {
        if (!c->stream.thumb[0]) return NULL;
        *src = BD_LIVE;
        return c->stream.thumb;
    }
    if (!c->live_checked) {
        if (c->ch.kind != IT_STREAM || !c->ch.thumb[0]) return NULL;
        *src = BD_OPENER;
        return c->ch.thumb;
    }
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < c->rows[r].videos.n && i < 4; i++) {
            const char *t = c->rows[r].videos.v[i].thumb;
            if (!t[0] || strstr(t, "/_404/")) continue;
            *src = BD_VOD;
            return t;
        }
    return NULL;
}

static void backdrop_req(const Screen *s, ImgReq *rq)
{
    memset(rq, 0, sizeof *rq);
    rq->w = (int)SCREEN_W;            /* the hero's size and URL: the same cache entry as its picture */
    rq->h = (int)BACKDROP_H;
    rq->crossfade_ms = anim_enabled() ? 250 : 1;
    rq->group = s->gen;
    rq->visible = 0;                  /* decoration: the cards' pictures go first */
}

/* the muted live preview: the Watch row has the focus, the header is at the top, no mini player */
static const Item *preview_item(const Ch *c)
{
    if (!c->live || c->area != FA_BUTTONS || c->rail.on || ps_mini_on()) return NULL;
    return &c->stream;
}

/* ---- loading ---- */

static void job_run(void *ud)
{
    ChJob *j = ud;
    if (j->what < 3) j->rc = twb_channel_videos(j->uid, KINDS[j->what], j->cursor, j->avatar, &j->got);
    else if (j->what == 3) j->rc = twb_channel_clips(j->uid, j->cursor, j->avatar, &j->got);
    else if (j->what == 4) j->rc = twb_live_stream(j->uid, &j->stream);
    else if (j->what == 6) j->rc = tw_schedule_next(j->uid, &j->plan);
    else if (j->follows_before == -2) {
        j->rc = tw_follows_cached(j->uid, NETP_VISIBLE, 3000);   /* on open: the followed list first (#516) */
    } else {
        TapiOpts o;                                   /* after the QR dialog: it may have changed elsewhere */
        memset(&o, 0, sizeof o);
        o.prio = NETP_VISIBLE;
        o.timeout_ms = 3000;
        j->rc = tapi_follows_channel(&o, j->uid);
    }
}

/* Live checks are numbered when they start: the page's own and the prefetch's may both answer,
 * and the later answer used to win even when it was the older question. */
static unsigned live_asks;
#ifdef SHRUG_DESKTOP
static int live_requests;         /* testdrive metric channel_live_requests */
#endif

static unsigned live_ask_next(void)
{
#ifdef SHRUG_DESKTOP
    td_metric("channel_live_requests", ++live_requests);
#endif
    return ++live_asks;
}

static void refilter(Ch *c, int r)
{
    ChRow *z = &c->rows[r];
    z->shown.n = 0;
    for (int i = 0; i < z->videos.n; i++) {
        if (c->vod_mode == VS_HIDE && card_vod_watched(&z->videos.v[i])) continue;
        Item *d = items_add(&z->shown);
        if (d) *d = z->videos.v[i];
    }
}

/* ---- prefetch and a short cache of first pages ----
 * channel_prefetch runs the row and live jobs at JP_BACKGROUND and keeps their answers for PF_MS; the page's own first
 * pages land there too. ch_enter shows what is fresh at once and asks only for the rest (the live check always). An
 * answer that comes while the page is open fills its row if the row has not got its first page yet.
 * The prefetch jobs of an entry share a job group of their own (PF_GROUP + index, never dropped):
 * without group and tag, jobs.c ran the five one after another (same run(), fire and forget), now they run side by side
 * on the background workers. A row whose prefetch is still queued or running is not asked a second time when the page
 * opens: ch_enter raises the entry's queued jobs to JP_VISIBLE and the answer fills the row through pf_done; ch_leave
 * lowers them again. The requests follow the job's priority (tw_browse.c opts): NETP_BACKGROUND while nobody waits, so
 * three prefetch requests never take the gate's slots of the page on screen. An entry with jobs in flight is never
 * reused for another channel (pf_find), so its group stays its own. */
enum { PF_N = 4, PF_MS = 120000, PF_LIVE_MS = 15000 };
#define PF_GROUP 0xC4F00000u      /* + entry index; far above Screen.gen (counts from 1), like chatpanel.c's groups */
typedef struct {
    char uid[24];
    Uint32 at[ROWS + 1];          /* app_now() of the answer, 0 = none */
    unsigned asked;               /* bit per what: a prefetch job is queued or running */
    ItemList rows[ROWS];
    int rc[ROWS + 1];
    Item stream;
    unsigned live_ask;            /* the number of the live check whose answer is kept */
} PfEnt;
static PfEnt pf[PF_N];

/* The entry of uid; with make, else a new one: a free entry first, then the one with the oldest answer among those
 * without jobs in flight. NULL when all four are on their way (review: the old pick started at
 * pf[0] and kept it when it was running, so a running pf[0] blocked every new entry). */
static PfEnt *pf_find(const char *uid, int make)
{
    for (int i = 0; i < PF_N; i++)
        if (pf[i].uid[0] && !strcmp(pf[i].uid, uid)) return &pf[i];
    if (!make) return NULL;
    PfEnt *old = NULL;
    Uint32 oldest = 0;
    for (int i = 0; i < PF_N; i++) {
        if (!pf[i].uid[0]) { old = &pf[i]; break; }
        if (pf[i].asked) continue;
        Uint32 a = 0;
        for (int w = 0; w <= ROWS; w++) if (pf[i].at[w] > a) a = pf[i].at[w];
        if (!old || a < oldest) { old = &pf[i]; oldest = a; }
    }
    if (!old) return NULL;
    for (int r = 0; r < ROWS; r++) items_free(&old->rows[r]);
    memset(old, 0, sizeof *old);
    snprintf(old->uid, sizeof old->uid, "%s", uid);
    return old;
}

static int pf_fresh(const PfEnt *e, int what)
{
    return e && e->at[what] && (Uint32)(app_now() - e->at[what]) < PF_MS;
}

static void pf_store(const ChJob *j)
{
    if (j->what > ROWS || j->cursor[0] || j->rc < 0 || (j->what < ROWS && j->rc != 0)) return;
    PfEnt *e = pf_find(j->uid, 1);
    if (!e) return;
    if (j->what < ROWS) {
        items_free(&e->rows[j->what]);
        items_copy(&e->rows[j->what], &j->got);
    } else {
        if (j->ask < e->live_ask) return;          /* an older question answering late */
        e->stream = j->stream;
        e->live_ask = j->ask;
    }
    e->rc[j->what] = j->rc;
    e->at[j->what] = app_now() ? app_now() : 1;
}

static void job_done(void *ud, int dropped);
static ChJob *new_job(Screen *s, int what);

/* The channel is offline: when does it go on? The text is made once and again on a return, not per
 * frame. One request per visit at most, behind the page's own ones. */
static void show_plan(Screen *s)
{
    Ch *c = s->st;
    SchedNext p;
    int r = c->live ? 0 : tw_schedule_peek(c->ch.user_id, &p);
    c->plan[0] = 0;
    if (r == 1) {
        char when[64], next[160];
        const char *what = p.game[0] ? p.game : p.title;
        fmt_when(p.start_ms, wall_ms(), pref_str(PREF_pref_clock_time_format), when, sizeof when);
        TRF(next, sizeof next, S_webos_plan_next, TA_S(when));
        snprintf(c->plan, sizeof c->plan, "%s%s%s", next, what[0] ? " \xC2\xB7 " : "", what);
    }
    if (r < 0 && !c->plan_asked) {
        ChJob *j = new_job(s, 6);
        c->plan_asked = 1;
        if (j && !jobs_submit(JP_BACKGROUND, s->gen, NULL, job_run, job_done, j)) free(j);
    }
    app_dirty();
}

/* a row or live answer into an open page */
static void apply(Screen *s, ChJob *j)
{
    {
        Ch *c = s->st;
        /* the first page once: a prefetch and the page's own request may both answer */
        if (j->what < ROWS && !j->cursor[0] && c->rows[j->what].done) return;
        if (j->what < ROWS && j->seq == c->rows[j->what].seq) {
            ChRow *z = &c->rows[j->what];
            int was_visible = row_visible(c, j->what);
            z->failed = j->rc != 0;
            for (int i = 0; i < j->got.n; i++) {
                Item *d = items_add(&z->videos);
                if (!d) break;
                *d = j->got.v[i];
                /* UiUtils.applySavedVodPositions: recordings only */
                if (d->kind == IT_VOD) {
                    d->progress_pct = progress_percent(d->vod_id, d->duration_s);
                    d->seen = d->progress_pct < 0 && stats_saw_live(d);     /* */
                }
            }
            z->has_cursor = j->got.cursor[0] != 0;
            snprintf(z->videos.cursor, sizeof z->videos.cursor, "%s", j->got.cursor);
            z->loading = 0;
            z->done = 1;
            refilter(c, j->what);
            /* a row appearing above the focused one moves it; keep the focus where it is on screen */
            if (!was_visible && row_visible(c, j->what) && c->area == FA_ROW) scroll_to_focus(c, 0);
            if (c->area == FA_RETRY && !all_empty(c)) c->area = FA_BUTTONS;
            app_dirty();
        } else if (j->what == 4) {
            if (j->ask < c->live_ask) return;      /* an older question than the answer shown */
            c->live_ask = j->ask;
            if (j->rc == 1) { c->stream = j->stream; c->live = 1; }
            else if (j->rc == 0 && c->live_checked) c->live = 0;   /* a newer answer: ended meanwhile */
            if (j->rc >= 0) c->live_checked = 1;   /* no answer: nobody knows, the page does not say "Offline" */
            dwell(c);
            if (c->live_checked) show_plan(s);
            app_dirty();
        } else if (j->what == 6) {
            if (j->rc >= 0) show_plan(s);
        } else if (j->what == 5) {
            if (j->rc >= 0) c->follows = j->rc;
            if (j->follows_before != -2 && j->follows_before != c->follows) {
                tw_followed_invalidate();
                app_emit(EV_FOLLOW, 0, strdup(c->ch.user_id), free);
            }
            app_dirty();
        }
#ifdef SHRUG_DESKTOP
        int total = 0;
        for (int r = 0; r < ROWS; r++) total += c->rows[r].videos.n;
        td_metric("channel_videos", total);
#endif
    }
}

static void job_done(void *ud, int dropped)
{
    ChJob *j = ud;
    if (!dropped) pf_store(j);
    if (!dropped && nav_alive(j->gen)) apply(j->s, j);
    items_free(&j->got);
    free(j);
}

/* The pictures of a prefetched row (step 1): its first PF_PICS cards in exactly the size and mask
 * the page's VodCard asks for (cards.c wide_card: w_dp 160, 16:9, rad(RAD_M), the 800x450 URL), so the image cache's key
 * matches and the page shows them at once. Before, the JSON came from the prefetch and the page still waited for its
 * pictures (page channel ready 2890 ms on the C3, 13 pictures of 1.3-1.9 s each). Group 0: they are not the page's
 * yet and must survive the menu closing; no visible flag, so pictures on screen go first. */
enum { PF_PICS = 5 };
static void pf_pictures(const ItemList *l)
{
    CardOpts o;
    memset(&o, 0, sizeof o);
    o.w_dp = 160;                 /* ch_enter's c->opts */
    o.show_info = 1;
    char url[400];
    for (int i = 0, got = 0; i < l->n && got < PF_PICS; i++) {
        const Item *it = &l->v[i];
        if (!it->thumb[0] || it->kind == IT_CHANNEL || it->kind == IT_GAME) continue;
        float hc, w = w_card_size(it, &o, &hc, NULL);
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = (int)lroundf(w);
        rq.h = (int)lroundf(hc);
        rq.radius = rad(RAD_M);
        item_card_pic_url(it->thumb, rq.w, rq.h, url, sizeof url);
        img_preload(url, &rq);
        got++;
#ifdef SHRUG_DESKTOP
        static int n_pics;
        td_metric("channel_pf_pictures", ++n_pics);
#endif
    }
}

static void pf_done(void *ud, int dropped)
{
    ChJob *j = ud;
    PfEnt *e = pf_find(j->uid, 0);
    if (e) e->asked &= ~(1u << j->what);
    if (!dropped) {
        if (j->what < ROWS && j->rc == 0 && !j->cursor[0]) pf_pictures(&j->got);
        pf_store(j);
        Screen *s = nav_find(&channel_def);
        if (s && !strcmp(((Ch *)s->st)->ch.user_id, j->uid)) {
            j->seq = ((Ch *)s->st)->rows[j->what < ROWS ? j->what : 0].seq;
            apply(s, j);
        }
    }
    items_free(&j->got);
    free(j);
}

static ChJob *new_job(Screen *s, int what)
{
    Ch *c = s->st;
    ChJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->s = s;
    j->gen = s->gen;
    j->what = what;
    j->follows_before = -2;
    snprintf(j->uid, sizeof j->uid, "%s", c->ch.user_id);
    snprintf(j->avatar, sizeof j->avatar, "%s", c->ch.avatar);
    return j;
}

static void submit(Screen *s, ChJob *j)
{
    if (j && !jobs_submit(JP_VISIBLE, s->gen, NULL, job_run, job_done, j)) free(j);
}

static void more(Screen *s, int r)
{
    Ch *c = s->st;
    ChRow *z = &c->rows[r];
    if (!z->has_cursor || z->loading) return;
    ChJob *j = new_job(s, r);
    if (!j) return;
    j->seq = z->seq;
    snprintf(j->cursor, sizeof j->cursor, "%s", z->videos.cursor);
    z->loading = 1;
    w_net_mark(&c->net);
    submit(s, j);
}

static void ask_live(Screen *s)
{
    ChJob *j = new_job(s, 4);
    if (j) j->ask = live_ask_next();
    submit(s, j);
}

/* "Try again" (OK, or the network's return): every row from its first page, and the live check if it had no answer
 * either (a live channel stayed "Offline" after an outage) */
static void retry_rows(Screen *s)
{
    Ch *c = s->st;
    if (!c->live_checked) ask_live(s);
    for (int r = 0; r < ROWS; r++) {
        c->rows[r].has_cursor = 1;
        c->rows[r].videos.cursor[0] = 0;
        c->rows[r].done = 0;
        c->rows[r].seq++;
        c->rows[r].loading = 0;
        more(s, r);
    }
    app_dirty();
}

static void load_follow(Screen *s, int before)
{
    if (!signed_in()) return;
    if (before == -2) {
        /* on open the followed list in memory answers in the first frame, without a request */
        Ch *c = s->st;
        int f = tw_follows_peek(c->ch.user_id);
        if (f >= 0) { c->follows = f; app_dirty(); return; }
    }
    ChJob *j = new_job(s, 5);
    if (!j) return;
    j->follows_before = before;
    submit(s, j);
}

/* a short dwell first: scrolling through channel hits must not load every page it passes */
enum { PF_DWELL_MS = 400 };
static struct { char uid[24], avatar[320]; AppTimer t; } pf_want;

/* ---- screen ---- */

static void ch_enter(Screen *s, const void *arg)
{
    Ch *c = s->st;
    const Item *it = arg;
    c->ch = *it;
    if (!c->ch.user_id[0] && it->kind == IT_CHANNEL) snprintf(c->ch.user_id, sizeof c->ch.user_id, "%s", it->id);
    /* Movie.description: the users lookup puts it into a channel item's title; a search hit's title is its last
     * stream title, that of a planned one is what it plans, and a stream's title is not a description */
    if (it->kind == IT_CHANNEL && it->row != ROW_SEARCH && it->row != ROW_UPCOMING)
        snprintf(c->desc, sizeof c->desc, "%s", it->title);
    c->follows = -1;
    c->favorite = fav_has(c->ch.user_id);
    const char *vs = pref_str(PREF_pref_vods_seen);
    c->vod_mode = !strcmp(vs, "show") ? VS_SHOW : !strcmp(vs, "hide") ? VS_HIDE : VS_DIM;
    c->opts.w_dp = 160;
    c->opts.show_info = 1;
    c->opts.show_progress = 1;
    c->opts.own_channel = 1;   /* title and age instead of this channel's avatar and name on every card (H21) */
    c->opts.dim = c->vod_mode == VS_DIM;
    c->opts.img_group = s->gen;
    c->area = FA_BUTTONS;
    c->btn = B_WATCH;
    for (int r = 0; r < ROWS; r++) c->rows[r].has_cursor = 1;
    /* a dwell still counting (OK within PF_DWELL_MS of the focus) would ask every row a second time beside the page's
     * own requests (review); the page asks now, its answers land in the cache too */
    if (pf_want.t) { app_timer_cancel(pf_want.t); pf_want.t = 0; }
    PfEnt *e = c->ch.user_id[0] ? pf_find(c->ch.user_id, 0) : NULL;
    for (int w = 0; w <= ROWS; w++) {
        if (!pf_fresh(e, w)) continue;
        ChJob *j = new_job(s, w);
        if (!j) continue;
        if (w < ROWS) { items_copy(&j->got, &e->rows[w]); j->seq = c->rows[w].seq; }
        else { j->stream = e->stream; j->ask = e->live_ask; }
        j->rc = e->rc[w];
        apply(s, j);
        items_free(&j->got);
        free(j);
    }
    /* a prefetch still on its way: the user waits for it now; ch_leave lowers it again */
    if (e && e->asked) jobs_set_group_prio(PF_GROUP + (unsigned)(e - pf), JP_VISIBLE);
    /* live: asked again, it changes; but a prefetch check still on its way, or one answered within PF_LIVE_MS (the
     * context menu's, a second before), is the fresh answer: raised above and applied by pf_done, or shown above
     * (both asked, and the later answer won even when it was the older question) */
    int live_fresh = e && e->at[ROWS] && (Uint32)(app_now() - e->at[ROWS]) < PF_LIVE_MS;
    if (!(e && (e->asked & (1u << ROWS))) && !live_fresh) ask_live(s);
    load_follow(s, -2);               /* before the rows: the focused button row shows Follow/Unfollow, one short request */
    w_net_mark(&c->net);              /* a prefetch on its way counts as this load */
    for (int r = 0; r < ROWS; r++) {
        if (c->rows[r].done) continue;
        if (e && (e->asked & (1u << r))) c->rows[r].loading = 1;   /* pf_done fills it */
        else more(s, r);
    }
    scroll_to_focus(c, 0);
}

static void pf_start(const char *uid, const char *avatar)
{
    PfEnt *e = pf_find(uid, 1);
    if (!e) return;
    for (int w = 0; w <= ROWS; w++) {
        if (pf_fresh(e, w) || (e->asked & (1u << w))) continue;
        ChJob *j = calloc(1, sizeof *j);
        if (!j) return;
        j->what = w;
        j->follows_before = -2;
        if (w == ROWS) j->ask = live_ask_next();
        snprintf(j->uid, sizeof j->uid, "%s", uid);
        snprintf(j->avatar, sizeof j->avatar, "%s", avatar);
        if (jobs_submit(JP_BACKGROUND, PF_GROUP + (unsigned)(e - pf), NULL, job_run, pf_done, j)) e->asked |= 1u << w;
        else free(j);
    }
}

static void pf_fire(void *ud)
{
    (void)ud;
    pf_want.t = 0;
    if (pf_want.uid[0]) pf_start(pf_want.uid, pf_want.avatar);
}

void channel_prefetch_now(const Item *ch)
{
    const char *uid = !ch ? "" : ch->user_id[0] ? ch->user_id : ch->kind == IT_CHANNEL ? ch->id : "";
    if (pf_want.t) { app_timer_cancel(pf_want.t); pf_want.t = 0; }
    snprintf(pf_want.uid, sizeof pf_want.uid, "%s", uid);
    snprintf(pf_want.avatar, sizeof pf_want.avatar, "%s", ch ? ch->avatar : "");
    if (uid[0]) pf_start(uid, pf_want.avatar);
}

void channel_prefetch(const Item *ch)
{
    const char *uid = !ch ? "" : ch->user_id[0] ? ch->user_id : ch->kind == IT_CHANNEL ? ch->id : "";
    if (pf_want.t && !strcmp(uid, pf_want.uid)) return;      /* already waiting for this one */
    if (pf_want.t) { app_timer_cancel(pf_want.t); pf_want.t = 0; }
    snprintf(pf_want.uid, sizeof pf_want.uid, "%s", uid);
    snprintf(pf_want.avatar, sizeof pf_want.avatar, "%s", ch ? ch->avatar : "");
    if (uid[0]) pf_want.t = app_timer(PF_DWELL_MS, pf_fire, NULL);
}

static void ch_leave(Screen *s)
{
    Ch *c = s->st;
    ps_dwell_clear();
    preview_want(s->gen, NULL, rectf(0, 0, 0, 0), 1);
    /* nobody waits for a raised prefetch any more: back to JP_BACKGROUND (and NETP_BACKGROUND, tw_browse.c opts), so
     * it does not queue before the next page's jobs; its answers still fill the cache (review) */
    PfEnt *e = c->ch.user_id[0] ? pf_find(c->ch.user_id, 0) : NULL;
    if (e && e->asked) jobs_set_group_prio(PF_GROUP + (unsigned)(e - pf), JP_BACKGROUND);
    for (int r = 0; r < ROWS; r++) { items_free(&c->rows[r].videos); items_free(&c->rows[r].shown); }
}

static void ch_pause(Screen *s)
{
    ps_dwell_clear();
    preview_want(s->gen, NULL, rectf(0, 0, 0, 0), 1);
}
static void ch_resume(Screen *s)
{
    if (((Ch *)s->st)->live_checked) show_plan(s);     /* the day, the language or the clock format may be another now */
    dwell(s->st);
}

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

static int first_row(const Ch *c, int from, int step)
{
    for (int r = from; r >= 0 && r < ROWS; r += step) if (row_visible(c, r)) return r;
    return -1;
}

static void watch(Screen *s)
{
    Ch *c = s->st;
    Item off;
    const Item *it = &c->stream;
    if (!c->live) {
        /* offlineStream: the player shows the rerun/offline picture */
        memset(&off, 0, sizeof off);
        off.kind = IT_STREAM;
        off.offset_s = -1;
        off.progress_pct = -1;
        off.row = ROW_CHANNEL_VIDEOS;
        snprintf(off.name, sizeof off.name, "%s", c->ch.name);
        snprintf(off.login, sizeof off.login, "%s", c->ch.login);
        snprintf(off.user_id, sizeof off.user_id, "%s", c->ch.user_id);
        snprintf(off.avatar, sizeof off.avatar, "%s", c->ch.avatar);
        it = &off;
    }
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = it;
    a.row = it->row;
    a.start_ms = -1;
    a.flags = NAVF_CLOSE_CALLER;
    unsigned gen = s->gen;
    nav_go(NAV_PLAYER, &a);
    if (nav_alive(gen)) nav_close(s);
}

static int ch_key(Screen *s, const KeyEv *k)
{
    Ch *c = s->st;
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    }
    int ok_click = (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK;
    if (c->rail.on) {
        int r = rail_key(&c->rail, k, -1);
        if (r == RAIL_KEY_CLICK) { rail_go(c->rail.sel, NAV_CHANNEL, acc_signed_in()); return 1; }
        if (r == RAIL_KEY_RIGHT) { c->rail.on = 0; dwell(c); app_dirty(); }
        return 1;
    }
    if (c->area == FA_BUTTONS) {
        if (!button_shown(c->btn)) c->btn = B_WATCH;
        if (arrow(k) && k->code == K_LEFT) {
            int b = c->btn - 1;
            while (b >= 0 && !button_shown(b)) b--;
            if (b >= 0) c->btn = b;
            else { rail_focus(&c->rail, -1); dwell(c); return 1; }   /* the left edge: the rail */
        } else if (arrow(k) && k->code == K_RIGHT) {
            for (int b = c->btn + 1; b < B__N; b++) if (button_shown(b)) { c->btn = b; break; }
        } else if (arrow(k) && k->code == K_DOWN) {
            int r = first_row(c, 0, 1);
            if (r >= 0) {
                c->area = FA_ROW;
                c->row = r;
                CardRow cr;
                row_cardrow(c, r, &cr);
                w_cardrow_focus(&cr, c->col[r]);
            } else { int kd; if (note_kind(c, &kd) && kd == NOTE_ERROR) c->area = FA_RETRY; }
        } else if (ok_click) {
            if (c->btn == B_WATCH) { watch(s); return 1; }
            if (c->btn == B_FOLLOW) {
                NavArg a;
                memset(&a, 0, sizeof a);
                a.item = &c->ch;
                a.row = ROW_CHANNEL_VIDEOS;
                a.start_ms = -1;
                nav_go(NAV_FOLLOW_QR, &a);
                return 1;
            }
            c->favorite = !c->favorite;
            fav_set(c->ch.user_id, c->favorite);
        } else {
            return 1;
        }
        scroll_to_focus(c, 1);
        dwell(c);
        app_dirty();
        return 1;
    }
    if (c->area == FA_RETRY) {
        if (arrow(k) && k->code == K_LEFT) { rail_focus(&c->rail, -1); return 1; }
        if (arrow(k) && k->code == K_UP) { c->area = FA_BUTTONS; scroll_to_focus(c, 1); dwell(c); app_dirty(); }
        else if (ok_click) retry_rows(s);
        return 1;
    }
    /* a row */
    if (!row_visible(c, c->row)) {
        int r = first_row(c, 0, 1);
        if (r < 0) { c->area = FA_BUTTONS; scroll_to_focus(c, 1); app_dirty(); return 1; }
        c->row = r;
    }
    ChRow *z = &c->rows[c->row];
    if (c->col[c->row] >= z->shown.n) c->col[c->row] = z->shown.n - 1;
    const Item *it = &z->shown.v[c->col[c->row]];
    if (ok_click) { browse_open(it); return 1; }
    if ((k->code == K_OK && k->act == KA_LONG) || (k->code == K_MENU && k->act == KA_CLICK)) {
        browse_context_menu(it);
        return 1;
    }
    if (!arrow(k)) return 1;
    int *col = &c->col[c->row];
    if (k->code == K_LEFT) { if (*col > 0) (*col)--; else { rail_focus(&c->rail, -1); return 1; } }
    else if (k->code == K_RIGHT) { if (*col < z->shown.n - 1) (*col)++; else return 1; }
    else if (k->code == K_DOWN) { int r = first_row(c, c->row + 1, 1); if (r < 0) return 1; c->row = r; }
    else if (k->code == K_UP) {
        int r = first_row(c, c->row - 1, -1);
        if (r >= 0) c->row = r;
        else {
            /* Up from the first row: Compose's focus search - among the buttons overlapping the card horizontally
             * (else all) the one whose centre is nearest to the card's centre */
            CardRow cr;
            row_cardrow(c, c->row, &cr);
            float w, x = PAD_L + w_cardrow_item_x(&cr, *col, &w) - scroller_offset(&z->sc), cx = x + w / 2;
            int best = B_WATCH, best_in = 0;
            float bd = 1e9f;
            for (int b = 0; b < B__N; b++) {
                if (!button_shown(b)) continue;
                ButtonSpec bs = button_spec(c, b);
                float bx = button_x(c, b), bw = w_button_width(&bs);
                int in = bx < x + w && bx + bw > x;
                float d = fabsf(bx + bw / 2 - cx);
                if (in > best_in || (in == best_in && d < bd)) { bd = d; best = b; best_in = in; }
            }
            c->area = FA_BUTTONS;
            c->btn = best;
        }
    } else return 1;
    if (c->area == FA_ROW) {
        CardRow cr;
        row_cardrow(c, c->row, &cr);
        w_cardrow_focus(&cr, c->col[c->row]);
    }
    scroll_to_focus(c, 1);
    dwell(c);
    app_dirty();
    return 1;
}

static int ch_tick(Screen *s, Uint32 now)
{
    (void)now;
    Ch *c = s->st;
    int redraw = backdrop_bake();      /* once per skin, shared with the hero; draw() never rasterises */
    /* the whole 16:9 picture across the width, its middle 680 px show (the hero's window), moved with the header */
    preview_want(s->gen, preview_item(c),
                 rectf(0, (BACKDROP_H - SCREEN_W * 9 / 16) / 2 - scroller_offset(&c->vert), SCREEN_W,
                       SCREEN_W * 9 / 16), 1);
    /* paging: a card within the last 4 of a row on screen (composed), the row has a cursor */
    float off = c->vert.s.x;
    for (int r = 0; r < ROWS; r++) {
        ChRow *z = &c->rows[r];
        if (!z->has_cursor || z->loading || !row_visible(c, r)) continue;
        float y = row_y(c, r) - off;
        if (y > SCREEN_H || y + dp(140) < 0) continue;
        CardRow cr;
        row_cardrow(c, r, &cr);
        float hoff = z->sc.s.x, w;
        float x = w_cardrow_item_x(&cr, z->shown.n - 4 < 0 ? 0 : z->shown.n - 4, &w);
        if (PAD_L + x - hoff < SCREEN_W) more(s, r);
    }
    return redraw;
}

static void ch_draw(Screen *s)
{
    Ch *c = s->st;
    gfx_tag("channel");
    float off = scroller_offset(&c->vert);
    /* gfx_begin_frame already cleared to the solid background: one full-screen pass fewer (home does the same). The
     * page scrolls up with the backdrop, whose gradient ends in the page's colours */
    if (T.s.background != BG_SOLID)
        gfx_page_part(rectf(0, -(off < BACKDROP_H ? off : BACKDROP_H), SCREEN_W, SCREEN_H), rectf(0, 0, SCREEN_W, SCREEN_H));
    HeadGeo g;
    head_geo(c, &g);
    float top = PAD_T - off;
    int pressed = keys_down(K_OK);
    accent_follow(s->gen, c->ch.login);   /* stream accent: buttons and their focus frame */

    /* backdrop: nothing until the picture is there, then it fades in with its gradient (the gradient over the plain
     * page colour alone would show nothing on a solid background and darken a gradient one) */
#ifdef SHRUG_DESKTOP
    if (BACKDROP_H - off > 0 && channel_td_backdrop) {
#else
    if (BACKDROP_H - off > 0) {
#endif
        Rectf box = rectf(0, -off, SCREEN_W, BACKDROP_H);
        float live = preview_shown(s->gen);
        int src;
        const char *thumb = backdrop_thumb(c, &src);
        char url[sizeof c->stream.thumb + 16];
        url[0] = 0;
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        if (thumb) {
            item_pic_url(thumb, 800, 450, url, sizeof url);
            backdrop_req(s, &rq);
        }
        int pic = url[0] && img_get(url, &rq).tex;
        if (live > 0) gfx_punch(box);
        if (pic && live < 1) img_draw(url, &rq, box, 0x00000000u, 1 - live);
        if (pic) accent_learn(c->ch.login, url, &rq, 1);
        if (pic || live > 0) backdrop_gradient(0, -off);
#ifdef SHRUG_DESKTOP
        td_metric("channel_backdrop", pic ? 1 : 0);
#endif
    }

    /* header */
    if (top + g.h > -dp(40)) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = rq.h = (int)dp(96);
        rq.circle = 1;
        rq.group = s->gen;
        rq.visible = 1;
        img_draw(c->ch.avatar, &rq, rectf(PAD_L, top + g.avatar_y, dp(96), dp(96)), T.c.placeholder, 1);
        accent_learn(c->ch.login, c->ch.avatar, &rq, 0);
        float cx = PAD_L + dp(96) + dp(20);
        TextStyle ns = st_name(), ss = st_small();
        TextBox nb = { col_w(), 1, TXT_LEFT };
        const char *name = c->ch.name[0] ? c->ch.name : c->ch.login;
        TextMetrics nm = text_draw(name, &ns, &nb, cx, top + g.name_y, T.c.text);
        if (c->live) {
            float bh = w_live_badge_h();
            w_live_badge(cx + nm.w + dp(10), top + g.name_y + (float)lroundf((text_line_height(&ns) - bh) / 2), 0);
        }
        char sub[320];
        subline(c, sub, sizeof sub);
        TextBox one = { col_w(), 1, TXT_LEFT };
        if (sub[0]) text_draw(sub, &ss, &one, cx, top + g.sub_y, T.c.textMedium);
        const char *t = body_text(c);
        TextBox three = { col_w(), 3, TXT_LEFT };
        if (t[0]) text_draw(t, &ss, &three, cx, top + g.text_y, T.c.textMuted);

        int fb = c->area == FA_BUTTONS && !c->rail.on ? c->btn : -1;
        for (int pass = 0; pass < 2; pass++)
            for (int b = 0; b < B__N; b++) {
                if (!button_shown(b) || (b == fb) != pass) continue;
                ButtonSpec bs = button_spec(c, b);
                w_button(fid(c, 1, b), &bs, button_x(c, b), top + g.btn_y, b == fb, b == fb && pressed);
            }
    }

    /* rows: cut at the screen edge (cardrow.c clips there), not at the LazyColumn's end padding (x 1824) like
     * Android: a card cut by the screen says "more to the right" */
    for (int r = 0; r < ROWS; r++) {
        if (!row_visible(c, r)) continue;
        float y = row_y(c, r) - off;
        if (y > SCREEN_H || y + dp(160) < 0) continue;
        CardRow cr;
        row_cardrow(c, r, &cr);
        int on = c->area == FA_ROW && c->row == r && !c->rail.on;
        cr.pressed = on && pressed;
        w_cardrow(c, &cr, y, on);
    }
    int kind;
    if (note_kind(c, &kind)) {
        EmptyState e;
        float h = note_state(c, kind, &e);
        int on = c->area == FA_RETRY && !c->rail.on;
        w_empty_state(fid(c, 2, 0), &e, rectf(PAD_L, row_y(c, ROWS) - off, SCREEN_W - PAD_L - dp(48), h), on,
                      on && pressed, NULL);
    }
    rail_draw_st(&c->rail, &c->rail, -1);
    gfx_tag(NULL);
}

static void ch_event(Screen *s, int ev, int a, void *data)
{
    (void)data;
    if (ev == EV_IMAGE && (unsigned)a == s->gen) app_dirty();
    int kind;
    Ch *c = s->st;
    if (w_net_retry(&c->net, s, ev, a, note_kind(c, &kind) && kind == NOTE_ERROR)) retry_rows(s);
}

static void ch_result(Screen *s, int code, const void *data)
{
    (void)data;
    Ch *c = s->st;
    if (code == FOLLOW_RESULT) load_follow(s, c->follows);
}

const ScreenDef channel_def = {
    "channel", sizeof(Ch), SCR_OPAQUE, TRANS_FADE, TRANS_FADE,
    ch_enter, ch_leave, ch_pause, ch_resume, ch_key, NULL, ch_tick, ch_draw, ch_event, ch_result
};
REGISTER_SCREEN(channel_def);

REGISTER_ROUTE(NAV_CHANNEL, channel_route, 10);
void channel_route(const struct NavArg *a)
{
    /* ChannelActivity finishes without a channel */
    if (!a || !a->item || !(a->item->user_id[0] || (a->item->kind == IT_CHANNEL && a->item->id[0]))) return;
    nav_push(&channel_def, a->item);
}

#ifdef SHRUG_DESKTOP
/* testdrive: channel_signed_in <0|1|auto> - stands in for acc_profile_loaded (replays run signed out);
 * channel_is <what> <value> - focus (button:<n>|row:<r>:<col>|retry), live, follows, favorite, rows (visible count),
 * row<r> (loaded count), backdrop (none|live|opener|vod: the picture's source), plan (the text behind "Offline") */
REGISTER_TD("channel_signed_in", td_channel_signed_in);
int td_channel_signed_in(const char *args)
{
    channel_td_signed_in = !args || !strcmp(args, "auto") ? -1 : atoi(args);
    app_dirty();
    return 0;
}

/* channel_follows <0|1>: the follow state of the open page (the relation is not in the recordings: its URL carries
 * the viewer's id) */
REGISTER_TD("channel_follows", td_channel_follows);
int td_channel_follows(const char *args)
{
    Screen *s = nav_find(&channel_def);
    if (!s || !args) { td_fail("channel_follows: no channel page"); return 1; }
    ((Ch *)s->st)->follows = atoi(args);
    app_dirty();
    return 0;
}

/* channel_backdrop_draw <0|1>: draw the backdrop (default) or leave it out, to compare frame times in one run */
REGISTER_TD("channel_backdrop_draw", td_channel_backdrop_draw);
int td_channel_backdrop_draw(const char *args)
{
    channel_td_backdrop = args ? atoi(args) : 1;
    app_dirty();
    return 0;
}

/* channel_offline: the open page as if the live check had said "offline" (the backdrop then takes a recording) */
REGISTER_TD("channel_offline", td_channel_offline);
int td_channel_offline(const char *args)
{
    (void)args;
    Screen *s = nav_find(&channel_def);
    if (!s) { td_fail("channel_offline: no channel page"); return 1; }
    Ch *c = s->st;
    c->live = 0;
    c->live_checked = 1;
    c->live_ask = ~0u;            /* a live answer still on its way loses */
    show_plan(s);
    return 0;
}

REGISTER_TD("channel_is", td_channel_is);
int td_channel_is(const char *args)
{
    char *av[3], buf[300], got[256];
    Screen *s = nav_find(&channel_def);
    if (!s || td_args(args, av, 3, buf, sizeof buf) < 2) { td_fail("channel_is: no channel page / usage"); return 1; }
    Ch *c = s->st;
    if (!strcmp(av[0], "focus")) {
        if (c->rail.on) snprintf(got, sizeof got, "rail:%d", c->rail.sel);
        else if (c->area == FA_BUTTONS) snprintf(got, sizeof got, "button:%d", c->btn);
        else if (c->area == FA_RETRY) snprintf(got, sizeof got, "retry");
        else snprintf(got, sizeof got, "row:%d:%d", c->row, c->col[c->row]);
    } else if (!strcmp(av[0], "live")) snprintf(got, sizeof got, "%d", c->live);
    else if (!strcmp(av[0], "checked")) snprintf(got, sizeof got, "%d", c->live_checked);
    else if (!strcmp(av[0], "follows")) snprintf(got, sizeof got, "%d", c->follows);
    else if (!strcmp(av[0], "favorite")) snprintf(got, sizeof got, "%d", c->favorite);
    else if (!strcmp(av[0], "plan")) snprintf(got, sizeof got, "%s", c->plan);
    else if (!strcmp(av[0], "backdrop")) {
        static const char *const names[] = { "none", "live", "opener", "vod" };
        int src;
        backdrop_thumb(c, &src);
        snprintf(got, sizeof got, "%s", names[src]);
    }
    else if (!strcmp(av[0], "rows")) {
        int n = 0;
        for (int r = 0; r < ROWS; r++) n += row_visible(c, r);
        snprintf(got, sizeof got, "%d", n);
    } else if (!strncmp(av[0], "row", 3) && av[0][3] >= '0' && av[0][3] < '0' + ROWS)
        snprintf(got, sizeof got, "%d", c->rows[av[0][3] - '0'].videos.n);
    else { td_fail("channel_is: unknown %s", av[0]); return 1; }
    if (strcmp(got, av[1])) { td_fail("channel_is %s: \"%s\", expected \"%s\"", av[0], got, av[1]); return 1; }
    return 0;
}
#endif
