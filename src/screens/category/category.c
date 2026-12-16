/*
 * The category page (P23; browse.md 1, browse-2; Android ui/tv/category/CategoryActivity.kt).
 *
 * NAV_CATEGORY opens it with the game (an IT_GAME item, or any item that carries game_id/game, e.g. a stream from the
 * context menu). Look in px: page background, padding start 160 / top 72 / end 96. Header Row (centred, 32 px apart):
 * box art 108 x 151 (272:380, r 8 dp, URL 272x380); Column (8 px apart): title 24 sp ExtraBold text, one line; the
 * viewer line 11 sp textMedium only when the game carries a count; the button row 12 px below, 16 px apart:
 * "Follow" (Follow QR dialog for the game), "All languages", the stream language (only with pref_show_language_row_games
 * and a language code), "Clips" - the last three are tabs (selected frame), switched on OK.
 * Body 36 px below the header: a 5-column grid (cells 310.4 px, card 300 px left-aligned, 28 / 36 px gaps, content
 * padding 16 top / 96 bottom), StreamCard or VodCard; the StatusNote at the body's top-left while the list is empty.
 *
 * Behaviour as Android: per tab its own list, cursor, loading/failed state (remember(tab)); page 1 loads at once; the
 * next page loads when a card within the last 5 is on screen (composed) and a cursor exists, deduplicated by login
 * (streams) or slug (clips); a failed later page ends paging on this tab silently; Retry (only with an empty list)
 * reloads page 1. Initial focus: the first card of a tab once it exists. Grid: 2-D moves, Up from the first row to the
 * nearest button. OK on a card opens it (Destinations), long OK / Menu the context menu, Back closes the page. No auto
 * refresh, nothing persisted. Scrolling: TV bring-into-view, the focused card at 0.3 of the grid's viewport.
 */
#include "app.h"
#include "cards.h"
#include "focus.h"
#include "events.h"
#include "gfx.h"
#include "img.h"
#include "jobs.h"
#include "keys.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "scroll.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "tw_browse.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* TAB_GAMES / TAB_TOP: the browse page (NAV_BROWSE): Twitch's top categories and top streams */
enum { TAB_ALL, TAB_LANGUAGE, TAB_CLIPS, TAB_GAMES, TAB_TOP };
enum { FA_NONE, FA_BUTTONS, FA_GRID, FA_RETRY };
/* in display order; which are shown depends on the mode (button_shown) */
enum { BTN_FOLLOW, BTN_ALL, BTN_LANGUAGE, BTN_CLIPS, BTN_GAMES, BTN_TOP, BTN_SORT, BTN__N };
#define COLS 5
#define COLS_GAMES 8

typedef struct {
    Item game;                    /* what the page was opened with (copied) */
    char title[96];
    long long viewers;
    int lang_possible;
    char lang_code[16];
    const char *lang_name;
    int tab;
    int browse;                   /* opened as the browse page, without a game */
    int sort;                     /* TWB_SORT_*: streams of the category or of all Twitch (kept across tabs) */
    int cols;                     /* COLS, or COLS_GAMES for box art */
    char sort_label[96];
    /* per tab (reset on a switch) */
    ItemList list;
    int has_cursor;               /* Android cursor != null */
    int loading, failed;
    unsigned seq;                 /* bumps on a tab switch / retry: late pages of the old one are ignored */
    int focus_first;              /* focus card 0 when it arrives (LaunchedEffect(tab) on item 0) */
    /* focus */
    int area, btn;
    GridNav grid;
    CardOpts card_stream, card_clip, card_game;
    float body_y;                 /* top of the grid's viewport (header height dependent) */
} Cat;

typedef struct {
    Screen *s;
    unsigned gen, seq;
    int tab, sort;
    char game_id[24], lang[16], cursor[160];
    ItemList got;
    int rc;
} CatJob;

extern const ScreenDef category_def;

/* ---- layout ---- */

#define PAD_L 160.0f
#define PAD_T 72.0f
#define CONTENT_W 1664.0f

static TextStyle st_title(void) { return text_style(24, FW_EXTRABOLD); }
static TextStyle st_viewers(void) { return text_style(11, FW_REGULAR); }
static float cell_w(const Cat *c) { return (CONTENT_W - (c->cols - 1) * dp(14)) / c->cols; }

static int n_buttons(const Cat *c) { (void)c; return BTN__N; }
static int button_shown(const Cat *c, int b)
{
    if (c->browse) return b == BTN_GAMES || b == BTN_TOP || (b == BTN_SORT && c->tab == TAB_TOP);
    if (b == BTN_GAMES || b == BTN_TOP) return 0;
    if (b == BTN_LANGUAGE) return c->lang_possible;
    if (b == BTN_SORT) return c->tab != TAB_CLIPS;
    return 1;
}

static const StrId SORT_NAME[TWB_SORT__N] = { S_category_sort_viewers, S_category_sort_viewers_asc,
                                               S_category_sort_recent, S_category_sort_relevance };

static const char *button_label(const Cat *c, int b)
{
    switch (b) {
    case BTN_FOLLOW: return tr(S_category_follow);
    case BTN_ALL: return tr(S_category_all_languages);
    case BTN_LANGUAGE: return c->lang_name;
    case BTN_GAMES: return tr(S_browse_categories);
    case BTN_TOP: return tr(S_browse_live);
    case BTN_SORT: {
        Cat *m = (Cat *)c;
        snprintf(m->sort_label, sizeof m->sort_label, "%s %s", tr(S_category_sort), tr(SORT_NAME[c->sort]));
        return c->sort_label;
    }
    default: return tr(S_category_clips);
    }
}

static int button_tab(int b)
{
    switch (b) {
    case BTN_ALL: return TAB_ALL;
    case BTN_LANGUAGE: return TAB_LANGUAGE;
    case BTN_GAMES: return TAB_GAMES;
    case BTN_TOP: return TAB_TOP;
    case BTN_CLIPS: return TAB_CLIPS;
    default: return -1;           /* Follow, Sort: no tab */
    }
}

static ButtonSpec button_spec(const Cat *c, int b)
{
    ButtonSpec bs;
    memset(&bs, 0, sizeof bs);
    bs.label = button_label(c, b);
    bs.icon = IC_NONE;
    bs.kind = button_tab(b) >= 0 && c->tab == button_tab(b) ? BTN_SELECTED : BTN_PLAIN;
    return bs;
}

typedef struct { float art_y, col_x, col_y, title_y, viewers_y, buttons_y, row_h, body_y; } Head;

static void head_geo(const Cat *c, Head *h)
{
    TextStyle ts = st_title(), vs = st_viewers();
    float col_h = text_line_height(&ts) + dp(4);
    if (c->browse) {              /* no box art: title and buttons from the left edge */
        float bh = dp(40);
        col_h += dp(6) + bh;
        h->row_h = col_h;
        h->art_y = PAD_T;
        h->col_x = PAD_L;
        h->col_y = PAD_T;
        h->title_y = PAD_T;
        h->viewers_y = h->title_y + text_line_height(&ts) + dp(4);
        h->buttons_y = h->col_y + col_h - bh;
        h->body_y = PAD_T + h->row_h + dp(18);
        return;
    }
    if (c->viewers > 0) col_h += text_line_height(&vs) + dp(4);
    float bh = dp(40);            /* every button of the row: tv-material MinHeight 40 dp (labelLarge fits) */
    col_h += dp(6) + bh;
    float art_h = (float)lroundf(dp(54) * 380.0f / 272.0f);
    h->row_h = col_h > art_h ? col_h : art_h;
    h->art_y = PAD_T + (h->row_h - art_h) / 2;
    h->col_x = PAD_L + dp(54) + dp(16);
    h->col_y = PAD_T + (h->row_h - col_h) / 2;
    h->title_y = h->col_y;
    h->viewers_y = h->title_y + text_line_height(&ts) + dp(4);
    h->buttons_y = h->col_y + col_h - bh;
    h->body_y = PAD_T + h->row_h + dp(18);
}

static float button_x(const Cat *c, int b)
{
    Head h;
    head_geo(c, &h);
    float x = h.col_x;
    for (int i = 0; i < b; i++) {
        if (!button_shown(c, i)) continue;
        ButtonSpec bs = button_spec(c, i);
        x += w_button_width(&bs) + dp(8);
    }
    return x;
}

static const CardOpts *card_opts(const Cat *c)
{
    return c->tab == TAB_CLIPS ? &c->card_clip : c->tab == TAB_GAMES ? &c->card_game : &c->card_stream;
}

static float card_h(const Cat *c, float *pic_h)
{
    float hc = 0, ht = 0;
    Item probe;
    memset(&probe, 0, sizeof probe);
    probe.kind = c->tab == TAB_CLIPS ? IT_CLIP : c->tab == TAB_GAMES ? IT_GAME : IT_STREAM;
    w_card_size(&probe, card_opts(c), &hc, &ht);
    if (pic_h) *pic_h = hc;
    return ht;
}

static float row_pitch(const Cat *c) { return card_h(c, NULL) + dp(18); }
static float card_x(const Cat *c, int i) { return PAD_L + (i % c->cols) * (cell_w(c) + dp(14)); }
static float card_w(const Cat *c) { return dp(card_opts(c)->w_dp); }
/* card i's top in the grid's content (content padding 8 dp) */
static float card_y_content(const Cat *c, int i) { return dp(8) + (i / c->cols) * row_pitch(c); }

static void sync_scroller(Cat *c)
{
    int rows = (c->list.n + c->cols - 1) / c->cols;
    c->grid.vert.viewport = SCREEN_H - c->body_y;
    c->grid.vert.content = dp(8) + (rows > 0 ? rows * row_pitch(c) - dp(18) : 0) + dp(48);
}

static void focus_card(Cat *c, int i, int animate)
{
    if (i < 0 || i >= c->list.n) return;
    c->area = FA_GRID;
    c->grid.idx = i;
    sync_scroller(c);
    float ph;
    card_h(c, &ph);
    float target = scroll_pivot_target(card_y_content(c, i), ph, c->grid.vert.viewport, c->grid.vert.content,
                                       PIVOT_DEFAULT);
    if (animate) scroller_focus(&c->grid.vert, card_y_content(c, i), ph, PIVOT_DEFAULT);
    else scroller_snap(&c->grid.vert, target);
    /* prefetch on a 700 ms dwell like the home rows: Android starts nothing here, the start just gets faster */
    if (c->list.v[i].kind == IT_STREAM) ps_dwell(&c->list.v[i]);
    else ps_dwell_clear();
}

/* ---- loading ---- */

static void job_run(void *ud)
{
    CatJob *j = ud;
    if (j->tab == TAB_CLIPS) j->rc = twb_category_clips(j->game_id, j->cursor, &j->got);
    else if (j->tab == TAB_GAMES) j->rc = twb_top_games(j->cursor, &j->got);
    else if (j->tab == TAB_TOP) j->rc = twb_streams_sorted(NULL, "", j->sort, j->cursor, &j->got);
    else j->rc = twb_streams_sorted(j->game_id, j->tab == TAB_LANGUAGE ? j->lang : "", j->sort, j->cursor, &j->got);
}

static void job_done(void *ud, int dropped)
{
    CatJob *j = ud;
    if (!dropped && nav_alive(j->gen)) {
        Cat *c = j->s->st;
        if (j->seq == c->seq) {
            c->failed = j->rc != 0;
            int before = c->list.n;
            for (int i = 0; i < j->got.n; i++) {
                const Item *it = &j->got.v[i];
                int dup = 0;
                for (int k = 0; k < c->list.n && !dup; k++)
                    dup = j->tab == TAB_CLIPS || j->tab == TAB_GAMES ? !strcmp(c->list.v[k].id, it->id)
                                                                     : !strcmp(c->list.v[k].login, it->login);
                if (dup) continue;
                Item *dst = items_add(&c->list);
                if (dst) *dst = *it;
            }
            c->has_cursor = j->got.cursor[0] != 0;
            snprintf(c->list.cursor, sizeof c->list.cursor, "%s", j->got.cursor);
            c->loading = 0;
            sync_scroller(c);
            if (c->focus_first && before == 0 && c->list.n > 0) {
                c->focus_first = 0;
                focus_card(c, 0, 0);
            }
            if (c->area == FA_RETRY && !(c->list.n == 0 && c->failed)) c->area = c->list.n ? FA_GRID : FA_NONE;
#ifdef SHRUG_DESKTOP
            td_metric("category_cards", c->list.n);
            td_metric("category_loads", 1 + (int)(j->cursor[0] != 0));
#endif
            app_dirty();
        }
    }
    items_free(&j->got);
    free(j);
}

static void more(Screen *s)
{
    Cat *c = s->st;
    if (!c->has_cursor || c->loading) return;
    CatJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->s = s;
    j->gen = s->gen;
    j->seq = c->seq;
    j->tab = c->tab;
    j->sort = c->sort;
    snprintf(j->game_id, sizeof j->game_id, "%s", c->game.game_id);
    snprintf(j->lang, sizeof j->lang, "%s", c->lang_code);
    snprintf(j->cursor, sizeof j->cursor, "%s", c->list.cursor);
    c->loading = 1;
    if (!jobs_submit(JP_VISIBLE, s->gen, NULL, job_run, job_done, j)) { free(j); c->loading = 0; }
}

static void reset_tab(Screen *s, int tab)
{
    Cat *c = s->st;
    items_free(&c->list);
    memset(&c->list, 0, sizeof c->list);
    c->tab = tab;
    c->cols = c->grid.cols = tab == TAB_GAMES ? COLS_GAMES : COLS;
    c->has_cursor = 1;            /* cursor = "" */
    c->loading = 0;
    c->failed = 0;
    c->seq++;
    c->focus_first = 1;
    c->grid.idx = 0;
    scroller_snap(&c->grid.vert, 0);
    if (c->area == FA_GRID || c->area == FA_RETRY) { c->area = FA_BUTTONS; ps_dwell_clear(); }
    more(s);
}

/* ---- screen ---- */

static void cat_enter(Screen *s, const void *arg)
{
    Cat *c = s->st;
    const Item *it = arg;
    c->game = *it;
    c->browse = it->kind == IT_ACTION && !strcmp(it->id, "browse");
    c->sort = TWB_SORT_VIEWERS;
    if (c->browse) {
        snprintf(c->title, sizeof c->title, "%s", tr(S_browse_title));
        c->viewers = 0;
    } else if (it->kind == IT_GAME) {
        if (!c->game.game_id[0]) snprintf(c->game.game_id, sizeof c->game.game_id, "%s", it->id);
        snprintf(c->title, sizeof c->title, "%s", it->name[0] ? it->name : it->game);
        c->viewers = it->viewers;
    } else {
        /* another item that names its category: the game part of it */
        snprintf(c->title, sizeof c->title, "%s", it->game);
        c->game.kind = IT_GAME;
        snprintf(c->game.id, sizeof c->game.id, "%s", it->game_id);
        snprintf(c->game.name, sizeof c->game.name, "%s", it->game);
        c->game.viewers = 0;
        c->viewers = 0;
    }
    c->grid.cols = COLS;
    c->card_stream.w_dp = 150;
    c->card_stream.show_info = 1;
    c->card_stream.img_group = s->gen;
    c->card_clip = c->card_stream;
    c->card_clip.show_progress = 1;
    c->card_clip.dim = !strcmp(pref_str(PREF_pref_vods_seen), "dim");
    c->card_game = c->card_stream;
    c->card_game.w_dp = 96;
    c->card_game.game_info = 1;
    pref_str_copy(PREF_prefs_languagerow, c->lang_code, sizeof c->lang_code);
    c->lang_possible = pref_bool(PREF_pref_show_language_row_games) && c->lang_code[0];
    c->lang_name = twb_language_name(c->lang_code);
    Head h;
    head_geo(c, &h);
    c->body_y = h.body_y;
    c->area = FA_NONE;
    c->btn = c->browse ? BTN_GAMES : BTN_ALL;
    if (c->browse) c->lang_possible = 0;
    reset_tab(s, c->browse ? TAB_GAMES : c->lang_possible && pref_bool(PREF_pref_language_row_as_primary) ? TAB_LANGUAGE : TAB_ALL);
    c->area = FA_NONE;
}

static void cat_leave(Screen *s)
{
    Cat *c = s->st;
    ps_dwell_clear();
    items_free(&c->list);
}

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

/* Compose's focus search between the button row and the grid: among the targets overlapping the source horizontally
 * (else all) the one whose centre is nearest to the source's centre. */
static int nearest_button(const Cat *c, float x0, float w0)
{
    int best = BTN_FOLLOW, best_in = 0;
    float bd = 1e9f, cx = x0 + w0 / 2;
    for (int b = 0; b < n_buttons(c); b++) {
        if (!button_shown(c, b)) continue;
        ButtonSpec bs = button_spec(c, b);
        float x = button_x(c, b), w = w_button_width(&bs);
        int in = x < x0 + w0 && x + w > x0;
        float d = fabsf(x + w / 2 - cx);
        if (in > best_in || (in == best_in && d < bd)) { bd = d; best = b; best_in = in; }
    }
    return best;
}

static int nearest_col(const Cat *c, float x0, float w0)
{
    int best = 0, best_in = 0;
    float bd = 1e9f, cx = x0 + w0 / 2;
    float w = card_w(c);
    for (int col = 0; col < c->cols && col < c->list.n; col++) {
        float x = card_x(c, col);
        int in = x < x0 + w0 && x + w > x0;
        float d = fabsf(x + w / 2 - cx);
        if (in > best_in || (in == best_in && d < bd)) { bd = d; best = col; best_in = in; }
    }
    return best;
}

static int retry_shown(const Cat *c) { return c->list.n == 0 && !c->loading && c->failed; }

static void press_button(Screen *s, int b)
{
    Cat *c = s->st;
    if (b == BTN_FOLLOW) {
        NavArg a;
        memset(&a, 0, sizeof a);
        a.item = &c->game;
        a.row = ROW_CATEGORY;
        a.start_ms = -1;
        nav_go(NAV_FOLLOW_QR, &a);
        return;
    }
    if (b == BTN_SORT) {          /* the next order; the list loads again in it, on the same tab */
        c->sort = (c->sort + 1) % TWB_SORT__N;
        reset_tab(s, c->tab);
        c->area = FA_BUTTONS;
        c->focus_first = 0;       /* the focus stays on the button: pressing again cycles on */
        return;
    }
    int t = button_tab(b);
    if (t >= 0 && t != c->tab) reset_tab(s, t);
    /* the Sort button comes and goes with the tab: keep the focus on a shown button */
    if (!button_shown(c, c->btn)) c->btn = b;
}

static int cat_key(Screen *s, const KeyEv *k)
{
    Cat *c = s->st;
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    }
    int ok_click = (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK;
    if (c->area == FA_NONE) {
        /* nothing focused yet (no card arrived): the first move focuses the first focusable, "Follow" */
        if (arrow(k) && (k->code == K_UP || k->code == K_DOWN || k->code == K_LEFT || k->code == K_RIGHT)) {
            c->area = FA_BUTTONS;
            c->btn = c->browse ? BTN_GAMES : BTN_FOLLOW;
            app_dirty();
        }
        return 1;
    }
    if (c->area == FA_BUTTONS) {
        if (arrow(k) && k->code == K_LEFT) {
            for (int b = c->btn - 1; b >= 0; b--) if (button_shown(c, b)) { c->btn = b; app_dirty(); break; }
        } else if (arrow(k) && k->code == K_RIGHT) {
            for (int b = c->btn + 1; b < n_buttons(c); b++) if (button_shown(c, b)) { c->btn = b; app_dirty(); break; }
        } else if (arrow(k) && k->code == K_DOWN) {
            ButtonSpec bs = button_spec(c, c->btn);
            if (c->list.n > 0) { focus_card(c, nearest_col(c, button_x(c, c->btn), w_button_width(&bs)), 1); app_dirty(); }
            else if (retry_shown(c)) { c->area = FA_RETRY; app_dirty(); }
        } else if (ok_click) {
            press_button(s, c->btn);
            app_dirty();
        }
        return 1;
    }
    if (c->area == FA_RETRY) {
        if (arrow(k) && k->code == K_UP) { c->area = FA_BUTTONS; app_dirty(); }
        else if (ok_click) {
            /* retry: cursor = "", attempt++ (the list is not cleared) */
            c->has_cursor = 1;
            c->list.cursor[0] = 0;
            c->seq++;
            c->failed = 0;
            more(s);
            app_dirty();
        }
        return 1;
    }
    /* grid */
    if (c->grid.idx >= c->list.n) c->grid.idx = c->list.n - 1;
    if (c->list.n <= 0) { c->area = FA_BUTTONS; app_dirty(); return 1; }
    const Item *it = &c->list.v[c->grid.idx];
    if (ok_click) { browse_open(it); return 1; }
    if ((k->code == K_OK && k->act == KA_LONG) || (k->code == K_MENU && k->act == KA_CLICK)) {
        browse_context_menu(it);
        return 1;
    }
    if (!arrow(k)) return 1;
    c->grid.n = c->list.n;
    int before = c->grid.idx;
    NavResult r = gridnav_key(&c->grid, k);
    if (r == NAVR_MOVED) {
        focus_card(c, c->grid.idx, 1);
        app_dirty();
    } else if (r == NAVR_EDGE_UP) {
        c->area = FA_BUTTONS;
        c->btn = nearest_button(c, card_x(c, before), card_w(c));
        ps_dwell_clear();
        app_dirty();
    }
    return 1;
}

static int cat_tick(Screen *s, Uint32 now)
{
    (void)now;
    Cat *c = s->st;
    /* paging: a card within the last 5 is composed (on screen) */
    if (c->has_cursor && !c->loading && c->list.n > 0) {
        float off = c->grid.vert.s.x, view = SCREEN_H - c->body_y;
        int last_row = (int)((off + view) / row_pitch(c));
        int last_visible = (last_row + 1) * c->cols - 1;
        if (last_visible >= c->list.n - 5) more(s);
    }
    return 0;
}

static void cat_draw(Screen *s)
{
    Cat *c = s->st;
    gfx_tag("category");
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    Head h;
    head_geo(c, &h);
    c->body_y = h.body_y;

    /* header: box art, title, viewers, buttons */
    char url[400];
    if (!c->browse) {
    item_pic_url(c->game.box_art[0] ? c->game.box_art : c->game.thumb, 272, 380, url, sizeof url);
    float aw = dp(54), ah = (float)lroundf(dp(54) * 380.0f / 272.0f);
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    rq.w = (int)aw;
    rq.h = (int)ah;
    rq.radius = rad(8);
    rq.group = s->gen;
    rq.visible = 1;
    img_draw(url, &rq, rectf(PAD_L, h.art_y, aw, ah), T.c.placeholder, 1);
    }

    TextStyle ts = st_title(), vs = st_viewers();
    TextBox one = { PAD_L + CONTENT_W - h.col_x, 1, TXT_LEFT };
    text_draw(c->title, &ts, &one, h.col_x, h.title_y, T.c.text);
    if (c->viewers > 0) {
        char v[96];
        TRP(v, sizeof v, P_category_viewers, c->viewers, TA_D(c->viewers));
        text_draw(v, &vs, &one, h.col_x, h.viewers_y, T.c.textMedium);
    }
    int pressed = keys_down(K_OK);
    int fb = c->area == FA_BUTTONS ? c->btn : -1;
    for (int b = 0; b < n_buttons(c); b++) {
        if (!button_shown(c, b) || b == fb) continue;
        ButtonSpec bs = button_spec(c, b);
        w_button(fid(c, 1, b), &bs, button_x(c, b), h.buttons_y, 0, 0);
    }
    if (fb >= 0) {
        ButtonSpec bs = button_spec(c, fb);
        w_button(fid(c, 1, fb), &bs, button_x(c, fb), h.buttons_y, 1, pressed);
    }

    /* body: status note over the (empty) grid */
    if (c->list.n == 0) {
        NoteKind nk;
        int show = 1;
        if (c->loading) nk = NOTE_LOADING;
        else if (c->failed) nk = NOTE_ERROR;
        else nk = NOTE_EMPTY;
        if (show)
            w_status_note(fid(c, 2, 0), nk, tr(c->tab == TAB_CLIPS ? S_category_clips_empty : S_category_empty),
                          PAD_L, h.body_y, c->area == FA_RETRY);
    } else {
        const CardOpts *o = card_opts(c);
        float off = scroller_offset(&c->grid.vert), top = h.body_y;
        float pitch = row_pitch(c);
        gfx_push_clip(rectf(0, top, SCREEN_W, SCREEN_H - top));
        int fi = c->area == FA_GRID ? c->grid.idx : -1;
        int first_row = (int)((off - dp(8)) / pitch) - 1, last_row = (int)((off + SCREEN_H - top) / pitch) + 1;
        if (first_row < 0) first_row = 0;
        for (int pass = 0; pass < 2; pass++) {
            for (int i = first_row * c->cols; i < c->list.n && i < (last_row + 1) * c->cols; i++) {
                int focused = i == fi;
                if (focused != pass) continue;
                float y = top + card_y_content(c, i) - off;
                w_card(fid(c, 3 + c->tab, i), &c->list.v[i], o, card_x(c, i), y, focused, focused && pressed);
            }
        }
        gfx_pop_clip();
    }
    gfx_tag(NULL);
}

static void cat_event(Screen *s, int ev, int a, void *data)
{
    (void)data;
    if (ev == EV_IMAGE && (unsigned)a == s->gen) app_dirty();
}

const ScreenDef category_def = {
    "category", sizeof(Cat), SCR_OPAQUE, TRANS_FADE, TRANS_FADE,
    cat_enter, cat_leave, NULL, NULL, cat_key, NULL, cat_tick, cat_draw, cat_event, NULL
};
REGISTER_SCREEN(category_def);

/* the browse page: the same page without a game, tabs Categories / Live channels */
REGISTER_ROUTE(NAV_BROWSE, browse_route, 10);
void browse_route(const struct NavArg *a)
{
    (void)a;
    Item none;
    memset(&none, 0, sizeof none);
    none.kind = IT_ACTION;
    snprintf(none.id, sizeof none.id, "browse");
    nav_push(&category_def, &none);
}

REGISTER_ROUTE(NAV_CATEGORY, category_route, 10);
void category_route(const struct NavArg *a)
{
    /* CategoryActivity finishes without a game */
    if (!a || !a->item) return;
    const Item *it = a->item;
    if (it->kind == IT_GAME ? !(it->game_id[0] || it->id[0]) : !it->game_id[0]) return;
    nav_push(&category_def, it);
}

#ifdef SHRUG_DESKTOP
/* testdrive: category_is <what> <value> - tab (all|language|clips), cards, focus (none|button:<n>|card:<i>|retry),
 * loading, failed */
REGISTER_TD("category_is", td_category_is);
int td_category_is(const char *args)
{
    char *av[3], buf[200], got[64];
    Screen *s = nav_find(&category_def);
    if (!s || td_args(args, av, 3, buf, sizeof buf) < 2) { td_fail("category_is: no category page / usage"); return 1; }
    Cat *c = s->st;
    if (!strcmp(av[0], "tab"))
        snprintf(got, sizeof got, "%s", c->tab == TAB_ALL ? "all" : c->tab == TAB_LANGUAGE ? "language" : c->tab == TAB_GAMES ? "games"
                                        : c->tab == TAB_TOP ? "top" : "clips");
    else if (!strcmp(av[0], "sort")) snprintf(got, sizeof got, "%d", c->sort);
    else if (!strcmp(av[0], "cards")) snprintf(got, sizeof got, "%d", c->list.n);
    else if (!strcmp(av[0], "loading")) snprintf(got, sizeof got, "%d", c->loading);
    else if (!strcmp(av[0], "failed")) snprintf(got, sizeof got, "%d", c->failed);
    else if (!strcmp(av[0], "cursor")) snprintf(got, sizeof got, "%d", c->has_cursor);
    else if (!strcmp(av[0], "focus")) {
        if (c->area == FA_NONE) snprintf(got, sizeof got, "none");
        else if (c->area == FA_BUTTONS) snprintf(got, sizeof got, "button:%d", c->btn);
        else if (c->area == FA_RETRY) snprintf(got, sizeof got, "retry");
        else snprintf(got, sizeof got, "card:%d", c->grid.idx);
    } else if (!strcmp(av[0], "dupes")) {
        int d = 0;
        for (int i = 0; i < c->list.n; i++)
            for (int k = 0; k < i; k++)
                d += c->tab == TAB_CLIPS ? !strcmp(c->list.v[i].id, c->list.v[k].id)
                                         : !strcmp(c->list.v[i].login, c->list.v[k].login);
        snprintf(got, sizeof got, "%d", d);
    } else { td_fail("category_is: unknown %s", av[0]); return 1; }
    if (strcmp(got, av[1])) { td_fail("category_is %s: \"%s\", expected \"%s\"", av[0], got, av[1]); return 1; }
    return 0;
}
#endif
