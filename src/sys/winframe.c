/* See winframe.h. */
#include "winframe.h"

#include <math.h>

#define UI_W 1920            /* the TV's frame: the UI's size at 100 % */
#define UI_H 1080

static int in(int v, int lo, int hi) { return v >= lo && v < hi; }

WfRect wf_button(const WfFrame *f, WfZone b)
{
    WfRect r = { 0, 0, 0, 0 };
    if (f->bar <= 0 || f->full || b < WFZ_MIN || b > WFZ_CLOSE) return r;
    r.w = f->btn_w;
    r.h = f->bar;
    r.x = f->w - (WFZ_CLOSE - b + 1) * f->btn_w;
    return r;
}

WfZone wf_zone(const WfFrame *f, int x, int y)
{
    if (f->full || x < 0 || y < 0 || x >= f->w || y >= f->h) return WFZ_CLIENT;
    if (!f->maxed && f->border > 0) {
        int b = f->border, c = 2 * f->border;         /* corners are easier to catch than the edges */
        int top = y < b, bottom = y >= f->h - b, left = x < b, right = x >= f->w - b;
        int ctop = y < c, cbottom = y >= f->h - c, cleft = x < c, cright = x >= f->w - c;
        if ((top && cleft) || (left && ctop)) return WFZ_TOPLEFT;
        if ((top && cright) || (right && ctop)) return WFZ_TOPRIGHT;
        if ((bottom && cleft) || (left && cbottom)) return WFZ_BOTTOMLEFT;
        if ((bottom && cright) || (right && cbottom)) return WFZ_BOTTOMRIGHT;
        if (top) return WFZ_TOP;
        if (bottom) return WFZ_BOTTOM;
        if (left) return WFZ_LEFT;
        if (right) return WFZ_RIGHT;
    }
    if (f->bar <= 0 || y >= f->bar) return WFZ_CLIENT;
    for (int b = WFZ_MIN; b <= WFZ_CLOSE; b++) {
        WfRect r = wf_button(f, (WfZone)b);
        if (in(x, r.x, r.x + r.w)) return (WfZone)b;
    }
    return WFZ_CAPTION;
}

void wf_base(int percent, int *bw, int *bh)
{
    if (percent < 50) percent = 50;
    if (percent > 100) percent = 100;
    *bw = (UI_W * 100 + percent / 2) / percent;
    *bh = (UI_H * 100 + percent / 2) / percent;
}

void wf_layout(int w, int h, int strip_px, int base_w, int base_h, WfLayout *o)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (base_w < UI_W) base_w = UI_W;
    if (base_h < UI_H) base_h = UI_H;
    if (strip_px < 0) strip_px = 0;
    if (strip_px > h / 2) strip_px = h / 2;
    /* window px per canvas unit: the base fits below the strip, the longer side of the window grows the UI */
    double s = fmin((double)w / base_w, (double)(h - strip_px) / base_h);
    if (s <= 0) s = 1.0 / base_h;
    int bar = strip_px ? (int)ceil(strip_px / s - 1e-9) : 0;
    int lw = (int)floor(w / s + 0.5), lh = (int)floor(h / s + 0.5);
    if (lw < base_w) lw = base_w;
    if (lh < base_h + bar) lh = base_h + bar;
    int uw = lw, uh = lh - bar;
    if (uw > uh * WF_ASPECT_MAX) uw = (int)(uh * WF_ASPECT_MAX);   /* beyond 32:9: margins beside the UI */
    if (uh > uw / WF_ASPECT_MIN) uh = (int)(uw / WF_ASPECT_MIN);   /* beyond 4:3: margins above and below */
    o->log_w = lw;
    o->log_h = lh;
    o->bar_l = bar;
    o->scale = fmin((double)w / lw, (double)h / lh);   /* SDL's own pick for this canvas */
    o->ui.w = uw;
    o->ui.h = uh;
    o->ui.x = (lw - uw) / 2;
    o->ui.y = bar + (lh - bar - uh) / 2;
}
