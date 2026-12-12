/*
 * Animated focus effects (focus.h; theme.md 4, home.md 3.7). Measured in tv-material 1.1.0 (javap, 2026-12-01):
 *  - SurfaceScaleKt.defaultScaleAnimationSpec: tween 300 ms on Focus, 500 ms on Unfocus, 120 ms on Press, 300 ms on
 *    Release/Cancel, easing SurfaceScaleTokens.enterEasing = CubicBezierEasing(0, 0, 0.2, 1);
 *  - CardDefaults.scale / ButtonDefaults.scale: pressedScale defaults to scale (1.0), focusedScale 1.1;
 *  - CardDefaults/ButtonDefaults.border: pressedBorder defaults to focusedBorder; .glow: pressedGlow defaults to the
 *    unfocused glow (none), so a held OK drops the glow and keeps the frame;
 *  - SurfaceBorderNode.draw: canvas inset by -inset (outwards), outline of the shape for that size, drawOutline with
 *    Stroke(width): the stroke is centred on the outline.
 * The theme's "animations" switch does not stop the focus scale (theme.md 4.4: it only drives cross-fades and the
 * splash), so this file starts its tweens itself instead of through tween_to.
 * Per kind (Android sources): card = CardDefaults.scale(focusScale) + focusFrame + focusGlow 14 dp (Widgets.kt);
 * button = ShrugButton: min(focusScale, 1.06), frame inset 2 dp, glow 10 dp; nav = home IconButton: library 1.1, no
 * frame; list = settings rows (noZoom + rowBorder); library button = plain tv-material Button 1.1 without frame
 * (theme-v3); swatch = colour dialog swatch: ClickableSurface 1.1 with a fixed 3 dp frame in the focus colour.
 */
#include "focus.h"
#include "anim.h"
#include "app.h"
#include "gfx.h"
#include "theme.h"

#include <string.h>

#define FOCUS_IN_MS 300
#define FOCUS_OUT_MS 500
#define PRESS_MS 120
#define RELEASE_MS 300
#define SLOTS 512

FocusId fid(const void *scope, int a, int b)
{
    uint64_t h = 1469598103934665603ULL;
    uint64_t v[3] = { (uint64_t)(uintptr_t)scope, (uint64_t)(unsigned)a, (uint64_t)(unsigned)b };
    for (int i = 0; i < 3; i++) h = (h ^ v[i]) * 1099511628211ULL;
    return h;
}

FocusId fid_str(const void *scope, const char *key)
{
    uint64_t h = fid(scope, 0, 0);
    for (; key && *key; key++) h = (h ^ (unsigned char)*key) * 1099511628211ULL;
    return h;
}

typedef struct {
    FocusId id;
    Tween tw;
    signed char focused, pressed;
    unsigned seen;
} Ent;

static Ent ents[SLOTS];
static int n_ents;
static unsigned frame_no = 1;

/* pointer hit list: built while drawing, read from the frame before */
#define HITS 256
typedef struct { FocusId id; Rectf r; int focused; } Hit;
static Hit hits[2][HITS];
static int n_hits[2], cur_hits;
static FocusId last_fx;
static int have_last_fx;

static Ent *find(FocusId id)
{
    for (int i = 0; i < n_ents; i++)
        if (ents[i].id == id) return &ents[i];
    return NULL;
}

/* the focused scale of a kind (theme.md 4.1, home.md 3.7) */
static float kind_scale(FocusKind k)
{
    switch (k) {
    case FX_CARD: return T.s.focusScale;
    case FX_BUTTON: return T.s.focusScale < 1.06f ? T.s.focusScale : 1.06f;
    case FX_NAV: case FX_LIB_BUTTON: case FX_SWATCH: return 1.1f;
    default: return 1.0f;
    }
}

static void start(Tween *tw, float to, int ms)
{
    float cur = tween_value(tw);
    if (cur == to && !tw->running) { tween_set(tw, to); return; }
    tw->from = cur;
    tw->to = to;
    tw->t0 = app_now();
    tw->dur_ms = ms;
    tw->e = EASE_LINEAR_OUT_SLOW_IN;
    tw->running = 1;
    app_animating();
}

FocusLook focus_fx(FocusId id, FocusKind kind, int focused, int pressed)
{
    FocusLook f;
    memset(&f, 0, sizeof f);
    focused = focused != 0;
    pressed = focused && pressed;
    float target = focused && !pressed ? kind_scale(kind) : 1.0f;

    last_fx = id;
    have_last_fx = 1;
    Ent *e = find(id);
    if (!e && n_ents < SLOTS) {
        /* a new element is composed unfocused first (Android requests focus after the first composition), so a
         * focused one grows in like a focus change */
        e = &ents[n_ents++];
        memset(e, 0, sizeof *e);
        e->id = id;
        tween_set(&e->tw, 1.0f);
    }
    if (e) {
        if (focused != e->focused || pressed != e->pressed) {
            int ms = focused != e->focused ? (focused ? FOCUS_IN_MS : FOCUS_OUT_MS) : (pressed ? PRESS_MS : RELEASE_MS);
            start(&e->tw, target, ms);
            e->focused = (signed char)focused;
            e->pressed = (signed char)pressed;
        } else if (e->tw.to != target) {
            start(&e->tw, target, FOCUS_IN_MS);   /* the theme's scale changed while focused */
        }
        e->seen = frame_no;
        f.scale = tween_value(&e->tw);
    } else {
        f.scale = target;
    }
    f.t = focused ? 1.0f : 0.0f;          /* colours switch without a fade (theme.md 4.1) */

    float theme_w = T.s.focusStyle == FOCUS_SCALE ? 0.0f : dp(T.s.borderWidth);   /* TvStyle.borderWidth */
    int glow = T.s.focusStyle == FOCUS_GLOW && focused && !pressed;
    f.border = T.c.focus;
    f.glow = argb_fade(T.c.focus, 0.55f);
    switch (kind) {
    case FX_CARD:
        f.border_w = focused ? theme_w : 0;
        f.glow_blur = glow ? dp(14) : 0;
        break;
    case FX_BUTTON:
        f.border_w = focused ? theme_w : 0;
        f.border_inset = dp(2);
        f.glow_blur = glow ? dp(10) : 0;
        break;
    case FX_LIST:
        f.border_w = focused ? theme_w : 0;
        break;
    case FX_SWATCH:
        f.border_w = focused ? dp(3) : 0;
        break;
    default:
        break;
    }
    if (f.border_w <= 0) f.border_w = 0;
    return f;
}

static void hit_add(FocusId id, Rectf r, int focused)
{
    Rectf fr = gfx_frame_rect(r);
    if (fr.w <= 0 || fr.h <= 0) return;
    Hit *h = hits[cur_hits];
    int n = n_hits[cur_hits];
    for (int i = n - 1; i >= 0; i--)
        if (h[i].id == id) { h[i].r = fr; return; }   /* glow then ring: one entry, the later rect */
    if (n >= HITS) return;
    if (focused < 0) {
        Ent *e = find(id);
        focused = e && e->focused;
    }
    h[n].id = id;
    h[n].r = fr;
    h[n].focused = focused;
    n_hits[cur_hits] = n + 1;
}

void focus_hit_rect(FocusId id, Rectf r, int focused) { hit_add(id, r, focused != 0); }

static void hit_last(Rectf r)
{
    if (have_last_fx) hit_add(last_fx, r, -1);
}

static int inside(Rectf r, float x, float y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

int focus_hit_at(float x, float y, FocusId *id, Rectf *r)
{
    const Hit *h = hits[!cur_hits];
    for (int i = n_hits[!cur_hits] - 1; i >= 0; i--)
        if (inside(h[i].r, x, y)) {
            if (id) *id = h[i].id;
            if (r) *r = h[i].r;
            return 1;
        }
    return 0;
}

int focus_hit_focused(FocusId *id, Rectf *r)
{
    const Hit *h = hits[!cur_hits];
    for (int i = n_hits[!cur_hits] - 1; i >= 0; i--)
        if (h[i].focused) {
            if (id) *id = h[i].id;
            if (r) *r = h[i].r;
            return 1;
        }
    return 0;
}

Uint32 focus_hit_frame(void) { return frame_no; }

void focus_glow(Rectf r, float radius_px, const FocusLook *f)
{
    hit_last(r);
    if (f->glow_blur > 0) gfx_glow(r, radius_px, f->glow_blur, f->glow);
}

/* The ring's outline is the shape grown by border_inset (a pill stays a pill); the stroke is centred on it, and
 * gfx strokes lie inside their rect, so the rect grows by another half stroke. */
void focus_ring(Rectf r, float radius_px, const FocusLook *f)
{
    hit_last(r);
    if (f->border_w <= 0) return;
    float in = f->border_inset, half = f->border_w / 2;
    int pill = radius_px * 2 >= (r.w < r.h ? r.w : r.h) - 0.01f;
    Rectf o = rectf(r.x - in - half, r.y - in - half, r.w + 2 * (in + half), r.h + 2 * (in + half));
    float rr = pill ? (o.w < o.h ? o.w : o.h) / 2 : (radius_px > 0 ? radius_px + half : 0);
    gfx_rrect_stroke(o, rr, f->border_w, f->border);
}

void focus_ring_circle(float cx, float cy, float r, const FocusLook *f)
{
    hit_last(rectf(cx - r, cy - r, 2 * r, 2 * r));
    if (f->border_w > 0) gfx_circle_stroke(cx, cy, r + f->border_inset + f->border_w / 2, f->border_w, f->border);
}

int focus_draw_order(int i, int focus_i, int n)
{
    if (focus_i < 0 || focus_i >= n) return i;
    if (i == n - 1) return focus_i;
    return i < focus_i ? i : i + 1;
}

/* end of a drawn frame: ids that were not drawn are forgotten (their animation state with them) */
void focus_gc(void)
{
    int k = 0;
    for (int i = 0; i < n_ents; i++)
        if (ents[i].seen == frame_no) ents[k++] = ents[i];
    n_ents = k;
    frame_no++;
    cur_hits = !cur_hits;
    n_hits[cur_hits] = 0;
    have_last_fx = 0;
}
