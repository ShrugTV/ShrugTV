/*
 * dev_gfx.c (P03, PC build only): the gfx component gallery, testdrive "gallery gfx <page>".
 *  0  anti-aliased corners: rounded rects of every radius in use, fractional radii, pills, circles, per-corner radii
 *  1  strokes and rings (inside the bounds), lines with and without round caps, convex polygons
 *  2  glows (card and button in GLOW style), baked shades (the home hero), the splash radial glow, page background
 *  3  state stacks: translate, scale, alpha, clip, group layers (exact alpha 0.4, scale 1.04), a cached layer, punch
 * Tags in the draw log tell tools/ref_render.py what to check: "ref:rr r=tl,tr,br,bl" and "ref:st r=R w=W" are
 * rendered by its Python reference and compared pixel by pixel (<= 1 LSB), "geo:x,y,w,h" is the expected rect in
 * frame px. Left/Right change the page, Back closes the gallery. Colours are fixed (no theme), so shots compare.
 * testdrive "shot_diff <a> <b>": metric shot_diff, the pixels that differ between two shots of this run.
 */
#include "gfx.h"
#include "app.h"
#include "reg.h"
#include "scr.h"
#include "testdrive.h"

#include <SDL2/SDL_image.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { int page; } Gallery;

#define BG 0xFF101014u
#define PAGES 4

static char tagbuf[96];

static const char *tagf(const char *fmt, double a, double b, double c, double d)
{
    snprintf(tagbuf, sizeof tagbuf, fmt, a, b, c, d);
    return tagbuf;
}

/* ---- page 0: corners ---- */

static void rr(float x, float y, float w, float h, float r, Argb c)
{
    gfx_tag(tagf("ref:rr r=%g,%g,%g,%g", r, r, r, r));
    gfx_rrect(rectf(x, y, w, h), r, c);
}

static void page_corners(void)
{
    static const float radii[] = { 2, 3, 4, 5, 6, 8, 10, 12, 13.6f, 16, 20, 22 };
    for (int i = 0; i < COUNT_OF(radii); i++) rr(60 + i * 150.0f, 60, 120, 80, radii[i], 0xFFFFFFFFu);
    static const float big[] = { 24, 26, 32, 40 };
    for (int i = 0; i < COUNT_OF(big); i++) rr(60 + i * 150.0f, 180, 120, 80, big[i], 0xFF9147FFu);
    rr(660, 180, 200, 80, 40, 0xFF9147FFu);                 /* pill (ShrugButton shape) */
    rr(900, 200, 161, 41, 20.5f, 0xFF9147FFu);              /* odd pill */
    rr(1100, 190, 10, 6, 3, 0xFFFFFFFFu);                   /* tiny: baked at its size */
    rr(1150, 180, 300, 80, 7.5f, 0xFFBF94FFu);
    static const float d[] = { 7, 8, 15, 16, 31, 32, 63, 96, 97 };
    float x = 60;
    for (int i = 0; i < COUNT_OF(d); i++) {
        float r = d[i] / 2;
        gfx_tag(tagf("ref:rr r=%g,%g,%g,%g", r, r, r, r));
        gfx_circle(x + r, 300 + r, r, 0xFFE91916u);
        x += d[i] + 40;
    }
    struct { float x, y, w, h, tl, tr, br, bl; } cs[] = {
        { 60, 440, 300, 160, 32, 32, 0, 0 },                /* sheet top corners */
        { 420, 440, 200, 120, 4, 20, 40, 10 },
        { 680, 440, 160, 160, 80, 0, 80, 0 },
        { 900, 440, 100, 60, 0, 0, 0, 0 },
    };
    for (int i = 0; i < COUNT_OF(cs); i++) {
        gfx_tag(tagf("ref:rr r=%g,%g,%g,%g", cs[i].tl, cs[i].tr, cs[i].br, cs[i].bl));
        gfx_rrect_corners(rectf(cs[i].x, cs[i].y, cs[i].w, cs[i].h), cs[i].tl, cs[i].tr, cs[i].br, cs[i].bl,
                          0xFFBF94FFu);
    }
    rr(60, 660, 600, 300, 52, 0xFFEFEFF1u);
    rr(720, 660, 320, 180, 20, 0xFF1F1F25u);                /* card shape on the page colour */
    rr(1100, 660, 20, 20, 10, 0xFFFFFFFFu);
    gfx_tag(NULL);
}

/* ---- page 1: strokes, lines, polygons ---- */

static void st(float x, float y, float w, float h, float r, float sw, Argb c)
{
    gfx_tag(tagf("ref:st r=%g w=%g", r, sw, 0, 0));
    gfx_rrect_stroke(rectf(x, y, w, h), r, sw, c);
}

static void page_strokes(void)
{
    struct { float r, w; } s[] = { { 20, 2 }, { 20, 4 }, { 20, 2.5f }, { 8, 3 }, { 3, 6 }, { 0, 2 }, { 32, 1 },
                                   { 10, 30 }, { 20, 1.5f } };
    for (int i = 0; i < COUNT_OF(s); i++) st(60 + i * 150.0f, 60, 120, 80, s[i].r, s[i].w, 0xFFFFFFFFu);
    st(60, 180, 200, 80, 40, 4, 0xFF9147FFu);
    st(300, 180, 320, 180, 20, 4, 0xFFFFFFFFu);             /* card focus frame: 2 dp border, r 10 dp */
    struct { float d, w; } c[] = { { 96, 4 }, { 97, 3 }, { 40, 2.5f }, { 192, 4 } };
    float x = 700;
    for (int i = 0; i < COUNT_OF(c); i++) {
        float r = c[i].d / 2;
        gfx_tag(tagf("ref:st r=%g w=%g", r, c[i].w, 0, 0));
        gfx_circle_stroke(x + r, 180 + r, r, c[i].w, 0xFFE91916u);
        x += c[i].d + 40;
    }
    gfx_tag("geo:100,500,300,80");
    gfx_line(100, 500, 400, 580, 4, 1, 0xFFFFFFFFu);
    gfx_tag("geo:100,620,300,0");
    gfx_line(100, 620, 400, 620, 4, 0, 0xFFFFFFFFu);        /* whole-px butt line: a plain rect */
    gfx_tag("geo:450,500,0,200");
    gfx_line(450, 500, 450, 700, 2.5f, 0, 0xFFFFFFFFu);     /* fractional width: baked raster */
    gfx_tag("geo:500,700,100,0");
    gfx_line(500, 700, 600, 700, 6, 1, 0xFF9147FFu);
    SDL_FPoint tri[3] = { { 700, 500 }, { 780, 550 }, { 700, 600 } };   /* play icon */
    gfx_tag("geo:700,500,80,100");
    gfx_poly(tri, 3, 0xFFFFFFFFu);
    SDL_FPoint hex[6] = { { 900, 500 }, { 960, 520.5f }, { 960, 579.5f }, { 900, 600 }, { 840, 579.5f },
                          { 840, 520.5f } };
    gfx_tag("geo:840,500,120,100");
    gfx_poly(hex, 6, 0xFFBF94FFu);
    gfx_tag(NULL);
}

/* ---- page 2: glow, shades, radial, page background ---- */

static void page_glow(void)
{
    /* GLOW focus style: focus alpha 0.55, 14 dp around cards, 10 dp around buttons (theme.md 3.6) */
    Rectf card = rectf(200, 160, 320, 180);
    gfx_tag("geo:150,110,420,280");
    gfx_glow(card, 20, 28, ARGB(140, 0xFFFFFF));
    gfx_tag(NULL);
    gfx_rrect(card, 20, 0xFF1F1F25u);
    gfx_rrect_stroke(card, 20, 4, 0xFFFFFFFFu);
    Rectf btn = rectf(700, 210, 240, 80);
    gfx_glow(btn, 40, 20, ARGB(140, 0xFFFFFF));
    gfx_rrect(btn, 40, 0xFFFFFFFFu);
    gfx_glow(rectf(1100, 200, 100, 100), 50, 28, ARGB(140, 0x9147FF));   /* small: baked at its size */
    /* home hero darkening (HomeScreen.kt, theme.md 3.5) over a coloured stand-in picture */
    Rectf hero = rectf(60, 460, 960, 340);
    gfx_fill(hero, 0xFF3366AAu);
    gfx_fill(rectf(560, 460, 460, 170), 0xFFE0A030u);
    Shade h = { 1, 0, 0.7f, 3, { { 0, ARGB(245, 0x0B0B0E) }, { 0.543f, ARGB(191, 0x0B0B0E) }, { 1, 0 } } };
    Shade v = { 0, 0.55f, 1, 2, { { 0, 0 }, { 1, 0xFF0B0B0Eu } } };
    gfx_tag("geo:60,460,960,340");
    gfx_shade(hero, &h);
    gfx_shade(hero, &v);
    gfx_tag(NULL);
    /* splash glow: accent alpha 0.28 -> transparent */
    gfx_tag("geo:1180,380,520,520");
    gfx_radial(1440, 640, 260, ARGB(71, 0x9147FF), 0);
    gfx_tag(NULL);
    gfx_page_background(rectf(60, 860, 960, 180));
}

/* ---- page 3: state stacks and layers ---- */

static void two_squares(float x, float y)
{
    gfx_fill(rectf(x, y, 150, 150), 0xFFE91916u);
    gfx_rrect(rectf(x + 75, y + 75, 150, 150), 20, 0xFF3366FFu);
}

static void page_stacks(void)
{
    gfx_push_translate(100, 100);
    gfx_tag("geo:100,100,100,60");
    gfx_rrect(rectf(0, 0, 100, 60), 10, 0xFFFFFFFFu);
    gfx_pop_translate();

    gfx_push_scale(400, 150, 1.1f);
    gfx_tag("geo:345,117,110,66");
    gfx_rrect(rectf(350, 120, 100, 60), 10, 0xFFFFFFFFu);
    gfx_pop_scale();

    gfx_push_translate(500, 0);
    gfx_push_scale(100, 150, 1.5f);
    gfx_tag("geo:525,105,150,90");
    gfx_rrect_stroke(rectf(50, 120, 100, 60), 10, 2, 0xFFFFFFFFu);
    gfx_pop_scale();
    gfx_pop_translate();

    gfx_push_alpha(0.5f);
    gfx_tag("geo:800,100,100,60");
    gfx_rrect(rectf(800, 100, 100, 60), 10, 0xFFFFFFFFu);
    gfx_pop_alpha();

    gfx_push_clip(rectf(1000, 100, 50, 50));
    gfx_tag("geo:980,80,100,100");
    gfx_fill(rectf(980, 80, 100, 100), 0xFFE91916u);
    gfx_pop_clip();
    gfx_tag(NULL);

    /* exact group alpha (dimmed VOD card): the overlap shows no red through the blue */
    gfx_tag("geo:100,400,225,225");
    if (!gfx_layer_begin(rectf(100, 400, 225, 225))) gfx_push_alpha(0.4f);
    gfx_tag(NULL);
    two_squares(100, 400);
    gfx_tag("geo:100,400,225,225");
    gfx_layer_end(0.4f, 1.0f);
    gfx_tag(NULL);
    /* per-primitive alpha for comparison: red shows through */
    gfx_push_alpha(0.4f);
    two_squares(400, 400);
    gfx_pop_alpha();
    /* splash exit: whole group scaled 1.04 about its centre */
    if (gfx_layer_begin(rectf(750, 400, 300, 200))) {
        gfx_rrect(rectf(750, 400, 300, 200), 16, 0xFF9147FFu);
        gfx_circle(900, 500, 60, 0xFFFFFFFFu);
        gfx_tag("geo:744,396,312,208");
        gfx_layer_end(1.0f, 1.04f);
        gfx_tag(NULL);
    } else {
        gfx_layer_end(1.0f, 1.04f);
    }
    /* cached panel, drawn twice; redrawn only when its content generation changes */
    Layer *l = gfx_cached_layer(0x50330001u, 300, 200);
    if (gfx_cached_begin(l, 1)) {
        gfx_rrect(rectf(0, 0, 300, 200), 20, 0xFF1F1F25u);
        gfx_circle(150, 100, 70, 0xFFE91916u);
        gfx_rrect_stroke(rectf(0, 0, 300, 200), 20, 3, 0xFFFFFFFFu);
        gfx_cached_end();
    }
    gfx_tag("geo:1150,400,300,200");
    gfx_cached_draw(l, rectf(1150, 400, 300, 200), 1.0f);
    gfx_tag("geo:1150,650,300,200");
    gfx_cached_draw(l, rectf(1150, 650, 300, 200), 0.5f);
    gfx_tag("geo:1500,400,200,150");
    gfx_punch(rectf(1500, 400, 200, 150));
    gfx_tag(NULL);
}

/* ---- the gallery screen ---- */

static void g_enter(Screen *s, const void *arg)
{
    Gallery *g = s->st;
    g->page = arg ? *(const int *)arg : 0;
}

static int g_key(Screen *s, const KeyEv *k)
{
    Gallery *g = s->st;
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    if (k->code == K_BACK) nav_pop();
    else if (k->code == K_LEFT) { g->page = (g->page + PAGES - 1) % PAGES; app_dirty(); }
    else if (k->code == K_RIGHT) { g->page = (g->page + 1) % PAGES; app_dirty(); }
    return 1;
}

static void g_draw(Screen *s)
{
    Gallery *g = s->st;
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), BG);
    switch (g->page) {
    case 0: page_corners(); break;
    case 1: page_strokes(); break;
    case 2: page_glow(); break;
    default: page_stacks(); break;
    }
}

static const ScreenDef gallery_def = {
    "gfx_gallery", sizeof(Gallery), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    g_enter, NULL, NULL, NULL, g_key, NULL, NULL, g_draw, NULL, NULL
};

void gallery_gfx(int page)
{
    page = page < 0 ? 0 : page % PAGES;
    Screen *top = nav_top();
    if (top && top->def == &gallery_def) ((Gallery *)top->st)->page = page;
    else nav_push(&gallery_def, &page);
    app_dirty();
}
REGISTER_GALLERY("gfx", gallery_gfx);

static SDL_Surface *shot_read(const char *name)
{
    char path[700];
    const char *dir = getenv("SHRUG_SHOT_DIR");
    snprintf(path, sizeof path, "%s/%s.png", dir ? dir : ".", name);
    SDL_Surface *s = IMG_Load(path);
    SDL_Surface *c = s ? SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ARGB8888, 0) : NULL;
    SDL_FreeSurface(s);
    return c;
}

REGISTER_TD("shot_diff", td_shot_diff);
int td_shot_diff(const char *td_args_)
{
    char a[64], b[64];
    if (!td_args_ || sscanf(td_args_, "%63s %63s", a, b) != 2) return -1;
    SDL_Surface *x = shot_read(a), *y = shot_read(b);
    int n = -1;
    if (x && y && x->w == y->w && x->h == y->h) {
        n = 0;
        for (int r = 0; r < x->h; r++) {
            const Uint32 *p = (const Uint32 *)((const Uint8 *)x->pixels + r * x->pitch);
            const Uint32 *q = (const Uint32 *)((const Uint8 *)y->pixels + r * y->pitch);
            for (int c = 0; c < x->w; c++) n += p[c] != q[c];
        }
    }
    SDL_FreeSurface(x);
    SDL_FreeSurface(y);
    td_metric("shot_diff", n);
    return n < 0 ? -1 : 0;
}
