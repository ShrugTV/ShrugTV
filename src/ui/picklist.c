/* The list to pick from (picklist.h). Everything comes from caches: rows and panel from the shape cache, the labels keep
 * their weight when the focus passes, so moving it renders no text anew. */
#include "picklist.h"
#include "app.h"
#include "gfx.h"
#include "scale.h"
#include "text.h"
#include "theme.h"
#include "widgets.h"

#include <math.h>
#include <string.h>

#define PAD SPACE(3)                     /* the panel's; its corner lies concentric around the rows' */
#define ROW_PAD SPACE(4)
#define ROW_GAP dp(2)
#define ROW_H dp(48)
#define ROW_MIN dp(36)
#define ICON dp(20)
#define FADE SPACE(6)                    /* the soft edge of a list that goes on */
#define MAX_SHARE 0.8f                   /* of the screen's height */
#define VIDEO_PANEL 0xFF17171Cu          /* opaque */

static const char CHECK[] = "\xE2\x9C\x93";

static TextStyle label_style(void) { return text_style(FS_SECTION, FW_MEDIUM); }
static TextStyle title_style(void) { return text_style(FS_SECTION, FW_BOLD); }

float picklist_row(int n, float room, float full, float min)
{
    if (n <= 0 || n * full <= room) return full;
    float fit = floorf(room / (float)n);
    return fit >= min ? fit : full;
}

static float head_h(const PickList *p)
{
    if (!p->title || !*p->title) return 0;
    TextStyle ts = title_style();
    return text_line_height(&ts) + SPACE(3);
}

static float limit(const PickList *p)
{
    float most = floorf(SCREEN_H * MAX_SHARE);
    return p->max_h > 0 && p->max_h < most ? p->max_h : most;
}

static float row_h(const PickList *p)
{
    return picklist_row(p->n, limit(p) - 2 * PAD - head_h(p) - (p->n > 1 ? (p->n - 1) * ROW_GAP : 0), ROW_H, ROW_MIN);
}

static float list_h(const PickList *p) { return p->n > 0 ? p->n * row_h(p) + (p->n - 1) * ROW_GAP : 0; }

float picklist_h(const PickList *p)
{
    float h = 2 * PAD + head_h(p) + list_h(p), most = limit(p);
    return h < most ? h : most;
}

static float text_w(const char *s, const TextStyle *ts) { return s && *s ? ceilf(text_measure(s, ts, NULL).w) : 0; }

float picklist_w(const PickList *p, float min_w, float max_w)
{
    TextStyle ls = label_style(), ts = title_style();
    float w = text_w(p->title, &ts);
    float more = (p->icons ? ICON + SPACE(3) : 0) + (p->selected >= 0 ? SPACE(3) + text_w(CHECK, &ls) : 0);
    for (int i = 0; i < p->n; i++) {
        float lw = text_w(p->labels[i], &ls) + more;
        if (lw > w) w = lw;
    }
    w += 2 * (PAD + ROW_PAD);
    return w < min_w ? min_w : w > max_w ? max_w : w;
}

void pick_row(FocusId id, const char *label, IconId icon, int selected, int disabled, Rectf r, int focused, int video)
{
    const Theme *th = video ? &TV : &T;
    TextStyle ls = label_style();
    focus_hit_rect(id, r, focused);
    int lit = focus_lit(id, focused);
    Argb fg = lit ? th->c.background : selected ? th->c.accentLight : th->c.text;
    float x = r.x + ROW_PAD, right = r.x + r.w - ROW_PAD, cy = r.y + r.h / 2, ty = cy - text_line_height(&ls) / 2;
    if (disabled) gfx_push_alpha(0.4f);
    if (lit) gfx_rrect(r, rad(RAD_S), th->c.ink);
    if (icon != IC_NONE) {
        icon_draw(icon, x, cy - ICON / 2, ICON, fg);
        x += ICON + SPACE(3);
    }
    if (selected) {
        right -= text_w(CHECK, &ls);
        text_draw(CHECK, &ls, NULL, right, ty, fg);
        right -= SPACE(3);
    }
    TextBox one = { right > x ? right - x : 1, 1, TXT_LEFT };
    if (label && *label) text_draw(label, &ls, &one, x, ty, fg);
    if (disabled) gfx_pop_alpha();
}

/* the panel's colour over the last bit of the list, as strong as there is more to see */
static void fade_edge(Rectf r, Argb fill, int top, float more)
{
    if (more <= 0.5f) return;
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.to = 1;
    sh.n = 2;
    sh.s[0].c = top ? fill : fill & 0x00FFFFFFu;
    sh.s[1].pos = 1;
    sh.s[1].c = top ? fill & 0x00FFFFFFu : fill;
    gfx_push_alpha(more < FADE ? more / FADE : 1.0f);
    gfx_shade(rectf(r.x, top ? r.y : r.y + r.h - FADE, r.w, FADE), &sh);
    gfx_pop_alpha();
}

void picklist_draw(const PickList *p, PickState *st, float x, float y)
{
    const Theme *th = p->video ? &TV : &T;
    float h = picklist_h(p), hh = head_h(p), rh = row_h(p), step = rh + ROW_GAP;
    Rectf panel = rectf(x, y, p->w, h), view = rectf(x, y + PAD + hh, p->w, h - 2 * PAD - hh);
    Argb fill = p->video ? VIDEO_PANEL : T.c.surfaceHigh;
    focus_hit_rect(0, panel, 0);             /* a click between the rows does not reach what lies beneath */
    gfx_rrect(panel, rad(RAD_L), fill);
    if (p->edge || p->video) gfx_rrect_stroke(panel, rad(RAD_L), dp(1), w_glass_edge(p->video));
    if (hh > 0) {
        TextStyle ts = title_style();
        TextBox one = { p->w - 2 * (PAD + ROW_PAD), 1, TXT_LEFT };
        text_draw(p->title, &ts, &one, x + PAD + ROW_PAD, y + PAD + SPACE(1), th->c.textMuted);
    }
    st->sc.viewport = view.h;
    st->sc.content = list_h(p);
    float max = st->sc.content - view.h, off = 0;
    if (max > 0.5f) {
        if (!st->followed)
            scroller_snap(&st->sc, scroll_pivot_target(p->focus * step, rh, view.h, st->sc.content, PIVOT_DEFAULT));
        else if (st->followed != p->focus + 1) scroller_focus(&st->sc, p->focus * step, rh, PIVOT_DEFAULT);
        off = scroller_offset(&st->sc);
    }
    st->followed = p->focus + 1;
    gfx_push_clip(view);
    for (int i = 0; i < p->n; i++) {
        float ry = view.y + i * step - off;
        if (ry + rh <= view.y || ry >= view.y + view.h) continue;
        pick_row(fid(p->scope, 1, i), p->labels[i], p->icons ? p->icons[i] : IC_NONE, i == p->selected,
                 p->disabled && p->disabled[i], rectf(x + PAD, ry, p->w - 2 * PAD, rh), i == p->focus, p->video);
    }
    if (max > 0.5f) {
        Rectf rows = rectf(x + PAD, view.y, p->w - 2 * PAD, view.h);
        fade_edge(rows, fill, 1, off);
        fade_edge(rows, fill, 0, max - off);
    }
    gfx_pop_clip();
}
