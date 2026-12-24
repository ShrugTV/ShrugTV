/*
 * Animated focus effects (focus.h; theme.md 4, home.md 3.7). Measured in tv-material 1.1.0 (javap, 2026-12-01):
 *  - SurfaceScaleKt.defaultScaleAnimationSpec: tween 300 ms on Focus, 500 ms on Unfocus, 120 ms on Press, 300 ms on
 *    Release/Cancel, easing SurfaceScaleTokens.enterEasing = CubicBezierEasing(0, 0, 0.2, 1);
 *  - CardDefaults.scale / ButtonDefaults.scale: pressedScale defaults to scale (1.0), focusedScale 1.1;
 *  - CardDefaults/ButtonDefaults.border: pressedBorder defaults to focusedBorder; .glow: pressedGlow defaults to the
 *    unfocused glow (none), so a held OK drops the glow and keeps the frame;
 *  - SurfaceBorderNode.draw: canvas inset by -inset (outwards), outline of the shape for that size, drawOutline with
 *    Stroke(width): the stroke is centred on the outline.
 * "Animations: Reduced" does not stop the focus scale (theme.md 4.4: it only drives cross-fades and the splash), "Off"
 * makes it jump (anim_still).
 * Per kind (Android sources): card = CardDefaults.scale(focusScale) + focusFrame + focusGlow 14 dp (Widgets.kt);
 * nav = home IconButton: library 1.1, no frame; library button = plain tv-material Button 1.1 without frame
 * (theme-v3); swatch = colour dialog swatch: ClickableSurface 1.1 with a fixed 3 dp frame in the focus colour.
 * The app's one focus language (the author's "buttons B") departs from Android for buttons and rows:
 * a lit button is a white pill at 1.10 (1.0 when the theme's focus scale is off) with a soft shadow (y 8 px, blur
 * 28 px, black 45 %) and no frame or glow in any focus style; nav items and library buttons get the same shadow; list
 * rows have no frame (their white fill shows the focus, widgets.c).
 * Desktop mouse mode (keys_mouse_mode): the hover takes the focus look's place - half the focus
 * scale, a thin faded frame on cards, no glow, no frame on buttons and rows (their fill shows it, focus_lit) - and the
 * focused element is drawn as if unfocused. The hit list keeps the real focus: the pointer steers by it.
 */
#include "focus.h"
#include "anim.h"
#include "app.h"
#include "gfx.h"
#include "keys.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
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
    signed char focused, pressed;   /* the screen's focus (hit list) */
    signed char lit;                /* what the scale animates to: the focus, or the hover in mouse mode */
    unsigned seen;
} Ent;

static Ent ents[SLOTS];
static int n_ents;
static unsigned frame_no = 1;

/* pointer hit list: built while drawing, read from the frame before */
#define HITS 256
#define SCROLLS 64
typedef FocusHit Hit;
static Hit hits[2][HITS];
static int n_hits[2], cur_hits;
static FocusId last_fx;
static int have_last_fx;
/* the scrollers read while drawing, in order (focus_scroll_note), per frame like the hits. A scroller's elements are
 * the ones drawn while the clip pushed after it was read is still open (depth, mark); parent: the scroller around it */
typedef struct { void *sc; int depth; unsigned mark, pushes; int parent; } Note;
static Note notes[2][SCROLLS];
static void *scrolls[2][SCROLLS];
static int n_scrolls[2];

/* desktop mouse mode: the pointer and the element under it */
#define TIP_MS 600
static struct { float x, y; int in; } pointer;
static FocusId hover_id;
static int hover_on;
static Uint32 hover_t0;

/* no focus under a dialog: the probe of the covering overlay, and whether its own draw began */
static int (*cover_probe)(void);
static int cover_drawn;
static unsigned cover_frame;      /* frame_no the cached answer belongs to */
static int cover_on;

void focus_cover(int (*covers)(void)) { cover_probe = covers; cover_frame = 0; }
void focus_cover_drawn(void) { cover_drawn = 1; }

int focus_covered(void)
{
    if (cover_drawn || !cover_probe) return 0;
    if (cover_frame != frame_no) {   /* the stack does not change while a frame is drawn: ask once per frame */
        cover_on = cover_probe() != 0;
        cover_frame = frame_no;
    }
    return cover_on;
}

#define SHADOW_BLUR 28.0f
#define SHADOW_DY 8.0f
#define SHADOW_C 0x73000000u      /* black 45 % */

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
    case FX_BUTTON: return T.s.focusScale > 1.0f ? 1.10f : 1.0f;   /* buttons B */
    case FX_NAV: case FX_LIB_BUTTON: case FX_SWATCH: return 1.1f;
    default: return 1.0f;
    }
}

static void start(Tween *tw, float to, int ms)
{
    float cur = tween_value(tw);
    if ((cur == to && !tw->running) || anim_still()) { tween_set(tw, to); return; }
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
    int covered = focus_covered();
    if (covered) focused = 0;            /* the page under a dialog */
    int mouse = keys_mouse_mode();
    int lit = covered ? 0 : mouse ? hover_on && id == hover_id : focused;
    pressed = lit && focused && pressed;
    float ks = kind_scale(kind);
    if (mouse) ks = 1.0f + (ks - 1.0f) * 0.5f;     /* a hover is a lighter touch than the TV's focus */
    float target = lit && !pressed ? ks : 1.0f;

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
        e->focused = (signed char)focused;
        if (lit != e->lit || pressed != e->pressed) {
            int ms = lit != e->lit ? (lit ? FOCUS_IN_MS : FOCUS_OUT_MS) : (pressed ? PRESS_MS : RELEASE_MS);
            start(&e->tw, target, ms);
            e->lit = (signed char)lit;
            e->pressed = (signed char)pressed;
        } else if (e->tw.to != target) {
            start(&e->tw, target, FOCUS_IN_MS);   /* the theme's scale changed while focused */
        }
        e->seen = frame_no;
        f.scale = tween_value(&e->tw);
        /* as good as there: the rect it rests with. 1e-7 wider, a pill of 202.5 px rounded the other way, and shape.c
         * baked it in a size no later frame draws */
        if (fabsf(f.scale - target) < 1e-6f) f.scale = target;
    } else {
        f.scale = target;
    }
    f.t = lit ? 1.0f : 0.0f;              /* colours switch without a fade (theme.md 4.1) */

    float theme_w = T.s.focusStyle == FOCUS_SCALE ? 0.0f : dp(T.s.borderWidth);   /* TvStyle.borderWidth */
    int glow = T.s.focusStyle == FOCUS_GLOW && focused && !pressed;
    f.border = T.c.focus;
    f.glow = argb_fade(T.c.focus, 0.55f);
    if (lit && !pressed && (kind == FX_BUTTON || kind == FX_LIB_BUTTON || kind == FX_NAV)) {
        f.shadow_blur = SHADOW_BLUR;   /* buttons B: the lit pill floats */
        f.shadow_dy = SHADOW_DY;
        f.shadow = SHADOW_C;
    }
    if (mouse) {
        /* no TV frame and no glow with the mouse: a thin faded frame shows which card the pointer is on */
        if (kind == FX_CARD && lit) {
            f.border_w = dp(1.5f);
            f.border = argb_fade(T.c.focus, 0.6f);
        }
        return f;
    }
    switch (kind) {
    case FX_CARD:
        f.border_w = focused ? theme_w : 0;
        f.glow_blur = glow ? dp(14) : 0;
        break;
    case FX_BUTTON:
    case FX_LIST:
        break;                    /* buttons B: no frame, no glow; the fill shows the focus */
    case FX_SWATCH:
        f.border_w = focused ? dp(3) : 0;
        break;
    default:
        break;
    }
    if (f.border_w <= 0) f.border_w = 0;
    return f;
}

/* the innermost scroller whose clip is open now: read at depth d under the clip it saw there (mark), and the clip at
 * level d + 1 was pushed after it was read */
static int open_note(void)
{
    int depth = gfx_clip_depth();
    const Note *nt = notes[cur_hits];
    for (int k = n_scrolls[cur_hits] - 1; k >= 0; k--)
        if (depth > nt[k].depth && gfx_clip_serial(nt[k].depth) == nt[k].mark &&
            gfx_clip_serial(nt[k].depth + 1) > nt[k].pushes)
            return k;
    return -1;
}

static void hit_add(FocusId id, Rectf r, int focused)
{
    if (focus_covered()) return;         /* a modal overlay takes every key: nothing under it can be clicked */
    Rectf fr = gfx_frame_rect(r);
    if (fr.w <= 0 || fr.h <= 0) return;
    Hit *h = hits[cur_hits];
    int n = n_hits[cur_hits];
    for (int i = n - 1; i >= 0; i--)
        if (id && h[i].id == id) { h[i].r = fr; return; }   /* glow then ring: one entry, the later rect */
    if (n >= HITS) return;
    if (focused < 0) {
        Ent *e = find(id);
        focused = e && e->focused;
    }
    h[n].id = id;
    h[n].r = fr;
    h[n].focused = focused;
    h[n].seq = open_note();
    h[n].tip[0] = 0;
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
            if (!h[i].id) return 0;      /* a panel: it hides what lies beneath */
            if (id) *id = h[i].id;
            if (r) *r = h[i].r;
            return 1;
        }
    return 0;
}

int focus_hit_find(FocusId id, Rectf *r)
{
    const Hit *h = hits[!cur_hits];
    for (int i = n_hits[!cur_hits] - 1; i >= 0; i--)
        if (h[i].id == id) {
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

/* ---- desktop mouse mode ---- */

static void hover_update(void)
{
    FocusId id = 0;
    int on = pointer.in && keys_mouse_mode() && focus_hit_at(pointer.x, pointer.y, &id, NULL);
    if (on == hover_on && (!on || id == hover_id)) return;
    hover_on = on;
    hover_id = on ? id : 0;
    hover_t0 = app_now();
    app_dirty();
    if (on) app_dirty_at(hover_t0 + TIP_MS);     /* the tooltip, if the element has one */
}

void focus_pointer_at(float x, float y)
{
    pointer.x = x;
    pointer.y = y;
    pointer.in = 1;
    hover_update();
}

void focus_pointer_leave(void)
{
    pointer.in = 0;
    hover_update();
}

int focus_hovered(FocusId *id)
{
    if (!hover_on || !keys_mouse_mode()) return 0;
    if (id) *id = hover_id;
    return 1;
}

Uint32 focus_hover_since(void) { return hover_on ? hover_t0 : 0; }

int focus_lit(FocusId id, int focused)
{
    if (focus_covered()) return 0;
    if (!keys_mouse_mode()) return focused;
    return hover_on && id == hover_id;
}

void focus_hit_tip(FocusId id, const char *text)
{
    Hit *h = hits[cur_hits];
    for (int i = n_hits[cur_hits] - 1; i >= 0; i--)
        if (h[i].id == id) {
            snprintf(h[i].tip, sizeof h[i].tip, "%s", text ? text : "");
            return;
        }
}

void focus_scroll_note(void *scroller)
{
    int n = n_scrolls[cur_hits], depth = gfx_clip_depth();
    if (n > 0 && scrolls[cur_hits][n - 1] == scroller && notes[cur_hits][n - 1].depth == depth) return;
    if (n >= SCROLLS) return;
    Note *nt = &notes[cur_hits][n];
    nt->parent = open_note();
    nt->sc = scroller;
    nt->depth = depth;
    nt->mark = gfx_clip_serial(depth);
    nt->pushes = gfx_clip_pushes();
    scrolls[cur_hits][n] = scroller;
    n_scrolls[cur_hits] = n + 1;
}

int focus_hit_list(int done, const FocusHit **out)
{
    int k = done ? !cur_hits : cur_hits;
    *out = hits[k];
    return n_hits[k];
}

int focus_scroll_list(void *const **out)
{
    *out = scrolls[!cur_hits];
    return n_scrolls[!cur_hits];
}

int focus_scroll_parent(int k) { return k >= 0 && k < n_scrolls[!cur_hits] ? notes[!cur_hits][k].parent : -1; }

void focus_glow(Rectf r, float radius_px, const FocusLook *f)
{
    hit_last(r);
    if (f->shadow_blur > 0 && ARGB_A(f->shadow))
        gfx_glow(rectf(r.x, r.y + f->shadow_dy, r.w, r.h), radius_px, f->shadow_blur, f->shadow);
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

void focus_over_video(FocusLook *f)
{
    f->border = ARGB(ARGB_A(f->border), TV.c.focus);
    f->glow = ARGB(ARGB_A(f->glow), TV.c.focus);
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
    n_scrolls[cur_hits] = 0;
    have_last_fx = 0;
    cover_drawn = 0;
    hover_update();              /* the frame just drawn may have moved something under a resting pointer */
}
