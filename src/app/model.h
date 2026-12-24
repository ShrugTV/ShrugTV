/* CONTRACT v1 - owner: P00b (real in wave 0). Destination: src/app/model.h.
 * The shared item behind every card, row, queue and hub snapshot, with every field an area spec asks for. */
#ifndef SHRUG_MODEL_H
#define SHRUG_MODEL_H

#include <stdint.h>
#include <stddef.h>

typedef enum {
    IT_STREAM,          /* live stream (id = stream id, user_* = channel) */
    IT_CHANNEL,         /* a channel (followed channels, search, live history offline) */
    IT_GAME,            /* a category (id = game id, box_art) */
    IT_VOD,             /* a video; vod_type tells archive / highlight / upload */
    IT_CLIP,            /* id = clip slug; vod_id + offset_s = source recording */
    IT_ACTION           /* a non-content tile (search action, "show more") */
} ItemKind;

typedef enum { VOD_ARCHIVE, VOD_HIGHLIGHT, VOD_UPLOAD } VodType;

/* Where an item came from: zapping refetches "the row" by this (player_live-8), filters and dimming depend on it. */
typedef enum {
    ROW_NONE, ROW_FOLLOWED_LIVE, ROW_LIVE_HISTORY, ROW_CONTINUE, ROW_FOLLOWED_CHANNELS, ROW_CLIPS,
    ROW_CLIPS_SURPRISE, ROW_FOLLOWED_CATEGORIES, ROW_PAST_BROADCASTS, ROW_TOP_CATEGORIES, ROW_TOP_STREAMS,
    ROW_LANGUAGE_STREAMS, ROW_CATEGORY, ROW_CATEGORY_LANG, ROW_CHANNEL_VIDEOS, ROW_CHANNEL_CLIPS, ROW_SEARCH,
    ROW_CLIPS_PAGE, ROW_SWITCHER, ROW_HIGHLIGHTS, ROW_DEEPLINK,
    ROW_UPCOMING,       /* home "Live soon": channels, started_ms = the planned start, game and
                           title = what is planned */
    ROW__N
} RowType;

/* v1 change: clip slugs reach 55 characters and more ("Adjective...Emote-<16 random>");
 * 48 bytes cut 27 of 64 measured slugs, and Twitch found no clip under the cut one. Every copy of an item id uses
 * ITEM_ID_MAX or sizeof the field. */
#define ITEM_ID_MAX 128

typedef struct Item {
    ItemKind kind;
    RowType row;
    char id[ITEM_ID_MAX];         /* stream id, video id, clip slug, game id, action name */
    char user_id[24], login[64], name[96];          /* channel: id, login, display name (CJK: 3 B per char) */
    char title[576];              /* 140 UTF-16 units of Twitch titles x up to 4 B */
    char game_id[24], game[96];
    char language[12];            /* broadcaster language ("de") */
    char type[12];                /* stream type: "live" / "rerun" ("" unknown) */
    char thumb[320];              /* picture URL; Twitch templates ({width}x{height}, %{width}) kept as received */
    char avatar[320];             /* channel profile picture */
    char box_art[320];            /* category box art template */
    char creator[96];             /* clip: creator display name */
    long long viewers;            /* live viewers */
    long long views;              /* VOD/clip views */
    long long followers;          /* channel followers (channel page, search) */
    int  duration_s;              /* VOD/clip length */
    int  offset_s;                /* clip: offset into its VOD (-1 none) */
    int  progress_pct;            /* VOD resume percentage, -1 = none */
    int  rank;                    /* clips charts / stage rank, 0 = none */
    VodType vod_type;
    int64_t started_ms;           /* stream start (epoch ms), 0 unknown */
    int64_t published_ms;         /* VOD/clip creation (epoch ms) */
    long long vod_id;             /* VOD id, or a clip's source VOD (0 none) */
    unsigned live : 1, favorite : 1, seen : 1, restricted : 1, followed : 1, dimmed : 1;
} Item;

typedef struct ItemList {
    Item *v;
    int n, cap;
    char cursor[160];             /* Helix/GQL pagination cursor ("" = end) */
    int failed;                   /* the request for this list failed (row isolation, home-v1) */
} ItemList;

Item *items_add(ItemList *l);                     /* zeroed, offset_s/progress_pct -1; NULL on OOM */
void  items_free(ItemList *l);                    /* frees v, keeps nothing */
void  items_copy(ItemList *dst, const ItemList *src);
int   items_find(const ItemList *l, const char *id);         /* index or -1 */
int   items_dedupe(ItemList *l);                  /* drops later duplicates by kind+id; returns removed count */
/* Fills Twitch picture templates for a display size: "{width}x{height}", "%{width}x%{height}", "-WxH.jpg" forms
 * (theme.md 5.2: previews 800x450, box art 2x the card). */
void  item_pic_url(const char *tmpl, int w, int h, char *out, size_t n);
/* A card picture drawn w x h px: live previews (previews-ttv) in the smallest CDN size that covers it
 * (320x180, 440x248, 640x360, else 800x450), everything else 800x450 as before */
void  item_card_pic_url(const char *tmpl, int w, int h, char *out, size_t n);

#endif
