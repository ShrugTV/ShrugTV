/*
 * Gallery of P11 (PC build only): the cards of cards.c in the layouts of the reference shots, so testdrive can compare
 * them (tests/regions/P11) and walk focus over them (tests/drive/P11/cards.td).
 *   gallery cards 0   home rows as in ref shot 31 (stream row at y 536, "continue" row with a placeholder VOD card)
 *   gallery cards 1   the stream row of ref shot 05, third card focused and scrolled to the pivot
 *   gallery cards 2   VOD and clip cards: progress strips, a watched recording and a seen clip dimmed (0.4), clip
 *                     views, rank badges
 *   gallery cards 3   search rows as in ref shot 24: channel cards and category cards, first category focused
 *   gallery cards 4   rank numbers: outlined stage numbers 1-3, rank badges small and big
 * Pictures: synthetic PNGs replayed from tests/net/P11/cards/ ("net cards" in the drive script; no network). Texts are
 * channel names and numbers as data, the row titles come from tr().
 * Keys: Left/Right move in the focused row (Right at the end stays), Up/Down change the row, Back closes.
 */
#include "app.h"
#include "cards.h"
#include "clock.h"
#include "gfx.h"
#include "reg.h"
#include "scr.h"
#include "scroll.h"
#include "text.h"
#include "theme.h"
#include "strings_ids.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

/* cr_P11.md 1 (until cards.h has them) */
void w_cardrow_focus(const CardRow *r, int i);

#define MAX_ROWS 3
#define MAX_CARDS 8

typedef struct {
    int page, row;
    int n_rows;
    int focus[MAX_ROWS];
    float y[MAX_ROWS];
    StrId title[MAX_ROWS];
    int n[MAX_ROWS];
    Item items[MAX_ROWS][MAX_CARDS];
    CardOpts opts[MAX_ROWS];
    Scroller sc[MAX_ROWS];
    int ranks;                    /* page 4: rank numbers */
} CardsGallery;

/* Synthetic pictures recorded in tests/net/P11/cards/ (tests/fixtures/P11/make_pictures.py) under Twitch's URL forms:
 * preview and box-art templates are filled by cards.c, avatars are used as they are. */
#define CDN "https://static-cdn.jtvnw.net/"
static void pics(Item *it, int k)
{
    snprintf(it->thumb, sizeof it->thumb, CDN "previews-ttv/live_user_gallery_%d-{width}x{height}.jpg", k % 6);
    snprintf(it->avatar, sizeof it->avatar, CDN "jtv_user_pictures/gallery_%d-profile_image-300x300.png", k % 6);
    snprintf(it->box_art, sizeof it->box_art, CDN "ttv-boxart/%d-{width}x{height}.jpg", 9000 + k % 6);
}

static Item *add(CardsGallery *g, int row, ItemKind kind, const char *name, const char *sub)
{
    Item *it = &g->items[row][g->n[row]++];
    memset(it, 0, sizeof *it);
    it->kind = kind;
    it->offset_s = -1;
    it->progress_pct = -1;
    snprintf(it->id, sizeof it->id, "%d-%d", row, g->n[row]);
    snprintf(it->name, sizeof it->name, "%s", name);
    snprintf(it->login, sizeof it->login, "%s", name);
    if (kind == IT_STREAM) snprintf(it->game, sizeof it->game, "%s", sub);
    else snprintf(it->title, sizeof it->title, "%s", sub);
    return it;
}

static Item *stream(CardsGallery *g, int row, const char *name, const char *game, long long viewers, int h, int m)
{
    Item *it = add(g, row, IT_STREAM, name, game);
    it->viewers = viewers;
    it->started_ms = wall_ms() - ((int64_t)h * 3600 + m * 60 + 10) * 1000;
    pics(it, g->n[row] - 1);
    it->live = 1;
    return it;
}

/* ref shots 05/31: the "continue" card has no picture yet and a resume point (pills 8 dp above the strip) */
static void continue_card(CardsGallery *g)
{
    Item *v = add(g, 1, IT_VOD, "Xaryu", "Weekly");
    v->duration_s = 6 * 3600 + 19 * 60 + 42;
    v->progress_pct = 40;
}

static void row(CardsGallery *g, StrId title, float y)
{
    int r = g->n_rows++;
    g->title[r] = title;
    g->y[r] = y;
    g->opts[r].show_info = 1;
    g->opts[r].show_progress = 1;
    g->opts[r].img_group = 0;
}

static void build(CardsGallery *g)
{
    switch (g->page) {
    case 0:     /* ref shot 31 */
        row(g, S_home_row_followed_live, 536);
        stream(g, 0, "ohnePixel", "Grand Theft Auto VI", 27020, 7, 25);
        stream(g, 0, "Xaryu", "World of Warcraft", 12702, 5, 26);
        stream(g, 0, "LIRIK", "ROB RUN", 11178, 4, 0);
        stream(g, 0, "Bonjwa", "Just Chatting", 9625, 6, 59);
        stream(g, 0, "forsen", "World of Warcraft", 3733, 6, 0);
        stream(g, 0, "Grubby", "World of Warcraft", 2346, 3, 20);
        row(g, S_home_row_continue_watching, 871);
        continue_card(g);
        g->row = -1;
        break;
    case 1:     /* ref shot 05 */
        row(g, S_home_row_followed_live, 536);
        stream(g, 0, "ohnePixel", "Grand Theft Auto VI", 27020, 7, 25);
        stream(g, 0, "Xaryu", "World of Warcraft", 14519, 5, 22);
        stream(g, 0, "LIRIK", "ROB RUN", 10978, 3, 56);
        stream(g, 0, "Bonjwa", "Just Chatting", 9517, 6, 56);
        stream(g, 0, "forsen", "World of Warcraft", 3733, 5, 56);
        stream(g, 0, "Grubby", "World of Warcraft", 2346, 3, 20);
        /* a 7th card as in ref 06: with six the strip ends before card 4 reaches the pivot (one step right) */
        stream(g, 0, "MauriceWeber", "Warhammer 40,000: Space Marine 2", 2206, 5, 1);
        row(g, S_home_row_continue_watching, 871);
        continue_card(g);
        g->row = 0;
        g->focus[0] = 2;
        break;
    case 2: {   /* VOD and clip cards */
        row(g, S_home_row_continue_watching, 80);
        g->opts[0].dim = 1;                                  /* pref_vods_seen = dim */
        Item *v = add(g, 0, IT_VOD, "Xaryu", "Weekly raid night with a very long title that ends in an ellipsis");
        v->duration_s = 6 * 3600 + 19 * 60 + 42; v->progress_pct = 30;
        pics(v, g->n[0] - 1);
        v = add(g, 0, IT_VOD, "LIRIK", "Watched to 95 percent");
        v->duration_s = 3 * 3600 + 5; v->progress_pct = 95;
        pics(v, g->n[0] - 1);
        v = add(g, 0, IT_VOD, "Bonjwa", "No resume point");
        v->duration_s = 7 * 3600 + 13 * 60 + 47;
        v = add(g, 0, IT_VOD, "forsen", "Finished");
        v->duration_s = 3600; v->progress_pct = 100;
        row(g, S_home_row_clips, 400);
        g->opts[1].dim = 1;                                  /* pref_clips_seen = dim */
        g->opts[1].show_rank = 1;
        Item *c = add(g, 1, IT_CLIP, "ohnePixel", "Meow");
        c->duration_s = 20; c->views = 21239; c->rank = 1;
        pics(c, g->n[1] - 1);
        c = add(g, 1, IT_CLIP, "Xaryu", "Seen before");
        c->duration_s = 33; c->views = 15002; c->rank = 2; c->seen = 1;
        pics(c, g->n[1] - 1);
        c = add(g, 1, IT_CLIP, "LIRIK", "No views yet");
        c->duration_s = 42; c->rank = 4;
        c = add(g, 1, IT_CLIP, "Bonjwa", "Seen, focused");
        c->duration_s = 39; c->views = 1200; c->rank = 12; c->seen = 1;
        g->row = 1;
        g->focus[1] = 3;
        break;
    }
    case 4:     /* rank numbers alone (ClipsStageScreen, ClipPicture) */
        g->ranks = 1;
        g->row = -1;
        break;
    default: {  /* ref shot 24 */
        static const char *chan[5] = { "gTasty", "GTAWiseGuy", "GTASeriesVideos", "gtav1822", "gta_ua_steam" };
        row(g, S_search_channels, 336);
        for (int i = 0; i < 5; i++) pics(add(g, 0, IT_CHANNEL, chan[i], ""), i);
        row(g, S_search_categories, 662);
        for (int i = 0; i < 5; i++) {
            Item *it = add(g, 1, IT_GAME, "Grand Theft Auto", "");
            if (i != 3) pics(it, i);                         /* the fourth stays a placeholder */
        }
        g->row = 1;
        g->focus[1] = 0;
        break;
    }
    }
}

static CardRow card_row(CardsGallery *g, int r)
{
    CardRow cr;
    cr.title = tr(g->title[r]);
    cr.items = g->items[r];
    cr.n = g->n[r];
    cr.focus = g->focus[r];
    cr.sc = &g->sc[r];
    cr.opts = g->opts[r];
    return cr;
}

static void cg_enter(Screen *s, const void *arg)
{
    CardsGallery *g = s->st;
    g->page = arg ? *(const int *)arg : 0;
    build(g);
    /* rows start scrolled to 0; the focused row shows its settled strip at once (the shot needs no spring) */
    for (int r = 0; r < g->n_rows; r++) {
        CardRow cr = card_row(g, r);
        w_cardrow_focus(&cr, g->focus[r]);
        scroller_snap(&g->sc[r], r == g->row ? g->sc[r].s.target : 0);
    }
}

static int cg_key(Screen *s, const KeyEv *k)
{
    CardsGallery *g = s->st;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) nav_pop(); return 1; }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    int r = g->row < 0 ? 0 : g->row;
    if (k->code == K_RIGHT && g->row >= 0 && g->focus[r] + 1 < g->n[r]) g->focus[r]++;
    else if (k->code == K_LEFT && g->row >= 0 && g->focus[r] > 0) g->focus[r]--;
    else if (k->code == K_DOWN && r + 1 < g->n_rows) r++;
    else if (k->code == K_UP && g->row > 0) r--;
    else if (g->row >= 0) return 1;
    g->row = r;
    CardRow cr = card_row(g, r);
    w_cardrow_focus(&cr, g->focus[r]);
    app_dirty();
    return 1;
}

static void cg_draw(Screen *s)
{
    CardsGallery *g = s->st;
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    for (int r = 0; r < g->n_rows; r++) {
        CardRow cr = card_row(g, r);
        w_cardrow(g, &cr, g->y[r], r == g->row);
    }
    if (g->ranks) {
        for (int i = 0; i < 3; i++) card_rank(i + 1, dp(80) + i * dp(110), 200, 0, 1);
        card_rank(1, dp(80) + 3 * dp(110), 240, 0, 0);
        card_rank(7, dp(80) + 3 * dp(110) + dp(40), 240, (float)sp_px(14), 0);
    }
}

const ScreenDef cards_gallery_def = {
    "gallery_cards", sizeof(CardsGallery), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    cg_enter, NULL, NULL, NULL, cg_key, NULL, NULL, cg_draw, NULL, NULL
};
REGISTER_SCREEN(cards_gallery_def);

REGISTER_GALLERY("cards", gallery_cards);
void gallery_cards(int page)
{
    nav_push(&cards_gallery_def, &page);
}
