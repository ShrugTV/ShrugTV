/*
 * "Send message" (P28, chat-21, player_live-30): PlayerSearchAndMessageOverlay.kt SEND_MESSAGE and
 * LiveChatClient.sendMessage (chat.md 1.10, 2.2, 2.9; player_live.md 15).
 *
 * A glass pill at the bottom centre (540 dp, Panel fill, 1.5 dp border glass 0.2, radius 26 dp x cornerScale):
 * send icon, a one-line text field (accent cursor, placeholder "Message <channel>" in the app's language, the same
 * text as the Windows field) and a "send" button, dark glass, white with the focus. The webOS app has no system
 * keyboard, so the on-screen keyboard of osk.h sits under the pill (Android's IME takes that place); the pill rises
 * with it.
 *
 * Sending: the trimmed text, not blank, by Helix POST chat/messages (user token, user:write:chat). Only live chat
 * sends; signed out, no user id or a recording: nothing (silently, like Android). After a send the overlay closes to
 * the bare video; Back closes it to the bar. The text is empty on every opening.
 *
 * A message Twitch did not take: the reason in the app's language (sendresult.h; Twitch's own
 * sentence where the app has none) as the client line "Message not sent: <reason>", or as a note on the screen when the
 * chat is hidden; the text comes back into the field it was typed in, the pill opens with it next time.
 * Slow mode: after a message of their own the user reads in the empty field how long to wait (mods, VIPs and the
 * broadcaster do not wait).
 * Answers: a message chosen in the reading mode, or a click on one in the Windows app, shows as
 * "Reply to <name>" in the pill or field and goes along as reply_parent_message_id.
 * Suggestions (chatsuggest.h): the TV shows up to eight in the empty strip above the keys, one
 * step up from the first row, without a text the emotes written last; the Windows app a list over the field. They are
 * looked up when the text changes, not per frame.
 * chat_panel_send: the messages of a paired phone and of Home Assistant go the same way; each one is answered.
 */
#include "account.h"
#include "anim.h"
#include "app.h"
#include "chat.h"
#include "chatsuggest.h"
#include "gfx.h"
#include "httpd.h"
#include "hub.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "focus.h"
#include "jobs.h"
#include "jw.h"
#include "keys.h"
#include "log.h"
#include "netstat.h"
#include "osk.h"
#include "player.h"
#include "scale.h"
#include "sendresult.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "text.h"
#include "theme.h"
#include "toast.h"
#include "tr.h"
#include "utf.h"
#include "widgets.h"

#define CHATPANEL_DECLS_ONLY
#include "chatpanel.c"
#define CHATVIEW_DECLS_ONLY
#include "chatview.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MSG_U16 500             /* Twitch's limit */
#define MSG_MAX (MSG_U16 * 3 + 1)       /* a UTF-16 unit is at most 3 bytes */
#define PILL_W 1080.0f
#define BUTTON_H 72.0f

enum { F_KEYBOARD, F_BUTTON, F_SUGGEST };

/* the suggestions for the text of a field */
typedef struct {
    ChatSug v[CHATSUG_MAX];
    int n, sel;
    int valid, closed;      /* Esc: gone until the text changes */
    int moved;              /* an arrow chose one: Enter takes it */
    char text[OSK_TEXT_MAX];        /* what they are for */
    int cursor;
    unsigned changes;
} Sug;

static struct {
    int open;
    Osk osk;
    int focus;
    int live;
    char channel[96];
    char broadcaster_id[24];
    int swallow;            /* OK release/click of the opening press (on the bar) still to come */
    Sug sug;
    ChatReply re;
    Spring rise;            /* 0 = shown, 1 = half a screen lower (slideInVertically { +height/2 }) */
} S;

enum { FROM_PILL, FROM_FIELD, FROM_PHONE, FROM_HOME };   /* FROM_HOME: Home Assistant, by MQTT */

typedef struct {
    int from;
    unsigned ws;            /* FROM_PHONE: its socket and the page's number of the message */
    int no;
    char broadcaster_id[24], sender_id[24];
    ChatReply re;
    char text[MSG_MAX];
    SendResult r;
    NetErr net;             /* SEND_NETWORK: what was wrong with the network */
} SendJob;

/* a message from the pill that was not sent: it opens with this text once more in the same channel */
static struct { char broadcaster_id[24], text[OSK_TEXT_MAX]; ChatReply re; } draft;

/* the last message written in the pill or the field: Up brings it back into the empty field */
static char last_text[OSK_TEXT_MAX];

/* slow mode: the channel of the user's last message and when the next one may follow */
static struct { char broadcaster_id[24]; Uint32 until; int shown; } slow;

/* tapi.c, not part of tapi.h: the answer with its body, whatever the status */
int tapi__helix_raw(const void *opts, const char *method, const char *pq, const char *body, Buf *out);

int cs_slow_left(void);

int cs_is_open(void) { return S.open; }
int cs_text_len(void) { return S.open ? (int)strlen(S.osk.text) : 0; }

/* ---- suggestions ---- */

#define SUG_FILE "chat_emotes"

static void sug_refresh(Sug *g, const Osk *o, int recent)
{
    static int loaded;
    if (!loaded) {
        char *json = NULL;
        loaded = 1;
        if (priv_read(SUG_FILE, &json) == 0) chatsug_recent_read(json);
        free(json);
    }
    unsigned ch = emotes_changes();
    int same = g->valid && g->cursor == o->cursor && !strcmp(g->text, o->text);
    if (same && g->changes == ch) return;
    if (!same) g->sel = g->moved = g->closed = 0;
    g->valid = 1;
    g->cursor = o->cursor;
    g->changes = ch;
    memcpy(g->text, o->text, sizeof g->text);
    if (o->text[0]) g->n = chatsug_find(o->text, o->cursor, cp_lines(), cp_providers(), g->v, CHATSUG_MAX);
    else g->n = recent ? chatsug_recent(cp_providers(), g->v, CHATSUG_MAX) : 0;
    if (g->sel >= g->n) g->sel = 0;
}

static int sug_shown(const Sug *g) { return g->closed ? 0 : g->n; }

static void sug_take(Sug *g, Osk *o, int i)
{
    char q[64];
    int start = o->cursor, mode;
    if (i < 0 || i >= sug_shown(g)) return;
    if (o->text[0] && !chatsug_token(o->text, o->cursor, &start, q, sizeof q, &mode)) return;
    chatsug_put(o->text, sizeof o->text, &o->cursor, start, g->v[i].word, MSG_U16);
    app_dirty();
}

static void sug_store(void)
{
    if (!chatsug_recent_changed()) return;
    char *json = chatsug_recent_json();
    if (json) priv_write(SUG_FILE, json);
    free(json);
}

/* the emote or the sign of a chatter, fitted into box */
static void sug_picture(const ChatSug *g, Rectf box, Argb ink)
{
    if (g->name) {
        float s = box.h * 0.8f;
        icon_draw(IC_ic_baseline_person_24px, box.x + (box.w - s) / 2, box.y + (box.h - s) / 2, s, ink);
        return;
    }
    char url[200];
    if (g->e.provider == EMOTES_TWITCH) emote_twitch_url(g->e.id, 0, url, sizeof url);
    else snprintf(url, sizeof url, "%s", g->e.url);
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    rq.visible = 1;
    ImgView v = img_get(url, &rq);
    int w = 0, h = 0;
    if (v.state != IMG_READY || !v.tex) return;
    SDL_QueryTexture(v.tex, NULL, NULL, &w, &h);
    if (w <= 0 || h <= 0) return;
    float k = box.h / (float)h;
    if ((float)w * k > box.w) k = box.w / (float)w;
    img_draw(url, &rq, rectf(box.x + (box.w - w * k) / 2, box.y + (box.h - h * k) / 2, w * k, h * k), 0, 1.0f);
}

/* "↪ Reply to Alice: the message" */
static void reply_text(const ChatReply *re, char *buf, size_t n)
{
    char to[200];
    TRF(to, sizeof to, S_webos_chat_reply_to, TA_S(re->name));
    snprintf(buf, n, "\xE2\x86\xAA %s: %s", to, re->text);
}

/* the field of the Windows app (below) */
int cf_focused(void);
int cf_suggestions(void);
int cf_reply(void);

/* keys_text_focus(): the pill or the Windows app's field takes the keyboard's characters */
static int text_probe(void) { return S.open || cf_focused(); }

int cs_suggestions(void) { return S.open ? sug_shown(&S.sug) : cf_suggestions(); }
int cs_reply(void) { return S.open ? S.re.id[0] != 0 : cf_reply(); }

void cs_open(const char *channel_name, const char *broadcaster_id, int live, const ChatReply *re)
{
    keys_text_overlay_probe(text_probe);   /* PC: Backspace deletes in the pill instead of closing it */
    S.open = 1;
    S.focus = F_KEYBOARD;
    S.swallow = 1;
    S.live = live;
    snprintf(S.channel, sizeof S.channel, "%s", channel_name ? channel_name : "");
    snprintf(S.broadcaster_id, sizeof S.broadcaster_id, "%s", broadcaster_id ? broadcaster_id : "");
    int again = draft.text[0] && !strcmp(draft.broadcaster_id, S.broadcaster_id);
    osk_init(&S.osk, OSK_LETTERS, again ? draft.text : "", 500);
    memset(&S.re, 0, sizeof S.re);
    if (re) S.re = *re;
    else if (again) S.re = draft.re;
    if (again) draft.text[0] = 0;
    S.sug.valid = 0;
    spring_snap(&S.rise, 1);
    spring_to(&S.rise, 0, 400);
    app_dirty();
}

void cs_close(void)
{
    S.open = 0;
    app_dirty();
}

void cs_text(const char *utf8)
{
    if (S.open && osk_text(&S.osk, utf8) != OSK_NONE) app_dirty();
}

static void send_run(void *ud)
{
    SendJob *j = ud;
    char body[MSG_MAX * 2 + 256];
    if (!send_body(body, sizeof body, j->broadcaster_id, j->sender_id, j->text, j->re.id)) {
        send_result_read(&j->r, 422, NULL, 0);      /* too long */
        return;
    }
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    Buf b;
    memset(&b, 0, sizeof b);
    tapi__helix_raw(&o, "POST", "chat/messages", body, &b);
    j->net = net_last_error();
    send_result_read(&j->r, (int)b.status, b.data, b.len);
    buf_free(&b);
}

/* The reason in the app's language, else Twitch's own sentence, else the status */
static const char *why_text(const SendJob *j, char *buf, size_t n)
{
    const char *t = NULL;
    ChatRoom room;
    switch (j->r.why) {
    case SEND_NETWORK:   t = netstat_text(j->net); break;
    case SEND_SERVER:    t = netstat_text(NETE_SERVER); break;
    case SEND_SIGN_IN:   t = tr(S_webos_chat_err_sign_in); break;
    case SEND_FORBIDDEN: t = tr(S_webos_chat_err_forbidden); break;
    case SEND_BANNED:    t = tr(S_webos_chat_err_banned); break;
    case SEND_TIMED_OUT: t = tr(S_webos_chat_err_timeout); break;
    case SEND_TOO_FAST:  t = tr(S_webos_chat_err_too_fast); break;
    case SEND_TOO_LONG:  t = tr(S_webos_chat_err_too_long); break;
    case SEND_DUPLICATE: t = tr(S_webos_chat_err_duplicate); break;
    case SEND_HELD:      t = tr(S_webos_chat_err_held); break;
    case SEND_BLOCKED:   t = tr(S_webos_chat_err_blocked); break;
    case SEND_VERIFY:    t = tr(S_webos_chat_err_verify); break;
    case SEND_FOLLOWERS: t = tr(S_player_chat_followers_only); break;
    case SEND_SUBS:      t = tr(S_player_chat_subs_only); break;
    case SEND_EMOTES:    t = tr(S_player_chat_emote_only); break;
    case SEND_UNIQUE:    t = tr(S_player_chat_unique); break;
    case SEND_SLOW: {
        int s = strcmp(slow.broadcaster_id, j->broadcaster_id) ? 0 : cs_slow_left();     /* what is left, if known */
        if (!s && chat_room(&room)) s = room.slow_s;
        if (s > 0) {
            TRF(buf, n, S_player_chat_slow_mode, TA_D(s));
            t = buf;
        }
        break;
    }
    default: break;
    }
    if (!t && j->r.words[0]) t = j->r.words;
    if (t) return t;
    snprintf(buf, n, "HTTP %d", j->r.status);
    return buf;
}

/* In the chat, where the user has just written; as a note on the screen when that chat does not show */
static void tell(const char *broadcaster_id, const char *why)
{
    const Item *it = cp_item();
    if (it && cp_is_live() && chat_panel_visible() && !strcmp(it->user_id, broadcaster_id)) {
        cp_add_system_line(CV_SYS_SEND_FAILED, why);
        return;
    }
    char note[400];
    TRF(note, sizeof note, S_player_chat_send_failed, TA_S(why));
    toast_system(note);
}

static void cf_give_back(const char *broadcaster_id, const char *text, const ChatReply *re);

/* The text back into the field it was typed in, unless something new stands there */
static void give_back(const SendJob *j)
{
    if (j->from == FROM_FIELD) {
        cf_give_back(j->broadcaster_id, j->text, &j->re);
    } else if (S.open && !strcmp(S.broadcaster_id, j->broadcaster_id)) {
        if (!S.osk.text[0]) {
            osk_init(&S.osk, OSK_LETTERS, j->text, 500);
            if (!S.re.id[0]) S.re = j->re;
        }
    } else {
        snprintf(draft.broadcaster_id, sizeof draft.broadcaster_id, "%s", j->broadcaster_id);
        snprintf(draft.text, sizeof draft.text, "%s", j->text);
        draft.re = j->re;
    }
    app_dirty();
}

/* The answer to a message from a phone or from Home Assistant; code NULL = sent */
static void answer(int from, unsigned ws, int no, const char *code, const char *why)
{
    JsonW w;
    if (from == FROM_HOME && !code) return;         /* the message itself shows in the chat */
    jw_init(&w, 0);
    jw_obj(&w);
    if (from == FROM_PHONE) {
        jw_kint(&w, "n", no);
        jw_kbool(&w, "ok", !code);
    }
    if (code) {
        jw_kstr(&w, "code", code);
        jw_kstr(&w, from == FROM_PHONE ? "text" : "reason", why);
    }
    jw_end(&w);
    if (w.oom) LOGW("chat", "no memory for the answer");
    else if (from == FROM_PHONE) ws_send_to(ws, "chat_sent", jw_cstr(&w));
    else hub_event("chat_not_sent", jw_cstr(&w));
    jw_free(&w);
}

static void send_done(void *ud, int dropped)
{
    SendJob *j = ud;
    if (dropped) { free(j); return; }
    char buf[200], code[48];
    const char *why = NULL;
    if (j->r.why != SEND_OK) {
        why = why_text(j, buf, sizeof buf);
        if (j->r.code[0]) snprintf(code, sizeof code, "%s", j->r.code);
        else if (j->r.why == SEND_NETWORK) snprintf(code, sizeof code, "network");
        else snprintf(code, sizeof code, "http_%d", j->r.status);
        LOGW("chat", "send failed: %s", code);
    }
    if (j->from >= FROM_PHONE) answer(j->from, j->ws, j->no, why ? code : NULL, why);
    if (why && j->from != FROM_PHONE) tell(j->broadcaster_id, why);      /* the phone shows its own */
    if (why && j->from < FROM_PHONE) give_back(j);
    free(j);
}

/* chatpanel.c: a message of the user came back from the chat, so slow mode counts from now */
void cs_own_line(const ChatMsg *m)
{
    const Item *it = cp_item();
    ChatRoom room;
    chatsug_used_line(m);
    sug_store();
    slow.until = 0;
    if (!it || !chat_room(&room) || room.slow_s <= 0 || (m->flags & (CHAT_MOD | CHAT_VIP | CHAT_BROADCASTER))) return;
    snprintf(slow.broadcaster_id, sizeof slow.broadcaster_id, "%s", it->user_id);
    slow.until = app_now() + (Uint32)room.slow_s * 1000;
    if (!slow.until) slow.until = 1;
    app_dirty();
}

/* seconds until the user may write again, 0 = now */
int cs_slow_left(void)
{
    const Item *it = cp_item();
    if (!slow.until || !it || strcmp(slow.broadcaster_id, it->user_id)) return 0;
    Sint32 ms = (Sint32)(slow.until - app_now());
    if (ms <= 0) slow.until = 0;
    return ms > 0 ? (ms + 999) / 1000 : 0;
}

/* One frame a second while a field shows the countdown; 1 = the number changed */
static int slow_tick(void)
{
    int left = cs_slow_left();
    if (left) app_dirty_at(slow.until - (Uint32)(left - 1) * 1000);
    if (left == slow.shown) return 0;
    slow.shown = left;
    return 1;
}

/* The placeholder of an empty field: how long slow mode still lasts, else nothing (0) */
static int slow_hint(char *buf, size_t n)
{
    int left = cs_slow_left();
    if (left) TRF(buf, n, S_player_chat_slow_mode, TA_D(left));
    return left;
}

/* PlayerViewModel.sendChatMessage -> LiveChatClient.sendMessage; every message goes through here.
 * 1 = submitted (the answer comes later). */
static int submit_job(int from, unsigned ws, int no, const char *broadcaster_id, int live, const char *text,
                      const ChatReply *re)
{
    const Account *a = acc_get();
    if (!live || !a || !a->signed_in || !a->user_id[0] || !broadcaster_id || !broadcaster_id[0]) return 0;
    SendJob *j = calloc(1, sizeof *j);
    if (!j) return 0;
    j->from = from;
    j->ws = ws;
    j->no = no;
    snprintf(j->broadcaster_id, sizeof j->broadcaster_id, "%s", broadcaster_id);
    snprintf(j->sender_id, sizeof j->sender_id, "%s", a->user_id);
    snprintf(j->text, sizeof j->text, "%s", text);
    if (re) j->re = *re;
    LOGI("chat", "message submitted (%u bytes)", (unsigned)strlen(text));   /* never the text itself */
    jobs_submit(JP_VISIBLE, 0, NULL, send_run, send_done, j);
    return 1;
}

/* the pill and the Windows app's field */
static int send_to(int from, const char *broadcaster_id, int live, const char *text, const ChatReply *re)
{
    if (!submit_job(from, 0, 0, broadcaster_id, live, text, re)) return 0;
    snprintf(last_text, sizeof last_text, "%s", text);
    chatsug_used_text(text);
    sug_store();
    return 1;
}

static void send_text(const char *text) { send_to(FROM_PILL, S.broadcaster_id, S.live, text, &S.re); }

/* trims like Kotlin's trim() (code units <= ' ') */
static int trimmed(const char *in, char *out, size_t n)
{
    while (*in && (unsigned char)*in <= ' ') in++;
    size_t k = strlen(in);
    while (k > 0 && (unsigned char)in[k - 1] <= ' ') k--;
    if (k >= n) k = n - 1;
    memcpy(out, in, k);
    out[k] = 0;
    return (int)k;
}

void chat_panel_send(const char *text, unsigned ws, int no)
{
    int from = ws ? FROM_PHONE : FROM_HOME;
    char t[MSG_MAX * 2];
    if (!trimmed(text ? text : "", t, sizeof t)) return;         /* blank: nothing to send */
    utf8_truncate_u16(t, MSG_U16);
    for (char *c = t; *c; c++)
        if ((unsigned char)*c < ' ' || *c == 0x7F) *c = ' ';     /* one line, like the paste into the field */
    const Item *it = cp_item();
    const char *id = it ? it->user_id : "";
    if (submit_job(from, ws, no, id, cp_is_live(), t, NULL)) return;
    const Account *a = acc_get();
    int in = a && a->signed_in && a->user_id[0];
    const char *code = in ? "no_chat" : "signed_out";
    const char *why = tr(in ? S_webos_chat_err_no_chat : S_webos_chat_err_signed_out);
    LOGW("chat", "message from %s not sent: %s", from == FROM_PHONE ? "a phone" : "Home Assistant", code);
    answer(from, ws, no, code, why);
    if (from == FROM_HOME) tell(id, why);
}

static int submit(void)
{
    char t[OSK_TEXT_MAX];
    if (!trimmed(S.osk.text, t, sizeof t)) return 0;      /* blank: nothing, the overlay stays */
    send_text(t);
    cs_close();
    /* dismissOverlay: back to the bare video */
    player_bar_show(1);
    player_bar_show(0);
    return 1;
}

int cs_key(const KeyEv *k)
{
    if (!S.open) return 0;
    if (k->act == KA_DOWN) S.swallow = 0;
    else if (S.swallow && (k->code == K_OK || k->code == K_ENTER)) return 1;
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) {
            cs_close();
            return 0;          /* the player goes back to the control bar */
        }
        return 1;
    }
    int down = k->act == KA_DOWN || k->act == KA_REPEAT;
    sug_refresh(&S.sug, &S.osk, 1);
    if (S.focus == F_SUGGEST && !S.sug.n) S.focus = F_KEYBOARD;
    if (S.focus == F_SUGGEST && k->code != K_DEL && k->code != K_CHAR && !(k->code >= K_0 && k->code <= K_9)) {
        int go = !down ? 0 : k->code == K_LEFT ? -1 : k->code == K_RIGHT ? 1 : 0;
        if (go && S.sug.sel + go >= 0 && S.sug.sel + go < S.sug.n) S.sug.sel += go;
        else if (k->code == K_DOWN && down) S.focus = F_KEYBOARD;
        else if (k->code == K_UP && down) S.focus = F_BUTTON;
        else if (k->code == K_ENTER && k->act == KA_DOWN && k->src == KS_KEYBOARD) submit();
        else if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
            sug_take(&S.sug, &S.osk, S.sug.sel);
            sug_refresh(&S.sug, &S.osk, 1);
            if (!S.sug.n) S.focus = F_KEYBOARD;
        }
        app_dirty();
        return 1;
    }
    if (k->code == K_CHAR && k->ch == '\t') {                /* a keyboard's Tab takes the first one */
        if (k->act == KA_DOWN) sug_take(&S.sug, &S.osk, S.sug.sel);
        return 1;
    }
    if (S.focus == F_BUTTON) {
        if (k->code == K_DOWN && down) S.focus = S.sug.n ? F_SUGGEST : F_KEYBOARD;
        else if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) submit();
        app_dirty();
        return 1;
    }
    if (k->code == K_ENTER && k->act == KA_DOWN) { submit(); return 1; }
    int r = osk_key(&S.osk, k);
    if (r == OSK_SUBMIT) submit();
    else if (r == OSK_LEAVE_UP && S.sug.n) {
        S.focus = F_SUGGEST;                    /* the one above the key */
        S.sug.sel = S.osk.col * CHATSUG_MAX / 10;
        if (S.sug.sel >= S.sug.n) S.sug.sel = S.sug.n - 1;
    } else if (r == OSK_LEAVE_UP) S.focus = F_BUTTON;
    app_dirty();
    return 1;
}

int cs_tick(Uint32 now)
{
    (void)now;
    return slow_tick() | !spring_done(&S.rise);
}

/* the strip above the keys (osk.h leaves its first 96 px empty): eight places, the picture with its word below */
static void suggest_draw(float x, float y)
{
    sug_refresh(&S.sug, &S.osk, 1);
    if (S.focus == F_SUGGEST && !S.sug.n) S.focus = F_KEYBOARD;
    TextStyle ts = text_style(FS_SUB, FW_REGULAR);
    const float W = 100, G = 4, H = 90;
    x += (840 - 8 * W - 7 * G) / 2;
    y += 14;
    for (int i = 0; i < S.sug.n; i++, x += W + G) {
        Rectf r = rectf(x, y, W, H);
        FocusId id = fid(&S, 1, i);
        focus_hit_rect(id, r, S.focus == F_SUGGEST && i == S.sug.sel);
        int lit = focus_lit(id, S.focus == F_SUGGEST && i == S.sug.sel);
        Argb ink = lit ? TV.c.background : TV.c.text;
        if (lit) gfx_rrect(r, 12, TV.c.ink | 0xFF000000u);
        else gfx_rrect(r, 12, 0x14FFFFFFu);
        sug_picture(&S.sug.v[i], rectf(x + 6, y + 8, W - 12, 46), ink);
        TextBox b = { W - 8, 1, TXT_CENTER };
        text_draw(S.sug.v[i].word, &ts, &b, x + 4, y + H - 6 - text_line_height(&ts), ink);
    }
}

void cs_draw(void)
{
    if (!S.open) return;
    float rise = spring_value(&S.rise);
    float alpha = 1.0f - rise;
    if (alpha < 0) alpha = 0;
    float oh = osk_height(&S.osk);
    float dy = roundf(rise * SCREEN_H / 2);
    gfx_push_alpha(alpha);
    gfx_tag("chat_send");
    /* the pill */
    TextStyle field = text_style(15, FW_REGULAR);
    TextStyle ph = text_style(14, FW_REGULAR);
    TextStyle btn = text_style(12, FW_BOLD);
    float fh = text_line_height(&field);
    float inner = BUTTON_H > fh ? BUTTON_H : fh;
    TextStyle rs = text_style(FS_TEXT, FW_REGULAR);
    float reh = S.re.id[0] ? text_line_height(&rs) + dp(8) : 0;        /* the line of the answered message */
    float H = inner + dp(10) * 2 + reh;
    float x = roundf((SCREEN_W - PILL_W) / 2);
    float y = roundf(SCREEN_H - oh - dp(16) - H) + dy;
    Rectf pill = rectf(x, y, PILL_W, H);
    gfx_rrect(pill, rad(26), ARGB(0xF0, TV.c.surface));
    gfx_rrect_stroke(pill, rad(26), dp(1.5f), glass_tv(0.2f));
    float cx = x + dp(18), mid = y + reh + (H - reh) / 2;
    if (S.re.id[0]) {
        char line[420];
        reply_text(&S.re, line, sizeof line);
        TextBox tb = { PILL_W - dp(36), 1, TXT_LEFT };
        text_draw(line, &rs, &tb, cx, y + dp(10), TV.c.textMuted);
    }
    icon_draw(IC_send_message, cx, mid - dp(10), dp(20), TV.c.textMuted);
    cx += dp(20) + dp(12);
    /* the button, right */
    const char *bl = tr(S_input_send);
    float bw = text_measure(bl, &btn, NULL).w + dp(16) * 2;
    float bx = x + PILL_W - dp(18) - bw;
    Rectf b = rectf(bx, mid - BUTTON_H / 2, bw, BUTTON_H);
    int bf = S.focus == F_BUTTON;
    focus_hit_rect(fid(&S, 0, 0), b, bf);
    bf = focus_lit(fid(&S, 0, 0), bf);                       /* mouse mode: the hovered one */
    if (bf) gfx_push_scale(b.x + b.w / 2, b.y + b.h / 2, 1.1f);
    if (bf) gfx_rrect(b, BUTTON_H / 2, ARGB(0xFF, TV.c.ink));
    else w_glass(b, BUTTON_H / 2, 1);                        /* white means focus (buttons B) */
    text_draw(bl, &btn, NULL, b.x + dp(16), mid - text_line_height(&btn) / 2,
              ARGB(0xFF, bf ? TV.c.background : TV.c.text));
    if (bf) gfx_pop_scale();
    /* the field */
    float fw = bx - dp(8) - cx;
    Rectf fr = rectf(cx, mid - fh / 2, fw, fh);
    if (!S.osk.text[0]) {
        char hint[200];
        if (!slow_hint(hint, sizeof hint)) TRF(hint, sizeof hint, S_webos_chat_field_hint, TA_S(S.channel));
        TextBox tb = { fw, 1, TXT_LEFT };
        text_draw(hint, &ph, &tb, cx, mid - text_line_height(&ph) / 2, 0xFF8C8C99u);
        gfx_fill(rectf(cx, fr.y + 2, 2, fh - 4), TV.c.accent);
    } else {
        int c = S.osk.cursor;
        if (c < 0) c = 0;
        if (c > (int)strlen(S.osk.text)) c = (int)strlen(S.osk.text);
        float cw = text_caret_x(S.osk.text, c, &field);
        float shift = cw > fw - 4 ? cw - (fw - 4) : 0;    /* keep the cursor in view */
        gfx_push_clip(fr);
        text_draw(S.osk.text, &field, NULL, cx - shift, fr.y, 0xFFFFFFFFu);
        if (S.focus == F_KEYBOARD) gfx_fill(rectf(cx - shift + cw, fr.y + 2, 2, fh - 4), TV.c.accent);
        gfx_pop_clip();
    }
    gfx_tag(NULL);
    gfx_pop_alpha();
    /* the keyboard below it */
    gfx_push_translate(0, dy);
    gfx_push_alpha(alpha);
    osk_draw(&S.osk, (SCREEN_W - 840) / 2.0f, SCREEN_H - oh, S.focus == F_KEYBOARD);
    suggest_draw((SCREEN_W - 840) / 2.0f, SCREEN_H - oh);
    gfx_pop_alpha();
    gfx_pop_translate();
}

/*
 * The Windows app's chat field (keyboard profile, the side-by-side layout of a live chat): a
 * one-line field fixed at the foot of the side chat, as on the Twitch website, always showing "Message <channel>".
 * The chat list ends above it (chatpanel.c reserves cf_height()). The TV and the Fire TV keep the pill above.
 *  - Focus: a click into it, or T over the bare picture (player.c; Enter there is OK and opens the bar). Focused, the
 *    keyboard's characters arrive as SDL_TEXTINPUT (keys_text_mode: umlauts, dead keys, IME) and no key reaches the
 *    player's shortcuts (keys_text_focus through text_probe: Space, Backspace, M, + and - stay text; cf_key takes
 *    every other key but the media keys). Backspace deletes, Left/Right move the caret, Ctrl+V pastes the clipboard
 *    (line breaks become spaces), Enter sends (send_to, the pill's path) and empties the field, Esc, the right button
 *    or a click beside it leaves. A click on the send symbol sends. A message that was not sent comes back.
 *  - Suggestions: a list over the field while a word is written; Tab or a click takes one, Up and
 *    Down choose (Enter then takes it), Esc closes the list. Up in the empty field brings the last message back.
 *  - Answers: a click on a message in the chat (chatpanel.c), again on the same one, Esc or a click on the line above
 *    the text drops it.
 *  - Signed out: the field stays, greyed (half alpha), with "Sign in to chat"; it takes no focus. Recordings and clips
 *    show none (their chat is a replay).
 *  - Looks like the search field (search.c, buttons B): dark glass at rest, hovered a light ground, focused a lighter
 *    ground and a stronger edge; a text-coloured caret that does not blink (no frames while it rests).
 * Cost: one cached rounded rect and edge, one cached text line and a 14 dp symbol per drawn chat frame; nothing per
 * frame while nothing changes.
 */
#ifdef SHRUG_DESKTOP
#include "scr.h"
#include "widgets.h"

#include <SDL2/SDL.h>

#define CF_GAP_TOP 8.0f
#define CF_GAP_BOTTOM 12.0f
#define CF_MAX_U16 500             /* Twitch's limit of a chat message */

static struct {
    int ready;
    int focused;
    Osk in;                 /* text and caret; osk_text inserts, osk_key's K_DEL deletes; its keys are never drawn */
    Rectf rect, send;       /* frame px of the last drawn frame; w = 0: not drawn */
    int hover;
    int swallow_up;         /* the left button's release of a click the field took */
    Sug sug;
    ChatReply re;
    Rectf list, re_line;    /* the suggestions and the line of the answered message, w = 0: not shown */
    float row_h;            /* of the list */
    int eat_ch;             /* the character of the T that focused it: its SDL_TEXTINPUT (if it comes: text input was
                             * on already) is not typed; the next key press ends it */
} F;

static void cf_ensure(void)
{
    if (F.ready) return;
    osk_init(&F.in, OSK_LETTERS, "", CF_MAX_U16);
    F.ready = 1;
}

static int player_on_top(void)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, "player");
}

int cf_focused(void) { return F.focused && player_on_top(); }

void cf_blur(void)
{
    F.eat_ch = 0;
    if (!F.focused) return;
    F.focused = 0;
    keys_text_mode(0);
    LOGD("chat", "field left");
    app_dirty();
}

int cf_focus(int eat_ch)
{
    if (cp_field_mode() != CF_ACTIVE) return 0;
    cf_ensure();
    F.eat_ch = eat_ch;
    if (F.focused) return 1;
    if (S.open) cs_close();
    F.focused = 1;
    keys_text_overlay_probe(text_probe);
    keys_text_mode(1);
    LOGD("chat", "field focused");
    app_dirty();
    return 1;
}

void cf_reset(void)
{
    cf_blur();
    F.ready = 0;
    F.hover = 0;
    F.swallow_up = 0;
    F.rect = F.send = F.list = F.re_line = rectf(0, 0, 0, 0);
    memset(&F.re, 0, sizeof F.re);
    F.sug.valid = F.sug.n = 0;
}

int cf_suggestions(void) { return F.focused ? sug_shown(&F.sug) : 0; }
int cf_reply(void) { return F.re.id[0] != 0; }

static void cf_submit(void)
{
    char t[OSK_TEXT_MAX];
    if (!trimmed(F.in.text, t, sizeof t)) return;
    const Item *it = cp_item();
    if (!send_to(FROM_FIELD, it ? it->user_id : NULL, cp_is_live(), t, &F.re)) return;   /* no channel id yet: the text stays */
    osk_init(&F.in, OSK_LETTERS, "", CF_MAX_U16);
    memset(&F.re, 0, sizeof F.re);
    app_dirty();
}

static void cf_give_back(const char *broadcaster_id, const char *text, const ChatReply *re)
{
    const Item *it = cp_item();
    if (!it || strcmp(it->user_id, broadcaster_id)) return;     /* another channel by now */
    cf_ensure();
    if (F.in.text[0]) return;
    osk_init(&F.in, OSK_LETTERS, text, CF_MAX_U16);
    if (!F.re.id[0]) F.re = *re;
}

/* a click on a message: the next text answers it; the same one again: it does not */
void cf_set_reply(const ChatReply *re)
{
    if (!cf_focus(0)) return;
    if (!strcmp(F.re.id, re->id)) memset(&F.re, 0, sizeof F.re);
    else F.re = *re;
    app_dirty();
}

int cf_tick(void) { return F.rect.w > 0 && slow_tick(); }

static int cp_prev(const char *s, int c)
{
    if (c <= 0) return 0;
    c--;
    while (c > 0 && ((unsigned char)s[c] & 0xC0) == 0x80) c--;
    return c;
}

static int cp_next(const char *s, int c)
{
    int n = (int)strlen(s);
    if (c >= n) return n;
    c++;
    while (c < n && ((unsigned char)s[c] & 0xC0) == 0x80) c++;
    return c;
}

static void cf_paste(void)
{
    if (!SDL_HasClipboardText()) return;
    char *c = SDL_GetClipboardText();
    if (!c) return;
    for (char *p = c; *p; p++)
        if (*p == '\r' || *p == '\n' || *p == '\t') *p = ' ';
    if (osk_text(&F.in, c) == OSK_CHANGED) app_dirty();
    SDL_free(c);
}

void cf_text(const char *utf8)
{
    if (!F.focused || !utf8) return;
    int eat = F.eat_ch;
    F.eat_ch = 0;
    if (eat && utf8[0] && !utf8[1] && (utf8[0] | 0x20) == (eat | 0x20)) return;   /* the T that focused it */
    if (osk_text(&F.in, utf8) == OSK_CHANGED) app_dirty();
}

int cf_key(const KeyEv *k)
{
    if (!F.focused) return 0;
    if (cp_field_mode() != CF_ACTIVE || !player_on_top()) { cf_blur(); return 0; }
    int move = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (k->act == KA_DOWN) F.eat_ch = 0;
    sug_refresh(&F.sug, &F.in, 0);
    int list = sug_shown(&F.sug);
    switch (k->code) {
    case K_PLAYPAUSE: case K_PLAY: case K_PAUSE: case K_STOP:
        return 0;                                   /* the keyboard's media keys stay the player's */
    case K_BACK:
        if (k->act != KA_DOWN) return 1;
        if (list) F.sug.closed = 1;
        else if (F.re.id[0]) memset(&F.re, 0, sizeof F.re);
        else cf_blur();
        app_dirty();
        return 1;
    case K_OK: case K_ENTER:
        if (k->act != KA_DOWN) return 1;
        if (list && F.sug.moved) sug_take(&F.sug, &F.in, F.sug.sel);
        else cf_submit();
        return 1;
    case K_UP: case K_DOWN:
        if (move && list) {
            /* the first arrow only says "this one" */
            if (F.sug.moved) F.sug.sel = (F.sug.sel + (k->code == K_UP ? list - 1 : 1)) % list;
            else if (k->code == K_UP) F.sug.sel = list - 1;
            F.sug.moved = 1;
            app_dirty();
        } else if (k->act == KA_DOWN && k->code == K_UP && !F.in.text[0] && last_text[0]) {
            osk_init(&F.in, OSK_LETTERS, last_text, CF_MAX_U16);
            sug_refresh(&F.sug, &F.in, 0);
            F.sug.closed = 1;                       /* the next Up is no choice in a list */
            app_dirty();
        }
        return 1;
    case K_DEL:
        if (osk_key(&F.in, k) != OSK_NONE) app_dirty();
        return 1;
    case K_LEFT: case K_RIGHT:
        if (move) {
            int c = k->code == K_LEFT ? cp_prev(F.in.text, F.in.cursor) : cp_next(F.in.text, F.in.cursor);
            if (c != F.in.cursor) { F.in.cursor = c; app_dirty(); }
        }
        return 1;
    case K_CHAR:
        if (k->ch == '\t') {
            if (k->act == KA_DOWN && list) sug_take(&F.sug, &F.in, F.sug.sel);
            return 1;
        }
        if (k->act == KA_DOWN && (k->ch == 'v' || k->ch == 'V') && (SDL_GetModState() & KMOD_CTRL)) cf_paste();
        return 1;
    default:
        return 1;                                   /* the text comes through cf_text; no shortcut fires */
    }
}

static int inside(Rectf r, float x, float y) { return r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

int cf_covers(float x, float y) { return inside(F.list, x, y); }

static int row_at(float y) { return F.row_h > 0 ? (int)((y - F.list.y - 6) / F.row_h) : -1; }

int cf_mouse(const SDL_Event *e)
{
    if (e->type == SDL_MOUSEMOTION && inside(F.list, (float)e->motion.x, (float)e->motion.y)) {
        int i = row_at((float)e->motion.y);
        if (i >= 0 && i < sug_shown(&F.sug) && i != F.sug.sel) { F.sug.sel = i; app_dirty(); }
        return 1;
    }
    if (e->type == SDL_MOUSEMOTION) {
        int h = cp_field_mode() == CF_ACTIVE && inside(F.rect, (float)e->motion.x, (float)e->motion.y);
        if (h != F.hover) { F.hover = h; app_dirty(); }
        return 0;
    }
    if (e->type == SDL_MOUSEBUTTONUP) {
        if (e->button.button != SDL_BUTTON_LEFT || !F.swallow_up) return 0;
        F.swallow_up = 0;
        return 1;
    }
    if (e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) return 0;
    float x = (float)e->button.x, y = (float)e->button.y;
    if (F.focused && inside(F.list, x, y)) {
        F.swallow_up = 1;
        sug_take(&F.sug, &F.in, row_at(y));
        return 1;
    }
    if (inside(F.re_line, x, y)) {
        F.swallow_up = 1;
        memset(&F.re, 0, sizeof F.re);
        app_dirty();
        return 1;
    }
    if (inside(F.rect, x, y) && cp_field_mode() != CF_NONE) {
        F.swallow_up = 1;
        if (cp_field_mode() != CF_ACTIVE) return 1;    /* greyed: nothing */
        cf_focus(0);
        if (inside(F.send, x, y)) cf_submit();
        return 1;
    }
    if (F.focused) {                                  /* a click beside it only leaves the field */
        cf_blur();
        F.swallow_up = 1;
        return 1;
    }
    return 0;
}

static TextStyle cf_style(void) { return text_style(13, FW_REGULAR); }

/* the line of the answered message, inside the field above the text */
static TextStyle re_style(void) { return text_style(FS_NOTE, FW_REGULAR); }
static float re_height(void)
{
    TextStyle ts = re_style();
    return F.re.id[0] ? text_line_height(&ts) + dp(4) : 0;
}

float cf_height(void)
{
    TextStyle fs = cf_style();
    float lh = text_line_height(&fs);
    return CF_GAP_TOP + dp(9) * 2 + (lh > dp(16) ? lh : dp(16)) + re_height() + CF_GAP_BOTTOM;
}

static void list_draw(Rectf r)
{
    sug_refresh(&F.sug, &F.in, 0);
    int n = F.focused ? sug_shown(&F.sug) : 0;
    F.list = rectf(0, 0, 0, 0);
    if (!n) return;
    TextStyle ts = cf_style(), ks = text_style(FS_SUB, FW_REGULAR);
    float rh = F.row_h = text_line_height(&ts) + dp(6), h = (float)n * rh + 12;
    F.list = rectf(r.x, r.y - 6 - h, r.w, h);
    gfx_tag("chat_suggest");
    gfx_rrect(F.list, 14, 0xFF1C1C24u);
    gfx_rrect_stroke(F.list, 14, 2, glass_tv(0.2f));
    for (int i = 0; i < n; i++) {
        Rectf q = rectf(r.x + 6, F.list.y + 6 + (float)i * rh, r.w - 12, rh);
        int sel = i == F.sug.sel, lit = sel && F.sug.moved;
        if (sel) gfx_rrect(q, 10, lit ? TV.c.ink | 0xFF000000u : 0x1FFFFFFFu);
        Argb ink = lit ? TV.c.background : TV.c.text;
        sug_picture(&F.sug.v[i], rectf(q.x + 6, q.y + 5, 56, rh - 10), ink);
        float kw = sel && !lit ? text_measure("Tab", &ks, NULL).w + 24 : 12;
        TextBox b = { q.w - 72 - kw, 1, TXT_LEFT };
        text_draw(F.sug.v[i].word, &ts, &b, q.x + 72, q.y + dp(3), ink);
        if (sel && !lit)
            text_draw("Tab", &ks, NULL, q.x + q.w - kw + 12, q.y + (rh - text_line_height(&ks)) / 2, TV.c.textMuted);
    }
    gfx_tag(NULL);
}

/* area: the panel's inner width at its foot (x, w), y = the top of the reserved cf_height() */
void cf_draw(Rectf area, int mode, const char *channel)
{
    if (mode == CF_NONE) { F.rect = F.send = F.list = F.re_line = rectf(0, 0, 0, 0); return; }
    cf_ensure();
    float h = cf_height() - CF_GAP_TOP - CF_GAP_BOTTOM, reh = re_height();
    Rectf r = rectf(area.x, area.y + CF_GAP_TOP, area.w, h);
    F.rect = r;
    float radius = rad(24) < h / 2 ? rad(24) : h / 2;
    int active = mode == CF_ACTIVE, focused = F.focused && active;
    gfx_tag("chat_field");
    if (focused) {
        gfx_rrect(r, radius, argb_fade(TV.c.ink, 0.12f));
        gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(TV.c.ink, 0.5f));
    } else if (F.hover && active) {
        gfx_rrect(r, radius, argb_fade(TV.c.ink, 0.08f));
        gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(TV.c.ink, 0.32f));
    } else {
        w_glass(r, radius, 1);
    }
    if (!active) gfx_push_alpha(0.5f);
    TextStyle fs = cf_style();
    float lh = text_line_height(&fs), ic = dp(14);
    float tx = r.x + dp(14), ty = r.y + reh + (h - reh - lh) / 2;
    float sx = r.x + r.w - dp(12) - ic;
    F.send = active ? rectf(sx - dp(6), r.y + reh, r.x + r.w - (sx - dp(6)), h - reh) : rectf(0, 0, 0, 0);
    F.re_line = rectf(0, 0, 0, 0);
    if (reh > 0) {
        char line[420];
        TextStyle rs = re_style();
        F.re_line = rectf(r.x, r.y, r.w, reh + dp(4));
        reply_text(&F.re, line, sizeof line);
        TextBox rb = { sx - dp(6) - tx, 1, TXT_LEFT };
        text_draw(line, &rs, &rb, tx, r.y + dp(6), TV.c.textMuted);
        text_draw("\xC3\x97", &fs, NULL, sx + 6, r.y + dp(4), TV.c.textMuted);
    }
    float tw = sx - dp(8) - tx;
    if (!F.in.text[0]) {
        char hint[200];
        if (!active) snprintf(hint, sizeof hint, "%s", tr(S_webos_chat_field_signed_out));
        else if (!slow_hint(hint, sizeof hint)) TRF(hint, sizeof hint, S_webos_chat_field_hint, TA_S(channel ? channel : ""));
        TextBox b = { tw, 1, TXT_LEFT };
        text_draw(hint, &fs, &b, tx, ty, TV.c.textMuted);
    }
    /* the text, scrolled so the caret stays inside (search.c) */
    float cx = text_caret_x(F.in.text, F.in.cursor, &fs);
    float off = cx > tw - dp(2) ? cx - (tw - dp(2)) : 0;
    gfx_push_clip(rectf(tx, ty - dp(2), tw, lh + dp(4)));
    if (F.in.text[0]) text_draw(F.in.text, &fs, NULL, tx - off, ty, TV.c.text);
    if (focused) gfx_fill(rectf(tx - off + cx, ty, dp(1), lh), TV.c.text);
    gfx_pop_clip();
    icon_draw(IC_send_message, sx, r.y + reh + (h - reh - ic) / 2, ic, F.in.text[0] && active ? TV.c.text : TV.c.textMuted);
    if (!active) gfx_pop_alpha();
    gfx_tag(NULL);
    list_draw(r);
}

int cf_text_len(void) { return F.ready ? (int)strlen(F.in.text) : 0; }

#else  /* the TV and Android: no field */
int cf_focused(void) { return 0; }
void cf_blur(void) {}
int cf_focus(int eat_ch) { (void)eat_ch; return 0; }
void cf_reset(void) {}
void cf_text(const char *utf8) { (void)utf8; }
int cf_key(const KeyEv *k) { (void)k; return 0; }
int cf_mouse(const SDL_Event *e) { (void)e; return 0; }
float cf_height(void) { return 0; }
void cf_draw(Rectf area, int mode, const char *channel) { (void)area; (void)mode; (void)channel; }
int cf_text_len(void) { return 0; }
int cf_tick(void) { return 0; }
static void cf_give_back(const char *id, const char *text, const ChatReply *re) { (void)id; (void)text; (void)re; }
void cf_set_reply(const ChatReply *re) { (void)re; }
int cf_covers(float x, float y) { (void)x; (void)y; return 0; }
int cf_suggestions(void) { return 0; }
int cf_reply(void) { return 0; }
#endif
