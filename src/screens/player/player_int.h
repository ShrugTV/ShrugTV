/*
 * Package-local header of P26 (the live player): shared by the files of src/screens/player/ only. Other packages use
 * src/contracts/player.h. One player exists at a time, so its state is one static struct (pl) instead of the screen's
 * state block; the Screen only marks that the player is open (its gen is the job and image group).
 */
#ifndef SHRUG_PLAYER_INT_H
#define SHRUG_PLAYER_INT_H

#include "anim.h"
#include "app.h"
#include "keys.h"
#include "menu.h"
#include "model.h"
#include "player.h"
#include "scr.h"
#include "types.h"

/* PlayerOverlayType (player_live.md 1.2) as far as the core draws them; the chat's own overlays (adjust, send) are
 * OV_CHAT and their keys go to chatpanel.h; speed, chapters and highlights belong to P27/P34 (their key() first). */
typedef enum { OV_NONE, OV_CONTROLS, OV_SWITCHER, OV_QUALITY, OV_STATS, OV_CHAT } PlOverlay;

/* PlaybackStatus (player_live.md 12.1) from media_state() and the start path */
typedef enum { PS_IDLE, PS_BUFFERING, PS_PLAYING, PS_PAUSED, PS_ENDED, PS_ERROR } PlStatus;

#define PL_QMAX 16
#define PL_HUD_NOTE_MS 2000          /* showHud */
#define PL_ZAP_INFO_MS 3500          /* the info corner after a zap (C port) */
#define PL_HUD_SEEK_MS 1200          /* SeekController seek targets */

typedef struct {
    char name[48];                   /* Twitch's NAME ("1080p60 (source)", "audio_only"), "Auto" first */
    int height;                      /* cap for media_set_quality: 0 = Auto (setting), -1 = audio only */
} PlQuality;

typedef struct {
    /* screen */
    Screen *scr;
    unsigned gen;                    /* Screen.gen: job and image group */
    int open, flags;                 /* NAVF_* of the opening route */
    const PlayerMode *mode;          /* the external mode (P27) that plays, NULL = the built-in live/basic mode */
    int builtin;                     /* 1 live, 2 basic (VOD/clip until P27 registers its mode) */
    Item cur;
    int has_item;
    ItemList queue;                  /* zapping row (copied) */
    int qi;
    RowType row;
    int row_fixed;                   /* NAVF_ROW_FIXED: zap through pl.queue as handed over, no refetch (#637) */

    /* overlay state */
    PlOverlay ov;
    Uint32 last_key;                 /* interaction clock (bar auto-hide, rest screen) */
    int leaving;                     /* Back left the player: the leaving note is drawn, keys do nothing */
    int leave_frames;
    Uint32 last_back;                /* pref_stream_double_tap_back */
    Uint32 mini_ask_at;              /* Back showed "go on in the mini player?" (pl_mini.c, #552), 0 = not shown */
    int to_mini;                     /* the screen closes into the mini player: the stream is not stopped */

    /* control bar */
    int bar_idx, more_open, more_idx, ok_seen, row_focus;
    Tween bar_fade;
    Uint32 bar_shown_at;

    /* playback */
    PlStatus status;
    int media_st;
    Uint32 playing_since;            /* app_now() of the first PLAYING of the item, 0 = not yet */
    Uint32 played_ms;                /* checkpoint clock */
    Uint32 last_tick;
    int neighbour_done;
    int wait_login;                  /* a channel known by its user id only: started after the lookup */
    int forced_error;                /* the lookup failed: ERROR without a start */
    Uint32 deferred_at;              /* row refetch and lookups wait for the picture (or 2 s): the start goes first */
    Uint32 info_at;                  /* the stream info of a channel by its id waits for its picture (or 2 s) */

    /* quality */
    PlQuality q[PL_QMAX];
    int nq, q_loaded, q_cur;         /* q_cur: index of the current quality, -1 = the setting ("Auto"/"Source") */
    int q_last_picture;              /* last picture quality before audio only (-1 = setting) */
    Menu qmenu, moremenu;

    /* chat */
    int chat_on;                     /* the player's CAPTIONS toggle (not saved) */
    int interim;                     /* -1 unknown, 1 = pl_chat.c stands in for the chat view (shim), 0 = real */
    Rectf chat_area;                 /* where the chat panel is (0x0 = none) */
    int chat_sbs;                    /* side by side: the video area shrinks */
    Spring pad_l, pad_r;             /* animated videoPadding (stiffness 400 like the chat panel, #554) */
    int channel_mini_want;           /* the bar's Channel button: the live stream goes on in the mini player (#552) */
    int cover_mini;                  /* it does, under a page */
    float placed_x, placed_w, placed_h;        /* the TV picture's window as last placed while the padding glides */
    Uint32 glide_us;                 /* longest media_set_window of the current glide (log) */

    /* centre column */
    char hud[160];
    Uint32 hud_until;
    Tween hud_fade;
    /* after a zap the info corner shows alone for a moment: which channel this is */
    Uint32 zap_info_until;
    Tween zap_fade;

    /* end of stream suggestion (12.4) */
    int sugg_state;                  /* 0 none, 1 loading, 2 shown, 3 cancelled */
    Item sugg;
    Uint32 sugg_at;                  /* countdown start */
    int sugg_countdown;

    /* the failure's cause on the status card and what OK does for it (playerr.h) */
    int perr;                        /* PerrCause; PERR_NONE while nothing failed */
    int perr_cap;                    /* the height cap OK lowered to (0 none); kept over pl_retry of the same item */
    int perr_vod_state;              /* the channel's last recording, for an offline channel: 0 none, 1 loading,
                                        2 found, 3 there is none */
    Item perr_vod;

    /* cards */
    char raid_name[96], raid_target[96], raid_target_id[24];
    Uint32 raid_until;
    char notice_title[336], notice_text[832], notice_image[320];
    Uint32 notice_until;

    /* follow state and lookups of the info corner */
    int followed;                    /* -1 unknown */
    Uint32 info_tick;

    /* rest screen */
    int rest;
    int64_t rest_wall;               /* wall_ms() of the pause start / the last key while paused (fake-able) */
    Tween rest_x, rest_y;
    long rest_slot;

    /* background */
    int bg_paused;                   /* paused by the app going to the background or by a page on top (one flag) */
    Uint32 bg_since;
    int hidden;                      /* the app is in the background (EV_FOREGROUND 0) */
    int covered;                     /* an opaque page (channel, search, statistics) is on top: no frames, no retries */
    int restart_on_resume;           /* the start was stopped when it was covered: start again when uncovered */

    /* stats overlay */
    float spark_rate[30], spark_buf[30];
    int n_spark;
    Uint32 stats_at;
    Uint32 ov_at;                    /* since when `ov` stands (the statistics come in like a menu, rise.h) */

    unsigned hub_sig;
} PlCore;

extern PlCore pl;

/* ---- player.c (core) ---- */
void pl_set_overlay(PlOverlay o);          /* setOverlay: toggles */
void pl_show_overlay(PlOverlay o);         /* showOverlay */
void pl_dismiss_overlay(void);
void pl_hud(const char *text, int ms);
Rectf pl_video_target(void);               /* where the video area glides to */
Rectf pl_video_area(void);                 /* the video rect with the animated padding */
int  pl_is_live(void);                     /* the item is a live stream (not a recording or a clip) */
void pl_play_item(const Item *it, const ItemList *queue, int index);   /* play() inside the open player */
void pl_retry(void);
void pl_restart_stream(void);              /* reload the same item keeping its quality (menu, audio only) */
void pl_toggle_audio_only(void);
void pl_jump_live(void);
long pl_behind_ms(void);                   /* live offset, -1 unknown */
int  pl_far_behind(void);
void pl_toggle_chat(void);
void pl_toggle_chat_layout(void);
void pl_toggle_audio_only(void);
void pl_toggle_pause(void);
void pl_pause(void);                       /* live: only with pl_pause_offered(), else a hint (#623) */
void pl_resume(void);                      /* live: at the paused point (P34's resume) */
int  pl_bar_pause_button(void);            /* pl_bar.c: 0 none, 1 Pause, 2 Play (#623) */
int  pl_bar_visible(void);                 /* pl_bar.c: buttons in the row, "More" not counted (#611) */
int  pl_pause_offered(void);               /* the bar's Pause button: 1 = what plays may be paused now */
void pl_leave(void);
void pl_leave_to_mini(void);
void pl_cover_mini_off(void);                /* red in the mini player over a page: pause as before */
void mini_cover_begin(const Item *it);       /* pl_mini.c: the player's own stream in the window over a page */
void mini_cover_end(void);         /* closes the screen, the live stream goes on in the mini player (pl_mini.c) */
void mini_begin(const Item *it);     /* pl_mini.c: after the screen closed with to_mini */
void mini_glide_from(Rectf from);    /* pl_mini.c: right after mini_begin, the picture glides from there (#560) */
Rectf mini_window(void);             /* pl_mini.c: where the mini player sits (frame px) */
void pl_quality_select(int i);             /* index into pl.q (-1 = the current only) */
const char *pl_quality_label(char *buf, size_t n);
int  pl_drift(const char *tag, float *dx, float *dy);   /* burn-in drift offset (11.3); 0 = off */
int  pl_ext_count(void);
const PlayerExt *pl_ext(int i);
void pl_cards_clear(void);                 /* play(): raid card, suggestion */
void pl_publish(void);
void pl_announce_info(void);               /* the current item learned more: EV_PLAYER PEV_ITEM_CHANGED, bus only */

/* ---- pl_bar.c ---- */
void pl_bar_open(int from_picture, int with_more);
int  pl_bar_key(const KeyEv *k);           /* 1 = consumed */
int  pl_bar_tick(Uint32 now);
void pl_captions_draw(void);               /* pl_captions.c, over the bar's gradient */
void pl_bar_draw(void);                    /* gradient, clock, info corner, buttons, More menu */
void pl_info_corner_draw(Rectf va, float alpha, float slide);
void pl_zap_info_draw(void);

int  pl_bar_volume_hit(float x, float y, Rectf *track);   /* the volume slider drawn and (x, y) on it (x < 0: drawn);
                                                           track: its rail */
void pl_bar_volume_focus(void);            /* the highlight goes to the volume button */

/* ---- pl_volume.c: the Windows app's volume keys, wheel, slider drag and sign ---- */
void pl_volume_sign(void);                 /* show the volume sign over the video for a moment */
int  pl_volume_sign_shown(void);
int  pl_volume_dragging(void);
int  pl_volume_icon(void);                 /* IconId: volume_up, volume_down or volume_off */

/* ---- pl_multi.c (multiview) ---- */
int  pl_multi_on(void);
void pl_multi_start(const Item *it);       /* it plays beside the live stream that plays; nothing for anything else */
void pl_multi_stop(void);
void pl_multi_cover(int covered);          /* an opaque page is over the player */
void pl_multi_place(float x, float w);     /* the video area (beside the chat): media_set_window for one or two */
void pl_multi_draw(Rectf va);
void pl_multi_window(int second, char *out, size_t n);   /* testdrive: where a picture is */
void pl_set_volume(int pct);               /* of the stream that is heard */

/* ---- pl_grow.c: the card's picture grows to the full picture while a live stream starts ---- */
void pl_grow_start(void);                  /* after the start: from the card focused in the last frame, if there is one */
void pl_grow_stop(void);
void pl_grow_draw(Rectf va);
int  pl_grow_state(void);                  /* 0 none, 1 grows or stands, 2 goes */

/* ---- pl_switcher.c ---- */
void pl_switcher_open(void);
void pl_switcher_close(void);
int  pl_switcher_key(const KeyEv *k);
int  pl_switcher_tick(Uint32 now);
void pl_switcher_draw(void);
int  pl_switcher_prepares(void);           /* 1 = the switcher's focused card holds the neighbour slot */

/* ---- pl_over.c: quality menu, statistics ---- */
void pl_quality_open(void);
int  pl_quality_key(const KeyEv *k);
void pl_quality_draw(void);
void pl_stats_draw(void);
Rectf pl_stats_box(void);                  /* where the statistics card lies (its height as last drawn) */
int  pl_stats_tick(Uint32 now);
void pl_quality_fetch(void);               /* the master's list (after the start) */
int  pl_quality_cap(void);                 /* the height cap of what plays (menu choice, else the setting's) */

/* ---- pl_cards.c: centre column, cards, rest screen, leaving note ---- */
int  pl_cards_tick(Uint32 now);
void pl_cards_draw(Rectf va);              /* notice, raid, centre column */
void pl_rest_draw(void);
void pl_audio_only_draw(Rectf va);
void pl_leaving_draw(void);
void pl_raid_offer(const char *target_id, const char *target_name);
int  pl_raid_ready(void);                  /* the raid card takes OK: "Stay" at once, "Join" after NS_OK_AFTER_MS */
void pl_notice(const char *title, const char *text, const char *image, int seconds);
void pl_suggest_next(void);                /* offerNext of a live stream */
void pl_suggest_cancel(void);
int  pl_status_card_shown(void);
void pl_cause_update(void);                /* the cause of an ERROR / offline end from ps_error() (status_changed) */
void pl_card_ok(void);                     /* OK on the status card: the cause's action (retry, lower, leave) */

/* ---- pl_zap.c: zapping, row refetch, neighbour prefetch ---- */
void pl_zap(int dir);
void pl_zap_refetch(void);                 /* refresh pl.queue from Helix in the background */
void pl_zap_prefetch(void);                /* the neighbour the next zap goes to (ps_prefetch_neighbour) */
void pl_zap_new_row(void);                 /* right before pl.queue is replaced: pl_last.c keeps the old row */
void pl_zap_info(void);                    /* the info corner alone for a moment: which channel came */
int  pl_same_channel(const Item *a, const Item *b);

/* ---- pl_last.c: the live channel watched before ---- */
const Item *pl_last_item(void);            /* the one the key goes to now, NULL = none */
int  pl_last_jumped(void);                 /* what plays was started by the key: hopping between the two */
void pl_last_keep_row(void);               /* takes pl.queue over (left empty) */

/* ---- pl_zap.c, lookups ---- */
void pl_lookup(void);                      /* avatar, login, follow state; stream info of an item without it */
void pl_info_lookup(void);                 /* stream info of an item without it (pl_lookup, or after the picture) */
int  pl_merge_info(Item *cur, const Item *got);   /* fills what a link left out; 1 = changed (pure) */

/* ---- the Windows app's chat field at the foot of the side chat (chatpanel.c / chatsend.c) ---- */
int  chat_panel_field_key(const KeyEv *k);   /* focused: takes the key (1); else 0 */
int  chat_panel_field_focus(int eat_ch);     /* T over the picture: 1 = focused; eat_ch = its character, not typed */
int  chat_panel_field_focused(void);
void chat_panel_field_blur(void);
int  chat_panel_mouse(const SDL_Event *e);   /* the mouse hook's first look: a click into or beside the field */
void chat_panel_text(const char *utf8);      /* chatpanel.c: the field or the send pill */
void chat_panel_open_read(void);             /* the reading mode (OV_CHAT) */

void ca_focus_width(void);                   /* chatadjust.c, right after chat_panel_open_adjust */

/* ---- pl_chat.c: interim chat while chatpanel.h is the wave-0 shim ---- */
int  pl_chat_interim(void);                /* 1 = the interim view stands in (no real chat panel) */
void pl_chat_open(const Item *it);
void pl_chat_close(void);
int  pl_chat_tick(Uint32 now);
void pl_chat_draw(void);
Rectf pl_chat_rect(void);

/* ---- tw_player.c: Helix requests (worker threads) ---- */
#define TWP_MAX_IDS 100
#define TWP_LISTS 6
typedef struct {                           /* main-thread state a request needs, copied by twp_ctx */
    RowType row;
    char game_id[24], login[64], user_id[24], lang[12];
    int nids;
    char ids[TWP_MAX_IDS][24];             /* live history, newest first */
} TwpCtx;
void twp_ctx(TwpCtx *c, RowType row, const Item *playing);      /* main thread */
int  twp_row(const TwpCtx *c, ItemList *out);                   /* the zapping row of c->row, 0 = ok */
int  twp_switcher_list(int list, const TwpCtx *c, ItemList *out);   /* list 0..5 of player_live.md 6.1 */
int  twp_user(Item *it);                   /* avatar / login / name by user id or login, 0 = ok */
int  twp_follows(const char *user_id);     /* 1 / 0, -1 unknown */
int  twp_stream(const Item *it, Item *out);   /* Helix stream of its channel, 0 = live */
/* the channel's newest past broadcast (the offline card's offer): 0 = found, 1 = none, -1 error */
int  twp_last_archive(const Item *channel, Item *out);
int  twp_master_qualities(const char *login, PlQuality *out, int max);
int  twp_parse_master(const char *text, PlQuality *out, int max);   /* pure (tests) */

/* drawing helpers shared by the files */
Argb pl_bg_a(int a);                       /* TV background with alpha a */

#endif
