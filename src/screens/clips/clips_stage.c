/*
 * Clips layout STAGE "Stage with rows" (P24; browse-12; Android ui/tv/clips/ClipsStageScreen.kt; browse.md 4.5).
 * Solid background; the focused clip (else the first) as a 680 x 382 dp backdrop top right, faded into the page to
 * the left and the bottom; header "CLIPS" + the 5 period chips, the source and sort menus (value only); an info block
 * (rank, length, views, age, title, channel, hint); rows: Top 10 with outlined numbers, new since yesterday, short ones,
 * the 3 biggest categories, all clips (with paging). OK plays the clip and then the rest of its row.
 */
#include "clips_page.h"

#include "app.h"
#include "cards.h"
#include "clock.h"
#include "gfx.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define X0 160.0f                     /* Android 56 dp; 160 px make room for home's icon rail */
#define RIGHT (SCREEN_W - 80.0f)      /* 1840 on the TV */
#define HEAD_Y 44.0f
#define INFO_W 800.0f
#define INFO_H 300.0f
#define TILE_W 300.0f
#define ROW_GAP 28.0f                 /* 14 dp */
#define LIST_PAD_B 120.0f

enum { SR_TOP, SR_NEW, SR_SHORT, SR_GAME, SR_ALL };

static float tile_h(void) { return floorf(TILE_W * 9.0f / 16.0f + 0.5f); }
static float info_y(void) { return HEAD_Y + CU_BTN_H + 44.0f; }
static float rows_y(void) { return info_y() + INFO_H; }

/* the title block of every layout (cu_title_draw); the count only when the chips still end before the menus */
static void title_sub(const ClipsPage *P, char *c, size_t n)
{
    c[0] = 0;
    if (P->n_shown <= 0) return;
    TRF(c, n, S_clips_count, TA_D(P->n_shown));
    float chips = 0;
    for (int p = 0; p < CP__N; p++) chips += cu_chip_width(P, p) + dp(4);
    float menus = cu_menu_width(P, MK_SOURCE, 0, 0) + dp(8) + cu_menu_width(P, MK_SORT, 0, 0);
    if (X0 + cu_title_width(tr(S_clips_title_short), c) + dp(16) + chips + dp(12) > RIGHT - menus) c[0] = 0;
}

static int head_items(const ClipsPage *P, HItem *h)
{
    char c[64];
    title_sub(P, c, sizeof c);
    float x = X0 + cu_title_width(tr(S_clips_title_short), c) + dp(16);
    int n = 0;
    for (int p = 0; p < CP__N; p++) {
        h[n].type = H_CHIP;
        h[n].idx = p;
        h[n].labelled = 0;
        h[n].x = x;
        h[n].y = HEAD_Y;
        h[n].w = cu_chip_width(P, p);
        h[n].h = CU_BTN_H;
        x += h[n].w + dp(4);
        n++;
    }
    float w1 = cu_menu_width(P, MK_SOURCE, 0, 0), w2 = cu_menu_width(P, MK_SORT, 0, 0);
    float mx = RIGHT - w1 - dp(8) - w2;
    int kinds[2] = { MK_SOURCE, MK_SORT };
    float ws[2] = { w1, w2 };
    for (int i = 0; i < 2; i++) {
        h[n].type = H_MENU;
        h[n].idx = kinds[i];
        h[n].labelled = 0;
        h[n].x = mx;
        h[n].y = HEAD_Y;
        h[n].w = ws[i];
        h[n].h = CU_BTN_H;
        mx += ws[i] + dp(8);
        n++;
    }
    return n;
}

/* ---- rows ---- */

static int row_len(int r, void *ud)
{
    ClipsPage *P = ud;
    return r < P->stage.n_rows ? P->stage.rows[r].n : 0;
}

static int row_item(const ClipsPage *P, int r, int c)   /* index into shown */
{
    const StageRow *row = &P->stage.rows[r];
    return row->key == SR_ALL ? c : row->idx[c];
}

static float num_w(int i)
{
    char s[8];
    snprintf(s, sizeof s, "%d", i + 1);
    TextStyle t = text_style(74, FW_EXTRABOLD);
    return ceilf(text_measure(s, &t, NULL).w);
}

static float item_x(const ClipsPage *P, int r, int c, float *tile_x)   /* left of item c in its lane (lane start 0) */
{
    const StageRow *row = &P->stage.rows[r];
    if (!row->numbered) {                                             /* plain items: 300 px, 12 dp apart */
        *tile_x = c * (TILE_W + dp(12));
        return *tile_x;
    }
    float x = 0;                                                      /* at most 10 numbered items */
    for (int k = 0; k < c; k++) x += num_w(k) + TILE_W + dp(4);
    *tile_x = x + num_w(c);
    return x;
}

static float lane_end(const ClipsPage *P, int r)                     /* right edge of the last item */
{
    int len = P->stage.rows[r].n;
    float tx;
    if (len <= 0) return 0;
    item_x(P, r, len - 1, &tx);
    return tx + TILE_W;
}

/* The number's Text is as tall as Inter's natural line box at 74 sp (179 px), taller than the 169 px tile (ref 43: the
 * tiles of "Top 10" sit 10 px lower than title + spacing + padding), even with lineHeight 60 sp. */
static float num_box_h(void)
{
    TextStyle t = text_style(74, FW_EXTRABOLD);
    return text_line_height(&t);
}

static float lane_h(const StageRow *row)
{
    if (row->numbered) return num_box_h() > tile_h() ? num_box_h() : tile_h();
    TextStyle t = text_style(9, FW_BOLD);
    return tile_h() + dp(5) + text_line_height(&t);
}

static float title_h(void)
{
    TextStyle t = text_style(13, FW_EXTRABOLD);
    return text_line_height(&t);
}

static float row_h(const StageRow *row) { return title_h() + dp(8) + dp(6) + lane_h(row) + dp(6); }

static float row_top(const ClipsPage *P, int r)
{
    float y = 0;
    for (int k = 0; k < r; k++) y += row_h(&P->stage.rows[k]) + ROW_GAP;
    return y;
}

static void add_row(ClipsPage *P, int key, const char *title, int numbered)
{
    if (P->stage.n_rows >= STAGE_MAX_ROWS) return;
    StageRow *r = &P->stage.rows[P->stage.n_rows++];
    memset(r, 0, sizeof *r);
    r->key = key;
    r->title = title;
    r->numbered = numbered;
}

static int by_newest(const void *a, const void *b, void *ud)
{
    const ClipsPage *P = ud;
    int64_t x = cp_shown(P, *(const int *)a)->published_ms, y = cp_shown(P, *(const int *)b)->published_ms;
    if (x != y) return x > y ? -1 : 1;
    return *(const int *)a - *(const int *)b;
}

static void stage_list_changed(ClipsPage *P)
{
    P->stage.n_rows = 0;
    if (P->n_shown > 0) {
        static char sort_title[96];
        static const StrId sorts[CO__N] = { S_clips_sort_views, S_clips_sort_relative, S_clips_sort_newest,
                                            S_clips_sort_shortest };
        snprintf(sort_title, sizeof sort_title, "%s", tr(sorts[P->set.sort]));
        add_row(P, SR_TOP, cp_ranked(P) ? tr(S_clips_row_top) : sort_title, 1);
        StageRow *r = &P->stage.rows[P->stage.n_rows - 1];
        for (int i = 0; i < P->n_shown && r->n < 10; i++) r->idx[r->n++] = i;
        /* new since yesterday: newest first, at most 15, only with 2 or more */
        int64_t day = wall_ms() - 86400000LL;
        int tmp[2000], nt = 0;
        for (int i = 0; i < P->n_shown && nt < 2000; i++)
            if (cp_shown(P, i)->published_ms > day) tmp[nt++] = i;
        for (int i = 1; i < nt; i++) {                                /* stable insertion sort, newest first */
            int x = tmp[i], j = i - 1;
            while (j >= 0 && by_newest(&tmp[j], &x, P) > 0) { tmp[j + 1] = tmp[j]; j--; }
            tmp[j + 1] = x;
        }
        if (nt >= 2) {
            add_row(P, SR_NEW, tr(S_clips_row_new), 0);
            r = &P->stage.rows[P->stage.n_rows - 1];
            for (int i = 0; i < nt && r->n < 15; i++) r->idx[r->n++] = tmp[i];
        }
        nt = 0;
        for (int i = 0; i < P->n_shown && nt < 15; i++) {
            int d = cp_shown(P, i)->duration_s;
            if (d >= 1 && d <= 20) tmp[nt++] = i;
        }
        if (nt >= 2) {
            add_row(P, SR_SHORT, tr(S_clips_row_short), 0);
            r = &P->stage.rows[P->stage.n_rows - 1];
            for (int i = 0; i < nt; i++) r->idx[r->n++] = tmp[i];
        }
        if (!P->game_filter[0]) {
            for (int c = 0; c < P->n_cats && c < 3; c++) {
                nt = 0;
                for (int i = 0; i < P->n_shown && nt < 15; i++)
                    if (!strcmp(cp_shown(P, i)->game_id, P->cats[c].id)) tmp[nt++] = i;
                if (nt < 2) continue;
                add_row(P, SR_GAME + 0, P->cats[c].name, 0);
                r = &P->stage.rows[P->stage.n_rows - 1];
                for (int i = 0; i < nt; i++) r->idx[r->n++] = tmp[i];
            }
        }
        add_row(P, SR_ALL, tr(S_clips_row_all), 0);
        P->stage.rows[P->stage.n_rows - 1].n = cp_visible(P);
        P->stage.rows[P->stage.n_rows - 1].watched = 1;
    }
    RowsNav *n = &P->stage.nav;
    n->n_rows = P->stage.n_rows;
    for (int r = 0; r < n->n_rows; r++) {
        int len = P->stage.rows[r].n;
        if (n->col[r] >= len) n->col[r] = len > 0 ? len - 1 : 0;
        n->horiz[r].viewport = SCREEN_W;                             /* LazyRow over the whole width, padding 56/40 dp */
        n->horiz[r].content = X0 + lane_end(P, r) + dp(40);
    }
    if (n->row >= n->n_rows) n->row = n->n_rows > 0 ? n->n_rows - 1 : 0;
    Scroller *v = &P->stage.vert;
    v->viewport = SCREEN_H - rows_y();
    v->content = P->stage.n_rows ? row_top(P, P->stage.n_rows) - ROW_GAP + LIST_PAD_B : 0;
    if (P->zone == Z_BODY && P->n_shown == 0) P->zone = Z_HEAD;
}

static void stage_reset(ClipsPage *P)
{
    memset(&P->stage, 0, sizeof P->stage);
}

static const Item *focused_clip(const ClipsPage *P)
{
    if (P->zone != Z_BODY) return NULL;
    const RowsNav *n = &P->stage.nav;
    if (n->row >= P->stage.n_rows || n->col[n->row] >= P->stage.rows[n->row].n) return NULL;
    return cp_shown(P, row_item(P, n->row, n->col[n->row]));
}

static void on_focus(ClipsPage *P)
{
    const Item *it = focused_clip(P);
    if (it) snprintf(P->stage.hero, sizeof P->stage.hero, "%s", it->id);   /* onFocus: the hero */
    RowsNav *n = &P->stage.nav;
    int r = n->row, c = n->col[r];
    float tx;
    float ix = item_x(P, r, c, &tx);
    scroller_focus(&n->horiz[r], X0 + ix, tx - ix + TILE_W, PIVOT_DEFAULT);
    scroller_focus(&P->stage.vert, row_top(P, r), row_h(&P->stage.rows[r]), PIVOT_DEFAULT);
    const StageRow *row = &P->stage.rows[r];
    if (row->watched) {
        /* composed: the items up to the right edge of the lane */
        float right = n->horiz[r].s.target + n->horiz[r].viewport - X0;
        int last = c;
        while (last + 1 < row->n && item_x(P, r, last + 1, &tx) < right) last++;
        cp_watch(P, last);
    }
}

static void stage_focus_first(ClipsPage *P)
{
    if (P->stage.n_rows <= 0) return;
    P->zone = Z_BODY;
    P->stage.nav.row = 0;
    P->stage.nav.col[0] = 0;
    on_focus(P);
}

static int stage_key(ClipsPage *P, const KeyEv *k)
{
    HItem h[HEAD_MAX];
    int nh = head_items(P, h);
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (P->zone == Z_HEAD) {
        if (k->code == K_DOWN && moving) {
            if (P->stage.n_rows > 0) {
                P->zone = Z_BODY;
                RowsNav *n = &P->stage.nav;
                /* the row on screen at the top of the list area */
                float top = P->stage.vert.s.target;
                int r = 0;
                while (r + 1 < P->stage.n_rows && row_top(P, r) + row_h(&P->stage.rows[r]) <= top) r++;
                n->row = r;
                on_focus(P);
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
    RowsNav *n = &P->stage.nav;
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        const StageRow *row = &P->stage.rows[n->row];
        int c = n->col[n->row];
        if (row->key == SR_ALL) { cp_play_shown_from(P, c, 0); return 1; }   /* the whole list from here */
        const Item *q[40];
        int nq = 0;
        for (int i = c; i < row->n; i++) q[nq++] = cp_shown(P, row->idx[i]);   /* the rest of its row */
        cp_play(P, q[0], q, nq);
        return 1;
    }
    NavResult r = rowsnav_key(n, k, row_len, P);
    if (r == NAVR_MOVED) { on_focus(P); return 1; }
    if (r == NAVR_EDGE_UP && nh > 0) {
        float tx;
        item_x(P, n->row, n->col[n->row], &tx);
        float cx = X0 + tx - scroller_offset(&n->horiz[n->row]) + TILE_W / 2;
        cu_head_focus(P, &h[cu_head_nearest(h, nh, cx)]);
        return 1;
    }
    return r != NAVR_NONE;
}

static const Item *stage_focused_item(const ClipsPage *P) { return focused_clip(P); }

/* ---- drawing ---- */

static const Item *hero_of(const ClipsPage *P)
{
    if (P->n_shown <= 0) return NULL;
    if (P->stage.hero[0])
        for (int i = 0; i < P->n_shown; i++)
            if (!strcmp(cp_shown(P, i)->id, P->stage.hero)) return cp_shown(P, i);
    return cp_shown(P, 0);
}

static void draw_info(ClipsPage *P, const Item *hero)
{
    float x = X0, y = info_y();
    char meta[200], dur[24], views[64], ago[64];
    clips_duration(hero->duration_s, dur, sizeof dur);
    cu_views(hero, views, sizeof views);
    cu_ago(hero, ago, sizeof ago);
    clips_join(meta, sizeof meta, dur, views, ago);
    TextStyle ms = text_style(10, FW_REGULAR), bs = text_style(9, FW_EXTRABOLD);
    float rowh = text_line_height(&ms), bh = text_line_height(&bs) + dp(4);
    if (bh > rowh) rowh = bh;
    float mx = x;
    int rank = cp_rank_of(P, hero->id);
    if (cp_ranked(P) && rank > 0) {
        char r[64], up[64];
        TRF(r, sizeof r, S_clips_rank, TA_D(rank));
        cu_upper(r, up, sizeof up);
        float bw = ceilf(text_measure(up, &bs, NULL).w) + dp(14);
        gfx_rrect(rectf(x, y + (rowh - bh) / 2, bw, bh), rad(4), T.c.accent);
        text_draw(up, &bs, NULL, x + dp(7), y + (rowh - bh) / 2 + dp(2), T.c.onAccent);
        mx += bw + dp(8);
    }
    text_draw(meta, &ms, NULL, mx, y + (rowh - text_line_height(&ms)) / 2, T.c.textMedium);
    y += rowh + dp(7);
    y += cu_text(hero->title, 24, FW_EXTRABOLD, 28, INFO_W, 2, x, y, T.c.text, 1) + dp(7);
    y += cu_channel_line(P, hero, x, y, dp(18), 11, "", INFO_W, T.c.textMuted) + dp(7);
    TextStyle hs = text_style(9, FW_REGULAR);
    text_draw(tr(S_clips_play_hint), &hs, NULL, x, y, T.c.textMuted);
}

static void draw_item(ClipsPage *P, int r, int c, float lane_x, float lane_y, float lh, int focused)
{
    const StageRow *row = &P->stage.rows[r];
    const Item *it = cp_shown(P, row_item(P, r, c));
    float tx;
    float ix = lane_x + item_x(P, r, c, &tx);
    tx += lane_x;
    float th = tile_h();
    int layered;
    if (row->numbered) {
        float ty = lane_y + lh - th;                                  /* bottom-aligned */
        cu_dim_begin(rectf(ix - 24, ty - 60, tx - ix + TILE_W + 48, th + 84), it->dimmed, &layered);
        /* the number: line box 60 sp, bottom-aligned, drawn shifted by (10, 8) dp under the tile */
        TextStyle ns = text_style(74, FW_EXTRABOLD);
        float nlh = (float)text_px(&ns) * 60.0f / 74.0f;
        card_rank(c + 1, ix + dp(10), lane_y + th - nlh + dp(8), 0, 1);   /* measured in ref 43: as on a 169 px row */
        cu_tile(P, fid(P, 's', r * 4096 + c), it, rectf(tx, ty, TILE_W, th), rad(10), 0, 0, 1, focused);
    } else {
        cu_dim_begin(rectf(ix - 24, lane_y - 24, TILE_W + 48, lh + 48), it->dimmed, &layered);
        cu_tile(P, fid(P, 's', r * 4096 + c), it, rectf(ix, lane_y, TILE_W, th), rad(10), 0, 0, 1, focused);
        TextStyle ts = text_style(9, FW_BOLD);
        TextBox one = { TILE_W - dp(2), 1, TXT_LEFT };
        text_draw(it->title, &ts, &one, ix + dp(2), lane_y + th + dp(5), T.c.textMedium);
    }
    cu_dim_end(it->dimmed, layered);
}

static void stage_draw(ClipsPage *P)
{
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), T.c.background);
    const Item *hero = hero_of(P);
    if (hero) {                                                       /* the backdrop (ClipVideo) */
        Rectf b = rectf(SCREEN_W - 1360, 0, 1360, 764);
        cu_video(P, hero, b, 0);
        Shade hs, vs;
        memset(&hs, 0, sizeof hs);
        memset(&vs, 0, sizeof vs);
        hs.horizontal = 1;
        hs.to = 1;
        hs.n = 3;
        hs.s[0].pos = 0;
        hs.s[0].c = T.c.background;
        hs.s[1].pos = 0.45f;
        hs.s[1].c = argb_fade(T.c.background, 0.55f);
        hs.s[2].pos = 1;
        hs.s[2].c = T.c.background & 0x00FFFFFFu;
        vs.to = 1;
        vs.n = 2;
        vs.s[0].pos = 0.55f;
        vs.s[0].c = T.c.background & 0x00FFFFFFu;
        vs.s[1].pos = 1;
        vs.s[1].c = T.c.background;
        gfx_shade(b, &hs);
        gfx_push_clip(rectf(b.x, b.y + b.h * 0.55f, b.w, b.h * 0.45f));   /* transparent above 55 %: less fill */
        gfx_shade(b, &vs);
        gfx_pop_clip();
    }
    /* header */
    HItem h[HEAD_MAX];
    int nh = head_items(P, h);
    {
        char c[64];
        title_sub(P, c, sizeof c);
        cu_title_draw(tr(S_clips_title_short), c, X0, HEAD_Y, CU_BTN_H, 0);
    }
    if (hero) draw_info(P, hero);

    float top = rows_y();
    if (P->n_shown == 0) {
        cu_note(P, X0, top, INFO_W);
    } else {
        float voff = scroller_offset(&P->stage.vert);
        /* the lanes end 12 dp left of the first tile (room for its focus growth) instead of running under the icon
         * rail, and a scrolled lane fades out there like home's rows (cardrow.c H4, H2) */
        float left = X0 - dp(12);
        gfx_push_clip(rectf(left, top, SCREEN_W - left, SCREEN_H - top));
        int fr = -1, fc = -1;
        float fy = 0, flh = 0, fx = 0;
        TextStyle rt = text_style(13, FW_EXTRABOLD);
        for (int r = 0; r < P->stage.n_rows; r++) {
            const StageRow *row = &P->stage.rows[r];
            float y = top + row_top(P, r) - voff;
            float rh = row_h(row);
            if (y > SCREEN_H || y + rh < top) continue;
            text_draw(row->title, &rt, NULL, X0, y, T.c.text);
            float lane_y = y + title_h() + dp(8) + dp(6), lh = lane_h(row);
            float lane_x = X0 - scroller_offset(&P->stage.nav.horiz[r]);
            int focus_c = P->zone == Z_BODY && !P->menu_open && P->stage.nav.row == r ? P->stage.nav.col[r] : -1;
            for (int c = 0; c < row->n; c++) {
                float tx;
                float ix = lane_x + item_x(P, r, c, &tx);
                if (ix > SCREEN_W) break;
                if (lane_x + tx + TILE_W < 0) continue;
                if (c == focus_c) { fr = r; fc = c; fy = lane_y; flh = lh; fx = lane_x; continue; }
                draw_item(P, r, c, lane_x, lane_y, lh, 0);
            }
            float off = scroller_offset(&P->stage.nav.horiz[r]);
            if (off > 0.5f) {                     /* one baked, cached shade per row (gfx_shade) */
                float fw = off < dp(120) ? off : dp(120);
                Shade sh;
                memset(&sh, 0, sizeof sh);
                sh.horizontal = 1;
                sh.to = 1;
                sh.n = 3;
                sh.s[0].pos = 0;    sh.s[0].c = T.c.background | 0xFF000000u;
                sh.s[1].pos = 0.4f; sh.s[1].c = argb_fade(T.c.background | 0xFF000000u, 0.75f);
                sh.s[2].pos = 1;    sh.s[2].c = argb_fade(T.c.background | 0xFF000000u, 0.0f);
                gfx_shade(rectf(left, lane_y - dp(12), fw, lh + dp(24)), &sh);
            }
        }
        if (fr >= 0) draw_item(P, fr, fc, fx, fy, flh, 1);
        gfx_pop_clip();
    }
    cu_head_draw(P, h, nh);
}

const ClipsLayoutOps clips_stage_ops = { stage_reset, stage_list_changed, stage_focus_first, stage_key,
                                         stage_focused_item, stage_draw };
