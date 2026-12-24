/*
 * Channel switcher (player_live.md 6; ChannelSwitcherOverlay.kt, SwitcherNav.kt, SwitcherLists.kt): Up in the picture
 * opens it over the whole screen; Up/Down step through the enabled lists (followed, same category, category in your
 * language, recently watched, top streams, top in your language; all off = followed), Down on the first list closes,
 * Left/Right move along the cards (no wrap), OK plays the card with its list as the new zapping row, Back closes.
 * The list the stream was picked from opens first, and every list starts on the playing channel, which stays in it
 * (OK on it only closes): Left/Right go on from the card it was picked from (before, the playing
 * channel was left out and every list started on its first card).
 * The channel watched before (pl_last.c) stands marked right before that start card in every list,
 * moved there from its own place or added: Up, Left, OK goes back to it on a remote without a key for it (Fire TV). As
 * the first card it would be up to 99 cards away. The zapping row handed over by another card is the plain list.
 * Every opening shows the lists of the last opening at once when they are under a minute old and made for the same
 * channel context, and refreshes them in the background (a list under 15 s old is not asked again); the followed list
 * of a first opening is taken from the zapping row when the stream came from it. A refreshed list replaces the shown
 * one only while its focus is on the first card. A list that turns out empty is skipped in the direction of the last
 * key and left out of the header. Before every opening dropped all lists and showed "Loading"
 * for one Helix request (160-450 ms on the C3).
 * The focused card is prepared in two stages like a card on a page, but later, because a stream already plays on the
 * same line: after 150 ms of rest its token (ps_prepare_token), after 600 ms its stream in the neighbour slot
 * (ps_prefetch_neighbour: master, variant, three fragments, then the bridge runs on). Paging through the cards thus
 * costs at most a token per card, not a bridge. OK on a card prepared that way starts like a zap to a prepared
 * neighbour (0.3 s on the C3); it is ready only about 600 ms + 1.1 s bridge after the focus came (estimated), an
 * earlier OK takes the in-flight way or saves the token (215 ms). Closing without OK gives the slot back to the
 * neighbour after PLAYER_PREFETCH_MS (3 s), not at once.
 *
 * pref_switcher_updown = off (ChannelSwitcherOverlay.kt stepKeys = false, the style before 1.37):
 * the header shows the title channel_switcher_title and every enabled list as a button (empty ones too, nothing is
 * skipped); the focus starts on the first button, Left/Right move along the buttons, OK opens that list, Down goes to
 * the cards and Up back to the button nearest above (Compose's 2D focus search). No count and no key hint on the right.
 *
 * Signed out the followed and recently watched lists are left out (they need the user token); all
 * lists off then keeps top streams instead of followed. The other lists come from GQL then (tw_player.c).
 *
 * Menu or a long OK on a card starts multiview with it (pl_multi.c); a note at the top right says so until that was
 * used twice (keyhints.h).
 */
#include "player_int.h"

#include "account.h"
#include "cards.h"
#include "gfx.h"
#include "media.h"
#include "jobs.h"
#include "keyhints.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "scale.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int on, loaded, empty;
    int playing;                  /* card of the playing channel, -1 = not in this list */
    int last;                     /* card of the channel watched before, -1 = none */
    int *at, n;                   /* the cards: their index in items, -1 = the channel before, not in this list */
    ItemList items;
} SwList;

#define SW_KEEP_MS 60000          /* a list of an earlier opening is shown for so long (and refreshed) */
#define SW_FRESH_MS 15000         /* ... and not even refreshed while it is this young */
#define SW_TOKEN_MS 150           /* focus rest before the card's token is fetched (stage 1) */
#define SW_DWELL_MS 600           /* ... and before its stream is prepared (stage 2, a bridge beside the playing one) */
#define SW_GIVE_BACK_MS 3000      /* after closing without OK: the neighbour is prepared again (PLAYER_PREFETCH_MS) */

/* The answer of the last request per list, unfiltered, with the context it was made for */
typedef struct {
    ItemList raw;
    Uint32 at;                    /* app_now() of the answer, 0 = none */
    char key[96];
} SwKept;

static struct {
    SwList l[TWP_LISTS];
    int cur, focus, dir;
    int moved;                    /* Left/Right moved the focus in the shown list since it was opened or changed */
    int buttons;                  /* pref_switcher_updown off: the lists are header buttons */
    int header;                   /* buttons style: the focus is on a header button (else on the cards) */
    int tab;                      /* buttons style: the list whose button has the focus */
    unsigned gen;                 /* opening generation: late answers of an earlier opening are dropped */
    Spring anim;                  /* 0 hidden .. 1 shown (fade + slide from +540 px, stiffness 400) */
    float offset_target;
    Spring scroll;
    SwKept kept[TWP_LISTS];
    char dwell_login[64];         /* the card the focus rests on, and since when */
    Uint32 dwell_at;
    int dwell_token;              /* its token was asked for */
    unsigned give_back;           /* the pending give-back to the neighbour (newest wins) */
    int prep;                     /* 1 = the switcher's card is the prepared neighbour */
    char prep_login[64];
    int has_last;                 /* last = the channel watched before, as of this opening */
    Item last;
} sw;

static const PrefId LIST_PREFS[TWP_LISTS] = {
    PREF_pref_switcher_list_followed, PREF_pref_switcher_list_same_game, PREF_pref_switcher_list_same_game_language,
    PREF_pref_switcher_list_history, PREF_pref_switcher_list_top_streams, PREF_pref_switcher_list_top_language
};

static StrId list_title(int i)
{
    static const int ids[TWP_LISTS] = {
        S_peek_tab_followed, S_switcher_tab_same_game, S_peek_tab_game_language, S_peek_tab_recent,
        S_peek_tab_top_streams, S_switcher_tab_top_language
    };
    return ids[i];
}

static int visible_list(int i) { return sw.l[i].on && !(sw.l[i].loaded && sw.l[i].empty); }
/* in the header: the step style leaves known-empty lists out, the button style shows every enabled one */
static int shown_list(int i) { return sw.buttons ? sw.l[i].on : visible_list(i); }

#define CARD_W dp(180)
#define CARD_PITCH (dp(180) + dp(16))
#define ROW_LEFT dp(48)

/* buttons style: Text 20 sp Bold with 24 dp after it, then a ShrugButton per list (13 sp, Bold when selected), 12 dp
 * apart */
static ButtonSpec tab_button(int i)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = tr(list_title(i));
    b.icon = IC_NONE;
    b.kind = BTN_PLAIN;           /* the selected list shows in accent text, not in a frame (tab_draw) */
    b.sp = 13;
    b.bold = i == sw.cur;
    return b;
}

/* One header button in the app's focus language: focused = the plain button's white fill with
 * dark text; the selected list while not focused = its label in accentLight on the plain glass, never a ring (before,
 * BTN_SELECTED drew a 2 dp accent frame, a third focus look next to the bar's pill and the cards' frame). The selected
 * label is drawn here over an empty button of the same size, scaled with the button's own focus animation, so the
 * fade-out after the focus left it lines up. */
static void tab_draw(int i, float x, float y, float w, float h, int focused)
{
    ButtonSpec b = tab_button(i);
    FocusId id = fid(&sw, 100, i);
    if (i != sw.cur || focus_lit(id, focused)) {
        w_button(id, &b, x, y, focused, 0);
        return;
    }
    const char *label = b.label;
    b.label = NULL;
    b.min_w_dp = w / dp(1);
    b.min_h_dp = h / dp(1);
    w_button(id, &b, x, y, focused, 0);
    FocusLook f = focus_fx(id, FX_BUTTON, focused, 0);   /* the same entry: reads the scale, starts nothing new */
    TextStyle ts = text_style(13, FW_BOLD);
    ts.tracking = 0.1f * 2.0f * T.s.textScale;          /* widgets.c btn_geo: labelLarge, 0.1 sp */
    TextMetrics m = text_measure(label, &ts, NULL);
    gfx_push_scale(x + w / 2, y + h / 2, f.scale);
    text_draw(label, &ts, NULL, x + (w - ceilf(m.w)) / 2, y + (h - text_line_height(&ts)) / 2, TV.c.accentLight);
    gfx_pop_scale();
}

/* buttons style: the x and width of each list's button (not shown: width 0); returns the button height */
static float tab_layout(float xs[TWP_LISTS], float ws[TWP_LISTS])
{
    TextStyle ts = text_style(20, FW_BOLD), bs = text_style(13, FW_BOLD);
    float x = ROW_LEFT + text_measure(tr(S_channel_switcher_title), &ts, NULL).w + dp(24);
    for (int i = 0; i < TWP_LISTS; i++) {
        xs[i] = x;
        ws[i] = 0;
        if (!shown_list(i)) continue;
        ButtonSpec b = tab_button(i);
        ws[i] = w_button_width(&b);
        x += ws[i] + dp(12);
    }
    float h = text_line_height(&bs) + 2 * dp(10);   /* widgets.c btn_geo: label + 10 dp padding, at least 40 dp */
    return h > dp(40) ? h : dp(40);
}

typedef struct { unsigned gen; int list; TwpCtx c; ItemList out; int ok; char key[96]; } SwJob;

/* What list i depends on besides the time: the playing channel's category, the language row, the watch history */
static void list_key(int i, const TwpCtx *c, char *out, size_t n)
{
    switch (i) {
    case 1: snprintf(out, n, "g=%s/%s", c->game_id[0] ? c->game_id : "u", c->game_id[0] ? "" : c->user_id); break;
    case 2: snprintf(out, n, "g=%s/%s;l=%s", c->game_id[0] ? c->game_id : "u", c->game_id[0] ? "" : c->user_id,
                     c->lang); break;
    case 3: snprintf(out, n, "h=%d/%s", c->nids, c->nids > 0 ? c->ids[0] : ""); break;
    case 5: snprintf(out, n, "l=%s", c->lang); break;
    default: out[0] = 0; break;
    }
}

static int is_playing(const Item *c)
{
    if (!pl.has_item) return 0;
    if (c->user_id[0] && pl.cur.user_id[0]) return !strcmp(c->user_id, pl.cur.user_id);
    return c->login[0] && !SDL_strcasecmp(c->login, pl.cur.login);
}

/* The cards of the list in their order (see the head of this file); playing = its index in items */
static void order_cards(SwList *l, int playing)
{
    int own = -1, start = playing >= 0 ? playing : 0;
    l->n = 0;
    l->playing = l->last = -1;
    free(l->at);
    l->at = malloc((size_t)(l->items.n + 1) * sizeof *l->at);
    if (!l->at) return;
    for (int i = 0; sw.has_last && i < l->items.n; i++)
        if (pl_same_channel(&l->items.v[i], &sw.last)) { own = i; break; }
    for (int i = 0; i < l->items.n; i++) {
        if (i == start && sw.has_last) { l->last = l->n; l->at[l->n++] = own; }
        if (i == own) continue;
        if (i == playing) l->playing = l->n;
        l->at[l->n++] = i;
    }
}

static const Item *card_item(const SwList *l, int c) { return l->at[c] >= 0 ? &l->items.v[l->at[c]] : &sw.last; }

/* l->items = raw, the playing channel included and remembered: the focus starts on it, so Left/Right go on from the
 * card it was picked from (before, it was left out and the focus started on the first card).
 * A list with nothing but the playing channel counts as empty. */
static void fill_list(SwList *l, const ItemList *raw)
{
    items_free(&l->items);
    memset(&l->items, 0, sizeof l->items);
    int playing = -1;
    for (int i = 0; i < raw->n; i++) {
        const Item *c = &raw->v[i];
        int me = is_playing(c);
        if (me && playing >= 0) continue;
        Item *d = items_add(&l->items);
        if (!d) continue;
        *d = *c;
        if (me) playing = l->items.n - 1;
    }
    l->loaded = 1;
    l->empty = l->items.n - (playing >= 0) == 0;
    order_cards(l, playing);
}

/* where the focus starts in list i: the playing channel, else the first card of the list */
static int start_focus(int i)
{
    const SwList *l = &sw.l[i];
    if (!l->loaded) return 0;
    return l->playing >= 0 ? l->playing : l->last == 0 && l->n > 1 ? 1 : 0;
}

/* puts the focus on the start card of the shown list and scrolls there at once */
static void focus_start(void)
{
    sw.focus = start_focus(sw.cur);
    sw.moved = 0;
    /* the start card in the middle, as far as the row reaches */
    int n = sw.l[sw.cur].n;
    float off = ROW_LEFT + sw.focus * CARD_PITCH + CARD_W / 2 - SCREEN_W / 2;
    /* in whole cards: the first card shown starts at the row's left edge instead of being cut at x = 0 (the middle
     * would put it anywhere); the focused card still lies in the left two thirds */
    off = floorf(off / CARD_PITCH) * CARD_PITCH;
    float max = ROW_LEFT + n * CARD_PITCH - dp(16) + ROW_LEFT - SCREEN_W;
    if (off > max) off = max;
    sw.offset_target = off > 0 ? off : 0;
    spring_snap(&sw.scroll, sw.offset_target);
}

static void keep(int i, const ItemList *raw, const char *key)
{
    SwKept *k = &sw.kept[i];
    items_free(&k->raw);
    memset(&k->raw, 0, sizeof k->raw);
    items_copy(&k->raw, raw);
    k->at = app_now();
    if (!k->at) k->at = 1;
    snprintf(k->key, sizeof k->key, "%s", key);
}

static void sw_run(void *ud)
{
    SwJob *j = ud;
    j->ok = twp_switcher_list(j->list, &j->c, &j->out) == 0;
}

static void step(int dir);

/* keeps the focused card in view (LazyRow bring-into-view), animated */
static void bring_into_view(void)
{
    float pitch = dp(180) + dp(16), left = dp(48);
    float fx = left + sw.focus * pitch, off = sw.offset_target;
    if (fx + dp(180) + left - off > SCREEN_W) off = fx + dp(180) + left - SCREEN_W;
    if (fx - left - off < 0) off = fx - left;
    if (off < 0) off = 0;
    if (off != sw.offset_target) { sw.offset_target = off; spring_to(&sw.scroll, off, 1500); }
}

static void sw_done(void *ud, int dropped)
{
    SwJob *j = ud;
    if (!dropped && j->ok) keep(j->list, &j->out, j->key);
    if (!dropped && j->gen == sw.gen && pl.open) {
        SwList *l = &sw.l[j->list];
        /* a list on screen with the focus beyond its first card keeps what it shows (the cards would move under the
         * focus); the refreshed answer is kept for the next opening. A failed refresh keeps the shown list. */
        int shown = l->loaded && !l->empty;
        if ((shown && !j->ok) || (shown && j->list == sw.cur && sw.moved && pl.ov == OV_SWITCHER)) {
            items_free(&j->out);
            free(j);
            return;
        }
        int was_loaded = l->loaded;
        /* the playing channel is left out */
        fill_list(l, &j->out);
        (void)was_loaded;
        if (j->list == sw.cur) {
            if (!sw.moved) focus_start();   /* a list not touched yet starts on the playing channel */
            if (l->empty && !sw.buttons) step(sw.dir ? sw.dir : 1);   /* the button style skips nothing */
        }
        app_dirty();
    }
    items_free(&j->out);
    free(j);
}

void pl_switcher_open(void)
{
    sw.gen++;
    int any = 0, signed_in = acc_signed_in();
    const Item *last = pl_last_item();
    sw.has_last = last != NULL;
    if (last) sw.last = *last;
    for (int i = 0; i < TWP_LISTS; i++) {
        items_free(&sw.l[i].items);
        free(sw.l[i].at);
        memset(&sw.l[i], 0, sizeof sw.l[i]);
        /* signed out the followed and recently watched lists are left out: Helix answers them 401 and the app has no
         * GQL way for them; the others ask GQL then (tw_player.c) */
        sw.l[i].on = pref_bool(LIST_PREFS[i]) && (signed_in || (i != 0 && i != 3));
        any |= sw.l[i].on;
    }
    if (!any) sw.l[signed_in ? 0 : 4].on = 1;   /* all off: followed stays (signed out: top streams) */
    TwpCtx ctx;
    twp_ctx(&ctx, ROW_NONE, pl.has_item ? &pl.cur : NULL);
    Uint32 now = app_now();
    int ask[TWP_LISTS];
    for (int i = 0; i < TWP_LISTS; i++) {
        ask[i] = sw.l[i].on;
        if (!sw.l[i].on) continue;
        char key[96];
        list_key(i, &ctx, key, sizeof key);
        SwKept *k = &sw.kept[i];
        Uint32 age = now - k->at;
        if (k->at && age < SW_KEEP_MS && !strcmp(k->key, key)) {
            fill_list(&sw.l[i], &k->raw);   /* shown at once, refreshed below unless it is quite new */
            ask[i] = age >= SW_FRESH_MS;
        } else if (i == 0 && pl.row == ROW_FOLLOWED_LIVE && pl.queue.n > 0) {
            fill_list(&sw.l[i], &pl.queue);   /* the zapping row is the followed list, fetched after the start */
        }
    }
    sw.cur = 0;
    while (sw.cur < TWP_LISTS && !sw.l[sw.cur].on) sw.cur++;
    /* the list the stream was picked from opens first, if it is one of the switcher's */
    static const RowType from[TWP_LISTS] = {
        ROW_FOLLOWED_LIVE, ROW_CATEGORY, ROW_CATEGORY_LANG, ROW_LIVE_HISTORY, ROW_TOP_STREAMS, ROW_LANGUAGE_STREAMS
    };
    for (int i = 0; i < TWP_LISTS; i++)
        if (sw.l[i].on && pl.row == from[i] && pl.row != ROW_NONE) { sw.cur = i; break; }
    sw.dir = 1;
    sw.buttons = !pref_bool(PREF_pref_switcher_updown);   /* read on every opening (remember in the overlay) */
    sw.header = sw.buttons;
    sw.tab = sw.cur;
    focus_start();
    spring_to(&sw.anim, 1.0f, 400);
    /* the first list shown may be known empty now: the step style starts on the next one */
    if (!sw.buttons && sw.cur < TWP_LISTS && sw.l[sw.cur].loaded && sw.l[sw.cur].empty) step(1);
    sw.dwell_login[0] = 0;
    for (int i = 0; i < TWP_LISTS; i++) {
        if (!ask[i]) continue;
        SwJob *j = calloc(1, sizeof *j);
        if (!j) continue;
        j->gen = sw.gen;
        j->list = i;
        j->c = ctx;
        list_key(i, &ctx, j->key, sizeof j->key);
        if (!jobs_submit(JP_VISIBLE, pl.gen, NULL, sw_run, sw_done, j)) free(j);
    }
}

int pl_switcher_prepares(void) { return sw.prep && pl.ov == OV_SWITCHER; }

/* The neighbour gets the slot back a while after the switcher closed: closing and opening again, or a card
 * played from it (it sets its own neighbour), do not build a bridge for nothing. Until then the switcher's card stays
 * prepared, a zap Right starts cold as without the switcher. */
static void give_back(void *ud)
{
    if ((unsigned)(uintptr_t)ud != sw.give_back || !pl.open || pl.ov == OV_SWITCHER) return;
    pl_zap_prefetch();
}

void pl_switcher_close(void)
{
    spring_to(&sw.anim, 0.0f, 400);
    sw.dwell_login[0] = 0;
    if (sw.prep) {
        sw.prep = 0;
        sw.prep_login[0] = 0;
        app_timer(SW_GIVE_BACK_MS, give_back, (void *)(uintptr_t)++sw.give_back);
    }
    app_dirty();
}

static void step(int dir)
{
    sw.dir = dir;
    for (int k = 1; k <= TWP_LISTS; k++) {
        int i = ((sw.cur + dir * k) % TWP_LISTS + TWP_LISTS) % TWP_LISTS;
        if (visible_list(i)) { sw.cur = i; break; }
    }
    focus_start();
    app_dirty();
}

static int first_visible(void)
{
    for (int i = 0; i < TWP_LISTS; i++) if (visible_list(i)) return i;
    return 0;
}

static void play_card(void)
{
    SwList *l = &sw.l[sw.cur];
    if (!l->loaded || sw.focus >= l->n) return;
    if (sw.focus == l->last) { last_channel_open(); return; }     /* as the key: with its own row */
    static const RowType rows[TWP_LISTS] = {
        ROW_FOLLOWED_LIVE, ROW_CATEGORY, ROW_CATEGORY_LANG, ROW_LIVE_HISTORY, ROW_TOP_STREAMS, ROW_LANGUAGE_STREAMS
    };
    ItemList q;
    memset(&q, 0, sizeof q);
    items_copy(&q, &l->items);
    for (int i = 0; i < q.n; i++) q.v[i].row = rows[sw.cur];
    int at = l->at[sw.focus];
    Item it = q.v[at];
    if (sw.focus == l->playing) {   /* it plays already: OK just closes */
        items_free(&q);
        pl_dismiss_overlay();
        return;
    }
    pl_dismiss_overlay();
    pl_play_item(&it, &q, at);
    items_free(&q);
}

static int multi_possible(void)
{
    const SwList *l = &sw.l[sw.cur];
    return l->loaded && sw.focus < l->n && pl.builtin == 1 && !pl.mode && media2_supported();
}

static void multi_card(void)
{
    SwList *l = &sw.l[sw.cur];
    if (!multi_possible() || sw.focus == l->playing) return;
    Item it = *card_item(l, sw.focus);
    keyhints_multi_used();
    pl_dismiss_overlay();
    pl_multi_start(&it);
}

/* buttons style: the key on the header buttons and the moves between header and cards */
static int buttons_key(const KeyEv *k)
{
    SwList *l = &sw.l[sw.cur];
    int press = k->act == KA_DOWN || k->act == KA_REPEAT;
    float xs[TWP_LISTS], ws[TWP_LISTS];
    tab_layout(xs, ws);
    switch (k->code) {
    case K_UP:
        if (press && !sw.header) {
            /* the button nearest above the focused card */
            float cx = ROW_LEFT + sw.focus * CARD_PITCH - spring_value(&sw.scroll) + CARD_W / 2, best = 1e9f;
            for (int i = 0; i < TWP_LISTS; i++) {
                if (ws[i] <= 0) continue;
                float d = fabsf(xs[i] + ws[i] / 2 - cx);
                if (d < best) { best = d; sw.tab = i; }
            }
            sw.header = 1;
            app_dirty();
        }
        return 1;
    case K_DOWN:
        if (press && sw.header && l->loaded && l->n > 0) {
            /* the card below the focused button */
            float cx = xs[sw.tab] + ws[sw.tab] / 2 + spring_value(&sw.scroll) - ROW_LEFT;
            int i = (int)floorf(cx / CARD_PITCH);
            sw.focus = i < 0 ? 0 : i >= l->n ? l->n - 1 : i;
            sw.header = 0;
            bring_into_view();
            app_dirty();
        }
        return 1;
    case K_LEFT: case K_RIGHT:
        if (!sw.header) return 0;
        if (press) {
            int d = k->code == K_LEFT ? -1 : 1;
            for (int i = sw.tab + d; i >= 0 && i < TWP_LISTS; i += d)
                if (ws[i] > 0) { sw.tab = i; app_dirty(); break; }
        }
        return 1;
    case K_OK: case K_ENTER:
        if (!sw.header) return 0;
        if (k->act == KA_CLICK && sw.tab != sw.cur) {
            sw.cur = sw.tab;
            focus_start();
            app_dirty();
        }
        return 1;
    default:
        return 0;
    }
}

int pl_switcher_key(const KeyEv *k)
{
    if (sw.buttons && k->code != K_BACK && buttons_key(k)) return 1;
    SwList *l = &sw.l[sw.cur];
    switch (k->code) {
    case K_BACK:
        if (k->act == KA_DOWN) pl_dismiss_overlay();
        return 1;
    case K_UP:
        if (k->act == KA_DOWN || k->act == KA_REPEAT) step(1);
        return 1;
    case K_DOWN:
        if (k->act == KA_DOWN || k->act == KA_REPEAT) {
            if (sw.cur == first_visible()) pl_dismiss_overlay();
            else step(-1);
        }
        return 1;
    case K_LEFT:
        if ((k->act == KA_DOWN || k->act == KA_REPEAT) && sw.focus > 0) { sw.focus--; sw.moved = 1; bring_into_view(); }
        return 1;
    case K_RIGHT:
        if ((k->act == KA_DOWN || k->act == KA_REPEAT) && sw.focus < l->n - 1) { sw.focus++; sw.moved = 1; bring_into_view(); }
        return 1;
    case K_OK: case K_ENTER:
        if (k->act == KA_CLICK) play_card();
        else if (k->act == KA_LONG) multi_card();
        return 1;
    case K_MENU:
        if (k->act == KA_DOWN) multi_card();
        return 1;
    default:
        return 0;
    }
}

static void sw_wake(void *ud) { (void)ud; }

/* The focused card: its token after SW_TOKEN_MS, its stream after SW_DWELL_MS (playstart's neighbour slot), so OK
 * starts it without token and bridge. Only live cards of the built-in live player. */
static void dwell_tick(Uint32 now)
{
    if (pl.ov != OV_SWITCHER) sw.prep = 0;   /* closed without pl_switcher_close (the player left) */
    if (pl.ov != OV_SWITCHER || pl.builtin != 1 || pl.mode || (sw.buttons && sw.header)) {
        sw.dwell_login[0] = 0;
        return;
    }
    SwList *l = &sw.l[sw.cur];
    const Item *it = l->loaded && sw.focus >= 0 && sw.focus < l->n && sw.focus != l->playing
                     ? card_item(l, sw.focus) : NULL;
    if (!it || !it->login[0] || !(it->live || it->kind == IT_STREAM)) {
        sw.dwell_login[0] = 0;
        return;
    }
    if (strcmp(sw.dwell_login, it->login) != 0) {
        snprintf(sw.dwell_login, sizeof sw.dwell_login, "%s", it->login);
        sw.dwell_at = now;
        sw.dwell_token = 0;
        app_timer(SW_TOKEN_MS + 5, sw_wake, NULL);
        app_timer(SW_DWELL_MS + 5, sw_wake, NULL);
        return;
    }
    Uint32 rest = (Uint32)(now - sw.dwell_at);
    if (rest < SW_TOKEN_MS) return;
    if (!sw.dwell_token) {
        sw.dwell_token = 1;
        if (!(sw.prep && !strcmp(sw.prep_login, it->login))) ps_prepare_token(it->login);
    }
    if (rest < SW_DWELL_MS) return;
    if (sw.prep && !strcmp(sw.prep_login, it->login)) return;
    sw.prep = 1;
    snprintf(sw.prep_login, sizeof sw.prep_login, "%s", it->login);
    ps_prefetch_neighbour(it);
}

/* "Previous channel" on its card's picture, top right (LIVE is top left), grown with the focused card */
static void last_mark(FocusId id, float x, float y, int focused)
{
    const char *s = tr(S_webos_last_channel);
    TextStyle ts = text_style(10, FW_SEMIBOLD);
    float w = ceilf(text_measure(s, &ts, NULL).w) + dp(10), pw = CARD_W;
    FocusLook f = focus_fx(id, FX_CARD, focused, 0);     /* the card's own entry: reads the scale, starts nothing */
    gfx_push_scale(x + pw / 2, y + lroundf(pw * 9 / 16) / 2.0f, f.scale);
    gfx_rrect(rectf(x + pw - dp(6) - w, y + dp(6), w, text_line_height(&ts) + dp(4)), rad(4), T.c.accent);
    text_draw(s, &ts, NULL, x + pw - dp(1) - w, y + dp(8), T.c.onAccent);
    gfx_pop_scale();
}

/* "OK hold: Multiview" (keyboard: "F1 Multiview") at the right edge, its foot at y: one key chip as in the pages' legend */
static void multi_note(float y)
{
    if (pl.ov != OV_SWITCHER || !multi_possible() || !keyhints_multi_wanted()) return;
    int kb = keys_profile() == KP_KEYBOARD;
    const char *cap = kb ? "F1" : tr(S_webos_keyhint_ok), *what = tr(kb ? S_home_multiview : S_webos_switcher_hold_multi);
    TextStyle ls = text_style(FS_NOTE, FW_MEDIUM), ks = text_style(FS_LABEL, FW_SEMIBOLD);
    float lh = text_line_height(&ls), kh = text_line_height(&ks) + 4;
    float cw = text_measure(cap, &ks, NULL).w + dp(10), lw = text_measure(what, &ls, NULL).w;
    float x = SCREEN_W - dp(48) - lw - dp(6) - cw, cy = y - (lh > kh ? lh : kh) / 2;
    gfx_tag("switcher_multi_note");
    gfx_rrect_stroke(rectf(x, cy - kh / 2, cw, kh), rad(RAD_XS), 2, TV.c.textMuted);
    text_draw(cap, &ks, NULL, x + dp(5), cy - kh / 2 + 2, TV.c.text);
    text_draw(what, &ls, NULL, x + cw + dp(6), cy - lh / 2, TV.c.textMedium);
    gfx_tag(NULL);
}

int pl_switcher_tick(Uint32 now)
{
    dwell_tick(now);
    return !spring_done(&sw.anim) || !spring_done(&sw.scroll);
}

void pl_switcher_draw(void)
{
    float a = spring_value(&sw.anim);
    if (pl.ov != OV_SWITCHER && a <= 0.01f) return;
    if (a < 0) a = 0;
    if (a > 1) a = 1;
    float slide = (1.0f - a) * (SCREEN_H / 2.0f);
    gfx_push_alpha(a);
    /* the chat panel lies under the cards' right end and its lines showed through the shade:
     * darkened to 85 % black while the switcher is open, one fill, fading with it */
    if (pl.chat_area.w > 0 && pl.chat_area.h > 0) gfx_fill(pl.chat_area, 0xD9000000u);
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.to = 1;
    sh.n = 4;
    sh.s[0] = (GradStop){ 0.0f, 0x00000000 };
    sh.s[1] = (GradStop){ 0.3f, 0xB3000000 };
    sh.s[2] = (GradStop){ 0.5f, pl_bg_a(0xE6) };
    sh.s[3] = (GradStop){ 1.0f, pl_bg_a(0xF2) };
    gfx_shade(rectf(0, slide, SCREEN_W, SCREEN_H), &sh);
    gfx_push_translate(0, slide);
    /* row */
    float row_top = SCREEN_H - dp(24) - dp(180);
    int cards_focused = pl.ov == OV_SWITCHER && !(sw.buttons && sw.header);
    SwList *l = &sw.l[sw.cur];
    TextStyle ns = text_style(14, FW_SEMIBOLD), cs = text_style(13, FW_REGULAR);
    if (!l->loaded || l->empty) {
        const char *msg = tr(!l->loaded ? S_home_loading : S_home_nobody_live);
        TextMetrics m = text_measure(msg, &cs, NULL);
        text_draw(msg, &cs, NULL, (SCREEN_W - m.w) / 2, row_top + (dp(170) - m.h) / 2, TV.c.textMuted);
    } else {
        CardOpts o;
        memset(&o, 0, sizeof o);
        o.w_dp = 180;
        o.show_info = 1;
        o.img_group = pl.gen;
        float pitch = dp(180) + dp(16), left = dp(48);
        float so = spring_value(&sw.scroll);
        gfx_push_clip(rectf(0, row_top - dp(24), SCREEN_W, dp(180) + dp(48) + dp(24)));
        for (int k = 0; k < l->n; k++) {
            int i = focus_draw_order(k, sw.focus, l->n), focused = cards_focused && i == sw.focus;
            float x = left + i * pitch - so;
            if (x > SCREEN_W || x + dp(180) < 0) continue;
            w_card(fid(&sw, sw.cur, i), card_item(l, i), &o, x, row_top, focused, 0);
            if (i == l->last) last_mark(fid(&sw, sw.cur, i), x, row_top, focused);
        }
        gfx_pop_clip();
    }
    if (sw.buttons) {
        /* header of the button style: title, then a button per enabled list (bottom 12 + 8 dp above the cards) */
        float xs[TWP_LISTS], ws[TWP_LISTS];
        float bh = tab_layout(xs, ws), by = row_top - dp(8) - dp(12) - bh;
        TextStyle ts = text_style(20, FW_BOLD);
        text_draw(tr(S_channel_switcher_title), &ts, NULL, ROW_LEFT, by + (bh - text_line_height(&ts)) / 2, TV.c.text);
        for (int i = 0; i < TWP_LISTS; i++)
            if (ws[i] > 0) tab_draw(i, xs[i], by, ws[i], bh, pl.ov == OV_SWITCHER && sw.header && i == sw.tab);
        multi_note(by - dp(10));
        gfx_pop_translate();
        gfx_pop_alpha();
        return;
    }
    /* header: the list names, the selected one underlined; right the count and the position. When both do not fit the
     * count goes first, then the names before the selected one and those after it that have no room */
    float hy = row_top - dp(8) - dp(12) - dp(6) - text_line_height(&ns);
    float w[TWP_LISTS] = { 0 }, all = -dp(22), upto = 0;
    int shown_n = 0, shown_at = 0, from = 0;
    for (int i = 0; i < TWP_LISTS; i++) {
        if (!visible_list(i)) continue;
        shown_n++;
        w[i] = text_measure(tr(list_title(i)), &ns, NULL).w + dp(22);
        all += w[i];
        if (i == sw.cur) { shown_at = shown_n; upto = all; }
    }
    char right[96], cnt[48];
    int pos = 0;
    if (l->loaded && !l->empty) {
        TRF(cnt, sizeof cnt, S_switcher_count, TA_D(l->items.n));
        pos = snprintf(right, sizeof right, "%s   ", cnt);
        if (pos >= (int)sizeof right) pos = 0;
    }
    snprintf(right + pos, sizeof right - (size_t)pos, "\xE2\x96\xB2 \xE2\x96\xBC   %d/%d", shown_at, shown_n);
    const char *rt = right;
    TextMetrics rm = text_measure(rt, &cs, NULL);
    float room = SCREEN_W - 2 * dp(48) - dp(22);
    if (pos && all > room - rm.w) rm = text_measure(rt = right + pos, &cs, NULL);
    room -= rm.w;
    while (from < sw.cur && upto > room) upto -= w[from++];
    float x = dp(48), end = x + room;
    for (int i = from; i < TWP_LISTS; i++) {
        if (w[i] <= 0) continue;
        if (i > sw.cur && x + w[i] - dp(22) > end) break;
        TextMetrics m = text_draw(tr(list_title(i)), &ns, NULL, x, hy, i == sw.cur ? TV.c.text : TV.c.textMuted);
        if (i == sw.cur) gfx_line(x, hy + m.h + dp(4), x + m.w, hy + m.h + dp(4), dp(3), 1, TV.c.accent);
        x += w[i];
    }
    text_draw(rt, &cs, NULL, SCREEN_W - dp(48) - rm.w, hy + (text_line_height(&ns) - rm.h) / 2, TV.c.textMuted);
    multi_note(hy - dp(10));
    gfx_pop_translate();
    gfx_pop_alpha();
}

#ifdef SHRUG_DESKTOP
#include "reg.h"
#include "testdrive.h"
/* "switcher_is style updown|buttons | focus header|cards | list <i> | tab <i> | card <i> | shown <n> | last <i> | note 0|1": last =
 * the card of the channel watched before, -1 = none */
REGISTER_TD("switcher_is", td_switcher_is);
int td_switcher_is(const char *td_args_)
{
    char buf[200], *argv[2], have[32];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) != 2) return 1;
    const char *w = argv[0];
    int shown = 0;
    for (int i = 0; i < TWP_LISTS; i++) shown += shown_list(i);
    if (!strcmp(w, "style")) snprintf(have, sizeof have, "%s", sw.buttons ? "buttons" : "updown");
    else if (!strcmp(w, "focus")) snprintf(have, sizeof have, "%s", sw.buttons && sw.header ? "header" : "cards");
    else if (!strcmp(w, "list")) snprintf(have, sizeof have, "%d", sw.cur);
    else if (!strcmp(w, "tab")) snprintf(have, sizeof have, "%d", sw.tab);
    else if (!strcmp(w, "card")) snprintf(have, sizeof have, "%d", sw.focus);
    else if (!strcmp(w, "shown")) snprintf(have, sizeof have, "%d", shown);
    else if (!strcmp(w, "last")) snprintf(have, sizeof have, "%d", sw.l[sw.cur].loaded ? sw.l[sw.cur].last : -1);
    else if (!strcmp(w, "note")) snprintf(have, sizeof have, "%d", pl.ov == OV_SWITCHER && multi_possible() && keyhints_multi_wanted());
    else return 1;
    if (strcmp(have, argv[1])) td_fail("switcher_is %s: \"%s\", expected \"%s\"", w, have, argv[1]);
    else td_log("switcher_is %s %s ok", w, have);
    return 0;
}
#endif
