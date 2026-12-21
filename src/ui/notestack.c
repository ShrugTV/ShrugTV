/*
 * The note stack (notestack.h). Before it, the raid card, the notice card, the centre note ("No
 * further channel in this row") and the toast each had their own place and box and covered one another. Now they
 * share one column top right under the clock, one box shape, and at most two show at once. The box is two cached
 * primitives (rounded fill and stroke); nothing is rasterised per frame.
 */
#include "notestack.h"
#include "app.h"
#include "gfx.h"
#include "theme.h"

#define NS_FILL 0xE6101014u       /* dark glass, opaque enough for white text over a bright picture */
#define NS_STROKE 0x2EFFFFFFu     /* 1.5 dp white at 18 %, the outline of the shared glass look */
#define NS_FILL_SOLID 0xFF101014u /* the same colour, opaque: over a status card (ns_solid) */

static int active, count, last_busy, solid;
static float right_x, next_y;

void ns_open(float right, float top)
{
    active = 1;
    count = 0;
    solid = 0;
    right_x = right;
    next_y = top;
}

int ns_place(float w, float h, Rectf *out)
{
    if (!active || count >= NS_MAX) return 0;
    if (w > NS_MAX_W) w = NS_MAX_W;
    *out = rectf(right_x - w, next_y, w, h);
    next_y += h + NS_GAP;
    count++;
    return 1;
}

int ns_active(void) { return active; }
int ns_count(void) { return count; }

void ns_frame_end(int screen_slots)
{
    last_busy = active ? screen_slots : 0;
    active = 0;
    count = 0;
    solid = 0;
}

void ns_solid(int on) { solid = on != 0; }

int ns_last_busy(void) { return last_busy; }

void ns_box(Rectf r, float alpha)
{
    gfx_push_alpha(alpha);
    gfx_rrect(r, NS_RADIUS, solid ? NS_FILL_SOLID : NS_FILL);
    gfx_rrect_stroke(r, NS_RADIUS, dp(1.5f), NS_STROKE);
    gfx_pop_alpha();
}

float ns_fade(Uint32 since, Uint32 now)
{
    Uint32 el = now - since;
    if (el >= NS_FADE_MS) return 1.0f;
    app_animating();
    float f = (float)el / NS_FADE_MS;
    return 1 - (1 - f) * (1 - f);
}
