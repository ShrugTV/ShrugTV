/* The time bar with chapters (chapterbar.h). */
#include "chapterbar.h"

#include "gfx.h"
#include "scale.h"
#include "theme.h"

float chapterbar_height(int focused) { return focused ? 10.0f : 6.0f; }

void chapterbar_piece(float x0, float x1, float y, float th, int l, int r, Argb c)
{
    if (x1 - x0 <= 0.5f) return;
    float rr = th / 2;
    if (rr > (x1 - x0) / 2) rr = (x1 - x0) / 2;
    if (!l && !r) { gfx_fill(rectf(x0, y, x1 - x0, th), c); return; }
    gfx_rrect_corners(rectf(x0, y, x1 - x0, th), l ? rr : 0, r ? rr : 0, r ? rr : 0, l ? rr : 0, c);
}

float chapterbar_track(float x, float w, float cy, int focused, long pos, long dur, const VodChapter *ch, int nch,
                       Argb accent)
{
    float th = chapterbar_height(focused), ty = cy - th / 2;
    float prog = (float)pos / (float)dur;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    float played = w * prog;
    if (!nch) {
        chapterbar_piece(x, x + w, ty, th, 1, 1, TV_TRACK);
        chapterbar_piece(x, x + played, ty, th, 1, played >= w - 0.5f, accent);
        return played;
    }
    for (int i = 0; i < nch; i++) {
        float x0 = w * (float)ch[i].pos_ms / (float)dur;
        float x1 = w * (float)chapter_end_ms(ch, nch, i, dur) / (float)dur;
        int first = i == 0, last = i == nch - 1 || x1 >= w;
        float s = x0 + (!first ? dp(1) : 0), e = x1 - (!last ? dp(1) : 0);
        /* chapters reaching past the end (a recording still growing, a duration the pipeline reports short) stay
         * inside the track instead of running to the screen edge */
        if (e > w) e = w;
        if (e <= s) continue;
        Argb c = chapter_color(ch[i].name);
        chapterbar_piece(x + s, x + e, ty, th, first, last, argb_fade(c, 0.3f));
        float pe = played < e ? played : e;
        if (pe > s) chapterbar_piece(x + s, x + pe, ty, th, first, last && pe >= e - 0.5f, c);
        if (last) break;
    }
    return played;
}

float chapterbar_playhead(float x, float w, float cy, int focused, float played)
{
    float r = focused ? dp(8) : dp(5);
    float hx = played < r ? r : played > w - r ? w - r : played;
    if (focused) gfx_glow(rectf(x + hx - r, cy - r + dp(1), 2 * r, 2 * r), r, dp(6), 0x80000000);
    gfx_circle(x + hx, cy, r, 0xFFFFFFFF);
    return hx;
}
