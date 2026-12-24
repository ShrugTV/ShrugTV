/*
 * icons.c (P05): the icons of the Android app (uncovered.md U4) as pre-rendered PNGs.
 * tools/gen_icons.py rasterises every vector drawable, the Media3 player icons and HomeIcons into
 * assets/icons/<file>_<px>.png (white on transparent, chat badges in colour, 2 px per dp of the places that draw them)
 * and generates the id table (icons_ids.h: IC_<name>, gen_icons[] with the sizes and the coloured flag).
 * A PNG is loaded on its first use (one texture per id and size, linear filtering) and kept; nothing is rasterised at
 * draw time. In a frame the file is read and decoded by a thread (bgload.h) and the icon shows a
 * frame or two later, until then another size of it if there is one; the splash's logo is asked for before the first
 * frame, where icon_tex reads at once. icon_draw picks the smallest rendered size >= the requested one in device
 * pixels (size x gfx_px_scale, the Windows window scale; else the largest) and lets the renderer scale, so focus
 * scaling (gfx_push_scale) and odd sizes cost nothing extra.
 * Tint: white PNG x tint (Compose Icon tints the whole vector, LocalContentColor); coloured icons keep their colours
 * and take only the tint's alpha. Every icon actually drawn gets an "icon" draw-log entry named after the drawable
 * (testdrive asserts); a PNG that fails to load draws and logs nothing, so such an assert catches a missing file.
 * PC build: the gallery "icons" (testdrive "gallery icons <page>"): 0 every icon in a grid, 1 the places of use.
 */
#include "icons.h"
#include "app.h"
#include "bgload.h"
#include "gfx.h"
#include "icons_ids.h"
#include "reg.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAX_SIZES 8

typedef struct {
    SDL_Texture *tex[MAX_SIZES];
    SDL_Surface *pic[MAX_SIZES];         /* decoded, not a texture yet */
    unsigned char state[MAX_SIZES];
} IconCache;
enum { PNG_NEW, PNG_ASKED, PNG_FAILED };

static IconCache cache[IC__N > 0 ? IC__N : 1];
static size_t cache_bytes;

static int pick(const GenIcon *g, int size_px)
{
    if (g->n == 0) return -1;
    for (int i = 0; i < g->n; i++)
        if (g->px[i] >= size_px) return i;
    return g->n - 1;
}

/* ud = id * MAX_SIZES + k */
static SDL_Surface *read_png(void *ud)
{
    int id = (int)(intptr_t)ud / MAX_SIZES, k = (int)(intptr_t)ud % MAX_SIZES;
    char rel[200];
    snprintf(rel, sizeof rel, "icons/%s_%u.png", gen_icons[id].file, (unsigned)gen_icons[id].px[k]);
    return bgload_png(rel);
}

static void arrived(void *ud, SDL_Surface *s)
{
    IconCache *c = &cache[(int)(intptr_t)ud / MAX_SIZES];
    int k = (int)(intptr_t)ud % MAX_SIZES;
    if (c->tex[k] || c->pic[k]) SDL_FreeSurface(s);        /* read at once meanwhile */
    else if (!s) c->state[k] = PNG_FAILED;
    else c->pic[k] = s;
    app_dirty();
}

static SDL_Texture *load(IconId id, int k)
{
    IconCache *c = &cache[id];
    if (c->tex[k] || c->state[k] == PNG_FAILED) return c->tex[k];
    void *ud = (void *)(intptr_t)(id * MAX_SIZES + k);
    if (!c->pic[k] && gfx_can_wait()) {
        if (c->state[k] == PNG_NEW) { c->state[k] = PNG_ASKED; bgload(read_png, arrived, ud); }
        return NULL;
    }
    if (!c->pic[k]) c->pic[k] = read_png(ud);
    if (!c->pic[k]) { c->state[k] = PNG_FAILED; return NULL; }
    if (gfx_defer()) return NULL;
    SDL_Surface *cv = c->pic[k];
    c->pic[k] = NULL;
    /* linear filtering for the scaled cases (focus 1.1, chat badges between sizes); the hint, not
       SDL_SetTextureScaleMode, because the TV's libSDL2 may predate 2.0.12 (as emoji.c) */
    const char *old = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    char keep[16];
    snprintf(keep, sizeof keep, "%s", old ? old : "0");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    c->tex[k] = gfx_create_texture(cv);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, keep);
    if (c->tex[k]) {
        SDL_SetTextureBlendMode(c->tex[k], SDL_BLENDMODE_BLEND);
        cache_bytes += (size_t)cv->w * (size_t)cv->h * 4;
    } else {
        c->state[k] = PNG_FAILED;
    }
    SDL_FreeSurface(cv);
    return c->tex[k];
}

SDL_Texture *icon_tex(IconId id, int size_px, int *w, int *h)
{
    if (w) *w = 0;
    if (h) *h = 0;
    if (id < 0 || id >= IC__N) return NULL;
    int k = pick(&gen_icons[id], size_px);
    if (k < 0) return NULL;
    SDL_Texture *t = load(id, k);
    if (t) {
        if (w) *w = gen_icons[id].px[k];
        if (h) *h = gen_icons[id].px[k];
    }
    return t;
}

void icon_draw(IconId id, float x, float y, float size_px, Argb tint)
{
    if (id < 0 || id >= IC__N || size_px <= 0) return;
    Rectf r = rectf(x, y, size_px, size_px);
    /* the Windows window scale: the size the icon covers in device pixels picks the PNG, and
     * the icon snaps to whole device pixels; 1 on the TV and Android */
    float k = gfx_px_scale();
    SDL_Texture *t = icon_tex(id, (int)(size_px * k + 0.999f), NULL, NULL);
    for (int i = 0; !t && i < gen_icons[id].n; i++) t = cache[id].tex[i];
    if (!t) return;
    Argb c = gen_icons[id].coloured ? (tint | 0x00FFFFFFu) : tint;
    if (k == 1.0f) gfx_tex(t, NULL, r, c);
    else gfx_tex_px(t, r, c);
    gfx_drawlog_note("icon", r, tint, gen_icon_names[id]);
}

IconId icon_by_name(const char *drawable_name)
{
    for (int i = 0; drawable_name && i < IC__N; i++)
        if (!strcmp(gen_icon_names[i], drawable_name)) return i;
    return IC_NONE;
}

void icons_quit(void)
{
    for (int i = 0; i < IC__N; i++)
        for (int k = 0; k < MAX_SIZES; k++)
            if (cache[i].tex[k]) {
                gfx_destroy_texture(cache[i].tex[k], (size_t)gen_icons[i].px[k] * gen_icons[i].px[k] * 4);
                cache[i].tex[k] = NULL;
            }
    cache_bytes = 0;
}
REGISTER_QUIT(icons_quit, INIT_ICONS);

#ifdef SHRUG_DESKTOP
/* ---- the gallery (PC build): fixed colours, so shots compare ---- */
#include "keys.h"
#include "scr.h"

#define G_BG 0xFF0B0B0Eu          /* TvColors.Background */
#define G_MUTED 0xFFA1A1AAu       /* textMuted of the default skin [assumption: only for the gallery] */
#define G_ACCENT 0xFF9147FFu
#define G_ACCENT_LIGHT 0xFFBF94FFu   /* accentLight of the default skin [assumption: only for the gallery] */
#define G_INK 0xFFFFFFFFu
#define G_PAGES 2

typedef struct { int page; } IconGallery;

static void ic(const char *name, float x, float y, float size, Argb tint)
{
    IconId id = icon_by_name(name);
    if (id == IC_NONE) return;
    icon_draw(id, x, y, size, tint);
}

/* every icon at its largest size up to 96 px, 14 per row (the logo on page 1) */
static void page_all(void)
{
    int k = 0;
    for (int i = 0; i < IC__N; i++) {
        const GenIcon *g = &gen_icons[i];
        if (g->n == 0 || !strcmp(g->file, "shrugtv_logo")) continue;
        int px = g->px[0];
        for (int j = 0; j < g->n; j++)
            if (g->px[j] <= 96) px = g->px[j];
        float cx = 120 + (k % 14) * 120.0f, cy = 110 + (k / 14) * 130.0f;
        gfx_fill(rectf(cx - 52, cy - 52, 104, 104), 0xFF1A1A20u);   /* one call per cell (draw_calls <= 600) */
        icon_draw(i, cx - px / 2.0f, cy - px / 2.0f, (float)px, G_INK);
        k++;
    }
}

/* the places of use (home.md 3.3, player_live.md 3.5, settings.md 2.1, chat badges, theme.md 5.10) */
static void page_uses(void)
{
    /* nav bar: 64 px circles at x 32, y 298 + 84 i; icon 32 px; inactive muted, focused a white disc with the
       background colour, active accentLight with a short bar at the left like siderail.c (buttons B,
), no accent disc */
    static const char *nav[] = { "home_search", "home_start", "home_clips", "home_stats", "home_settings",
                                 "home_profile" };
    for (int i = 0; i < 6; i++) {
        float y = 298 + 84.0f * i;
        Argb tint = i == 0 ? G_BG : i == 1 ? G_ACCENT_LIGHT : G_MUTED;
        if (i == 0) gfx_circle(64, y + 32, 32, G_INK);
        if (i == 1) gfx_rrect(rectf(64 - 46, y + 32 - 16, 6, 32), 3, G_ACCENT_LIGHT);
        ic(nav[i], 48, y + 16, 32, tint);
    }
    /* player bar (compact): 80 px circles, 40 px icons, 100 px apart (ref shot 84) */
    static const char *bar[] = { "ic_baseline_high_quality_24px", "exo_icon_rewind", "ic_baseline_chat_24px",
                                 "ic_baseline_aspect_ratio_24px", "ic_baseline_person_24px", "ic_follow_fill",
                                 "magnify", "ic_highlights", "send_message", "ic_resize_chat", "ic_emotes_reload",
                                 "stat4nerds", "ic_remote" };
    for (int i = 0; i < COUNT_OF(bar); i++) {
        float cx = 258 + 100.0f * i;
        gfx_circle(cx, 968, 40, i == 0 ? G_INK : 0x33FFFFFFu);
        ic(bar[i], cx - 20, 948, 40, i == 0 ? G_BG : G_INK);
    }
    /* settings rows (36 px) and the rail (40 px) */
    static const char *set[] = { "ic_home_mqtt", "ic_row_visibility", "ic_baseline_language_24px", "ic_filter_03",
                                 "ic_baseline_refresh_24px", "ic_photo_size_select_large_24px", "ic_show_preview",
                                 "trashcan", "ic_palette_24px", "ic_baseline_play_circle_outline_24px", "ic_peekview",
                                 "ic_clock_outline", "ic_baseline_chat_24px", "ic_baseline_aspect_ratio_24px",
                                 "ic_baseline_notifications_active_24px", "ic_phone_browser", "ic_baseline_build_24px",
                                 "arrow_decision_mod", "bug", "ic_baseline_info_24px" };
    for (int i = 0; i < COUNT_OF(set); i++) {
        ic(set[i], 200 + 60.0f * i, 120, 36, G_INK);
        ic(set[i], 200 + 60.0f * i, 180, 40, G_MUTED);
    }
    /* chat badges at every rendered size and between two sizes (45 px) */
    static const char *badge[] = { "broadcaster", "ic_moderator", "prime", "verified", "vip", "default_subicon" };
    static const float bs[] = { 24, 32, 45, 72 };
    for (int i = 0; i < COUNT_OF(badge); i++)
        for (int j = 0; j < COUNT_OF(bs); j++) ic(badge[i], 200 + 90.0f * j, 280 + 90.0f * i, bs[j], G_ACCENT);
    /* player info heart / star (16 dp), the Watch button's play (14 dp), Media3 check (16 dp) */
    ic("home_heart", 600, 280, 32, 0xFFBF94FFu);
    ic("home_star", 650, 280, 32, 0xFFFFC34Du);
    ic("home_play", 700, 282, 28, G_INK);
    ic("exo_ic_check", 750, 280, 32, G_INK);
    /* the splash logo, 320 px at the centre of its own half, and its start-window alias */
    ic("shrugtv_logo", 1100, 260, 320, G_INK);
    ic("splash_logo", 1500, 260, 320, G_INK);
}

static void ig_enter(Screen *s, const void *arg)
{
    IconGallery *g = s->st;
    g->page = arg ? *(const int *)arg : 0;
}

static int ig_key(Screen *s, const KeyEv *k)
{
    IconGallery *g = s->st;
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    if (k->code == K_BACK) nav_pop();
    else if (k->code == K_LEFT || k->code == K_RIGHT) { g->page = (g->page + 1) % G_PAGES; app_dirty(); }
    return 1;
}

static void ig_draw(Screen *s)
{
    IconGallery *g = s->st;
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), G_BG);
    if (g->page == 0) page_all();
    else page_uses();
}

static const ScreenDef icon_gallery_def = {
    "icons_gallery", sizeof(IconGallery), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    ig_enter, NULL, NULL, NULL, ig_key, NULL, NULL, ig_draw, NULL, NULL
};

void gallery_icons(int page)
{
    page = page < 0 ? 0 : page % G_PAGES;
    Screen *top = nav_top();
    if (top && top->def == &icon_gallery_def) ((IconGallery *)top->st)->page = page;
    else nav_push(&icon_gallery_def, &page);
    app_dirty();
}
REGISTER_GALLERY("icons", gallery_icons);
#endif
