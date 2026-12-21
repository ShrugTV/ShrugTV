/*
 * Colourful placeholders (accent.h placeholder_art;, option pref_placeholder_art, off by default).
 *
 * A card without its picture yet shows a dark diagonal gradient of two colours whose hue comes from a hash of the
 * channel or category name, so a row still loading reads as a row of different cards instead of one grey band.
 * Drawn in two passes: the shape (rounded rect or circle, the cached corner textures of gfx) in the first colour, then
 * a white texture whose alpha rises from the top-left to the bottom-right corner, masked by the same shape and
 * tinted with the second colour. The ramp is baked once per size and shape (at most RAMPS kept, 230 KB for the
 * 320 x 180 card); the two colours once per name and theme (a direct-mapped table keyed on theme_gen), so a frame
 * computes no colour and rasterises nothing once the sizes are known.
 */
#include "accent.h"
#include "gfx.h"
#include "text.h"
#include "theme.h"

#include <math.h>
#include <string.h>

void img_mask(SDL_Surface *s, float radius, int circle);   /* img.c, exposed for tests */

#define RAMPS 8
#define PAIRS 256

typedef struct { int w, h, r10, circle; SDL_Texture *tex; unsigned used; } Ramp;
typedef struct { Uint32 hash; unsigned gen; Argb a, b; } Pair;

static Ramp ramps[RAMPS];
static Pair pairs[PAIRS];
static unsigned clock_;

static Uint32 fnv32(const char *s)
{
    Uint32 h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h ? h : 1;
}

static const Pair *pair_of(const char *seed)
{
    Uint32 h = fnv32(seed);
    Pair *p = &pairs[h & (PAIRS - 1)];
    unsigned g = theme_gen();
    if (p->hash == h && p->gen == g) return p;
    /* the page's placeholder lightness: darker and lighter by a few steps, low chroma, hues 40 degrees apart */
    double L0 = accent_lightness(T.c.placeholder), hue = (double)(h % 360u) * 3.14159265358979 / 180.0;
    int light = L0 > 0.6;
    double La = light ? L0 - 0.03 : L0 + 0.05, Lb = light ? L0 - 0.09 : L0 - 0.02;
    p->hash = h;
    p->gen = g;
    p->a = accent_oklch(La, 0.05, hue);
    p->b = accent_oklch(Lb, 0.06, hue + 0.70);
    return p;
}

static SDL_Texture *ramp_of(int w, int h, float radius, int circle)
{
    int r10 = circle ? 0 : (int)lroundf(radius * 10);
    Ramp *old = &ramps[0];
    for (int i = 0; i < RAMPS; i++) {
        Ramp *rp = &ramps[i];
        if (rp->tex && rp->w == w && rp->h == h && rp->r10 == r10 && rp->circle == circle) {
            rp->used = ++clock_;
            return rp->tex;
        }
        if (!rp->tex || rp->used < old->used) old = rp;
    }
    if (gfx_deferring() || w <= 0 || h <= 0 || w > 1024 || h > 1024) return NULL;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    float kx = w > 1 ? 0.5f / (float)(w - 1) : 0, ky = h > 1 ? 0.5f / (float)(h - 1) : 0;
    for (int y = 0; y < h; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + (size_t)y * (size_t)s->pitch);
        for (int x = 0; x < w; x++) {
            Uint32 a = (Uint32)((x * kx + y * ky) * 255.0f + 0.5f);
            row[x] = a << 24 | 0xFFFFFFu;
        }
    }
    img_mask(s, radius, circle);
    SDL_Texture *t = gfx_create_texture(s);
    SDL_FreeSurface(s);
    if (!t) return NULL;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (old->tex) gfx_destroy_texture(old->tex, (size_t)old->w * (size_t)old->h * 4);
    old->tex = t;
    old->w = w;
    old->h = h;
    old->r10 = r10;
    old->circle = circle;
    old->used = ++clock_;
    return t;
}

void placeholder_art(Rectf r, float radius_px, int circle, const char *seed, const char *label)
{
    if (!seed || !*seed) seed = "?";
    const Pair *p = pair_of(seed);
    if (circle) gfx_circle(r.x + r.w / 2, r.y + r.h / 2, (r.w < r.h ? r.w : r.h) / 2, p->a);
    else if (radius_px > 0) gfx_rrect(r, radius_px, p->a);
    else gfx_fill(r, p->a);
    SDL_Texture *t = ramp_of((int)lroundf(r.w), (int)lroundf(r.h), radius_px, circle);
    if (t) gfx_tex(t, NULL, r, p->b);
    if (label && *label && r.h >= dp(60)) {
        TextStyle ts = text_style(10, FW_BOLD);   /* one white texture per name in the text cache, tinted here */
        float lh = text_line_height(&ts);
        TextBox box = { r.w - dp(16) > 1 ? r.w - dp(16) : 1, 1, TXT_CENTER };
        text_draw(label, &ts, &box, r.x + dp(8), r.y + (r.h - lh) / 2, argb_fade(T.c.text, 0.45f));
    }
}
