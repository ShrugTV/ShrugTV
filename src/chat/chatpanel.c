/*
 * The chat panel of the player (P28): implements src/contracts/chatpanel.h (chat-1, chat-2, chat-11, chat-14,
 * chat-16, chat-19, chat-20, chat-26, chat-v4, chat-v5; chat.md 1.2, 1.3, 2.1, 2.4).
 *
 *  - Layouts: side by side (default; opaque ChatSide, the player shrinks the picture to the rest), over the video
 *    (black at the chosen opacity), transparent (no background, the last 8 lines younger than 30 s, no status line,
 *    text shadow by default). Width 2 x widthDp (Auto = 16 x text sp), height 33..100 %, top/middle/bottom, left/right.
 *  - Inside: padding 8/24 px, room status line (slow · followers · subs · emotes · unique), the rows bottom-anchored
 *    (newest at the bottom, clipped at the top).
 *  - Holding: the wheel over the chat (Windows app) or the reading mode (bar "Read chat": Up/Down
 *    go from line to line, OK answers one, Back ends) keeps the lines where they are. What the reader sees is an
 *    anchor line and how many px of it lie below the list's edge; new lines join the list behind it and only count in
 *    the pill at the foot ("Paused · 12 new"), a click on it or scrolling past the newest line goes on. While held up
 *    to CHATLINES_HELD lines stay.
 *  - Lifecycle (PlayerChatController): live = IRC chat_join + emotes/badges/history, events through the chat delay
 *    into chatlines; a recording = vodchat.c paced by the player's position; a clip = the recording's chat from the
 *    clip's offset, or no panel when it has none. Settings are read at every open and again when a chat, filter
 *    or highlight preference changes while the panel is open (a size change restarts the chat, as Adjust does).
 *    A recording's position comes from chat_panel_vod_position, else from media_position_ms().
 *  - In the background the live chat runs on for 120 s, like the phone companion and MQTT (lifecycle.c, mqtt.c), then
 *    it ends with its emote sockets and the FrankerFaceZ timer; back in front it starts again, the history fills the
 *    gap. A minimised window of the Windows app is no background (app.c).
 *  - Visibility is not saved (CAPTIONS, the bar's Chat button); the panel fades in/out with a 1/3-width slide
 *    (spring 400); the picture glides by the player's own spring (player_set_chat_area via chat_panel_rect).
 *  - Redraw: new lines at most every 250 ms; the line animation (fade / slide / slow) draws vsync frames only while it
 *    runs; idle = 0 frames. Burn-in drift moves the panel by whole px only when the rounded offset changes.
 *  - "Adjust chat" (chatadjust.c) and "Send message" (chatsend.c) are drawn and keyed through here; so is the Windows
 *    app's chat field at the foot of the side chat (chatsend.c): the list ends above it.
 */
#ifndef CHATPANEL_DECLS
#define CHATPANEL_DECLS

#include "chatcfg.h"
#include "chatlines.h"
#include "chatpanel.h"

/* For chatadjust.c and chatsend.c */
ChatAppearance *cp_appearance(void);
void cp_appearance_changed(void);         /* live preview of a step (rect, text size) */
void cp_adjust_closed(void);              /* Back from Adjust: restart when the emote/text sizes changed */
void cp_add_system_line(int sys, const char *text);    /* shown at once, without the chat delay */
const Item *cp_item(void);
int  cp_is_live(void);
/* the Windows app's chat field (chatsend.c): none, live and signed in, greyed (signed out) */
enum { CF_NONE, CF_ACTIVE, CF_SIGNED_OUT };
int  cp_field_mode(void);
/* the message an answer goes to; id "" = none */
typedef struct { char id[40]; char name[64]; char text[160]; } ChatReply;
const ChatLines *cp_lines(void);          /* NULL = no chat */
unsigned cp_providers(void);              /* EMOTES_MASK bits the chat shows */

/* Requested as chatpanel.h appends (docs/arch/archive/cr_P28.md 1, 2); defined here meanwhile */
void chat_panel_text(const char *utf8);

#endif

#ifndef CHATPANEL_DECLS_ONLY

#include "account.h"
#include "anim.h"
#include "app.h"
#include "chat.h"
#include "chatcolor.h"
#include "chatfilter.h"
#include "chatlines.h"
#include "clock.h"
#include "emotes.h"
#include "events.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scale.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "utf.h"

#define CHATDELAY_DECLS_ONLY
#include "chatdelay.c"
#define CHATVIEW_DECLS_ONLY
#include "chatview.c"
#define VODCHAT_DECLS_ONLY
#include "vodchat.c"
#define SEVENWS_DECLS_ONLY
#include "sevenws.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* chatadjust.c, chatsend.c */
int  ca_is_open(void);
void ca_open(void);
void ca_close(void);
int  ca_key(const KeyEv *k);
int  ca_tick(Uint32 now);
void ca_draw(void);
int  cs_is_open(void);
void cs_open(const char *channel_name, const char *broadcaster_id, int live, const ChatReply *re);
void cs_close(void);
int  cs_key(const KeyEv *k);
int  cs_tick(Uint32 now);
void cs_draw(void);
void cs_text(const char *utf8);
void cs_own_line(const ChatMsg *m);
int  cs_text_len(void);
int  cs_slow_left(void);
int  cf_focused(void);
void cf_blur(void);
int  cf_focus(int eat_ch);
void cf_reset(void);
void cf_text(const char *utf8);
int  cf_key(const KeyEv *k);
int  cf_mouse(const SDL_Event *e);
float cf_height(void);
void cf_draw(Rectf area, int mode, const char *channel);
int  cf_text_len(void);
int  cf_tick(void);
void cf_set_reply(const ChatReply *re);
int  cf_covers(float x, float y);
int  cs_suggestions(void);
int  cs_reply(void);

#define PAD_H 8.0f
#define PAD_V 24.0f
#define PAD_BOTTOM 8.0f           /* newest row near the corner like the sides (the author 2026-12-15) */
#define REDRAW_MS 250
#define TRANSPARENT_MAX 8
#define TRANSPARENT_AGE_MS 30000
#define BACKGROUND_MS 120000
#define IMG_GROUP_BASE 0xC2810000u
#define HOLD_H 68.0f              /* the strip of the pill under the held lines */
#define READ_HINT_H 36.0f         /* and the reading mode's line of keys under it */
#define WHEEL_PX 120.0f           /* one notch */

enum { K_NONE_ITEM, K_LIVE, K_VOD, K_CLIP };

typedef struct {
    ChatEvent e;
    long long due;
} Held;

static struct {
    int open;               /* an item is set */
    int kind;               /* K_* */
    Item it;
    int visible;
    int joined;             /* live chat running */
    int vod_started;
    ChatCfg cfg;
    ChatFilter filter;
    int filter_loaded;
    ChatAppearance look, look_start;
    ChatLines lines;
    int lines_ok;
    ChatDelay delay;
    Held *held;
    int nheld, cap_held;
    ChatViewCtx vc;
    char my_id[24];             /* the signed-in user, "" = signed out */
    unsigned gen;
    /* redraw */
    unsigned drawn_version;
    Uint32 last_commit;
    long long committed_max_id;     /* newest line id shown */
    /* line animation */
    Tween slide;            /* px the old rows are still pushed down */
    long long anim_first_id;        /* rows with id >= this fade in */
    Uint32 anim_t0;
    int anim_move_ms, anim_add_ms;
    /* panel in/out */
    Spring shown;
    /* recording */
    long vod_pos;               /* chat_panel_vod_position, -1 = none: the media clock is read instead */
    Uint32 vod_tick_at;
    /* transparent layout */
    Uint32 transp_at;
    long long transp_ids[TRANSPARENT_MAX];
    int ntransp;
    /* drift */
    int drift_x, drift_y;
    int listen_chat, listen_emotes, listen_account, listen_prefs, listen_theme;
    unsigned mirror_version;
    int reloading;
    /* in the background */
    int listen_fg;
    AppTimer bg_timer;          /* until the live chat ends */
    int away;                   /* it ended: none is started before the app is back in front */
    /* held */
    int hold, read;             /* the lines stand still; the reading mode has the keys */
    long long anchor;           /* the line at the list's lower edge ... */
    float off;                  /* ... and how many px of it lie below that edge, 0 <= off < its height */
    long long hold_from;        /* lines with this id or a later one are "new" */
    long long sel;              /* the reading mode's line */
    float list_h;               /* the list's height without the strip of the pill, from the last frame */
    Rectf list_r, pill;         /* frame px of the last frame, w = 0: not drawn */
    float mx, my;
    int pill_hover, swallow_up;
    long long hover_id;         /* the line under the pointer that a click answers, -1 = none */
    struct { long long id; float y, h; } drawn[64];
    int ndrawn;
} P;

/* ---- helpers ---- */

static long long now_ll(void) { return (long long)app_now(); }

static int join_wanted(void) { return P.cfg.join_chat; }

static int layout(void) { return P.look.layout; }

/* The Windows app keeps an input field under the live chat beside the picture (cp_field_mode), shown or not */
static int field_layout(void)
{
#ifdef SHRUG_DESKTOP
    return keys_profile() == KP_KEYBOARD && P.open && P.kind == K_LIVE && join_wanted() &&
           layout() == CHAT_LAYOUT_SIDE_BY_SIDE;
#else
    return 0;
#endif
}

static float chat_text_px(void) { return chat_appearance_text_sp(&P.look) * CHAT_DENSITY; }

static void panel_rect(Rectf *r)
{
    float w = roundf(chat_appearance_width_dp(&P.look) * CHAT_DENSITY);
    float h = roundf(SCREEN_H * (float)P.look.height_percent / 100.0f);
    float x = P.look.on_left ? 0 : SCREEN_W - w;
    float y = P.look.vertical == CHAT_VERTICAL_TOP ? 0
            : P.look.vertical == CHAT_VERTICAL_MIDDLE ? roundf((SCREEN_H - h) / 2) : SCREEN_H - h;
    *r = rectf(x, y, w, h);
}

/* the view context after a change of size, layout or skin */
static void refresh_ctx(void)
{
    ChatViewCtx *c = &P.vc;
    c->cfg = &P.cfg;
    c->filter = P.filter_loaded ? &P.filter : NULL;
    c->text_px = chat_text_px();
    Rectf r;
    panel_rect(&r);
    c->row_w = r.w - 2 * PAD_H;
    int shadow = P.cfg.text_shadow == CHAT_SHADOW_ON ||
                 (P.cfg.text_shadow == CHAT_SHADOW_AUTO && layout() == CHAT_LAYOUT_TRANSPARENT);
    c->shadow = shadow;
    c->vod = P.kind == K_VOD || P.kind == K_CLIP;
    c->group = IMG_GROUP_BASE + (P.gen & 0xFFFF);
    c->gen++;
    app_dirty();
}

/* sizes of a (re)start: the emote and badge px of the current Adjust state (PlayerViewModel.kt:117-121) */
static void start_sizes(void)
{
    float px = chat_text_px();
    P.vc.emote_px = chat_emote_px(P.look.emote_value, px, CHAT_DENSITY);
    int b = (int)(px * 1.15f);
    P.vc.badge_px = b < 1 ? 1 : b;
    P.look_start = P.look;
    EmotesConfig ec;
    chatcfg_emotes(&P.cfg, &ec);
    ec.emote_px = P.vc.emote_px;
    ec.badge_px = P.vc.badge_px;
    emotes_configure(&ec);
}

static void held_clear(void) { P.nheld = 0; }

/* back to 200 lines; the caller sees to the picture */
static void hold_drop(void)
{
    if (P.hold && P.lines_ok) chatlines_set_max(&P.lines, CHATLINES_MAX);
    P.hold = 0;
    P.sel = P.hover_id = -1;
}

static void lines_reset(void)
{
    hold_drop();
    if (P.lines_ok) chatlines_clear(&P.lines);
    held_clear();
    P.committed_max_id = -1;
    P.drawn_version = 0;
    P.ntransp = 0;
    tween_set(&P.slide, 0);
    P.anim_first_id = -1;
    app_dirty();
}

static void stop_all(void)
{
    sw_stop();
    if (P.joined) chat_leave();
    P.joined = 0;
    if (P.vod_started) vodchat_stop();
    P.vod_started = 0;
    img_forget_group(IMG_GROUP_BASE + (P.gen & 0xFFFF));
    lines_reset();
    cv_clear();
}

static void add_line_now(const ChatMsg *m)
{
    ChatEvent e;
    memset(&e, 0, sizeof e);
    e.kind = CHAT_LINE_MSG;
    e.gen = chat_gen();
    e.wall_ms = wall_ms();
    e.msg = *m;
    if (P.lines_ok) chatlines_apply(&P.lines, &e, P.filter_loaded ? &P.filter : NULL, now_ll());
}

/* PlayerChatController.start */
static void pull_events(void);

static void read_account(void)
{
    const Account *a = acc_get();
    int in = a && a->signed_in;
    snprintf(P.my_id, sizeof P.my_id, "%s", in ? a->user_id : "");
    snprintf(P.vc.my_login, sizeof P.vc.my_login, "%s", in ? a->login : "");
    snprintf(P.vc.my_display, sizeof P.vc.my_display, "%s", in ? a->display_name : "");
    P.vc.profile_loaded = acc_profile_loaded();
}

static void start_chat(void)
{
    stop_all();
    P.gen++;
    start_sizes();
    refresh_ctx();
    read_account();
    P.vc.surface = TV.c.surface & 0xFFFFFFu;
    P.vc.accent = TV.c.accent & 0xFFFFFFu;
    P.vc.name_mode = P.cfg.name_colors;
    if (P.kind == K_LIVE) {
        if (!join_wanted() || !P.it.login[0] || P.away) return;
        chatdelay_init(&P.delay, P.cfg.delay_auto, P.cfg.delay_ms);
        chat_join(P.it.login);
        emotes_enter(P.it.user_id, P.it.login, P.cfg.recent_messages);
        P.joined = 1;
        /* live emote updates and 7TV cosmetics (P36) while the live chat is read */
        sw_start(P.it.user_id, P.cfg.paints_7tv, P.cfg.badges_7tv, P.cfg.personal_7tv);
        /* Reading needs no sign-in (the core and 7TV know no account), writing does: one line above the live ones says
         * so, except where the input field does already */
        if (!acc_signed_in() && !field_layout()) cp_add_system_line(CV_SYS_SIGN_IN, NULL);
        pull_events();      /* the core keeps an event queue from the first chat_events call on */
    } else if (P.kind == K_VOD) {
        if (!join_wanted() || !P.cfg.vod_chat) return;   /* an empty panel, like Android (chat-v5) */
        long long vid = P.it.vod_id > 0 ? P.it.vod_id : atoll(P.it.id);
        if (vid <= 0) return;
        emotes_enter(P.it.user_id, P.it.login, 0);
        vodchat_start(vid, 0, NULL);
        P.vod_started = 1;
    } else if (P.kind == K_CLIP) {
        if (!join_wanted() || !P.cfg.vod_chat) { vodchat_start(0, 0, NULL); P.vod_started = 1; return; }
        emotes_enter(P.it.user_id, P.it.login, 0);
        if (P.it.vod_id > 0 && P.it.offset_s >= 0) vodchat_start(P.it.vod_id, (double)P.it.offset_s, NULL);
        else vodchat_start(0, 0, P.it.id);
        P.vod_started = 1;
    }
    P.vod_tick_at = 0;
    P.vod_pos = -1;
    LOGI("chat", "start %s (%s)", P.it.login[0] ? P.it.login : P.it.id,
         P.kind == K_LIVE ? "live" : P.kind == K_VOD ? "recording" : "clip");
}

static int unavailable(void)
{
    return (P.kind == K_CLIP && P.vod_started && vodchat_state() == VODCHAT_UNAVAILABLE) ||
           (P.kind == K_CLIP && !P.vod_started);
}

/* ---- events ---- */

static void push_held(const ChatEvent *e, long long due)
{
    if (P.nheld == P.cap_held) {
        int cap = P.cap_held ? P.cap_held * 2 : 64;
        Held *h = realloc(P.held, sizeof *h * (size_t)cap);
        if (!h) return;
        P.held = h;
        P.cap_held = cap;
    }
    P.held[P.nheld].e = *e;
    P.held[P.nheld].due = due;
    P.nheld++;
}

static void release_held(long long now)
{
    int k = 0;
    while (k < P.nheld && P.held[k].due <= now) {
        if (P.held[k].e.gen == chat_gen() && P.lines_ok)
            chatlines_apply(&P.lines, &P.held[k].e, P.filter_loaded ? &P.filter : NULL, now);
        k++;
    }
    if (!k) return;
    memmove(P.held, P.held + k, sizeof *P.held * (size_t)(P.nheld - k));
    P.nheld -= k;
}

/* A message the user wrote (from any device). The user id is known from the sign-in on, the login a moment later. */
static int own_message(const ChatEvent *e)
{
    if (e->kind != CHAT_LINE_MSG || (e->msg.flags & (CHAT_NOTICE | CHAT_SYSTEM))) return 0;
    return (P.my_id[0] && !strcmp(e->msg.user_id, P.my_id)) ||
           (P.vc.my_login[0] && !strcmp(e->msg.user, P.vc.my_login));
}

static void pull_events(void)
{
    static ChatEvent buf[32];
    int n;
    long long now = now_ll();
    while ((n = chat_events(buf, 32)) > 0) {
        for (int i = 0; i < n; i++) {
            const ChatEvent *e = &buf[i];
            if (!P.joined || e->gen != chat_gen()) continue;
            int history = e->kind == CHAT_LINE_MSG && (e->msg.flags & CHAT_HISTORY);
            if (history) {
                if (P.lines_ok) chatlines_apply(&P.lines, e, P.filter_loaded ? &P.filter : NULL, now);
                continue;
            }
            long long due = chatdelay_due(&P.delay, now, media_live_offset_ms());
            /* the user's own line answers the send, so it shows at once: held back for the picture it came about 4 s
             * later on the TV and looked lost */
            int own = own_message(e);
            if (own) cs_own_line(&e->msg);
            if (own || (due <= now && P.nheld == 0)) {
                if (P.lines_ok) chatlines_apply(&P.lines, e, P.filter_loaded ? &P.filter : NULL, now);
            } else {
                push_held(e, due);
            }
        }
        if (n < 32) break;
    }
}

static void reload_prefs(void)
{
    if (P.reloading) return;
    P.reloading = 1;
    if (P.filter_loaded) chatfilter_free(&P.filter);
    chatcfg_load(&P.cfg);
    chatfilter_load(&P.filter);
    P.filter_loaded = 1;
    if (P.lines_ok) P.lines.merge_window_ms = P.cfg.merge_window_ms;
    P.look = P.cfg.look;
    int move;
    P.anim_add_ms = chat_animation_ms(P.cfg.animation, &move);
    P.anim_move_ms = move;
    if (!ca_is_open() && chat_appearance_sizes_differ(&P.look, &P.look_start)) start_chat();
    else refresh_ctx();
    if (P.joined && P.kind == K_LIVE)       /* 7TV switches changed: P36 restarts its sockets */
        sw_start(P.it.user_id, P.cfg.paints_7tv, P.cfg.badges_7tv, P.cfg.personal_7tv);
    P.reloading = 0;
}

static void on_event(int ev, int a, void *data, void *ud)
{
    (void)a;
    (void)data;
    (void)ud;
    if (!P.open) return;
    if (ev == EV_CHAT) {
        pull_events();
    } else if (ev == EV_EMOTES) {
        app_dirty();
    } else if (ev == EV_PREFS) {
        /* a chat setting changed elsewhere (settings page over the player, phone, import): apply it like Android's
         * ChatPanel.applyPrefs on return; a size change restarts the chat as Adjust does on close */
        const char *key = data;
        if (key && (strstr(key, "chat") || !strncmp(key, "pref_show_", 10) || !strncmp(key, "pref_filter_", 12) ||
                    !strcmp(key, "*")))
            reload_prefs();
    } else if (ev == EV_THEME) {        /* "Animations: Off" stops the running chat too */
        if (P.cfg.still != anim_still()) reload_prefs();
    } else if (ev == EV_ACCOUNT) {
        read_account();
    }
}

static void background_over(void *ud)
{
    (void)ud;
    P.bg_timer = 0;
    P.away = 1;
    if (!P.joined) return;
    LOGI("chat", "background for 120 s: the live chat ends");
    stop_all();
}

static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (P.bg_timer) app_timer_cancel(P.bg_timer);
    P.bg_timer = 0;
    if (!a) {
        if (!P.away) P.bg_timer = app_timer(BACKGROUND_MS, background_over, NULL);
    } else if (P.away) {
        P.away = 0;
        if (P.open && P.kind == K_LIVE) start_chat();
    }
}

static void ensure_listeners(void)
{
    if (!P.listen_fg) {
        P.listen_fg = app_listen(EV_FOREGROUND, on_foreground, NULL);
        if (!app_foreground()) on_foreground(EV_FOREGROUND, 0, NULL, NULL);
    }
    if (!P.listen_chat) P.listen_chat = app_listen(EV_CHAT, on_event, NULL);
    if (!P.listen_emotes) P.listen_emotes = app_listen(EV_EMOTES, on_event, NULL);
    if (!P.listen_account) P.listen_account = app_listen(EV_ACCOUNT, on_event, NULL);
    if (!P.listen_prefs) P.listen_prefs = app_listen(EV_PREFS, on_event, NULL);
    if (!P.listen_theme) P.listen_theme = app_listen(EV_THEME, on_event, NULL);
}

/* ---- chatpanel.h ---- */

static int kind_of(const Item *it)
{
    if (!it) return K_NONE_ITEM;
    if (it->kind == IT_VOD) return K_VOD;
    if (it->kind == IT_CLIP) return K_CLIP;
    if (it->kind == IT_STREAM || it->kind == IT_CHANNEL) return it->login[0] ? K_LIVE : K_NONE_ITEM;
    return K_NONE_ITEM;
}

static int same_item(const Item *it, int kind)
{
    if (!P.open || kind != P.kind) return 0;
    if (kind == K_LIVE) return !strcmp(P.it.login, it->login);
    if (kind == K_VOD) return !strcmp(P.it.id, it->id) && P.it.vod_id == it->vod_id;
    if (kind == K_CLIP) return !strcmp(P.it.id, it->id);
    return 0;
}

/* A link names the channel by its login only; the player finds the user id later and opens the same item again: the
 * channel's emotes, badges and 7TV updates are loaded now, the lines stay */
static void learn_user_id(const Item *it)
{
    if (P.it.user_id[0] || !it->user_id[0]) return;
    snprintf(P.it.user_id, sizeof P.it.user_id, "%s", it->user_id);
    if (!P.joined && !P.vod_started) return;
    emotes_enter(P.it.user_id, P.it.login, P.joined && P.cfg.recent_messages);
    if (P.joined) sw_start(P.it.user_id, P.cfg.paints_7tv, P.cfg.badges_7tv, P.cfg.personal_7tv);
}

void chat_panel_open(const Item *it)
{
    int kind = kind_of(it);
    if (kind == K_NONE_ITEM) { chat_panel_close(); return; }
    if (same_item(it, kind)) {                 /* a quality change keeps the chat (runsFor) */
        learn_user_id(it);
        return;
    }
    cf_reset();                                /* another channel: the field starts empty */
    ensure_listeners();
    if (!P.lines_ok) P.lines_ok = chatlines_init(&P.lines, 0) == 0;
    if (P.filter_loaded) chatfilter_free(&P.filter);
    chatcfg_load(&P.cfg);
    chatfilter_load(&P.filter);
    P.filter_loaded = 1;
    if (P.lines_ok) P.lines.merge_window_ms = P.cfg.merge_window_ms;
    P.look = P.cfg.look;
    int was_open = P.open;
    P.open = 1;
    P.kind = kind;
    P.it = *it;
    int move;
    P.anim_add_ms = chat_animation_ms(P.cfg.animation, &move);
    P.anim_move_ms = move;
    if (!was_open) spring_snap(&P.shown, P.visible ? 1.0f : 0.0f);
    start_chat();
}

void chat_panel_close(void)
{
    if (!P.open) return;
    if (ca_is_open()) ca_close();
    if (cs_is_open()) cs_close();
    cf_reset();
    P.read = 0;
    stop_all();
    P.open = 0;
    P.kind = K_NONE_ITEM;
    spring_snap(&P.shown, 0);
    app_dirty();
}

void chat_panel_set_visible(int on)
{
    on = on != 0;
    if (on == P.visible) return;
    P.visible = on;
    if (!on) {
        cf_blur();
        P.read = 0;
        hold_drop();
    }
    spring_to(&P.shown, on ? 1.0f : 0.0f, 400);
    if (on) {
        /* rows laid out while hidden stay; the newest are shown without an add animation */
        P.anim_first_id = -1;
        tween_set(&P.slide, 0);
    }
    app_dirty();
}

int chat_panel_visible(void) { return P.visible; }

ChatLayout chat_panel_layout(void) { return (ChatLayout)layout(); }

int chat_panel_rect(Rectf *out)
{
    if (!P.open || !P.visible || unavailable()) {
        if (out) *out = rectf(0, 0, 0, 0);
        return 0;
    }
    Rectf r;
    panel_rect(&r);
    if (out) *out = r;
    return 1;
}

void chat_panel_vod_position(long ms) { P.vod_pos = ms; }

void chat_panel_open_adjust(void)
{
    if (!P.open) return;
    if (cs_is_open()) cs_close();
    /* showForEditor: the chat shows while editing, if joined */
    if (join_wanted() && !P.visible) chat_panel_set_visible(1);
    ca_open();
    app_dirty();
}

void chat_panel_open_send(void)
{
    if (!P.open) return;
    if (ca_is_open()) ca_close();
    cf_blur();
    P.read = 0;
    hold_drop();
    cs_open(P.it.name[0] ? P.it.name : P.it.login, P.it.user_id, P.kind == K_LIVE, NULL);
    app_dirty();
}

void chat_panel_reload_emotes(void)
{
    emotes_reload(EMOTES_ALL);
    sw_restart();       /* LiveChatClient.emotesReload starts the live updates anew */
    app_dirty();
}

float chat_panel_delay_s(void)
{
    if (!P.open || !P.joined || P.kind != K_LIVE) return -1;
    return (float)chatdelay_current_ms(&P.delay) / 1000.0f;
}

/* ---- holding and reading ---- */

static int line_index(long long id)
{
    for (int i = P.lines.n - 1; i >= 0; i--)
        if (P.lines.v[i].id == id) return i;
    return -1;
}

static float row_h(int i) { return cv_row_height(cv_row(&P.lines.v[i], &P.vc)); }

static float strip_h(void) { return !P.hold && !P.read ? 0 : HOLD_H + (P.read ? READ_HINT_H : 0); }

static float held_h(void) { return P.list_h - strip_h(); }

/* The anchor in its bounds again after a scroll, after the oldest lines went or a row changed its height:
 * 1 = the newest line's end is reached. */
static int hold_norm(void)
{
    int n = P.lines.n, i = line_index(P.anchor), end;
    float h;
    if (!n) return 1;
    if (i < 0) { i = 0; P.off = 0; }              /* it was among the lines that went */
    while (P.off < 0 && i + 1 < n) P.off += row_h(++i);
    end = P.off <= 0 && i == n - 1;
    if (P.off < 0) P.off = 0;
    while (i > 0 && P.off >= (h = row_h(i))) { P.off -= h; i--; }
    float sum = -P.off, want = held_h();
    for (int k = i; k >= 0 && sum < want; k--) sum += row_h(k);
    if (sum < want) {                             /* above the oldest line there is nothing */
        P.off -= want - sum;
        while (P.off < 0 && i + 1 < n) P.off += row_h(++i);
        if (P.off < 0) P.off = 0;
    }
    P.anchor = P.lines.v[i].id;
    return end;
}

static int hold_start(void)
{
    if (P.hold) return 1;
    if (!P.lines_ok || !P.lines.n || !P.visible || P.list_h <= 0) return 0;
    int i = P.lines.n - 1;
    while (i > 0 && P.lines.v[i].id > P.committed_max_id) i--;
    float before = strip_h();
    P.hold = 1;
    chatlines_set_max(&P.lines, CHATLINES_HELD);  /* no memory: it stays at 200 */
    P.anchor = P.lines.v[i].id;
    P.hold_from = P.anchor + 1;
    P.off = strip_h() - before;                   /* the strip covers the newest lines, nothing jumps */
    P.anim_first_id = -1;
    hold_norm();
    app_dirty();
    return 1;
}

/* the chat runs on: the newest lines come in from below */
static void hold_release(void)
{
    if (!P.hold) { P.read = 0; app_dirty(); return; }
    int i = line_index(P.anchor);
    float h = strip_h();
    int far_ = i < P.lines.n - 1 || P.off > h;
    P.read = 0;
    hold_drop();
    P.committed_max_id = P.lines.n ? P.lines.v[P.lines.n - 1].id : -1;
    P.drawn_version = P.lines.version;
    P.anim_first_id = -1;
    tween_set(&P.slide, far_ ? P.list_h * 0.25f : -h);
    tween_to(&P.slide, 0, ANIM_NORMAL, EASE_COME);
    app_dirty();
}

/* d px towards the older lines (d < 0: the newer ones); past the newest one the chat runs on, except while reading */
static void scroll_by(float d)
{
    int fresh = !P.hold;
    if (fresh && (d <= 0 || !hold_start())) return;
    int a = line_index(P.anchor);
    float off = P.off, moved;
    P.off += d;
    int end = hold_norm(), b = line_index(P.anchor);
    if (d < 0 && end && !P.read) { hold_release(); return; }
    moved = P.off - off;
    for (int i = b + 1; i <= a; i++) moved += row_h(i);
    for (int i = a + 1; a >= 0 && i <= b; i++) moved -= row_h(i);
    if (fresh && moved <= 0) { hold_release(); return; }      /* all lines fit: nothing to scroll */
    tween_set(&P.slide, tween_value(&P.slide) - moved);
    tween_to(&P.slide, 0, ANIM_FAST, EASE_COME);
    app_dirty();
}

static int may_reply(const ChatLine *l)
{
    return P.kind == K_LIVE && P.my_id[0] && !l->deleted && !(l->msg.flags & (CHAT_NOTICE | CHAT_SYSTEM)) &&
           l->msg.id[0] && l->msg.name[0];
}

static void reply_to(const ChatLine *l, ChatReply *re)
{
    snprintf(re->id, sizeof re->id, "%s", l->msg.id);
    snprintf(re->name, sizeof re->name, "%s", l->msg.name);
    snprintf(re->text, sizeof re->text, "%s", l->msg.text);
    size_t n = strlen(re->text);
    if (n == sizeof re->text - 1) {               /* cut: not within a character */
        while (n > 0 && ((unsigned char)re->text[n - 1] & 0xC0) == 0x80) n--;
        re->text[n ? n - 1 : 0] = 0;
    }
}

void chat_panel_open_read(void)
{
    if (!P.open) return;
    if (ca_is_open()) ca_close();
    if (cs_is_open()) cs_close();
    cf_blur();
    hold_start();
    P.read = 1;
    P.sel = P.hold ? P.anchor : -1;
    if (P.hold) { P.off = 0; hold_norm(); }
    app_dirty();
}

static void read_move(int by)
{
    if (!P.hold && !hold_start()) return;
    int i = line_index(P.sel), a = line_index(P.anchor), n = P.lines.n;
    if (a < 0) { hold_norm(); a = line_index(P.anchor); }
    int j = i < 0 ? a : i + by;
    j = j < 0 ? 0 : j > n - 1 ? n - 1 : j;
    P.sel = P.lines.v[j].id;
    if (j >= a) {
        float d = P.off;
        for (int k = a + 1; k <= j; k++) d += row_h(k);
        if (d > 0) scroll_by(-d);
    } else {
        float top = -P.off;
        for (int k = a; k >= j; k--) top += row_h(k);
        if (top > held_h()) scroll_by(top - held_h());
    }
    app_dirty();
}

static int read_key(const KeyEv *k)
{
    int move = k->act == KA_DOWN || k->act == KA_REPEAT;
    switch (k->code) {
    case K_BACK:
        if (k->act != KA_DOWN) return 1;
        hold_release();
        return 0;                                 /* the player goes back to the control bar */
    case K_UP: if (move) read_move(-1); return 1;
    case K_DOWN: if (move) read_move(1); return 1;
    case K_CH_UP: if (move) read_move(-8); return 1;
    case K_CH_DOWN: if (move) read_move(8); return 1;
    case K_OK: case K_ENTER: {
        int i = k->act == KA_DOWN && P.hold ? line_index(P.sel) : -1;
        if (i < 0 || !may_reply(&P.lines.v[i])) return 1;
        ChatReply re;
        reply_to(&P.lines.v[i], &re);
        hold_release();
        cs_open(P.it.name[0] ? P.it.name : P.it.login, P.it.user_id, 1, &re);
        return 1;
    }
    default: return 1;
    }
}

int chat_panel_key(const KeyEv *k)
{
    if (ca_is_open()) return ca_key(k);
    if (cs_is_open()) return cs_key(k);
    if (P.read) return read_key(k);
    return 0;
}

#ifdef SHRUG_DESKTOP
static int in_rect(Rectf r, float x, float y) { return r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

/* the line under the pointer that a click answers: only with the input field beside it, -1 = none */
static long long line_at(float x, float y)
{
    if (cp_field_mode() != CF_ACTIVE || P.read || !in_rect(P.list_r, x, y) || cf_covers(x, y)) return -1;
    for (int i = 0; i < P.ndrawn; i++)
        if (y >= P.drawn[i].y && y < P.drawn[i].y + P.drawn[i].h) {
            int k = line_index(P.drawn[i].id);
            return k >= 0 && may_reply(&P.lines.v[k]) ? P.drawn[i].id : -1;
        }
    return -1;
}

/* the Windows app's pointer over the chat; 1 = taken */
static int hold_mouse(const SDL_Event *e)
{
    if (!P.open || !P.visible || unavailable() || ca_is_open() || cs_is_open()) return 0;
    if (e->type == SDL_MOUSEMOTION) {
        P.mx = (float)e->motion.x;
        P.my = (float)e->motion.y;
        int h = in_rect(P.pill, P.mx, P.my);
        long long id = h ? -1 : line_at(P.mx, P.my);
        if (h != P.pill_hover || id != P.hover_id) app_dirty();
        P.pill_hover = h;
        P.hover_id = id;
        return 0;
    }
    if (e->type == SDL_MOUSEWHEEL) {
        Rectf r;
        panel_rect(&r);
        if (!in_rect(r, P.mx, P.my) || (layout() == CHAT_LAYOUT_TRANSPARENT && !P.hold)) return 0;
        int y = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
        if (!y) return 0;
        if (y > 5) y = 5;
        if (y < -5) y = -5;
        scroll_by((float)y * WHEEL_PX);
        return 1;
    }
    if (e->type == SDL_MOUSEBUTTONUP && e->button.button == SDL_BUTTON_LEFT && P.swallow_up) {
        P.swallow_up = 0;
        return 1;
    }
    if (e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) return 0;
    float x = (float)e->button.x, y = (float)e->button.y;
    if (P.hold && !P.read && in_rect(P.pill, x, y) && !cf_covers(x, y)) {
        hold_release();
        P.pill_hover = 0;
        P.swallow_up = 1;
        return 1;
    }
    int i = line_index(line_at(x, y));
    if (i < 0) return 0;
    ChatReply re;
    reply_to(&P.lines.v[i], &re);
    cf_set_reply(&re);
    P.swallow_up = 1;
    return 1;
}
#endif

void chat_panel_text(const char *utf8)
{
    if (cf_focused()) cf_text(utf8);
    else if (cs_is_open()) cs_text(utf8);
}

/* ---- the Windows app's chat field (player_int.h) ---- */

int cp_field_mode(void)
{
    if (!P.visible || !field_layout()) return CF_NONE;
    const Account *a = acc_get();
    return a && a->signed_in && a->user_id[0] ? CF_ACTIVE : CF_SIGNED_OUT;
}

int  chat_panel_field_key(const KeyEv *k) { return cf_key(k); }
int  chat_panel_field_focus(int eat_ch) { return cf_focus(eat_ch); }
int  chat_panel_field_focused(void) { return cf_focused(); }
void chat_panel_field_blur(void) { cf_blur(); }
int  chat_panel_mouse(const SDL_Event *e)
{
#ifdef SHRUG_DESKTOP
    if (hold_mouse(e)) return 1;
#endif
    return cf_mouse(e);
}

/* ---- for chatadjust.c / chatsend.c ---- */

ChatAppearance *cp_appearance(void) { return &P.look; }

void cp_appearance_changed(void)
{
    chat_appearance_save(&P.look);
    refresh_ctx();
}

void cp_adjust_closed(void)
{
    if (P.open && chat_appearance_sizes_differ(&P.look, &P.look_start)) {
        LOGI("chat", "text or emote size changed: chat restarts");
        start_chat();
    }
}

void cp_add_system_line(int sys, const char *text)
{
    ChatMsg m;
    memset(&m, 0, sizeof m);
    m.flags = CHAT_SYSTEM;
    m.sys = sys;
    snprintf(m.text, sizeof m.text, "%s", text ? text : "");
    add_line_now(&m);       /* the answer to something the user did: not held back for the picture */
    app_dirty();
}

const Item *cp_item(void) { return P.open ? &P.it : NULL; }
int cp_is_live(void) { return P.open && P.kind == K_LIVE; }
const ChatLines *cp_lines(void) { return P.open && P.lines_ok ? &P.lines : NULL; }
unsigned cp_providers(void) { return P.cfg.providers; }

/* ---- tick ---- */

static void drift_now(int *dx, int *dy)
{
    *dx = *dy = 0;
    if (!pref_bool(PREF_pref_player_burn_in)) return;
    /* BurnIn.drift(now, 8 dp): re-targeted every 15 s, linear in between (RestScreen.kt) */
    const double A = 16, Pd = 360000.0;
    int64_t t = wall_ms();
    int64_t slot = t / 15000;
    double f = (double)(t % 15000) / 15000.0;
    double t0 = (double)(slot * 15000), t1 = t0 + 15000;
    double x0 = round(sin(2 * M_PI * t0 / Pd) * A), x1 = round(sin(2 * M_PI * t1 / Pd) * A);
    double y0 = round(sin(2 * M_PI * t0 / (Pd * 1.37)) * A), y1 = round(sin(2 * M_PI * t1 / (Pd * 1.37)) * A);
    *dx = (int)lround(x0 + (x1 - x0) * f);
    *dy = (int)lround(y0 + (y1 - y0) * f);
}

/* the transparent layout's set: not deleted, younger than 30 s, the last 8 (every 2 s) */
static int transparent_pick(long long now)
{
    long long ids[TRANSPARENT_MAX];
    int n = 0;
    for (int i = P.lines.n - 1; i >= 0 && n < TRANSPARENT_MAX; i--) {
        const ChatLine *l = &P.lines.v[i];
        if (l->deleted || now - l->added_ms >= TRANSPARENT_AGE_MS) continue;
        ids[n++] = l->id;
    }
    int changed = n != P.ntransp;
    for (int i = 0; !changed && i < n; i++) changed = ids[i] != P.transp_ids[i];
    memcpy(P.transp_ids, ids, sizeof ids);
    P.ntransp = n;
    return changed;
}

static int animating(Uint32 now)
{
    if (!tween_done(&P.slide)) return 1;
    if (P.anim_first_id >= 0 && (Sint32)(now - P.anim_t0) < P.anim_move_ms + P.anim_add_ms) return 1;
    return 0;
}

/* new lines become visible: the rows above move up (slide) and the new ones fade in (DefaultItemAnimator) */
static void commit(Uint32 now)
{
    long long newest = P.lines.n ? P.lines.v[P.lines.n - 1].id : -1;
    if (!P.hold && P.cfg.animation != CHAT_ANIM_OFF && P.visible && P.committed_max_id >= 0 && newest > P.committed_max_id &&
        layout() != CHAT_LAYOUT_TRANSPARENT) {
        float h = 0;
        for (int i = P.lines.n - 1; i >= 0 && P.lines.v[i].id > P.committed_max_id; i--) {
            ChatRow *r = cv_row(&P.lines.v[i], &P.vc);
            h += cv_row_height(r);
        }
        P.anim_first_id = P.committed_max_id + 1;
        P.anim_t0 = now;
        if (P.anim_move_ms > 0) {
            float cur = tween_value(&P.slide);
            tween_set(&P.slide, cur + h);
            tween_to(&P.slide, 0, P.anim_move_ms, EASE_FAST_OUT_SLOW_IN);
        }
    }
    P.committed_max_id = newest;
    P.drawn_version = P.lines.version;
    P.last_commit = now;
}

int chat_panel_tick(Uint32 now)
{
    if (!P.open) return 0;
    int redraw = 0;
    long long nowl = (long long)now;
    if (P.nheld) {
        release_held(nowl);
        if (P.nheld) app_dirty_at((Uint32)P.held[0].due);
    }
    /* recording: once a second while shown and not paused (VodChatController); a paused recording's clock stands
     * still, and the wake-up drew a frame a second (CPU rule). The key that resumes wakes the
     * loop, and the overdue tick runs at once. */
    if (P.vod_started && P.visible && vodchat_state() == VODCHAT_RUNNING && media_state() != MEDIA_PAUSED) {
        if (!P.vod_tick_at || (Sint32)(now - P.vod_tick_at) >= 1000) {
            P.vod_tick_at = now;
            static VodMsg due[64];
            /* the player may hand the position (chat_panel_vod_position); else the media clock of the item that
             * plays (VodChatController reads player.currentPosition itself) */
            long pos = P.vod_pos >= 0 ? P.vod_pos : media_position_ms();
            VodStep s = vodchat_tick(pos, due, 64);
            if (s.reset && P.lines_ok) { hold_drop(); chatlines_clear(&P.lines); P.committed_max_id = -1; redraw = 1; }
            for (int i = 0; i < s.ndue; i++) add_line_now(&due[i].m);
        }
        app_dirty_at(P.vod_tick_at + 1000);
    }
    /* the spring is read here as well: chat_panel_draw skips it while the chat is unavailable (a clip without a
     * recording), and a spring nobody reads never settles, so the player drew without end */
    if (!spring_done(&P.shown)) {
        spring_value(&P.shown);
        redraw = 1;
    }
    if (!P.visible && spring_done(&P.shown)) {
        /* hidden: lines keep arriving; nothing to draw */
        P.drawn_version = P.lines_ok ? P.lines.version : 0;
        P.committed_max_id = P.lines.n ? P.lines.v[P.lines.n - 1].id : -1;
        return redraw;
    }
    cv_images_changed();
    if (P.lines_ok && P.lines.version != P.drawn_version) {
        if ((Sint32)(now - P.last_commit) >= REDRAW_MS) {
            commit(now);
            redraw = 1;
        } else {
            app_dirty_at(P.last_commit + REDRAW_MS);
        }
    }
    if (layout() == CHAT_LAYOUT_TRANSPARENT && P.lines_ok) {
        if (!P.transp_at || (Sint32)(now - P.transp_at) >= 2000 || redraw) {
            P.transp_at = now;
            if (transparent_pick(nowl)) redraw = 1;
        }
        app_dirty_at(P.transp_at + 2000);
    }
    int dx, dy;
    drift_now(&dx, &dy);
    if (dx != P.drift_x || dy != P.drift_y) {
        P.drift_x = dx;
        P.drift_y = dy;
        redraw = 1;
    }
    if (pref_bool(PREF_pref_player_burn_in)) app_dirty_at(now + 1000);
    if (animating(now)) {
        app_animating();
        redraw = 1;
    }
    if (ca_is_open() && ca_tick(now)) redraw = 1;
    if (cs_is_open() && cs_tick(now)) redraw = 1;
    if (cf_tick()) redraw = 1;
    if (cf_focused() && cp_field_mode() != CF_ACTIVE) cf_blur();   /* signed out, layout changed */
    return redraw;
}

/* ---- draw ---- */

static void room_status(char *out, size_t n)
{
    out[0] = 0;
    const ChatRoom *r = &P.lines.room;
    if (!r->known) return;
    const char *parts[5];
    char slow[64];
    int k = 0;
    if (r->slow_s > 0) {
        TRF(slow, sizeof slow, S_player_chat_slow_mode, TA_D(r->slow_s));
        parts[k++] = slow;
    }
    if (r->followers_min >= 0) parts[k++] = tr(S_player_chat_followers_only);
    if (r->subs_only) parts[k++] = tr(S_player_chat_subs_only);
    if (r->emote_only) parts[k++] = tr(S_player_chat_emote_only);
    if (r->unique) parts[k++] = tr(S_player_chat_unique);
    size_t o = 0;
    for (int i = 0; i < k; i++) o += (size_t)snprintf(out + o, o < n ? n - o : 0, "%s%s", i ? " \xC2\xB7 " : "", parts[i]);
}

static int transparent_has(long long id)
{
    for (int i = 0; i < P.ntransp; i++)
        if (P.transp_ids[i] == id) return 1;
    return 0;
}

static float row_anim_alpha(long long id, Uint32 now)
{
    if (P.anim_first_id < 0 || id < P.anim_first_id) return 1.0f;
    Sint32 t = (Sint32)(now - P.anim_t0) - P.anim_move_ms;
    if (t <= 0) return 0.0f;
    if (t >= P.anim_add_ms || P.anim_add_ms <= 0) return 1.0f;
    return (float)t / (float)P.anim_add_ms;
}

/* the pill under the held lines: how many came since, and in the reading mode what the keys do */
static void draw_strip(Rectf r)
{
    char buf[120], hint[200];
    int fresh = 0;
    for (int i = P.lines_ok && P.hold ? P.lines.n - 1 : -1; i >= 0; i--) {
        if (P.lines.v[i].id < P.hold_from) break;
        fresh++;
    }
    if (fresh) TRF(buf, sizeof buf, S_webos_chat_paused_new, TA_D(fresh));
    else snprintf(buf, sizeof buf, "%s", tr(S_webos_chat_paused));
    TextStyle ts = text_style(FS_TEXT, FW_SEMIBOLD), hs = text_style(FS_NOTE, FW_REGULAR);
    float ic = P.read ? 0 : dp(14), gap = P.read ? 0 : dp(6), h = 48;
    TextBox b = { r.w - dp(28) - ic - gap, 1, TXT_LEFT };
    float tw = text_measure(buf, &ts, &b).w, w = tw + gap + ic + dp(28);
    P.pill = rectf(roundf(r.x + (r.w - w) / 2), r.y + (HOLD_H - h) / 2, w, h);
    gfx_rrect(P.pill, h / 2, 0xE6202028u);
    if (P.pill_hover && !P.read) gfx_rrect(P.pill, h / 2, 0x26FFFFFFu);
    gfx_rrect_stroke(P.pill, h / 2, 2, glass_tv(0.2f));
    text_draw(buf, &ts, &b, P.pill.x + dp(14), P.pill.y + (h - text_line_height(&ts)) / 2, 0xFFFFFFFFu);
    if (ic > 0) icon_draw(IC_chevron_down, P.pill.x + w - dp(14) - ic, P.pill.y + (h - ic) / 2, ic, 0xFFFFFFFFu);
    if (!P.read) return;
    int pc = keys_profile() == KP_KEYBOARD, i = P.hold ? line_index(P.sel) : -1;
    size_t o = 0;
    hint[0] = 0;
    if (i >= 0 && may_reply(&P.lines.v[i])) {
        TRF(hint, sizeof hint - 8, S_webos_chat_key_reply, TA_S(pc ? "Enter" : "OK"));
        o = strlen(hint);
        o += (size_t)snprintf(hint + o, sizeof hint - o, " \xC2\xB7 ");
    }
    TRF(hint + o, sizeof hint - o, S_webos_chat_key_live, TA_S(pc ? "Esc" : tr(S_webos_chat_key_back)));
    TextBox hb = { r.w, 1, TXT_CENTER };
    text_draw(hint, &hs, &hb, r.x, r.y + HOLD_H, glass_tv(0.75f));
}

void chat_panel_draw(void)
{
    if (!P.open || unavailable()) {
        if (ca_is_open()) ca_draw();
        if (cs_is_open()) cs_draw();
        return;
    }
    float shown = spring_value(&P.shown);
    if (shown > 0.004f) {
        Rectf r;
        panel_rect(&r);
        /* enter/exit: fade + slide; side by side by the full width, so its edge moves with the picture, which glides on
         * the same spring, over the video by a third */
        float part = layout() == CHAT_LAYOUT_SIDE_BY_SIDE ? 1.0f : 1.0f / 3.0f;
        float slide = (1.0f - shown) * r.w * part * (P.look.on_left ? -1.0f : 1.0f);
        float ox = (float)P.drift_x + roundf(slide), oy = (float)P.drift_y;
        Rectf pr = rectf(r.x + ox, r.y + oy, r.w, r.h);
        gfx_push_alpha(shown);
        gfx_tag("chat_panel");
        int lay = layout();
        if (lay == CHAT_LAYOUT_SIDE_BY_SIDE) gfx_fill(pr, ARGB(0xFF, TV.c.chatSide));
        else if (lay == CHAT_LAYOUT_TRANSPARENT && (P.hold || P.read)) gfx_fill(pr, 0xB3000000u);   /* all lines show then */
        else if (lay == CHAT_LAYOUT_OVERLAY) gfx_fill(pr, ARGB((int)lroundf((float)P.look.opacity_index * 25.5f), 0));
        float top = pr.y + PAD_V;
        char status[200];
        if (lay != CHAT_LAYOUT_TRANSPARENT && P.lines_ok) room_status(status, sizeof status);
        else status[0] = 0;
        if (status[0]) {
            TextStyle ts = text_style(12, FW_REGULAR);
            TextBox b = { pr.w - 2 * PAD_H - 40, 0, TXT_LEFT };
            TextMetrics tm = text_draw(status, &ts, &b, pr.x + PAD_H + 20, top, glass_tv(0.7f));
            top += tm.h + 12;
        }
        int fm = cp_field_mode();
        float foot = fm != CF_NONE ? cf_height() : PAD_BOTTOM;
        Rectf list = rectf(pr.x + PAD_H, top, pr.w - 2 * PAD_H, pr.y + pr.h - foot - top);
        Rectf fr = rectf(list.x, list.y + list.h, list.w, foot);
        P.list_h = list.h;
        list.h -= strip_h();
        P.list_r = list;
        P.ndrawn = 0;
        if (P.lines_ok && P.lines.n && list.h > 0) {
            Uint32 now = app_now();
            gfx_push_clip(list);
            float bottom = list.y + list.h, y = bottom + tween_value(&P.slide);
            int from = P.lines.n - 1;
            if (P.hold) {
                hold_norm();
                from = line_index(P.anchor);
                y += P.off;
                while (y < bottom && from + 1 < P.lines.n) y += row_h(++from);     /* gliding towards older lines */
            }
            for (int i = from; i >= 0 && y > list.y; i--) {
                const ChatLine *l = &P.lines.v[i];
                if (l->id > P.committed_max_id && !P.hold) continue;      /* not committed yet (redraw rate) */
                if (lay == CHAT_LAYOUT_TRANSPARENT && !P.hold && (l->deleted || !transparent_has(l->id))) continue;
                ChatRow *row = cv_row(l, &P.vc);
                float h = cv_row_height(row);
                y -= h;
                if (y >= bottom) continue;
                int look = P.read && l->id == P.sel ? CV_ROW_SELECTED : l->id == P.hover_id ? CV_ROW_HOVER : CV_ROW_PLAIN;
                cv_row_draw(row, &P.vc, list.x, y, row_anim_alpha(l->id, now), look);
                if (P.ndrawn < 64) {
                    P.drawn[P.ndrawn].id = l->id;
                    P.drawn[P.ndrawn].y = y;
                    P.drawn[P.ndrawn++].h = h;
                }
                if (P.cfg.separators) {
                    gfx_fill(rectf(list.x, y + h, list.w, 1), 0x24FFFFFFu);
                    gfx_fill(rectf(list.x, y + h + 1, list.w, 1), 0x12FFFFFFu);
                }
            }
            gfx_pop_clip();
        }
        P.pill = rectf(0, 0, 0, 0);
        if (P.hold || P.read) draw_strip(rectf(list.x, list.y + list.h, list.w, strip_h()));
        gfx_tag(NULL);
        cf_draw(fr, fm, P.it.name[0] ? P.it.name : P.it.login);
        gfx_pop_alpha();
    }
    if (ca_is_open()) ca_draw();
    if (cs_is_open()) cs_draw();
}

/* ---- testdrive (PC) ---- */
#ifdef SHRUG_DESKTOP
#include "testdrive.h"

static int flood_left, flood_n;
static AppTimer flood_timer;

static void flood_cb(void *ud)
{
    (void)ud;
    if (flood_left <= 0) { app_timer_cancel(flood_timer); flood_timer = 0; return; }
    char line[300], ch[64];
    chat_channel(ch);
    snprintf(line, sizeof line, "@color=#1E90FF;display-name=Flood%d;id=fl%d :flood!flood@x PRIVMSG #%s :line %d",
             flood_n % 7, flood_n, ch, flood_n);
    chat_feed_line(line);
    flood_n++;
    flood_left--;
}

/* "chat_panel adjust | send | read | field | type <text> | sys <text> | vod <ms> | flood <n> <ms> | away | report"
 * field: focuses the Windows app's chat field
 * away: the 120 s in the background are over now (after "p31_fg 0")
 * report: metrics chat_lines, chat_visible, chat_rect_w, chat_rect_x, chat_delay_ms, chat_layout, chat_measure_drift,
 *         chat_field_mode (0 none, 1 live, 2 greyed), chat_field_focused, chat_field_len, chat_send_len (the pill's
 *         text), chat_slow_left (seconds of slow mode the user still waits), chat_joined (the live chat runs), chat_hold,
 *         chat_read, chat_new (lines since the hold), chat_anchor and chat_sel (index from the newest line, 0 = it),
 *         chat_suggestions (how many show), chat_reply (1 = the field or pill answers a message), chat_off (px of the anchor below the edge) */
REGISTER_TD("chat_panel", td_chat_panel);
int td_chat_panel(const char *td_args_)
{
    char buf[1200], *argv[8];
    int n = td_args(td_args_, argv, 8, buf, sizeof buf);
    if (n < 1) return 1;
    if (!strcmp(argv[0], "adjust")) { chat_panel_open_adjust(); return 0; }
    if (!strcmp(argv[0], "send")) { chat_panel_open_send(); return 0; }
    if (!strcmp(argv[0], "read")) { chat_panel_open_read(); return 0; }
    if (!strcmp(argv[0], "field")) { cf_focus(0); return 0; }
    if (!strcmp(argv[0], "type") && n > 1) { chat_panel_text(argv[1]); return 0; }
    if (!strcmp(argv[0], "sys") && n > 1) { cp_add_system_line(CV_SYS_SEND_FAILED, argv[1]); return 0; }
    if (!strcmp(argv[0], "vod") && n > 1) { chat_panel_vod_position(atol(argv[1])); return 0; }
    if (!strcmp(argv[0], "away")) {
        if (!P.bg_timer) { td_fail("chat_panel away: the app is not in the background"); return 1; }
        app_timer_cancel(P.bg_timer);
        background_over(NULL);
        return 0;
    }
    if (!strcmp(argv[0], "flood") && n > 2) {
        flood_left = atoi(argv[1]);
        if (flood_timer) app_timer_cancel(flood_timer);
        flood_timer = app_every((Uint32)atoi(argv[2]), flood_cb, NULL);
        return 0;
    }
    if (!strcmp(argv[0], "report")) {
        Rectf r;
        int vis = chat_panel_rect(&r);
        td_metric("chat_lines", P.lines_ok ? P.lines.n : 0);
        td_metric("chat_visible", vis);
        td_metric("chat_rect_x", r.x);
        td_metric("chat_rect_w", r.w);
        td_metric("chat_rect_h", r.h);
        td_metric("chat_layout", layout());
        td_metric("chat_delay_ms", P.joined ? (double)chatdelay_current_ms(&P.delay) : -1);
        td_metric("chat_adjust_open", ca_is_open());
        td_metric("chat_send_open", cs_is_open());
        td_metric("chat_field_mode", cp_field_mode());
        td_metric("chat_field_focused", cf_focused());
        td_metric("chat_field_len", cf_text_len());
        td_metric("chat_send_len", cs_text_len());
        td_metric("chat_slow_left", cs_slow_left());
        td_metric("chat_measure_drift", cv_measure_drift());
        td_metric("chat_joined", P.joined);
        int fresh = 0, a = P.hold ? line_index(P.anchor) : -1, s = P.read ? line_index(P.sel) : -1;
        for (int i = P.hold ? P.lines.n - 1 : -1; i >= 0 && P.lines.v[i].id >= P.hold_from; i--) fresh++;
        td_metric("chat_hold", P.hold);
        td_metric("chat_suggestions", cs_suggestions());
        td_metric("chat_reply", cs_reply());
        td_metric("chat_read", P.read);
        td_metric("chat_new", fresh);
        td_metric("chat_anchor", a < 0 ? -1 : P.lines.n - 1 - a);
        td_metric("chat_sel", s < 0 ? -1 : P.lines.n - 1 - s);
        td_metric("chat_off", P.off);
        return 0;
    }
    return 1;
}
#endif

#endif
