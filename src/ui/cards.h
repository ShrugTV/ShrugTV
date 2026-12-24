/* CONTRACT v1 - owner: P00b, implemented by P11. Destination: src/ui/cards.h.
 * Content cards 1:1 (theme.md 5.1-5.6, browse.md 0.4): WideCard (stream 320x180 r20 with LIVE badge, viewer pill,
 * uptime pill, avatar + name + game info row; VOD with duration pill, progress strip, date; clip with views and
 * length), ChannelCard (192 px circle + name in textMedium), GameCard (192x268 box art, no text), rank numbers.
 * Dimmed cards (seen VODs/clips) are drawn at exactly 0.4 group alpha through gfx_layer_*. */
#ifndef SHRUG_CARDS_H
#define SHRUG_CARDS_H

#include "types.h"
#include "model.h"
#include "focus.h"
#include "img.h"
#include "scroll.h"

typedef struct {
    float w_dp;                   /* card width in dp (160 = 320 px default; 150 for 300 px grids) */
    int dim;                      /* the row's setting is dim (pref_vods_seen for recordings, pref_clips_seen for
                                     clip rows); which cards dim is card_dimmed() */
    int show_info;                /* info row under the picture */
    int hide_badge;               /* no LIVE badge (followed channels row) */
    int show_progress;            /* VOD resume strip */
    int show_rank;                /* clips: rank number */
    unsigned img_group;           /* Screen.gen of the page */
    int game_info;                /* v1 append: category name and viewers under the box art */
    int starts;                   /* v1 append: channels with a planned stream: under the name
                                     when it starts (Item.started_ms) and what it is (game, else title) */
    int own_channel;              /* v1 append (H21): the cards sit on their channel's page, so
                                     the info row of a VOD/clip shows its title and date instead of avatar and name */
    int stream_title;             /* v1 append: a stream's info row shows its title instead of
                                     its category, which every card of a category's page would repeat */
} CardOpts;

/* Size of the card for it: picture height and total height including the info row. Returns the width in px. */
float w_card_size(const Item *it, const CardOpts *o, float *h_card, float *h_total);
/* v1 append: the card w_card drew focused in the last frame; 1 = there is one */
int   card_focused_item(Item *out);
/* v1 append: the card w_card drew focused in the frame being drawn now; 1 = there is one */
int   card_focused_now(Item *out);
/* v1 append: the picture of the stream card of `login` drawn focused in the last frame: its
 * request (img.h) and where it stood on the screen. 1 = there is one and all of it was on the screen */
int   card_focused_pic(const char *login, char *url, size_t n, ImgReq *rq, Rectf *at);
/* One card with its focus effect (scale about its centre, border/glow per theme). */
void  w_card(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed);
void  card_rank(int rank, float x, float y, float h_px, int outlined);   /* clips stage/charts outlined numbers */

/* A titled row of cards: title, horizontal strip with 24 px focus room, focused card drawn last, pivot scrolling. */
typedef struct {
    const char *title;
    const Item *items;
    int n;
    int focus;                    /* -1 = row not focused */
    Scroller *sc;                 /* the row's horizontal scroller (kept by the screen) */
    CardOpts opts;
    int pressed;                  /* v1 append (cr_P11.md 3): OK held on the focused card, it shrinks to 1.0 in
                                     120 ms (theme.md 4.1); honoured by cardrow.c from P11's follow-up (#409) */
} CardRow;
float w_cardrow(const void *scope, const CardRow *r, float y, int row_focused);   /* returns the row height */
float w_cardrow_height(const CardRow *r);

/* v1 append (P11, cr_P11.md 1) */
int   card_vod_watched(const Item *it);             /* VodSeen.watched: a recording (not clip/stream/channel/game) >= 90 %
                                                       or watched live (Item.seen) */
int   card_dimmed(const Item *it, const CardOpts *o);   /* drawn at 0.4: Item.dimmed, or CardOpts.dim and (a clip with
                                                       Item.seen, or a watched recording); never streams/channels/games */
float w_cardrow_item_x(const CardRow *r, int i, float *w);   /* card i's left edge in the strip (first card 0), width */
void  w_cardrow_focus(const CardRow *r, int i);     /* r->sc: viewport/content of the strip, card i to the pivot 0.3 */

#endif
