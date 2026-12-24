/*
 * A titled row of cards (cards.h CardRow; home.md 3.4, browse.md 0.4, theme.md 4.5-4.6). Android: HomeScreen.kt
 * CardRow L341-L360, SearchActivity.kt L193-L197, ChannelActivity.kt L290 - all the same shape:
 *   Column(spacedBy 10 dp) { Text(title, 14 sp Bold, text); LazyRow(focusEdgeLeft, spacedBy 14 dp,
 *                                                             contentPadding(start = 12 dp, end = 48 dp)) }
 * inside a list that starts 80 dp from the left screen edge. In px: title at x 160, cards 20 px below the title's line
 * box, first card at x 160, 28 px apart; the strip's viewport runs from x 136 (12 dp of focus room, Widgets.kt
 * focusEdgeLeft) to the right screen edge and clips there, so a grown first card is not cut. A page that starts its
 * rows elsewhere pushes a gfx translate around w_cardrow.
 * The focused card is drawn last (it grows over its neighbours). Dimmed cards that are not focused share one group
 * layer per row (they never overlap each other), so a row costs 2 target switches, not 2 per card.
 * Scrolled, the card cut at the strip's left edge (next to the icon rail) fades out under a gradient in the page
 * background instead of ending in a hard stripe (H4): one baked, cached shade per row, as wide as
 * the scroll offset up to 120 dp, drawn before the focused card, in the colour the page has at this place
 * (gfx_page_fade; on Ocean, Nord and Sunset the plain background was a dark patch). A row of streams
 * only shows no LIVE badges (H5): the badge says something only next to cards that are not live.
 */
#include "cards.h"
#include "gfx.h"
#include "text.h"
#include "theme.h"

#include <string.h>

/* v1 append requested in docs/arch/archive/cr_P11.md 1 (declared here until cards.h has them) */
int   card_dimmed(const Item *it, const CardOpts *o);
float w_cardrow_item_x(const CardRow *r, int i, float *w);
void  w_cardrow_focus(const CardRow *r, int i);
/* cards.c */
void  card_draw_body(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed);
Rectf card_bounds(const Item *it, const CardOpts *o, float x, float y, int focused);
int   card_grown(FocusId id, int focused, int pressed);

#define DIM_ALPHA 0.4f

static float row_x(void) { return dp(80); }        /* LazyColumn padding(start = 80.dp) */
static float edge(void) { return dp(12); }         /* FocusBorder */
static float gap(void) { return dp(14); }          /* Arrangement.spacedBy(14.dp) */
static float end_pad(void) { return dp(48); }      /* contentPadding(end = 48.dp) */
static float fade_max(void) { return dp(120); }    /* H4: widest left-edge fade */

static TextStyle title_style(void) { return text_style(14, FW_BOLD); }

static float title_block(const CardRow *r)
{
    if (!r->title) return 0;
    TextStyle ts = title_style();
    return text_line_height(&ts) + dp(10);
}

float w_cardrow_item_x(const CardRow *r, int i, float *w)
{
    float x = 0;
    if (w) *w = 0;
    if (!r || i < 0 || i >= r->n) return 0;
    for (int k = 0; k < i; k++) x += w_card_size(&r->items[k], &r->opts, NULL, NULL) + gap();
    if (w) *w = w_card_size(&r->items[i], &r->opts, NULL, NULL);
    return x;
}

/* Strip geometry for the scroller: viewport = from x 136 to the screen edge, content = 12 dp + cards + gaps + 48 dp;
 * card i's position in it is 12 dp + its x. TV bring-into-view puts it at the pivot 0.3 (scroll.h). */
void w_cardrow_focus(const CardRow *r, int i)
{
    if (!r || !r->sc || i < 0 || i >= r->n) return;
    float w, x = w_cardrow_item_x(r, i, &w), last_w;
    float last = w_cardrow_item_x(r, r->n - 1, &last_w);
    r->sc->viewport = SCREEN_W - (row_x() - edge());
    r->sc->content = edge() + last + last_w + end_pad();
    scroller_focus(r->sc, edge() + x, w, PIVOT_DEFAULT);
}

float w_cardrow_height(const CardRow *r)
{
    float h = 0;
    for (int i = 0; r && i < r->n; i++) {
        float ht;
        w_card_size(&r->items[i], &r->opts, NULL, &ht);
        if (ht > h) h = ht;
    }
    return r ? title_block(r) + h : 0;
}

/* A row's focus ids: stable while the screen keeps the row's scroller (or title) and the card's index. */
static int row_key(const CardRow *r)
{
    if (r->sc) return (int)(intptr_t)r->sc;
    unsigned h = 2166136261u;
    for (const char *p = r->title ? r->title : ""; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
    return (int)h;
}

/* On screen, with room for a grown, framed, glowing card */
static int visible(float x, float w, float left)
{
    float grow = dp(48);
    return x + w >= left - grow && x <= SCREEN_W + grow;
}

float w_cardrow(const void *scope, const CardRow *r, float y, int row_focused)
{
    if (!r) return 0;
    float x0 = row_x(), strip_y = y + title_block(r);
    if (r->title) {
        TextStyle ts = title_style();
        text_draw(r->title, &ts, NULL, x0, y, T.c.text);
    }
    float h = w_cardrow_height(r) - title_block(r);
    if (r->n <= 0) return title_block(r) + h;

    float off = r->sc ? scroller_offset(r->sc) : 0;
    float left = x0 - edge();
    int fi = row_focused && r->focus >= 0 && r->focus < r->n ? r->focus : -1;
    int key = row_key(r);

    /* H5: the LIVE badge only in a row that mixes streams with other cards */
    CardRow rr = *r;
    {
        int live = 0, other = 0;
        for (int i = 0; i < r->n && !(live && other); i++) {
            if (r->items[i].kind == IT_STREAM) live = 1;
            else other = 1;
        }
        if (!other) rr.opts.hide_badge = 1;
    }
    r = &rr;

    /* LazyRow clips its viewport horizontally only (clipScrollableContainer leaves room across the scroll axis) */
    gfx_push_clip(rectf(left, -SCREEN_H, SCREEN_W - left, 3 * SCREEN_H));

    /* pass 0: dimmed cards that are not focused, in one layer over their union; pass 1: the others; pass 2: the
     * focused card (w_card gives it its own layer when it is dimmed) */
    Rectf u = rectf(0, 0, 0, 0);
    int any = 0;
    for (int pass = 0; pass < 3; pass++) {
        int layered = 0;
        if (pass == 0) {
            /* union of the dimmed, visible, unfocused cards */
            float x = x0 - off;
            for (int i = 0; i < r->n; i++) {
                const Item *it = &r->items[i];
                float w = w_card_size(it, &r->opts, NULL, NULL);
                float cx = x;
                x += w + gap();
                if (i == fi || !visible(cx, w, left) || !card_dimmed(it, &r->opts)) continue;
                Rectf b = card_bounds(it, &r->opts, cx, strip_y, card_grown(fid(scope, key, i), 0, 0));
                if (!any) u = b;
                else {
                    float x1 = SHRUG_MAX(u.x + u.w, b.x + b.w), y1 = SHRUG_MAX(u.y + u.h, b.y + b.h);
                    u.x = SHRUG_MIN(u.x, b.x); u.y = SHRUG_MIN(u.y, b.y);
                    u.w = x1 - u.x; u.h = y1 - u.y;
                }
                any = 1;
            }
            if (!any) continue;
            layered = gfx_layer_begin(u);
            if (!layered) gfx_push_alpha(DIM_ALPHA);
        }
        float x = x0 - off;
        for (int i = 0; i < r->n; i++) {
            const Item *it = &r->items[i];
            float w = w_card_size(it, &r->opts, NULL, NULL);
            float cx = x;
            x += w + gap();
            if (!visible(cx, w, left)) continue;
            int focused = i == fi, dim = card_dimmed(it, &r->opts);
            if (!(focused ? pass == 2 : dim ? pass == 0 : pass == 1)) continue;
            FocusId id = fid(scope, key, i);
            if (focused) w_card(id, it, &r->opts, cx, strip_y, 1, r->pressed);   /* shrinks on OK down (#409) */
            else card_draw_body(id, it, &r->opts, cx, strip_y, 0, 0);
        }
        if (pass == 1 && off > 0.5f) {
            /* H4: the cut card fades into the page under the rail; the focused card (pass 2) stays on top */
            float fw = off < fade_max() ? off : fade_max();
            Shade sh;
            memset(&sh, 0, sizeof sh);
            sh.horizontal = 1;
            sh.from = 0;
            sh.to = 1;
            sh.n = 3;
            sh.s[0].pos = 0;    sh.s[0].c = 0xFF000000u;
            sh.s[1].pos = 0.4f; sh.s[1].c = argb_fade(0xFF000000u, 0.75f);
            sh.s[2].pos = 1;    sh.s[2].c = 0x00000000u;
            gfx_page_fade(rectf(left, strip_y - dp(12), fw, h + dp(24)), &sh);
        }
        if (pass == 0) {
            if (!layered) gfx_pop_alpha();
            gfx_layer_end(DIM_ALPHA, 1.0f);
        }
    }
    /* the first card past each edge in a warm pass: its texts are ready before it scrolls in */
    {
        float x = x0 - off;
        int before = -1, after = -1;
        float bx = 0, ax = 0;
        for (int i = 0; i < r->n; i++) {
            float w = w_card_size(&r->items[i], &r->opts, NULL, NULL);
            if (visible(x, w, left)) { x += w + gap(); continue; }
            if (x < left) { before = i; bx = x; }
            else { after = i; ax = x; break; }
            x += w + gap();
        }
        gfx_warm_begin();
        if (before >= 0) card_draw_body(fid(scope, key, before), &r->items[before], &r->opts, bx, strip_y, 0, 0);
        if (after >= 0) card_draw_body(fid(scope, key, after), &r->items[after], &r->opts, ax, strip_y, 0, 0);
        gfx_warm_end();
    }
    gfx_pop_clip();
    return title_block(r) + h;
}
