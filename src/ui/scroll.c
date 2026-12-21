/*
 * TV scrolling and focus movement (scroll.h; home.md 5.2, settings.md 2.2, theme.md 4.6).
 * Compose foundation 1.13 on a leanback device uses PivotBringIntoViewSpec(parentFraction 0.3, childFraction 0):
 *     target = 0.3 * C;  if (S <= C && C - target < S) target = C - S;  scroll by L - target
 * (L = leading edge of the focused item in the viewport, S its size, C the viewport), clamped to the scroll range,
 * animated by spring(dampingRatio 1, stiffness 1500); a new key press retargets the running spring.
 */
#include "scroll.h"
#include "focus.h"

float scroll_pivot_target(float item_pos, float item_size, float viewport, float content, float pivot)
{
    float target = viewport * pivot;
    if (item_size <= viewport && viewport - target < item_size) target = viewport - item_size;
    float off = item_pos - target;
    float max = content - viewport;
    if (off > max) off = max;
    if (off < 0) off = 0;
    return off;
}

void scroller_focus(Scroller *sc, float item_pos, float item_size, float pivot)
{
    spring_to(&sc->s, scroll_pivot_target(item_pos, item_size, sc->viewport, sc->content, pivot), 1500.0f);
}

void scroller_snap(Scroller *sc, float offset) { spring_snap(&sc->s, offset); }

float scroller_offset(Scroller *sc)
{
    focus_scroll_note(sc);       /* the desktop wheel finds the scroller under the pointer by it */
    return spring_value(&sc->s);
}

/* The desktop wheel: the target moves by d, clamped to the content; the spring is softer than a
 * focus move's, so a run of notches glides. The focus stays: the next key brings it into view again. */
int scroller_wheel(Scroller *sc, float d)
{
    float max = sc->content - sc->viewport;
    if (max <= 0.5f) return 0;
    float t = sc->s.target + d;
    if (t > max) t = max;
    if (t < 0) t = 0;
    if (t != sc->s.target) spring_to(&sc->s, t, 1000.0f);
    return 1;
}

static int moving(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

/* Rows of cards: Left/Right inside a row, Right at the end stays (rowKeepsRight, Widgets.kt L128-L130); Up/Down to
 * the next row that has cards, which restores its remembered card (focusRestorer), clamped when the row shrank. */
NavResult rowsnav_key(RowsNav *n, const KeyEv *k, int (*row_len)(int row, void *ud), void *ud)
{
    if (!moving(k) || n->n_rows <= 0) return NAVR_NONE;
    if (n->n_rows > SCROLL_MAX_ROWS) n->n_rows = SCROLL_MAX_ROWS;
    if (n->row < 0) n->row = 0;
    if (n->row >= n->n_rows) n->row = n->n_rows - 1;
    int len = row_len(n->row, ud);
    int *col = &n->col[n->row];
    if (*col >= len) *col = len > 0 ? len - 1 : 0;
    if (*col < 0) *col = 0;
    switch (k->code) {
    case K_LEFT:
        if (*col > 0) { (*col)--; return NAVR_MOVED; }
        return NAVR_EDGE_LEFT;
    case K_RIGHT:
        if (*col < len - 1) { (*col)++; return NAVR_MOVED; }
        return NAVR_NONE;
    case K_UP:
    case K_DOWN: {
        int step = k->code == K_UP ? -1 : 1;
        for (int r = n->row + step; r >= 0 && r < n->n_rows; r += step) {
            int l = row_len(r, ud);
            if (l <= 0) continue;
            n->row = r;
            if (n->col[r] >= l) n->col[r] = l - 1;
            if (n->col[r] < 0) n->col[r] = 0;
            return NAVR_MOVED;
        }
        return step < 0 ? NAVR_EDGE_UP : NAVR_EDGE_DOWN;
    }
    default:
        return NAVR_NONE;
    }
}

/* A grid with a fixed column count; Down into a shorter last row lands on its last item (geometric search). */
NavResult gridnav_key(GridNav *n, const KeyEv *k)
{
    if (!moving(k) || n->n <= 0 || n->cols <= 0) return NAVR_NONE;
    if (n->idx < 0) n->idx = 0;
    if (n->idx >= n->n) n->idx = n->n - 1;
    int i = n->idx;
    switch (k->code) {
    case K_LEFT:
        if (i % n->cols == 0) return NAVR_EDGE_LEFT;
        n->idx--;
        return NAVR_MOVED;
    case K_RIGHT:
        if (i % n->cols == n->cols - 1 || i + 1 >= n->n) return NAVR_EDGE_RIGHT;
        n->idx++;
        return NAVR_MOVED;
    case K_UP:
        if (i < n->cols) return NAVR_EDGE_UP;
        n->idx -= n->cols;
        return NAVR_MOVED;
    case K_DOWN:
        if (i + n->cols >= n->n) {
            if ((n->n - 1) / n->cols > i / n->cols) { n->idx = n->n - 1; return NAVR_MOVED; }
            return NAVR_EDGE_DOWN;
        }
        n->idx += n->cols;
        return NAVR_MOVED;
    default:
        return NAVR_NONE;
    }
}

/* A list whose skippable rows (headers, info rows) take no focus; the ends stop (no wrap). */
NavResult listnav_key(ListNav *n, const KeyEv *k)
{
    if (!moving(k) || n->n <= 0) return NAVR_NONE;
    int step = k->code == K_UP ? -1 : k->code == K_DOWN ? 1 : 0;
    if (!step) return NAVR_NONE;
    for (int i = n->idx + step; i >= 0 && i < n->n; i += step)
        if (!n->skippable || !n->skippable(i, n->ud)) { n->idx = i; return NAVR_MOVED; }
    return step < 0 ? NAVR_EDGE_UP : NAVR_EDGE_DOWN;
}
