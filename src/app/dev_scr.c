/*
 * PC-only testdrive word of the screen stack (P00b):
 *   nav_fade_is <0|1>   whether a page transition lies over the last drawn frame; logs its alpha, frames so far and the
 *                       time of the snapshot, and reports them as metrics fade_alpha, fade_frames, fade_capture_us
 */
#ifdef SHRUG_DESKTOP
#include "scr.h"

#include "reg.h"
#include "testdrive.h"

#include <stdlib.h>

void nav_fade_info(int *on, float *alpha, unsigned *capture_us, unsigned *frames);   /* scr.c */

REGISTER_TD("nav_fade_is", td_nav_fade_is);
int td_nav_fade_is(const char *args)
{
    int on;
    float a;
    unsigned us, frames;
    nav_fade_info(&on, &a, &us, &frames);
    td_metric("fade_alpha", a);
    td_metric("fade_frames", frames);
    td_metric("fade_capture_us", us);
    td_log("nav fade %d, alpha %.2f, frames %u, capture %u us", on, a, frames, us);
    if (on != atoi(args)) td_fail("nav_fade_is: %d, expected %s", on, args);
    return 0;
}
#endif
