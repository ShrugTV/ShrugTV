/* CONTRACT v1 - owner: P00b, implemented by P16. Destination: src/contracts/hub.h.
 * The playback hub (companion.md 4.1/5.2, login_misc.md 7, uncovered U6): a copied snapshot of what plays, events
 * (raid, stream_ended, followed_live and the like), and the command router with Android's exact parser
 * (HubCommandRouter.parse, unit-tested). Producers: the player modes (fill_hub), main thread. Consumers: the companion
 * (httpd thread, /api/state and WS "state"), MQTT (wave 4). Commands from those threads go through hub_dispatch,
 * which posts EV_HUB_CMD to the main thread; REGISTER_HUB sinks execute them. */
#ifndef SHRUG_HUB_H
#define SHRUG_HUB_H

#include <stdint.h>

struct JsonW;
struct Item;

/* /api/state "status" (companion.md 4.1) */
typedef enum { HUB_IDLE, HUB_BUFFERING, HUB_PLAYING, HUB_PAUSED, HUB_ENDED, HUB_ERROR } HubStatus;

typedef struct HubState {
    HubStatus status;                 /* "kind" is none only when the snapshot names no item (Android: no movie =
                                         IDLE); a player loading an item reports status "idle" with kind "live".
                                         hub.c decides by login, name, user_id, vod_id, clip, is_vod, is_clip */
    int playing, paused, is_vod, is_clip, audio_only, chat_visible, multiview, followed, favorite;
    int player_open;                  /* a player registered its commands ("player_open") */
    int volume;                       /* 0..100, -1 unknown (written as Android's default 100) */
    char login[64], name[96], user_id[24], title[576], category[96], language[16];
    char avatar_url[320], thumbnail_url[320];   /* "" = null */
    char quality[40], chat_layout[16];
    char qualities[16][40];
    int n_qualities;
    long long viewers;
    int64_t started_at_ms;            /* 0 = null in JSON */
    long behind_live_s;               /* -1 unknown (written as Android's default 0) */
    long long vod_id;                 /* a number whenever kind is vod (a clip without its recording: 0), null for
                                         live */
    long position_s, duration_s;      /* VOD/clip, -1 = null */
    char clip[128];                   /* clip slug, "" = null */
    /* v1 append: why playback failed (playerr.h perr_name: "network", "geo", "offline", ...),
       "" = nothing failed. Only MQTT's state carries it ("error", absent when ""); /api/state stays Android's */
    char error[24];
    /* v1 append: nobody needs the picture: only sound plays, no chat, no key for 30 s. mqtt.c
       sets it in its own copy (0 here); only MQTT's state carries it ("screen_idle", absent when 0) */
    int screen_idle;
} HubState;

void hub_publish(const HubState *s);  /* main thread; copies under a mutex; WS "state" debounced 300 ms */
void hub_get(HubState *out);          /* any thread */
void hub_clear(void);                 /* nothing plays */
/* /api/state body and WS "state" payload: Android field order and explicit nulls (companion-18). */
int  hub_state_json(struct JsonW *w);
/* Event to the companion/MQTT ({"event_type":type, ...data}). data_obj_json: a JSON object written with jw.h whose
 * members are appended after event_type with their JSON types kept (favorite as bool, ids as strings, null as null);
 * NULL = no data. Any thread. */
void hub_event(const char *type, const char *data_obj_json);

typedef struct HubCmd {
    char name[24];                    /* Android's name after parsing, except "watch", which becomes "watch" (login),
                                         "watchVod" or "watchClip"; "notify" fills title, text, image, seconds and
                                         on = 1 when a text was given; quality, chat_layout and chat_message
                                         values are in text (position_s -1 = absent) */
    char login[64];
    long long vod_id;
    long position_s;
    char clip[128];
    int on;                           /* boolean argument, -1 = absent */
    int volume;                       /* -1 = absent */
    int seconds;                      /* -1 = absent */
    char text[832], title[336], image[320];   /* text <= 200, title <= 80 UTF-16 units (UTF-8 up to 4 B each) */
} HubCmd;

int  hub_parse(const char *name, const char *payload_json, HubCmd *out);   /* 0 = valid (pure) */
/* any thread -> main thread; reaches the REGISTER_HUB sinks only while player_is_open(); without a player hub.c
 * itself starts the player for watch* and shows the toast for notify (HubCommandRouter.run) */
void hub_dispatch(const char *name, const char *payload_json);

/* v1 append (P16, cr_P16.md 1). HubSnapshot.of (uncovered.md U6): the PlaybackSnapshot.IDLE values, and the item part
 * of a snapshot. hub_fill_item sets kind (is_vod/is_clip), name (display name, else login), login, user_id (only > 0),
 * title, category, viewers, started_at_ms (live only), language (not blank, not "N/A"), thumbnail_url (thumb, else
 * box art), behind_live_s (live only; live_offset_ms < 0 = unknown -> 0), vod_id/position_s/duration_s (recording or
 * clip; duration only when > 0), clip, favorite. status, avatar_url, quality(ies), chat, multiview, volume,
 * audio_only, followed and player_open stay as the caller set them. m NULL = IDLE (player_open kept). Main thread. */
void hub_idle(HubState *s);
void hub_fill_item(HubState *s, const struct Item *m, int vod, long long pos_ms, long long dur_ms,
                   long long live_offset_ms);

#endif
