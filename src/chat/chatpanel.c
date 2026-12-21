/*
 * The chat panel of the player (P28): implements src/contracts/chatpanel.h (chat-1, chat-2, chat-11, chat-14,
 * chat-16, chat-19, chat-20, chat-26, chat-v4, chat-v5; chat.md 1.2, 1.3, 2.1, 2.4).
 *
 *  - Layouts: side by side (default; opaque ChatSide, the player shrinks the picture to the rest), over the video
 *    (black at the chosen opacity), transparent (no background, the last 8 lines younger than 30 s, no status line,
 *    text shadow by default). Width 2 x widthDp (Auto = 16 x text sp), height 33..100 %, top/middle/bottom, left/right.
 *  - Inside: padding 8/24 px, room status line (slow · followers · subs · emotes · unique), the rows bottom-anchored
 *    (newest at the bottom, clipped at the top), no scrolling.
 *  - Lifecycle (PlayerChatController): live = IRC chat_join + emotes/badges/history, events through the chat delay
 *    into chatlines; a recording = vodchat.c paced by the player's position; a clip = the recording's chat from the
 *    clip's offset, or no panel when it has none. Settings are read at every open and again when a chat, filter
 *    or highlight preference changes while the panel is open (a size change restarts the chat, as Adjust does).
 *    A recording's position comes from chat_panel_vod_position, else from media_position_ms().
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
#include "chatpanel.h"

/* For chatadjust.c and chatsend.c */
ChatAppearance *cp_appearance(void);
void cp_appearance_changed(void);         /* live preview of a step (rect, text size) */
void cp_adjust_closed(void);              /* Back from Adjust: restart when the emote/text sizes changed */
void cp_add_system_line(int sys, const char *text);
const Item *cp_item(void);
int  cp_is_live(void);
/* the Windows app's chat field (chatsend.c): none, live and signed in, greyed (signed out) */
enum { CF_NONE, CF_ACTIVE, CF_SIGNED_OUT };
int  cp_field_mode(void);

/* Requested as chatpanel.h appends (docs/arch/cr_P28.md 1, 2); defined here meanwhile */
void chat_panel_text(const char *utf8);
int  chat_panel_lines(ChatMsg *out, int max, unsigned *version);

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
#include "img.h"
#include "keys.h"
#include "log.h"
#include "media.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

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
void cs_open(const char *channel_name, const char *broadcaster_id, int live);
void cs_close(void);
int  cs_key(const KeyEv *k);
int  cs_tick(Uint32 now);
void cs_draw(void);
void cs_text(const char *utf8);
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

#define PAD_H 8.0f
#define PAD_V 24.0f
#define PAD_BOTTOM 8.0f           /* newest row near the corner like the sides (the author 2026-12-15) */
#define REDRAW_MS 250
#define TRANSPARENT_MAX 8
#define TRANSPARENT_AGE_MS 30000
#define IMG_GROUP_BASE 0xC2810000u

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
    int anon;               /* signed out at the start: history only, then "Sign in to see the chat" */
    int signin_shown;
    AppTimer signin_timer;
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
    int listen_chat, listen_emotes, listen_account, listen_prefs;
    unsigned mirror_version;
    int reloading;
} P;

/* ---- helpers ---- */

static long long now_ll(void) { return (long long)app_now(); }

static int join_wanted(void) { return P.cfg.join_chat; }

static int layout(void) { return P.look.layout; }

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

static void lines_reset(void)
{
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
    if (P.signin_timer) app_timer_cancel(P.signin_timer);
    P.signin_timer = 0;
    P.anon = 0;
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

/* Signed out, LiveChatClient.connect posts only "Sign in to see the chat", after the history (loadRecentMessages runs
 * first and blocks). The C chat core reads IRC anonymously; the panel keeps Android's behaviour and shows the history
 * lines alone, then this line (reading the live chat signed out is a proposal in #439, not built). */
static void show_sign_in(void)
{
    if (P.signin_timer) app_timer_cancel(P.signin_timer);
    P.signin_timer = 0;
    if (!P.anon || P.signin_shown) return;
    P.signin_shown = 1;
    ChatMsg m;
    memset(&m, 0, sizeof m);
    m.flags = CHAT_SYSTEM;
    m.sys = CV_SYS_SIGN_IN;
    add_line_now(&m);
    app_dirty();
}

static void signin_cb(void *ud)
{
    (void)ud;
    P.signin_timer = 0;
    if (P.open) show_sign_in();   /* no history came (empty or failed): the line alone */
}

static void start_chat(void)
{
    stop_all();
    P.gen++;
    start_sizes();
    refresh_ctx();
    const Account *a = acc_get();
    snprintf(P.vc.my_login, sizeof P.vc.my_login, "%s", a && a->signed_in ? a->login : "");
    snprintf(P.vc.my_display, sizeof P.vc.my_display, "%s", a && a->signed_in ? a->display_name : "");
    P.vc.profile_loaded = acc_profile_loaded();
    P.vc.surface = TV.c.surface & 0xFFFFFFu;
    P.vc.accent = TV.c.accent & 0xFFFFFFu;
    P.vc.name_mode = P.cfg.name_colors;
    if (P.kind == K_LIVE) {
        if (!join_wanted() || !P.it.login[0]) return;
        chatdelay_init(&P.delay, P.cfg.delay_auto, P.cfg.delay_ms);
        chat_join(P.it.login);
        emotes_enter(P.it.user_id, P.it.login, P.cfg.recent_messages);
        P.joined = 1;
        P.anon = !(a && a->signed_in);
        /* live emote updates and 7TV cosmetics (P36) while the live chat is read */
        if (!P.anon) sw_start(P.it.user_id, P.cfg.paints_7tv, P.cfg.badges_7tv, P.cfg.personal_7tv);
        P.signin_shown = 0;
        if (P.anon) {
            if (P.cfg.recent_messages) P.signin_timer = app_timer(4000, signin_cb, NULL);
            else show_sign_in();
        }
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
                if (P.anon && (e->msg.flags & CHAT_SYSTEM) && e->msg.sys == CHAT_SYS_HISTORY_END) show_sign_in();
                continue;
            }
            if (P.anon) continue;   /* signed out: no live lines (show_sign_in) */
            long long due = chatdelay_due(&P.delay, now, media_live_offset_ms());
            if (due <= now && P.nheld == 0) {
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
    if (P.joined && P.kind == K_LIVE && !P.anon)     /* 7TV switches changed: P36 restarts its sockets */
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
    } else if (ev == EV_ACCOUNT) {
        P.vc.profile_loaded = acc_profile_loaded();
        const Account *ac = acc_get();
        snprintf(P.vc.my_login, sizeof P.vc.my_login, "%s", ac && ac->signed_in ? ac->login : "");
        snprintf(P.vc.my_display, sizeof P.vc.my_display, "%s", ac && ac->signed_in ? ac->display_name : "");
    }
}

static void ensure_listeners(void)
{
    if (!P.listen_chat) P.listen_chat = app_listen(EV_CHAT, on_event, NULL);
    if (!P.listen_emotes) P.listen_emotes = app_listen(EV_EMOTES, on_event, NULL);
    if (!P.listen_account) P.listen_account = app_listen(EV_ACCOUNT, on_event, NULL);
    if (!P.listen_prefs) P.listen_prefs = app_listen(EV_PREFS, on_event, NULL);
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
    if (P.joined && !P.anon) sw_start(P.it.user_id, P.cfg.paints_7tv, P.cfg.badges_7tv, P.cfg.personal_7tv);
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
    if (!on) cf_blur();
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
    cs_open(P.it.name[0] ? P.it.name : P.it.login, P.it.user_id, P.kind == K_LIVE);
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

int chat_panel_key(const KeyEv *k)
{
    if (ca_is_open()) return ca_key(k);
    if (cs_is_open()) return cs_key(k);
    return 0;
}

void chat_panel_text(const char *utf8)
{
    if (cf_focused()) cf_text(utf8);
    else if (cs_is_open()) cs_text(utf8);
}

/* ---- the Windows app's chat field (player_int.h) ---- */

int cp_field_mode(void)
{
#ifdef SHRUG_DESKTOP
    if (keys_profile() != KP_KEYBOARD || !P.open || P.kind != K_LIVE || !P.visible || !join_wanted() ||
        layout() != CHAT_LAYOUT_SIDE_BY_SIDE)
        return CF_NONE;
    const Account *a = acc_get();
    return a && a->signed_in && a->user_id[0] ? CF_ACTIVE : CF_SIGNED_OUT;
#else
    return CF_NONE;
#endif
}

int  chat_panel_field_key(const KeyEv *k) { return cf_key(k); }
int  chat_panel_field_focus(int eat_ch) { return cf_focus(eat_ch); }
int  chat_panel_field_focused(void) { return cf_focused(); }
void chat_panel_field_blur(void) { cf_blur(); }
int  chat_panel_mouse(const SDL_Event *e) { return cf_mouse(e); }

int chat_panel_lines(ChatMsg *out, int max, unsigned *version)
{
    if (version) *version = P.lines_ok ? P.lines.version : 0;
    if (!P.open || !P.lines_ok || !out) return 0;
    int first = P.lines.n > max ? P.lines.n - max : 0, k = 0;
    for (int i = first; i < P.lines.n; i++) {
        out[k] = P.lines.v[i].msg;
        if (P.lines.v[i].deleted) out[k].flags |= CHAT_DELETED;
        k++;
    }
    return k;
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
    if (P.joined) {
        /* client lines go through the live delay like every live event (chat.md 1.4) */
        ChatEvent e;
        memset(&e, 0, sizeof e);
        e.kind = CHAT_LINE_MSG;
        e.gen = chat_gen();
        e.wall_ms = wall_ms();
        e.msg = m;
        long long now = now_ll();
        push_held(&e, chatdelay_due(&P.delay, now, media_live_offset_ms()));
    } else {
        add_line_now(&m);
    }
    app_dirty();
}

const Item *cp_item(void) { return P.open ? &P.it : NULL; }
int cp_is_live(void) { return P.open && P.kind == K_LIVE; }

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
    if (P.cfg.animation != CHAT_ANIM_OFF && P.visible && P.committed_max_id >= 0 && newest > P.committed_max_id &&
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
            if (s.reset && P.lines_ok) { chatlines_clear(&P.lines); P.committed_max_id = -1; redraw = 1; }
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
        else if (lay == CHAT_LAYOUT_OVERLAY) gfx_fill(pr, ARGB((int)lroundf((float)P.look.opacity_index * 25.5f), 0));
        float top = pr.y + PAD_V;
        char status[200];
        if (lay != CHAT_LAYOUT_TRANSPARENT && P.lines_ok) room_status(status, sizeof status);
        else status[0] = 0;
        if (status[0]) {
            TextStyle ts = text_style(12, FW_REGULAR);
            TextBox b = { pr.w - 2 * PAD_H - 40, 0, TXT_LEFT };
            TextMetrics tm = text_draw(status, &ts, &b, pr.x + PAD_H + 20, top, glass(0.7f));
            top += tm.h + 12;
        }
        int fm = cp_field_mode();
        float foot = fm != CF_NONE ? cf_height() : PAD_BOTTOM;
        Rectf list = rectf(pr.x + PAD_H, top, pr.w - 2 * PAD_H, pr.y + pr.h - foot - top);
        if (P.lines_ok && P.lines.n && list.h > 0) {
            Uint32 now = app_now();
            gfx_push_clip(list);
            float y = list.y + list.h + tween_value(&P.slide);
            for (int i = P.lines.n - 1; i >= 0 && y > list.y; i--) {
                const ChatLine *l = &P.lines.v[i];
                if (l->id > P.committed_max_id) continue;      /* not committed yet (redraw rate) */
                if (lay == CHAT_LAYOUT_TRANSPARENT && (l->deleted || !transparent_has(l->id))) continue;
                ChatRow *row = cv_row(l, &P.vc);
                float h = cv_row_height(row);
                y -= h;
                cv_row_draw(row, &P.vc, list.x, y, row_anim_alpha(l->id, now));
                if (P.cfg.separators) {
                    gfx_fill(rectf(list.x, y + h, list.w, 1), 0x24FFFFFFu);
                    gfx_fill(rectf(list.x, y + h + 1, list.w, 1), 0x12FFFFFFu);
                }
            }
            gfx_pop_clip();
        }
        gfx_tag(NULL);
        cf_draw(rectf(list.x, list.y + list.h, list.w, foot), fm, P.it.name[0] ? P.it.name : P.it.login);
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

/* "chat_panel adjust | send | field | type <text> | sys <text> | vod <ms> | flood <n> <ms> | report"
 * field: focuses the Windows app's chat field
 * report: metrics chat_lines, chat_visible, chat_rect_w, chat_rect_x, chat_delay_ms, chat_layout, chat_measure_drift,
 *         chat_field_mode (0 none, 1 live, 2 greyed), chat_field_focused, chat_field_len */
REGISTER_TD("chat_panel", td_chat_panel);
int td_chat_panel(const char *td_args_)
{
    char buf[1200], *argv[8];
    int n = td_args(td_args_, argv, 8, buf, sizeof buf);
    if (n < 1) return 1;
    if (!strcmp(argv[0], "adjust")) { chat_panel_open_adjust(); return 0; }
    if (!strcmp(argv[0], "send")) { chat_panel_open_send(); return 0; }
    if (!strcmp(argv[0], "field")) { cf_focus(0); return 0; }
    if (!strcmp(argv[0], "type") && n > 1) { chat_panel_text(argv[1]); return 0; }
    if (!strcmp(argv[0], "sys") && n > 1) { cp_add_system_line(CV_SYS_SEND_FAILED, argv[1]); return 0; }
    if (!strcmp(argv[0], "vod") && n > 1) { chat_panel_vod_position(atol(argv[1])); return 0; }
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
        td_metric("chat_measure_drift", cv_measure_drift());
        return 0;
    }
    return 1;
}
#endif

#endif
