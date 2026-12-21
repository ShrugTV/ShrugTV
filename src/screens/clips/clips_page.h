/* Package-local header of P24: the state of the clips page (Android ClipsState.kt ClipsUi) shared by the page frame
 * (clips.c), the building blocks (clipsui.c) and the four layouts (clips_fine.c, clips_stage.c, clips_charts.c,
 * clips_tv.c). Included only by the .c files of src/screens/clips. */
#ifndef SHRUG_CLIPS_PAGE_H
#define SHRUG_CLIPS_PAGE_H

#include "clips_int.h"
#include "focus.h"
#include "keys.h"
#include "menu.h"
#include "scr.h"
#include "scroll.h"
#include "siderail.h"
#include "text.h"
#include "types.h"
#include "widgets.h"

#define CLIPS_MAX_CATS 128
#define CLIPS_MAX_STATIONS 8
#define STAGE_MAX_ROWS 8

typedef enum { MK_PERIOD, MK_SOURCE, MK_CATEGORY, MK_SORT, MK__N } MenuKind;
typedef enum { Z_NONE, Z_HEAD, Z_BODY, Z_RETRY, Z_SIDE } Zone;   /* Z_SIDE: Clip TV stations */
enum { H_CHIP, H_MENU };

/* one focusable element of a layout's header row (chips and choice menus), with its geometry */
typedef struct { int type, idx, labelled; float x, y, w, h; } HItem;
#define HEAD_MAX 10

typedef struct { const char *title; int key; int n; int numbered, watched; int idx[40]; } StageRow;   /* key: see stage */
typedef struct { char key[32]; const char *name; int n, off; } Station;   /* off: into tv.st_idx */

typedef struct ClipsPage {
    Screen *scr;
    unsigned gen;
    ClipsSettings set;
    ItemList clips;               /* the pool as loaded (Item.seen / dimmed refreshed on every return) */
    int *shown;                   /* indices into clips: pool, category, seen hidden */
    int n_shown, cap_shown;
    int visible;                  /* visibleCount, capped by n_shown when read (cu_visible) */
    int loading, failed, retry_tick, loading_more;
    NetMark net;                  /* the network when the last load started (EV_NET 1 retries) */
    unsigned load_seq, more_seq;
    char game_filter[24];         /* "" = all categories */
    ClipsCat cats[CLIPS_MAX_CATS];
    int n_cats;
    int layout;
    Uint32 note_at;               /* app_now() of the last layout change: the "Menu: layout" note shows briefly */
    int focused_first;            /* the first-focus request ran (once per page visit) */
    int resumes;
    int refreshing;               /* the pool from memory shows, an older one is loaded again behind it (#488) */
    int user_moved;               /* a key moved the focus this visit: a refreshed pool does not replace the list */

    /* focus */
    int zone;
    int head_type, head_idx;      /* the focused header element by identity (a menu may come and go) */
    int pressed;

    /* the choice popup */
    Menu menu;
    int menu_open, menu_kind;
    float menu_x, menu_y;
    Item video;                   /* the clip whose muted preview the layout drew last (kind IT_CLIP, else none) */
    Rectf video_r;
    char menu_text[CLIPS_MAX_CATS + 1][96];

    /* per layout (reset on a layout switch: Android keeps them inside the layout composable) */
    struct { GridNav grid; float *row_y, *row_h; int n_rows; } fine;
    struct { RowsNav nav; StageRow rows[STAGE_MAX_ROWS]; int n_rows; char hero[ITEM_ID_MAX]; Scroller vert; } stage;
    struct { int idx; Scroller vert; char hero[ITEM_ID_MAX]; int head_menu_side; } charts;
    struct { Station st[CLIPS_MAX_STATIONS]; int n_st; int *st_idx; int st_cap; char station[32]; int focus_st;
             int strip; char focus_clip[ITEM_ID_MAX]; char on_air[ITEM_ID_MAX]; Scroller side, strip_sc; } tv;
    SideRail rail;                /* home's icon rail, "Clips" marked */
} ClipsPage;

/* ---- clips.c (frame) ---- */
static inline const Item *cp_shown(const ClipsPage *P, int i) { return &P->clips.v[P->shown[i]]; }
int  cp_visible(const ClipsPage *P);                   /* min(visibleCount, shown) */
void cp_watch(ClipsPage *P, int i);                    /* ClipsUi.Watch(i) */
void cp_play(ClipsPage *P, const Item *it, const Item *const *queue, int n_queue);   /* ClipsUi.play */
void cp_play_shown_from(ClipsPage *P, int i, int queue_whole);   /* play shown[i]; queue = shown, or shown.drop(i) */
void cp_context(ClipsPage *P, const Item *it);         /* Destinations.contextMenu */
void cp_open_menu(ClipsPage *P, int kind, float bx, float by);
void cp_pick_period(ClipsPage *P, int period);
void cp_retry(ClipsPage *P);
int  cp_ranked(const ClipsPage *P);
int  cp_rank_of(const ClipsPage *P, const char *slug);   /* 1-based place in shown, 0 = none */

/* ---- clipsui.c (ClipsCommon.kt building blocks) ---- */
const char *cu_period_name(int p);
const char *cu_menu_label(int kind);                   /* "Time frame", ... */
const char *cu_menu_value(const ClipsPage *P, int kind);
float cu_menu_width(const ClipsPage *P, int kind, int labelled, float max_w);
/* the one title block of the clips page: title 26 sp extra bold, an optional sub line (count)
 * 12 sp muted and bottom-aligned with it, centred in a row of height h from y; video = over a picture (white texts).
 * Width of the title alone or with the sub line (sub NULL or "": none). */
float cu_title_width(const char *title, const char *sub);
void  cu_title_draw(const char *title, const char *sub, float x, float y, float h, int video);
void  cu_menu_draw(const ClipsPage *P, int kind, int labelled, float x, float y, float w, int focused);
float cu_chip_width(const ClipsPage *P, int period);
#define CU_BTN_H 80.0f                                 /* tv Button min height 40 dp */
void  cu_head_draw(ClipsPage *P, const HItem *h, int n);
int   cu_head_find(const ClipsPage *P, const HItem *h, int n);   /* focused index or -1 */
int   cu_head_nearest(const HItem *h, int n, float cx);
void  cu_head_focus(ClipsPage *P, const HItem *h);
int   cu_head_key(ClipsPage *P, const HItem *h, int n, const KeyEv *k);   /* Left/Right/OK in the header row; 1 = used */
void  cu_picture(const char *url, Rectf r, float radius, int circle, unsigned group, float alpha);
/* the same for a hero (crossfade 1: the old picture stays until the new one is there; one per size and page) */
void  cu_picture_fade(const char *url, Rectf r, float radius, int circle, unsigned group, float alpha, int crossfade);
/* the hero of a layout: its picture, and with pref_clips_live_preview its muted clip under it (preview.h) */
void  cu_video(ClipsPage *P, const Item *it, Rectf r, float radius);
void  cu_shade_bottom(Rectf r, float radius);          /* the card shade: transparent at 55 % -> black 78 % */
void  cu_clip_picture(const ClipsPage *P, const Item *it, Rectf r, float radius, int rank, int big, int show_length);
void  cu_tile(const ClipsPage *P, FocusId id, const Item *it, Rectf r, float radius, int rank, int big, int show_length,
              int focused);
float cu_channel_line(const ClipsPage *P, const Item *it, float x, float y, float avatar_px, float sp, const char *extra,
                      float max_w, Argb color);        /* returns the row height */
float cu_note(ClipsPage *P, float x, float y, float w);   /* EmptyNote: height, 0 when shown is not empty */
void  cu_ago(const Item *it, char *out, size_t n);
void  cu_upper(const char *in, char *out, size_t n);   /* String.uppercase() (Locale.ROOT) for the kickers */
void  cu_views(const Item *it, char *out, size_t n);   /* "21,239 views" (clips_views), "" when 0 */
TextStyle cu_btn_style(float sp, int weight);   /* text in a tv Button: 0.1 sp letter spacing */
float cu_text(const char *s, float sp, int weight, float line_h_sp, float max_w, int max_lines, float x, float y, Argb c,
              int draw);                               /* a Compose Text block; returns its height */
void  cu_dim_begin(Rectf bounds, int dim, int *layered);
void  cu_dim_end(int dim, int layered);

/* ---- layouts ---- */
typedef struct {
    void (*reset)(ClipsPage *P);                        /* a new layout or a new list */
    void (*list_changed)(ClipsPage *P);                 /* shown or visible changed */
    void (*focus_first)(ClipsPage *P);                  /* firstFocus.requestFocus() */
    int  (*key)(ClipsPage *P, const KeyEv *k);          /* arrows and OK; 1 = used */
    const Item *(*focused_item)(const ClipsPage *P);    /* a clip has the focus (Menu = its context menu) */
    void (*draw)(ClipsPage *P);
} ClipsLayoutOps;
void clips_tv_next(ClipsPage *P);                      /* Clip TV: the next clip goes on air */
extern const ClipsLayoutOps clips_fine_ops, clips_stage_ops, clips_charts_ops, clips_tv_ops;

#endif
