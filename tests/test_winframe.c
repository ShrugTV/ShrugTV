/* Tests for src/sys/winframe.c: the title bar's hit-test zones and the canvas layout of
 * the Windows app. python tools/build.py test --only test_winframe */
#include "winframe.h"

#include <stdio.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    WfFrame f = { 1280, 752, 32, 46, 6, 0, 0 };
    /* bar: caption, the three buttons at the right end, resize bands and corners around it */
    CHECK(wf_zone(&f, 600, 16) == WFZ_CAPTION);
    CHECK(wf_zone(&f, 1279 - 10, 16) == WFZ_CLOSE);
    CHECK(wf_zone(&f, 1280 - 46 - 1, 16) == WFZ_MAX);
    CHECK(wf_zone(&f, 1280 - 92 - 1, 16) == WFZ_MIN);
    CHECK(wf_zone(&f, 1280 - 138 - 1, 16) == WFZ_CAPTION);
    CHECK(wf_zone(&f, 600, 400) == WFZ_CLIENT);
    CHECK(wf_zone(&f, 600, 32) == WFZ_CLIENT);       /* first row below the bar */
    CHECK(wf_zone(&f, 600, 2) == WFZ_TOP);
    CHECK(wf_zone(&f, 1279, 2) == WFZ_TOPRIGHT);
    CHECK(wf_zone(&f, 1279, 8) == WFZ_TOPRIGHT);     /* corner band is twice the edge */
    CHECK(wf_zone(&f, 1279, 400) == WFZ_RIGHT);
    CHECK(wf_zone(&f, 0, 400) == WFZ_LEFT);
    CHECK(wf_zone(&f, 3, 3) == WFZ_TOPLEFT);
    CHECK(wf_zone(&f, 600, 751) == WFZ_BOTTOM);
    CHECK(wf_zone(&f, 1279, 751) == WFZ_BOTTOMRIGHT);
    CHECK(wf_zone(&f, 0, 751) == WFZ_BOTTOMLEFT);
    CHECK(wf_zone(&f, -1, 10) == WFZ_CLIENT);
    WfRect r = wf_button(&f, WFZ_CLOSE);
    CHECK(r.x == 1234 && r.w == 46 && r.h == 32 && r.y == 0);
    /* maximised: no resize bands, the top row is the caption (dragging it down restores) */
    f.maxed = 1;
    CHECK(wf_zone(&f, 600, 0) == WFZ_CAPTION);
    CHECK(wf_zone(&f, 1279, 0) == WFZ_CLOSE);
    CHECK(wf_zone(&f, 0, 400) == WFZ_CLIENT);
    /* bar hidden over a video: the top is the page (mouse moves there bring the bar back), edges still resize */
    f.maxed = 0;
    f.bar = 0;
    CHECK(wf_zone(&f, 600, 16) == WFZ_CLIENT);
    CHECK(wf_zone(&f, 600, 1) == WFZ_TOP);
    r = wf_button(&f, WFZ_MIN);
    CHECK(r.w == 0);
    /* full screen: everything is the page */
    f.bar = 32;
    f.full = 1;
    CHECK(wf_zone(&f, 600, 16) == WFZ_CLIENT);
    CHECK(wf_zone(&f, 0, 0) == WFZ_CLIENT);

    /* the base per "Interface size" */
    int bw, bh;
    wf_base(100, &bw, &bh);
    CHECK(bw == 1920 && bh == 1080);
    wf_base(80, &bw, &bh);
    CHECK(bw == 2400 && bh == 1350);
    wf_base(70, &bw, &bh);
    CHECK(bw == 2743 && bh == 1543);
    wf_base(90, &bw, &bh);
    CHECK(bw == 2133 && bh == 1200);
    wf_base(150, &bw, &bh);                          /* never larger than the TV's */
    CHECK(bw == 1920 && bh == 1080);

    /* layout at 100 %: 16:9 window plus the strip fills exactly, no margin */
    WfLayout l;
    wf_layout(1280, 752, 32, 1920, 1080, &l);
    CHECK(l.bar_l == 48);
    CHECK(l.log_w == 1920 && l.log_h == 1128);
    CHECK(l.ui.x == 0 && l.ui.y == 48 && l.ui.w == 1920 && l.ui.h == 1080);
    /* maximised on 2560x1392 (task bar): the UI as wide as the window, no pillars any more */
    wf_layout(2560, 1392, 32, 1920, 1080, &l);
    CHECK(l.bar_l == 26);
    CHECK(l.log_h == 1106);
    CHECK(l.log_w >= 2030 && l.log_w <= 2040);
    CHECK(l.ui.x == 0 && l.ui.y == 26 && l.ui.w == l.log_w && l.ui.h == 1080);
    CHECK(l.log_w * l.scale <= 2560.5 && l.log_h * l.scale <= 1392.5 && l.log_h * l.scale >= 1391);
    /* the same window at 80 %: at least 2400x1350 below the strip */
    wf_layout(2560, 1392, 32, 2400, 1350, &l);
    CHECK(l.bar_l == 32);
    CHECK(l.ui.h == 1350 && l.ui.y == 32 && l.ui.x == 0 && l.ui.w == l.log_w);
    CHECK(l.log_w >= 2538 && l.log_w <= 2544);
    /* the player (no strip) at 80 % on 3440x1440: 3225x1350 */
    wf_layout(3440, 1440, 0, 2400, 1350, &l);
    CHECK(l.bar_l == 0 && l.ui.w == 3225 && l.ui.h == 1350 && l.ui.x == 0 && l.ui.y == 0);
    /* tall window: the UI grows down to 4:3, the rest above and below in the background colour */
    wf_layout(800, 1000, 32, 1920, 1080, &l);
    CHECK(l.log_w == 1920 && l.ui.x == 0 && l.ui.w == 1920);
    CHECK(l.ui.h == 1440);
    CHECK(l.ui.y == l.bar_l + (l.log_h - l.bar_l - 1440) / 2);
    /* full screen 16:9: plain 1920x1080 */
    wf_layout(1920, 1080, 0, 1920, 1080, &l);
    CHECK(l.log_w == 1920 && l.log_h == 1080 && l.bar_l == 0 && l.ui.x == 0 && l.ui.y == 0 && l.scale == 1.0);
    CHECK(l.ui.w == 1920 && l.ui.h == 1080);
    /* 21:9 fills; 4:3 fills; beyond 32:9 the UI stops growing and is centred */
    wf_layout(2560, 1080, 0, 1920, 1080, &l);
    CHECK(l.log_w == 2560 && l.log_h == 1080 && l.ui.x == 0 && l.ui.w == 2560);
    wf_layout(1024, 768, 0, 1920, 1080, &l);
    CHECK(l.log_w == 1920 && l.log_h == 1440 && l.ui.y == 0 && l.ui.h == 1440);
    wf_layout(5120, 1080, 0, 1920, 1080, &l);
    CHECK(l.ui.w == 3840 && l.ui.x == 640 && l.ui.h == 1080);
    /* a base below the TV's frame is raised to it */
    wf_layout(1920, 1080, 0, 100, 100, &l);
    CHECK(l.ui.w == 1920 && l.ui.h == 1080);

    if (failures) { printf("test_winframe: %d failure(s)\n", failures); return 1; }
    printf("test_winframe: ok\n");
    return 0;
}
