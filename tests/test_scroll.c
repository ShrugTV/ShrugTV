/* LINK: anim.c */
/*
 * Unit test of src/ui/scroll.c (P08): Compose's PivotBringIntoViewSpec with the numbers of home.md 5.2 (card strip:
 * viewport 1784 px, focused card's left edge at 535 px in the strip; row list: viewport 556 px, target 167 px), the
 * large-item rule, clamping, the spring scroller and the row / grid / list focus moves.
 */
#define FAKE_THEME
#include "fixtures/P08/fakes.h"
#include "scroll.h"

void focus_scroll_note(void *scroller) { (void)scroller; }   /* focus.c: the desktop wheel (#630) */

static KeyEv key(KeyCode c, KeyAction a)
{
    KeyEv k;
    memset(&k, 0, sizeof k);
    k.code = c;
    k.act = a;
    return k;
}

static const int LENS[5] = { 8, 0, 3, 12, 1 };
static int row_len(int row, void *ud) { (void)ud; return LENS[row]; }

static int header(int i, void *ud) { (void)ud; return i == 0 || i == 4 || i == 5; }

static void test_pivot(void)
{
    /* home.md 5.2: cards 320 px wide with 28 px gap = pitch 348; strip 1784 px; content of 12 cards + 96 px end pad */
    float pitch = 348, vp = 1784, content = 12 * 320 + 11 * 28 + 96;
    CHECK(scroll_pivot_target(0 * pitch, 320, vp, content, PIVOT_DEFAULT) == 0);          /* card 0: no scroll */
    CHECK(scroll_pivot_target(1 * pitch, 320, vp, content, PIVOT_DEFAULT) == 0);          /* card 1: clamped */
    float off = scroll_pivot_target(2 * pitch, 320, vp, content, PIVOT_DEFAULT);
    CHECK(near_f(2 * pitch - off, 535.2f, 0.01f));                                       /* left edge at 535 */
    CHECK(scroll_pivot_target(11 * pitch, 320, vp, content, PIVOT_DEFAULT) == content - vp);   /* end clamps */
    /* rows: viewport 556 px, target 0.3 * 556 = 166.8 -> focusing row 1 (card top at 401 in the list) scrolls 234 */
    CHECK(near_f(scroll_pivot_target(400.8f, 180, 556, 3000, PIVOT_DEFAULT), 234.0f, 0.01f));
    /* an item that does not fit below the pivot is aligned to the end instead (C - target < S <= C) */
    CHECK(near_f(scroll_pivot_target(1000, 500, 556, 5000, PIVOT_DEFAULT), 1000 - 56, 0.01f));
    /* an item larger than the viewport keeps the pivot */
    CHECK(near_f(scroll_pivot_target(1000, 700, 556, 5000, PIVOT_DEFAULT), 1000 - 166.8f, 0.01f));
    /* content shorter than the viewport never scrolls */
    CHECK(scroll_pivot_target(300, 100, 556, 400, PIVOT_DEFAULT) == 0);
}

static void test_scroller(void)
{
    Scroller sc;
    memset(&sc, 0, sizeof sc);
    sc.viewport = 1784;
    sc.content = 4444;
    fake_now = 1000;
    scroller_snap(&sc, 0);
    CHECK(scroller_offset(&sc) == 0);
    scroller_focus(&sc, 3 * 348.0f, 320, PIVOT_DEFAULT);
    float target = 3 * 348.0f - 535.2f;
    fake_now += 16;
    float o1 = scroller_offset(&sc);
    CHECK(o1 > 0 && o1 < target);
    int frames = 1;
    while (!spring_done(&sc.s) && frames < 100) { fake_now += 16; scroller_offset(&sc); frames++; }
    printf("  scroller: %.1f px settled in %d frames of 16 ms\n", target, frames);
    CHECK(near_f(scroller_offset(&sc), target, 0.001f) && frames * 16 <= 400);
    /* a key press during the animation retargets it without a stop */
    scroller_focus(&sc, 4 * 348.0f, 320, PIVOT_DEFAULT);
    fake_now += 16;
    float m1 = scroller_offset(&sc);
    scroller_focus(&sc, 5 * 348.0f, 320, PIVOT_DEFAULT);
    fake_now += 16;
    float m2 = scroller_offset(&sc);
    CHECK(m1 > target && m2 > m1 && sc.s.v > 0);
}

static void test_rows(void)
{
    RowsNav n;
    memset(&n, 0, sizeof n);
    n.n_rows = 5;
    KeyEv r = key(K_RIGHT, KA_DOWN), l = key(K_LEFT, KA_DOWN), u = key(K_UP, KA_DOWN), d = key(K_DOWN, KA_DOWN);
    CHECK(rowsnav_key(&n, &l, row_len, NULL) == NAVR_EDGE_LEFT);
    CHECK(rowsnav_key(&n, &u, row_len, NULL) == NAVR_EDGE_UP);
    for (int i = 0; i < 7; i++) CHECK(rowsnav_key(&n, &r, row_len, NULL) == NAVR_MOVED);
    CHECK(n.col[0] == 7 && rowsnav_key(&n, &r, row_len, NULL) == NAVR_NONE && n.col[0] == 7);   /* rowKeepsRight */
    KeyEv rep = key(K_LEFT, KA_REPEAT), up_ev = key(K_LEFT, KA_UP), click = key(K_LEFT, KA_CLICK);
    CHECK(rowsnav_key(&n, &rep, row_len, NULL) == NAVR_MOVED && n.col[0] == 6);
    CHECK(rowsnav_key(&n, &up_ev, row_len, NULL) == NAVR_NONE && rowsnav_key(&n, &click, row_len, NULL) == NAVR_NONE);
    /* Down skips the empty row 1, row 2 starts at its remembered (first) card */
    CHECK(rowsnav_key(&n, &d, row_len, NULL) == NAVR_MOVED && n.row == 2 && n.col[2] == 0);
    rowsnav_key(&n, &r, row_len, NULL);
    rowsnav_key(&n, &r, row_len, NULL);
    CHECK(n.col[2] == 2);
    CHECK(rowsnav_key(&n, &d, row_len, NULL) == NAVR_MOVED && n.row == 3);
    CHECK(rowsnav_key(&n, &u, row_len, NULL) == NAVR_MOVED && n.row == 2 && n.col[2] == 2);   /* restored */
    CHECK(rowsnav_key(&n, &u, row_len, NULL) == NAVR_MOVED && n.row == 0 && n.col[0] == 6);
    /* a remembered column beyond a shrunk row is clamped */
    n.row = 3;
    n.col[4] = 9;
    CHECK(rowsnav_key(&n, &d, row_len, NULL) == NAVR_MOVED && n.row == 4 && n.col[4] == 0);
    CHECK(rowsnav_key(&n, &d, row_len, NULL) == NAVR_EDGE_DOWN);
    KeyEv ok = key(K_OK, KA_DOWN);
    CHECK(rowsnav_key(&n, &ok, row_len, NULL) == NAVR_NONE);
}

static void test_grid_and_list(void)
{
    GridNav g;
    memset(&g, 0, sizeof g);
    g.n = 10;
    g.cols = 4;
    KeyEv r = key(K_RIGHT, KA_DOWN), l = key(K_LEFT, KA_DOWN), u = key(K_UP, KA_DOWN), d = key(K_DOWN, KA_DOWN);
    CHECK(gridnav_key(&g, &l) == NAVR_EDGE_LEFT && gridnav_key(&g, &u) == NAVR_EDGE_UP);
    g.idx = 3;
    CHECK(gridnav_key(&g, &r) == NAVR_EDGE_RIGHT);
    CHECK(gridnav_key(&g, &d) == NAVR_MOVED && g.idx == 7);
    CHECK(gridnav_key(&g, &d) == NAVR_MOVED && g.idx == 9);    /* shorter last row: its last item */
    CHECK(gridnav_key(&g, &d) == NAVR_EDGE_DOWN);
    CHECK(gridnav_key(&g, &r) == NAVR_EDGE_RIGHT);             /* last item */
    CHECK(gridnav_key(&g, &u) == NAVR_MOVED && g.idx == 5);
    g.idx = 8;
    CHECK(gridnav_key(&g, &l) == NAVR_EDGE_LEFT);

    ListNav ln;
    memset(&ln, 0, sizeof ln);
    ln.n = 7;
    ln.idx = 1;
    ln.skippable = header;
    CHECK(listnav_key(&ln, &u) == NAVR_EDGE_UP && ln.idx == 1);   /* row 0 is a header */
    CHECK(listnav_key(&ln, &d) == NAVR_MOVED && ln.idx == 2);
    listnav_key(&ln, &d);
    CHECK(listnav_key(&ln, &d) == NAVR_MOVED && ln.idx == 6);     /* skips 4 and 5 */
    CHECK(listnav_key(&ln, &d) == NAVR_EDGE_DOWN && ln.idx == 6);
    CHECK(listnav_key(&ln, &l) == NAVR_NONE);
}

int main(void)
{
    test_pivot();
    test_scroller();
    test_rows();
    test_grid_and_list();
    if (failures) printf("test_scroll: %d failure(s)\n", failures);
    else printf("test_scroll: ok\n");
    return failures != 0;
}
