/*
 * Clips layout FINE "Grid with menus" (P24; browse-11; Android ui/tv/clips/ClipsFineScreen.kt; browse.md 4.4).
 * Page background of the theme, padding start 64 / top 26 / end 40 dp. Header: "Clips" 26 sp ExtraBold and "%d clips",
 * then the choice menus with labels (period, channels, category when the pool has categories, sort) in the width
 * left over (the last one shortens its value). Grid of 4 ClipCards, 18 dp apart, content padding 10/48/4/4 dp.
 */
#include "clips_page.h"

#include "app.h"
#include "gfx.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD_L 128.0f
#define PAD_T 52.0f
#define RIGHT 1840.0f                 /* 1920 - 40 dp */
#define CONTENT_W (RIGHT - PAD_L)     /* 1712 */
#define COLS 4
#define GAP 36.0f                     /* 18 dp */
#define GRID_PAD_T 20.0f
#define GRID_PAD_B 96.0f
#define GRID_PAD_S 8.0f

static float col_w(void) { return (CONTENT_W - 2 * GRID_PAD_S - (COLS - 1) * GAP) / COLS; }   /* 397 */
static float pic_h(void) { return floorf(col_w() * 9.0f / 16.0f + 0.5f); }

/* the title block: "Clips" and, when there are clips, the count */
static float title_w(const ClipsPage *P, float *count_x)
{
    TextStyle t = text_style(26, FW_EXTRABOLD);
    float w = ceilf(text_measure(tr(S_clips_title_short), &t, NULL).w);
    *count_x = PAD_L + w + dp(10);
    if (P->n_shown > 0) {
        char c[64];
        TRF(c, sizeof c, S_clips_count, TA_D(P->n_shown));
        TextStyle cs = text_style(12, FW_REGULAR);
        w += dp(10) + ceilf(text_measure(c, &cs, NULL).w);
    }
    return w;
}

static float head_h(void)
{
    TextStyle t = text_style(26, FW_EXTRABOLD);
    float th = text_line_height(&t);
    return th > CU_BTN_H ? th : CU_BTN_H;
}

static float body_top(void) { return PAD_T + head_h() + dp(14); }

static int head_items(const ClipsPage *P, HItem *h)
{
    int kinds[4], nk = 0;
    kinds[nk++] = MK_PERIOD;
    kinds[nk++] = MK_SOURCE;
    if (P->n_cats > 0) kinds[nk++] = MK_CATEGORY;
    kinds[nk++] = MK_SORT;
    float cx;
    float tw = title_w(P, &cx);
    float room = CONTENT_W - tw - dp(16);
    float w[4], total = 0;
    for (int i = 0; i < nk; i++) {
        float left = room - total - (i > 0 ? dp(8) : 0);
        w[i] = cu_menu_width(P, kinds[i], 1, left > 0 ? left : 1);
        total += w[i] + (i > 0 ? dp(8) : 0);
    }
    float x = RIGHT - total, y = PAD_T + (head_h() - CU_BTN_H) / 2;
    for (int i = 0; i < nk; i++) {
        h[i].type = H_MENU;
        h[i].idx = kinds[i];
        h[i].labelled = 1;
        h[i].x = x;
        h[i].y = y;
        h[i].w = w[i];
        h[i].h = CU_BTN_H;
        x += w[i] + dp(8);
    }
    return nk;
}

/* ---- the grid ---- */

static float card_h(const ClipsPage *P, const Item *it)
{
    (void)P;
    float th = cu_text(it->title, 10, FW_BOLD, 13, col_w() - dp(2), 2, 0, 0, 0, 0);
    TextStyle ls = text_style(9, FW_REGULAR);
    float lh = text_line_height(&ls), line = lh > dp(16) ? lh : dp(16);
    return pic_h() + dp(6) + th + dp(4) + line;
}

static void fine_list_changed(ClipsPage *P)
{
    int vis = cp_visible(P);
    int rows = (vis + COLS - 1) / COLS;
    float *ny = realloc(P->fine.row_y, sizeof *ny * (size_t)(rows ? rows : 1));
    if (ny) P->fine.row_y = ny;
    float *nh = realloc(P->fine.row_h, sizeof *nh * (size_t)(rows ? rows : 1));
    if (nh) P->fine.row_h = nh;
    if (!ny || !nh) { P->fine.n_rows = 0; return; }
    float y = GRID_PAD_T;
    for (int r = 0; r < rows; r++) {
        float h = 0;
        for (int c = 0; c < COLS && r * COLS + c < vis; c++) {
            float ch = card_h(P, cp_shown(P, r * COLS + c));
            if (ch > h) h = ch;
        }
        P->fine.row_y[r] = y;
        P->fine.row_h[r] = h;
        y += h + GAP;
    }
    P->fine.n_rows = rows;
    P->fine.grid.n = vis;
    P->fine.grid.cols = COLS;
    if (P->fine.grid.idx >= vis) P->fine.grid.idx = vis > 0 ? vis - 1 : 0;
    Scroller *sc = &P->fine.grid.vert;
    sc->viewport = SCREEN_H - body_top();
    sc->content = (rows ? y - GAP : GRID_PAD_T) + GRID_PAD_B;
    if (P->zone == Z_BODY && vis == 0) P->zone = Z_HEAD;
}

static void scroll_to(ClipsPage *P)
{
    int r = P->fine.grid.idx / COLS;
    if (r < P->fine.n_rows) scroller_focus(&P->fine.grid.vert, P->fine.row_y[r], P->fine.row_h[r], PIVOT_DEFAULT);
}

/* the last item a LazyVerticalGrid has composed: the end of the rows in the viewport at the scroll target */
static void watch(ClipsPage *P)
{
    float top = P->fine.grid.vert.s.target, bottom = top + P->fine.grid.vert.viewport;
    int last = 0;
    for (int r = 0; r < P->fine.n_rows; r++)
        if (P->fine.row_y[r] < bottom) last = r * COLS + COLS - 1;
    int vis = cp_visible(P);
    if (last >= vis) last = vis - 1;
    if (last >= 0) cp_watch(P, last);
}

static void fine_reset(ClipsPage *P)
{
    memset(&P->fine.grid, 0, sizeof P->fine.grid);
    P->fine.n_rows = 0;
}

static void fine_focus_first(ClipsPage *P)
{
    if (cp_visible(P) <= 0) return;
    P->zone = Z_BODY;
    P->fine.grid.idx = 0;
    scroll_to(P);
    watch(P);
}

static float card_x(int i) { return PAD_L + GRID_PAD_S + (i % COLS) * (col_w() + GAP); }

static int fine_key(ClipsPage *P, const KeyEv *k)
{
    HItem h[HEAD_MAX];
    int nh = head_items(P, h);
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (P->zone == Z_HEAD) {
        if (k->code == K_DOWN && moving) {
            int vis = cp_visible(P);
            if (vis > 0) {
                int i = cu_head_find(P, h, nh);
                float cx = i >= 0 ? h[i].x + h[i].w / 2 : PAD_L;
                /* the nearest card of the first row on screen */
                float top = P->fine.grid.vert.s.target;
                int r0 = 0;
                while (r0 + 1 < P->fine.n_rows && P->fine.row_y[r0] + P->fine.row_h[r0] < top) r0++;
                int best = r0 * COLS;
                float bd = 1e9f;
                for (int c = 0; c < COLS && r0 * COLS + c < vis; c++) {
                    float d = fabsf(card_x(c) + col_w() / 2 - cx);
                    if (d < bd) { bd = d; best = r0 * COLS + c; }
                }
                P->zone = Z_BODY;
                P->fine.grid.idx = best;
                scroll_to(P);
                watch(P);
            } else if (P->failed && !P->loading) {
                P->zone = Z_RETRY;
            }
            return 1;
        }
        return cu_head_key(P, h, nh, k);
    }
    if (P->zone == Z_RETRY) {
        if (k->code == K_UP && moving && nh > 0) cu_head_focus(P, &h[0]);
        return 1;
    }
    if (P->zone != Z_BODY) return 0;
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        cp_play_shown_from(P, P->fine.grid.idx, 1);                 /* queue = the whole list as shown */
        return 1;
    }
    NavResult r = gridnav_key(&P->fine.grid, k);
    if (r == NAVR_MOVED) {
        scroll_to(P);
        watch(P);
        return 1;
    }
    if (r == NAVR_EDGE_UP && nh > 0) {
        int i = cu_head_nearest(h, nh, card_x(P->fine.grid.idx) + col_w() / 2);
        cu_head_focus(P, &h[i]);
        return 1;
    }
    return r != NAVR_NONE;
}

static const Item *fine_focused_item(const ClipsPage *P)
{
    if (P->zone != Z_BODY || P->fine.grid.idx >= cp_visible(P)) return NULL;
    return cp_shown(P, P->fine.grid.idx);
}

/* ClipCard (ClipsCommon.kt L232-L241): tile with rank, two-line title, channel line; 0.4 when seen and dimmed */
static void card(ClipsPage *P, int i, float x, float y, int focused)
{
    const Item *it = cp_shown(P, i);
    float w = col_w(), ph = pic_h();
    int layered;
    cu_dim_begin(rectf(x - 24, y - 24, w + 48, P->fine.row_h[i / COLS] + 48), it->dimmed, &layered);
    cu_tile(P, fid(P, 'g', i), it, rectf(x, y, w, ph), rad(10), cp_ranked(P) ? i + 1 : 0, 0, 1, focused);
    float ty = y + ph + dp(6);
    float th = cu_text(it->title, 10, FW_BOLD, 13, w - dp(2), 2, x + dp(2), ty, T.c.text, 1);
    cu_channel_line(P, it, x + dp(2), ty + th + dp(4), dp(16), 9, "", w - dp(2), T.c.textMuted);
    cu_dim_end(it->dimmed, layered);
}

static void fine_draw(ClipsPage *P)
{
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    /* header */
    float cx;
    title_w(P, &cx);
    TextStyle t = text_style(26, FW_EXTRABOLD);
    float hh = head_h(), th = text_line_height(&t), ty = PAD_T + (hh - th) / 2;
    text_draw(tr(S_clips_title_short), &t, NULL, PAD_L, ty, T.c.text);
    if (P->n_shown > 0) {
        char c[64];
        TRF(c, sizeof c, S_clips_count, TA_D(P->n_shown));
        TextStyle cs = text_style(12, FW_REGULAR);
        text_draw(c, &cs, NULL, cx, ty + th - dp(4) - text_line_height(&cs), T.c.textMuted);   /* bottom-aligned */
    }
    HItem h[HEAD_MAX];
    int nh = head_items(P, h);

    /* body */
    float top = body_top();
    cu_note(P, PAD_L, top, CONTENT_W);
    int vis = cp_visible(P);
    if (vis > 0 && P->fine.n_rows > 0) {
        float off = scroller_offset(&P->fine.grid.vert);
        gfx_push_clip(rectf(0, top, SCREEN_W, SCREEN_H - top));
        int f = P->zone == Z_BODY && !P->menu_open ? P->fine.grid.idx : -1;
        for (int r = 0; r < P->fine.n_rows; r++) {
            float y = top + P->fine.row_y[r] - off;
            if (y > SCREEN_H || y + P->fine.row_h[r] < top - 40) continue;
            for (int c = 0; c < COLS; c++) {
                int i = r * COLS + c;
                if (i >= vis || i == f) continue;
                card(P, i, card_x(i), y, 0);
            }
        }
        if (f >= 0 && f < vis) card(P, f, card_x(f), top + P->fine.row_y[f / COLS] - off, 1);   /* focused last */
        gfx_pop_clip();
    }
    cu_head_draw(P, h, nh);
}

const ClipsLayoutOps clips_fine_ops = { fine_reset, fine_list_changed, fine_focus_first, fine_key, fine_focused_item,
                                        fine_draw };
