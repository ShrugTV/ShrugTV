/* See backdrop.h. Moved out of the hero (P21) for the channel page's backdrop: one texture for
 * both pages instead of a second 5.2 MB copy.
 *
 * HeroGradient (HomeScreen.kt L258-L276): Android paints a 240 x 85 bitmap and stretches it to 1920 x 680. Pass 1 over
 * x 0..0.7 w: B at 0.96 x heroDim, 0.75 x heroDim at 0.543, transparent; pass 2 over y 0.55 h..h: transparent to B,
 * source-over. Pass 1 is stronger here (H3): Android's falls under 75 % from the middle of the
 * text on, so a bright picture showed through the title, the description and the buttons. Here B at 0.96 x heroDim
 * to x 520, 0.88 x heroDim at x 1100 (behind the longest description and the buttons), transparent at x 1500. Here the
 * same two passes are computed once per skin at the drawn size, so a frame draws one unscaled texture: stretched, the
 * two shades cost 9 ms per frame in the software renderer (measured 2026-12-01: 13.4 ms with them, 4.5 ms without);
 * one unscaled texture is a plain copy on the TV's GPU as well.
 *
 * B is the page's colour behind each pixel (gfx_page_color), not the skin's plain background: on a page with a gradient
 * or a tint (Ocean, Nord, Sunset) the picture ended in an edge of up to 18 levels at y 680.
 *
 * HeroGradient's stops run unpremultiplied to Color.Transparent, transparent black, so each fade passes a darker B on
 * its way: on the light skin a dirty grey band over the picture (242 -> 178, the same ticket). Only the near-black pages
 * keep that: there it is 5 levels at most, and the main skin's home screen stays as it was. */
#include "backdrop.h"

#include "app.h"
#include "bgload.h"
#include "gfx.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* pass 1 in px of the 1920 px frame (H3) */
#define H_FULL_X 520.0f
#define H_TEXT_X 1100.0f
#define H_END_X 1500.0f

/* Cinema (px of the 1920 x 1080 frame): the left shade is whole behind the texts, lighter at the top; the bottom one
 * lies behind the rows (they start at y 614) */
#define F_H 1080                          /* the TV's frame */
#define F_SCALE 2                         /* baked at half size */
#define F_LEFT_X 640.0f
#define F_TEXT_X 1040.0f
#define F_END_X 1500.0f
#define F_LEFT_A 0.92f
#define F_TEXT_A 0.80f
#define F_TOP_A 0.55f                     /* the left shade's share at y 0 */
#define F_TOP_Y 260.0f                    /* whole from here on */
#define F_LOW_Y 380.0f                    /* the bottom shade begins */
#define F_ROWS_Y 660.0f
#define F_ROWS_A 0.90f
#define F_END_A 0.96f

#define DARK_END 24                       /* every channel of the background below it: transparent black ends */
#define PAGE_STEP 8                       /* px: the page's colour changes by a fifth of a level in that */

/* What the picture is made of, taken from T on the main thread: grad_make reads nothing else, so any thread may run it */
typedef struct { PageLook page; Rectf frame; float dim; } Key;

/* a gradient's texture: the hero's and the channel page's, and Cinema's */
typedef struct {
    SDL_Texture *tex;
    Key key;
    int asked;                            /* a bake runs; stays 1 when one failed: the two shades do */
    size_t bytes;
} Grad;
typedef struct { Key k; Grad *g; } Job;

static Grad band, full;

static Rectf page(void) { return rectf(0, 0, SCREEN_W, SCREEN_H); }

static Key key_now(void)
{
    Key k;
    memset(&k, 0, sizeof k);
    k.page = gfx_page_look();
    k.dim = T.s.heroDim;
    if (k.page.kind != BG_SOLID) k.frame = page();        /* a tint's centre lies in the middle of the frame */
    return k;
}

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

static int current(const Grad *g)
{
    Key k = key_now();
    return g->tex && !memcmp(&k, &g->key, sizeof k);
}

int backdrop_ready(void) { return current(&band); }
int backdrop_full_ready(void) { return current(&full); }

/* On the thread of bgload.c: its Key is all it reads */
static SDL_Surface *grad_make(void *ud)
{
    const Key *k = &((const Job *)ud)->k;
    const Argb b = k->page.bg;
    const float dim = k->dim;
    int w = (int)BACKDROP_W, h = (int)BACKDROP_H;
    SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!sf) return NULL;
    float br = ARGB_R(b) / 255.0f, bg = ARGB_G(b) / 255.0f, bb = ARGB_B(b) / 255.0f;
    float a0 = 0.96f * dim > 1 ? 1 : 0.96f * dim, a1 = 0.88f * dim > 1 ? 1 : 0.88f * dim;
    /* the colour of the transparent ends (see the top) */
    const int solid = k->page.kind == BG_SOLID;
    const float e = ARGB_R(b) < DARK_END && ARGB_G(b) < DARK_END && ARGB_B(b) < DARK_END ? 0.0f : 1.0f;
    const float hpos[4] = { 0, H_FULL_X / H_END_X, H_TEXT_X / H_END_X, 1 }, hal[4] = { a0, a0, a1, 0 };
    const float hrgb[4][3] = { { br, bg, bb }, { br, bg, bb }, { br, bg, bb }, { e * br, e * bg, e * bb } };
    const float vpos[2] = { 0, 1 }, val[2] = { 0, 1 };
    const float vrgb[2][3] = { { e * br, e * bg, e * bb }, { br, bg, bb } };
    Argb pc[(int)BACKDROP_W / PAGE_STEP] = { 0 };
    const float kx = k->frame.w / BACKDROP_W;
    /* pass 1 per column; pass 2 in bitmap rows (85), as the stretched bitmap samples them */
    float *row = malloc(sizeof(float) * 4 * (size_t)w);
    if (!row) { SDL_FreeSurface(sf); return NULL; }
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
        Uint32 *px = (Uint32 *)((Uint8 *)sf->pixels + (size_t)y * (size_t)sf->pitch);
        if (by >= 46.75f) grad_stop((by - 46.75f) / 38.25f, vpos, val, vrgb, 2, v);
        else if (solid && y) { memcpy(px, sf->pixels, (size_t)w * 4); continue; }     /* pass 1 alone: the same row */
        if (!solid && y % PAGE_STEP == 0)
            for (int i = 0; i < w / PAGE_STEP; i++)
                pc[i] = gfx_page_look_color(&k->page, k->frame, (i + 0.5f) * PAGE_STEP * kx, y + 0.5f * PAGE_STEP);
        for (int x = 0; x < w; x++) {
            const float *d = row + 4 * x;
            /* premultiplied source-over: pass 2 over pass 1 */
            float oa = v[3] + d[3] * (1 - v[3]);
            if (!solid) {                 /* both passes in the page's colour here */
                px[x] = ARGB((Uint32)(oa * 255 + 0.5f), pc[x / PAGE_STEP]);
                continue;
            }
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
    return sf;
}

static float smooth(float v, float from, float to)
{
    float u = (v - from) / (to - from);
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return u * u * (3 - 2 * u);
}

/* Cinema's gradient at a frame px, before heroDim. The curves have no edge where they begin or end. */
static float full_left(float x)
{
    if (x <= F_TEXT_X) return F_LEFT_A + (F_TEXT_A - F_LEFT_A) * smooth(x, F_LEFT_X, F_TEXT_X);
    return F_TEXT_A * (1 - smooth(x, F_TEXT_X, F_END_X));
}
static float full_top(float y) { return F_TOP_A + (1 - F_TOP_A) * smooth(y, 0, F_TOP_Y); }
static float full_low(float y)
{
    if (y <= F_ROWS_Y) return F_ROWS_A * smooth(y, F_LOW_Y, F_ROWS_Y);
    return F_ROWS_A + (F_END_A - F_ROWS_A) * smooth(y, F_ROWS_Y, F_H);
}

static float dimmed(float a, float dim) { return a * dim > 1 ? 1 : a * dim; }

/* On the thread of bgload.c, like grad_make: the page's colour with the two shades' alpha */
static SDL_Surface *full_make(void *ud)
{
    const Key *k = &((const Job *)ud)->k;
    const int w = (int)BACKDROP_W / F_SCALE, h = F_H / F_SCALE, solid = k->page.kind == BG_SOLID;
    SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!sf) return NULL;
    enum { STEP = PAGE_STEP / F_SCALE };
    float col[(int)BACKDROP_W / F_SCALE];
    Argb pc[(int)BACKDROP_W / PAGE_STEP] = { 0 };
    const float up = solid ? 0 : k->frame.h - F_H;
    for (int x = 0; x < w; x++) col[x] = full_left((x + 0.5f) * F_SCALE);
    for (int y = 0; y < h; y++) {
        const float fy = (y + 0.5f) * F_SCALE, top = full_top(fy), low = dimmed(full_low(fy), k->dim);
        Uint32 *px = (Uint32 *)((Uint8 *)sf->pixels + (size_t)y * (size_t)sf->pitch);
        if (y % STEP == 0)
            for (int i = 0; i < w / STEP; i++)
                pc[i] = solid ? k->page.bg
                              : gfx_page_look_color(&k->page, k->frame, (i + 0.5f) * PAGE_STEP, up + fy + 0.5f * PAGE_STEP);
        for (int x = 0; x < w; x++) {
            float a = dimmed(col[x] * top, k->dim);
            a = low + a * (1 - low);
            px[x] = ARGB((Uint32)(a * 255 + 0.5f), pc[x / STEP]);
        }
    }
    return sf;
}

static void grad_done(void *ud, SDL_Surface *sf)
{
    Job j = *(Job *)ud;
    free(ud);
    if (!sf) return;
    size_t bytes = (size_t)sf->w * (size_t)sf->h * 4;
    /* linear: Cinema's is drawn at twice its size. The hint, as in gfx.c: the TV's SDL has no SDL_SetTextureScaleMode */
    const char *q = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    char old[16];
    snprintf(old, sizeof old, "%s", q ? q : "");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_Texture *t = gfx_create_texture(sf);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, old[0] ? old : "nearest");
    SDL_FreeSurface(sf);
    if (!t) return;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (j.g->tex) gfx_destroy_texture(j.g->tex, j.g->bytes);
    j.g->tex = t;
    j.g->key = j.k;
    j.g->bytes = bytes;
    j.g->asked = 0;
    app_dirty();
}

static int bake(Grad *g, SDL_Surface *(*make)(void *))
{
    if (g->asked || current(g)) return 0;
    Job *job = malloc(sizeof *job);
    if (!job) return 0;
    job->k = key_now();
    job->g = g;
    g->asked = 1;
    bgload(make, grad_done, job);
    return 0;
}

int backdrop_bake(void) { return bake(&band, grad_make); }
int backdrop_full_bake(void) { return bake(&full, full_make); }

void backdrop_full(void)
{
    /* the shades keep their px in every frame: from the left edge and from the bottom one, where texts and rows are; a
     * larger frame (the Windows app) continues the first line upwards and the last column to the right */
    const float up = SCREEN_H - F_H, right = SCREEN_W - BACKDROP_W;
    if (backdrop_full_ready()) {
        /* the top right has no alpha: nothing is drawn there */
        const int xs = (int)F_END_X / F_SCALE, ys = (int)F_LOW_Y / F_SCALE;
        const int w = (int)BACKDROP_W / F_SCALE, h = F_H / F_SCALE;
        SDL_Rect a = { 0, 0, xs, ys }, b = { 0, ys, w, h - ys }, top = { 0, 0, xs, 1 }, side = { w - 1, ys, 1, h - ys };
        gfx_tex(full.tex, &a, rectf(0, up, F_END_X, F_LOW_Y), 0xFFFFFFFFu);
        gfx_tex(full.tex, &b, rectf(0, up + F_LOW_Y, BACKDROP_W, F_H - F_LOW_Y), 0xFFFFFFFFu);
        if (up > 0) gfx_tex(full.tex, &top, rectf(0, 0, F_END_X, up), 0xFFFFFFFFu);
        if (right > 0) gfx_tex(full.tex, &side, rectf(BACKDROP_W, up + F_LOW_Y, right, F_H - F_LOW_Y), 0xFFFFFFFFu);
        return;
    }
    /* until the bake: about the same with two shades */
    const float dim = T.s.heroDim;
    Argb l = gfx_page_color(page(), 0, up + F_LOW_Y), v = gfx_page_color(page(), SCREEN_W / 2.0f, (float)SCREEN_H);
    Shade s;
    memset(&s, 0, sizeof s);
    s.horizontal = 1;
    s.to = 1;
    s.n = 4;
    s.s[0].pos = 0;                      s.s[0].c = argb_fade(l, dimmed(F_LEFT_A, dim));
    s.s[1].pos = F_LEFT_X / F_END_X;     s.s[1].c = s.s[0].c;
    s.s[2].pos = F_TEXT_X / F_END_X;     s.s[2].c = argb_fade(l, dimmed(F_TEXT_A, dim));
    s.s[3].pos = 1;                      s.s[3].c = l & 0x00FFFFFFu;
    gfx_shade(rectf(0, 0, F_END_X, (float)SCREEN_H), &s);
    s.horizontal = 0;
    s.n = 3;
    s.s[0].pos = 0;                      s.s[0].c = v & 0x00FFFFFFu;
    s.s[1].pos = (F_ROWS_Y - F_LOW_Y) / (F_H - F_LOW_Y);
    s.s[1].c = argb_fade(v, dimmed(F_ROWS_A, dim));
    s.s[2].pos = 1;                      s.s[2].c = argb_fade(v, dimmed(F_END_A, dim));
    gfx_shade(rectf(0, up + F_LOW_Y, (float)SCREEN_W, F_H - F_LOW_Y), &s);
}

void backdrop_gradient(float x0, float y0)
{
    /* across the frame's width: 1 on the TV, wider in the Windows app */
    const float kx = SCREEN_W / BACKDROP_W;
    if (backdrop_ready()) {
        /* only where it has alpha: the left H_END_X, and the bottom 0.45 h to the right of it */
        const int xs = (int)H_END_X, ys = (int)(BACKDROP_H * 0.55f);
        SDL_Rect a = { 0, 0, xs, (int)BACKDROP_H }, b = { xs, ys, (int)BACKDROP_W - xs, (int)BACKDROP_H - ys };
        gfx_tex(band.tex, &a, rectf(x0, y0, a.w * kx, (float)a.h), 0xFFFFFFFFu);
        gfx_tex(band.tex, &b, rectf(x0 + b.x * kx, y0 + (float)b.y, b.w * kx, (float)b.h), 0xFFFFFFFFu);
        return;
    }
    /* until the bake: the same stops, the page's colour from the middle and the bottom of the picture */
    Argb b = gfx_page_color(page(), 0, BACKDROP_H / 2), vb = gfx_page_color(page(), SCREEN_W / 2, BACKDROP_H);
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
    v.s[1].pos = 1; v.s[1].c = vb;
    gfx_shade(rectf(x0, y0 + BACKDROP_H * 0.55f, BACKDROP_W * kx, BACKDROP_H * 0.45f), &v);
}
