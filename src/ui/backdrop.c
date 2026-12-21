/* See backdrop.h. Moved out of the hero (P21) for the channel page's backdrop: one texture for
 * both pages instead of a second 5.2 MB copy.
 *
 * HeroGradient (HomeScreen.kt L258-L276): Android paints a 240 x 85 bitmap and stretches it to 1920 x 680. Pass 1 over
 * x 0..0.7 w: B at 0.96 x heroDim, 0.75 x heroDim at 0.543, transparent; pass 2 over y 0.55 h..h: transparent to B,
 * source-over. Pass 1 is stronger here (H3): Android's falls under 75 % from the middle of the
 * text on, so a bright picture showed through the title, the description and the buttons. Here B at 0.96 x heroDim
 * to x 520, 0.88 x heroDim at x 1100 (behind the longest description and the buttons), transparent at x 1500. Here the same two passes are computed once per (background, heroDim) at the drawn size, so a frame
 * draws one unscaled texture: stretched, the two shades cost 9 ms per frame in the software renderer (measured
 * 2026-12-01: 13.4 ms with them, 4.5 ms without); one unscaled texture is a plain copy on the TV's GPU as well.
 * Skia interpolates gradient colours unpremultiplied; Color.Transparent is transparent black. */
#include "backdrop.h"

#include "gfx.h"
#include "theme.h"

#include <stdlib.h>
#include <string.h>

/* pass 1 in px of the 1920 px frame (H3) */
#define H_FULL_X 520.0f
#define H_TEXT_X 1100.0f
#define H_END_X 1500.0f

static SDL_Texture *grad_tex;
static Argb grad_bg;
static float grad_dim = -1;

static void grad_stop(float t, const float *pos, const float *al, const float (*rgb)[3], int n, float out[4])
{
    int i = 0;
    while (i < n - 2 && t > pos[i + 1]) i++;
    float u = pos[i + 1] > pos[i] ? (t - pos[i]) / (pos[i + 1] - pos[i]) : 0;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    for (int c = 0; c < 3; c++) out[c] = rgb[i][c] + (rgb[i + 1][c] - rgb[i][c]) * u;
    out[3] = al[i] + (al[i + 1] - al[i]) * u;
}

int backdrop_ready(void)
{
    return grad_tex && grad_bg == T.c.background && grad_dim == T.s.heroDim;
}

int backdrop_bake(void)
{
    if (backdrop_ready()) return 0;
    Argb b = T.c.background;
    float dim = T.s.heroDim;
    int w = (int)BACKDROP_W, h = (int)BACKDROP_H;
    SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!sf) return 0;
    float br = ARGB_R(b) / 255.0f, bg = ARGB_G(b) / 255.0f, bb = ARGB_B(b) / 255.0f;
    float a0 = 0.96f * dim > 1 ? 1 : 0.96f * dim, a1 = 0.88f * dim > 1 ? 1 : 0.88f * dim;
    const float hpos[4] = { 0, H_FULL_X / H_END_X, H_TEXT_X / H_END_X, 1 }, hal[4] = { a0, a0, a1, 0 };
    const float hrgb[4][3] = { { br, bg, bb }, { br, bg, bb }, { br, bg, bb }, { 0, 0, 0 } };
    const float vpos[2] = { 0, 1 }, val[2] = { 0, 1 };
    const float vrgb[2][3] = { { 0, 0, 0 }, { br, bg, bb } };
    /* pass 1 per column; pass 2 in bitmap rows (85), as the stretched bitmap samples them */
    float *row = malloc(sizeof(float) * 4 * (size_t)w);
    if (!row) { SDL_FreeSurface(sf); return 0; }
    for (int x = 0; x < w; x++) {
        float px = (x + 0.5f) * BACKDROP_W / w;
        float *o = row + 4 * x;
        if (px < H_END_X) {
            /* smoothstep inside the last stretch: no visible edge where the shade ends */
            grad_stop(px / H_END_X, hpos, hal, hrgb, 4, o);
            if (px > H_TEXT_X) {
                float u = (px - H_TEXT_X) / (H_END_X - H_TEXT_X);
                o[3] = a1 * (1 - u * u * (3 - 2 * u));
            }
        } else o[0] = o[1] = o[2] = o[3] = 0;
    }
    for (int y = 0; y < h; y++) {
        float by = (y + 0.5f) * 85.0f / h, v[4] = { 0, 0, 0, 0 };
        if (by >= 46.75f) grad_stop((by - 46.75f) / 38.25f, vpos, val, vrgb, 2, v);
        Uint32 *px = (Uint32 *)((Uint8 *)sf->pixels + (size_t)y * (size_t)sf->pitch);
        for (int x = 0; x < w; x++) {
            const float *d = row + 4 * x;
            /* premultiplied source-over: pass 2 over pass 1 */
            float oa = v[3] + d[3] * (1 - v[3]);
            float pr = v[0] * v[3] + d[0] * d[3] * (1 - v[3]);
            float pg = v[1] * v[3] + d[1] * d[3] * (1 - v[3]);
            float pb = v[2] * v[3] + d[2] * d[3] * (1 - v[3]);
            Uint32 A = (Uint32)(oa * 255 + 0.5f), R = 0, G = 0, B = 0;
            if (oa > 0) {
                R = (Uint32)(pr / oa * 255 + 0.5f);
                G = (Uint32)(pg / oa * 255 + 0.5f);
                B = (Uint32)(pb / oa * 255 + 0.5f);
            }
            px[x] = A << 24 | (R > 255 ? 255 : R) << 16 | (G > 255 ? 255 : G) << 8 | (B > 255 ? 255 : B);
        }
    }
    free(row);
    SDL_Texture *t = gfx_create_texture(sf);
    SDL_FreeSurface(sf);
    if (!t) return 0;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (grad_tex) gfx_destroy_texture(grad_tex, (size_t)w * (size_t)h * 4);
    grad_tex = t;
    grad_bg = b;
    grad_dim = dim;
    return 1;
}

void backdrop_gradient(float x0, float y0)
{
    /* across the frame's width: 1 on the TV, wider in the Windows app */
    const float kx = SCREEN_W / BACKDROP_W;
    if (backdrop_ready()) {
        /* only where it has alpha: the left H_END_X, and the bottom 0.45 h to the right of it */
        const int xs = (int)H_END_X, ys = (int)(BACKDROP_H * 0.55f);
        SDL_Rect a = { 0, 0, xs, (int)BACKDROP_H }, b = { xs, ys, (int)BACKDROP_W - xs, (int)BACKDROP_H - ys };
        gfx_tex(grad_tex, &a, rectf(x0, y0, a.w * kx, (float)a.h), 0xFFFFFFFFu);
        gfx_tex(grad_tex, &b, rectf(x0 + b.x * kx, y0 + (float)b.y, b.w * kx, (float)b.h), 0xFFFFFFFFu);
        return;
    }
    Argb b = T.c.background;
    float dim = T.s.heroDim;
    float a0 = 0.96f * dim, a1 = 0.88f * dim;
    if (a0 > 1) a0 = 1;
    if (a1 > 1) a1 = 1;
    Shade h;
    memset(&h, 0, sizeof h);
    h.horizontal = 1;
    h.from = 0;
    h.to = 1;
    h.n = 4;
    h.s[0].pos = 0; h.s[0].c = argb_fade(b, a0);
    h.s[1].pos = H_FULL_X / H_END_X; h.s[1].c = argb_fade(b, a0);
    h.s[2].pos = H_TEXT_X / H_END_X; h.s[2].c = argb_fade(b, a1);
    h.s[3].pos = 1; h.s[3].c = 0x00000000u;           /* Color.Transparent */
    gfx_shade(rectf(x0, y0, H_END_X * kx, BACKDROP_H), &h);
    Shade v;
    memset(&v, 0, sizeof v);
    v.horizontal = 0;
    v.from = 0;
    v.to = 1;
    v.n = 2;
    v.s[0].pos = 0; v.s[0].c = 0x00000000u;
    v.s[1].pos = 1; v.s[1].c = b | 0xFF000000u;
    gfx_shade(rectf(x0, y0 + BACKDROP_H * 0.55f, BACKDROP_W * kx, BACKDROP_H * 0.45f), &v);
}
