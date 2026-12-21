/* Geometry of the Windows app's own window frame: the title bar's zones for the hit test
 * and the canvas the UI is scaled into. Pure and portable (no Win32, no SDL calls), so tests/test_winframe.c
 * checks it on every build; only winapp.c uses it. All sizes in window pixels unless named _l (canvas units). */
#ifndef SHRUG_WINFRAME_H
#define SHRUG_WINFRAME_H

typedef enum {
    WFZ_CLIENT, WFZ_CAPTION, WFZ_MIN, WFZ_MAX, WFZ_CLOSE,
    WFZ_TOPLEFT, WFZ_TOP, WFZ_TOPRIGHT, WFZ_RIGHT, WFZ_BOTTOMRIGHT, WFZ_BOTTOM, WFZ_BOTTOMLEFT, WFZ_LEFT
} WfZone;

typedef struct {
    int w, h;          /* client area = the whole window */
    int bar;           /* height of the visible title bar, 0 = none (full screen, hidden over a video) */
    int btn_w;         /* width of one of the three buttons at the right end of the bar */
    int border;        /* resize band along the edges (not maximised, not full screen) */
    int maxed, full;
} WfFrame;

typedef struct { int x, y, w, h; } WfRect;

WfZone wf_zone(const WfFrame *f, int x, int y);
WfRect wf_button(const WfFrame *f, WfZone b);        /* WFZ_MIN, WFZ_MAX or WFZ_CLOSE; 0x0 without a bar */

/* The canvas handed to SDL_RenderSetLogicalSize: as wide and high as the window in canvas units (so SDL leaves no
 * letterbox of its own), a strip of bar_l units at the top for the title bar, and below it the UI. The UI is at least
 * base_w x base_h (1920x1080 divided by the "Interface size") and takes the window's shape
 *: a wider window gives a wider UI, a taller one a taller UI, so no margin is left. Only beyond
 * WF_ASPECT_MIN..WF_ASPECT_MAX (4:3 to 32:9) does the UI stop growing; the rest goes beside or under it, centred, in
 * the app's background colour. */
#define WF_ASPECT_MIN (4.0 / 3.0)
#define WF_ASPECT_MAX (32.0 / 9.0)

typedef struct {
    int log_w, log_h;  /* canvas */
    int bar_l;         /* strip height in canvas units, 0 = none */
    double scale;      /* window px per canvas unit, as SDL computes it */
    WfRect ui;         /* the UI's viewport in canvas units = SCREEN_W x SCREEN_H of the Windows app */
} WfLayout;

void wf_layout(int w, int h, int strip_px, int base_w, int base_h, WfLayout *out);

/* The UI's least size for an "Interface size" in percent (100 = the TV's 1920x1080; 50..100, others clamp) */
void wf_base(int percent, int *base_w, int *base_h);

#endif
