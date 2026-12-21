/*
 * Desktop mouse mode, the parts that draw or scroll (focus.h): the tooltip of a symbol-only
 * element and the wheel. The hover itself lives in focus.c next to the hit list it is looked up in.
 *
 * The wheel finds its scroller without help from the screens: scroller_offset() reports every scroller read while a
 * frame is drawn (focus_scroll_note), and an element belongs to the innermost scroller whose clip is still open when
 * it is drawn (read at clip depth d, then a clip pushed at d + 1: the list's own clip). The scrollers nest the same
 * way (focus_scroll_parent). The direct elements of a scroller say which way it runs (all on one line = a row,
 * spread over several lines = a list or a grid). Down the list goes to the innermost scroller around the element under the pointer that
 * is not a row - on the home page the cards belong to their row's scroller, the rows to the page's - and sideways to
 * the row under the pointer. A screen that draws its list without a clip of its own gets no wheel (nothing breaks,
 * the notch goes nowhere); measured on the home page (drive pc_mouse.td), read for the others.
 */
#ifdef SHRUG_DESKTOP
#include "focus.h"
#include "app.h"
#include "gfx.h"
#include "scr.h"
#include "scroll.h"
#include "text.h"
#include "theme.h"

#include <string.h>

#define TIP_MS 600

enum { DIR_UNKNOWN, DIR_ROW, DIR_LIST };

static int last_took;            /* what the last focus_wheel() scrolled: 1 = something (focus_wheel_last, drive tests) */
static unsigned drawn_ver;       /* nav_version() and frame of the last drawn frame: its scroller pointers are valid */
static Uint32 drawn_frame;

typedef struct { int n; float x0, x1, y0, y1; } Span;

/* the centres of a scroller's direct hits */
static Span span_of(const FocusHit *h, int n, int k)
{
    Span s = { 0, 1e9f, -1e9f, 1e9f, -1e9f };
    for (int i = 0; i < n; i++) {
        if (h[i].seq != k) continue;
        float cx = h[i].r.x + h[i].r.w / 2;
        if (cx < s.x0) s.x0 = cx;
        if (cx > s.x1) s.x1 = cx;
        if (h[i].r.y < s.y0) s.y0 = h[i].r.y;
        if (h[i].r.y + h[i].r.h > s.y1) s.y1 = h[i].r.y + h[i].r.h;
        s.n++;
    }
    return s;
}

/* A row is what lies on one line: every centre within half the smallest element height. Anything spread over several
 * lines is a list - a grid too, however wide it is (the browse grid is 8 columns by about 3 visible lines and was
 * taken for a row while the extents were compared, so the wheel went nowhere there). */
static int dir_of(const FocusHit *h, int n, int k)
{
    float cy0 = 1e9f, cy1 = -1e9f, hmin = 1e9f;
    int c = 0;
    for (int i = 0; i < n; i++) {
        if (h[i].seq != k) continue;
        float cy = h[i].r.y + h[i].r.h / 2;
        if (cy < cy0) cy0 = cy;
        if (cy > cy1) cy1 = cy;
        if (h[i].r.h < hmin) hmin = h[i].r.h;
        c++;
    }
    if (c < 2) return DIR_UNKNOWN;
    return cy1 - cy0 < hmin / 2 ? DIR_ROW : DIR_LIST;
}

static int scrollable(const Scroller *sc) { return sc->content - sc->viewport > 0.5f; }

static float dist2(Rectf r, float x, float y)
{
    float dx = x < r.x ? r.x - x : x > r.x + r.w ? x - r.x - r.w : 0;
    float dy = y < r.y ? r.y - y : y > r.y + r.h ? y - r.y - r.h : 0;
    return dx * dx + dy * dy;
}

int focus_wheel_last(void) { return last_took; }

int focus_wheel(float x, float y, float dx, float dy)
{
    last_took = 0;
    const FocusHit *h;
    void *const *sc;
    int n = focus_hit_list(1, &h), ns = focus_scroll_list(&sc);
    /* the pointers are the last frame's: only while that frame's screens are still there */
    if (n <= 0 || ns <= 0 || drawn_ver != nav_version() || drawn_frame + 1 != focus_hit_frame()) return 0;
    int at = -1;
    float best = 1e18f;
    for (int i = n - 1; i >= 0; i--) {        /* the topmost element under the pointer, else the nearest one */
        float d = dist2(h[i].r, x, y);
        if (d < best) { best = d; at = i; }
        if (d == 0) break;
    }
    if (at < 0 || h[at].seq < 0) return 0;
    int took = 0;
    if (dy != 0) {
        int pick = -1, empty = -1, loose = -1;
        for (int k = h[at].seq; k >= 0 && pick < 0; k = focus_scroll_parent(k)) {
            if (!scrollable((Scroller *)sc[k])) continue;
            int d = dir_of(h, n, k);
            if (d == DIR_LIST) pick = k;
            else if (d == DIR_UNKNOWN) {
                if (span_of(h, n, k).n == 0) { if (empty < 0) empty = k; }   /* the page around rows */
                else if (loose < 0) loose = k;                               /* one element: a row or a list */
            }
        }
        if (pick < 0) pick = empty >= 0 ? empty : loose;
        if (pick >= 0) took |= scroller_wheel((Scroller *)sc[pick], dy);
    }
    if (dx != 0) {
        for (int k = h[at].seq; k >= 0; k = focus_scroll_parent(k)) {
            if (!scrollable((Scroller *)sc[k]) || dir_of(h, n, k) != DIR_ROW) continue;
            Span s = span_of(h, n, k);
            if (y < s.y0 || y > s.y1) continue;
            took |= scroller_wheel((Scroller *)sc[k], dx);
            break;
        }
    }
    last_took = took;
    if (took) app_dirty();       /* from an event: app_animating() alone is dropped outside a frame */
    return took;
}

/* The tooltip: a dark pill under the element (over it near the bottom edge; right of it in the side bar, where it
 * would cover the next symbol), after the pointer rested TIP_MS */
void focus_draw_tip(void)
{
    drawn_ver = nav_version();
    drawn_frame = focus_hit_frame();
    FocusId id;
    Uint32 since = focus_hover_since();
    if (!focus_hovered(&id) || !since || app_now() - since < TIP_MS) return;
    const FocusHit *h;
    int n = focus_hit_list(0, &h);
    for (int i = n - 1; i >= 0; i--) {
        if (h[i].id != id) continue;
        if (!h[i].tip[0]) return;
        TextStyle ts = text_style(11, 500);
        ts.tracking = 0;
        TextMetrics m = text_measure(h[i].tip, &ts, NULL);
        float lh = text_line_height(&ts), pw = m.w + dp(20), ph = lh + dp(10), gap = dp(6);
        Rectf r = h[i].r;
        float px = r.x + r.w / 2 - pw / 2, py = r.y + r.h + gap;
        if (r.x + r.w < dp(80)) {               /* the side bar's symbols stand one under the other: beside it */
            px = r.x + r.w + gap;
            py = r.y + r.h / 2 - ph / 2;
        } else if (py + ph > SCREEN_H - dp(4)) py = r.y - gap - ph;
        if (py < dp(4)) py = dp(4);
        if (py + ph > SCREEN_H - dp(4)) py = SCREEN_H - dp(4) - ph;
        if (px < dp(4)) px = dp(4);
        if (px + pw > SCREEN_W - dp(4)) px = SCREEN_W - dp(4) - pw;
        gfx_tag("tooltip");
        gfx_rrect(rectf(px, py, pw, ph), dp(6), 0xF0202024u);
        gfx_rrect_stroke(rectf(px, py, pw, ph), dp(6), 1.0f, 0x33FFFFFFu);
        text_draw(h[i].tip, &ts, NULL, px + dp(10), py + dp(5), 0xFFF2F2F4u);
        gfx_tag(NULL);
        return;
    }
}
#endif
