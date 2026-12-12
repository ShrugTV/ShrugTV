/*
 * Gallery of P08 (PC build only): rows of plain cards with the animated focus of focus.c and pivot scrolling of
 * scroll.c, so testdrive can walk focus at vsync and then assert that the loop goes idle again (CPU rule).
 *   gallery focus 0   cards (FX_CARD) in 3 rows of 12, the home strip geometry of home.md 5.2
 *   gallery focus 1   the same with buttons (FX_BUTTON, pills) in the first row
 * The look follows the theme in effect (testdrive "theme <skin>" switches it). No text: nothing to translate.
 */
#include "anim.h"
#include "app.h"
#include "focus.h"
#include "gfx.h"
#include "reg.h"
#include "scr.h"
#include "scroll.h"
#include "theme.h"

#include <string.h>

#define ROWS 3
#define COLS 12
#define CARD_W 320.0f
#define CARD_H 180.0f
#define GAP 28.0f
#define STRIP_X 136.0f            /* home.md 5.2: strip viewport x 136..1920 */
#define LIST_Y 120.0f
#define ROW_PITCH 300.0f
#define LIST_PAD 24.0f            /* room above row 0: a grown, framed first row is not cut by the list clip */

typedef struct {
    int page, pressed;
    RowsNav nav;
} FocusGallery;

static int row_len(int row, void *ud)
{
    (void)ud;
    return row >= 0 && row < ROWS ? COLS : 0;
}

static void fg_enter(Screen *s, const void *arg)
{
    FocusGallery *st = s->st;
    st->page = arg ? *(const int *)arg : 0;
    st->nav.n_rows = ROWS;
    st->nav.vert.viewport = SCREEN_H - LIST_Y;
    st->nav.vert.content = LIST_PAD + ROWS * ROW_PITCH + 300;
    scroller_snap(&st->nav.vert, 0);
    for (int r = 0; r < ROWS; r++) {
        st->nav.horiz[r].viewport = SCREEN_W - STRIP_X;
        st->nav.horiz[r].content = COLS * CARD_W + (COLS - 1) * GAP + dp(48);
        scroller_snap(&st->nav.horiz[r], 0);
    }
}

static int fg_key(Screen *s, const KeyEv *k)
{
    FocusGallery *st = s->st;
    if (k->code == K_BACK && k->act == KA_DOWN) { nav_pop(); return 1; }
    if (k->code == K_OK) {
        int p = k->act == KA_DOWN || k->act == KA_REPEAT || k->act == KA_LONG;
        if (p != st->pressed) { st->pressed = p; app_dirty(); }
        return 1;
    }
    NavResult r = rowsnav_key(&st->nav, k, row_len, NULL);
    if (r == NAVR_MOVED) {
        int row = st->nav.row;
        scroller_focus(&st->nav.horiz[row], st->nav.col[row] * (CARD_W + GAP), CARD_W, PIVOT_DEFAULT);
        scroller_focus(&st->nav.vert, LIST_PAD + row * ROW_PITCH, CARD_H, PIVOT_DEFAULT);
        app_dirty();
    }
    return 1;
}

static void fg_draw(Screen *s)
{
    FocusGallery *st = s->st;
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    float vy = scroller_offset(&st->nav.vert);
    gfx_push_clip(rectf(0, LIST_Y, SCREEN_W, SCREEN_H - LIST_Y));
    for (int r = 0; r < ROWS; r++) {
        float y = LIST_Y + LIST_PAD + r * ROW_PITCH - vy;
        float hx = scroller_offset(&st->nav.horiz[r]);
        int focus_i = r == st->nav.row ? st->nav.col[r] : -1;
        int buttons = st->page == 1 && r == 0;
        /* the row clip starts 12 dp left of the first card (focusEdgeLeft, theme.md 4.5) */
        gfx_push_clip(rectf(STRIP_X - dp(12), y - dp(12), SCREEN_W, CARD_H + dp(24)));
        for (int i = 0; i < COLS; i++) {
            int c = focus_draw_order(i, focus_i, COLS);
            int focused = c == focus_i;
            Rectf box = rectf(STRIP_X + c * (CARD_W + GAP) - hx, y, CARD_W, buttons ? dp(40) : CARD_H);
            float radius = buttons ? box.h / 2 : rad(10);
            FocusLook f = focus_fx(fid(st, r, c), buttons ? FX_BUTTON : FX_CARD, focused, focused && st->pressed);
            gfx_push_scale(box.x + box.w / 2, box.y + box.h / 2, f.scale);
            focus_glow(box, radius, &f);
            Argb fill = buttons ? (focused ? T.c.ink : glass(0.12f)) : (c % 3 == 0 ? T.c.placeholder : T.c.surface);
            gfx_rrect(box, radius, fill);
            if (!buttons) gfx_rrect(rectf(box.x + dp(6), box.y + dp(6), dp(30), dp(12)), rad(4), T.c.live);
            focus_ring(box, radius, &f);
            gfx_pop_scale();
        }
        gfx_pop_clip();
    }
    gfx_pop_clip();
}

const ScreenDef focus_gallery_def = {
    "gallery_focus", sizeof(FocusGallery), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    fg_enter, NULL, NULL, NULL, fg_key, NULL, NULL, fg_draw, NULL, NULL
};
REGISTER_SCREEN(focus_gallery_def);

REGISTER_GALLERY("focus", gallery_focus);
void gallery_focus(int page)
{
    nav_push(&focus_gallery_def, &page);
}
