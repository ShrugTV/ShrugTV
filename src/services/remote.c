/*
 * The phone as a remote (companion.md 5.2, companion-9): the WebSocket messages "key", "text" and "cmd" of the
 * unchanged companion page, port of CompanionServer.Session.handle and KeyInjector.kt.
 *  - "key": one of the 14 names of KeyInjector.KEYS becomes a press (DOWN, UP, CLICK at once) of ShrugTV's own
 *    screen; "del" is the delete key, never Back; unknown names are ignored; nothing happens while the app is not in
 *    front (Android: no resumed activity).
 *  - "text": up to 200 UTF-16 units for the focused text field (the top screen's text()).
 *  - "cmd": the hub commands of HubCommandRouter.NAMES; the payload is a JSON string (missing or null = "", a number
 *    or boolean as its text, an object or array drops the message).
 *  - "cmd" chat_message goes out in the user's name, so only a paired phone may send one,
 *    whatever the PIN switch says for the rest of the page, and only with pref_companion_chat. It carries the page's
 *    number "n" and is always answered: "chat_sent" {"n","ok"[,"code","text"]}, code "pair" and "off" from here, the
 *    rest from chatsend.c (chat_panel_send).
 * The handlers run on the httpd thread; the key layer queues to the main thread, the foreground check runs there.
 */
#include "app.h"
#include "events.h"
#include "keys.h"
#include "reg.h"
#include "chatpanel.h"
#include "hub.h"
#include "httpd.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "utf.h"
#include "log.h"
#ifdef SHRUG_DESKTOP
#include "scr.h"
#include "testdrive.h"
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "Companion"
#define MAX_TEXT 200                /* CompanionServer.MAX_TEXT */

/* KeyInjector.KEYS */
static const struct { const char *name; KeyCode code; } KEYS[] = {
    { "up", K_UP }, { "down", K_DOWN }, { "left", K_LEFT }, { "right", K_RIGHT },
    { "ok", K_OK }, { "back", K_BACK }, { "menu", K_MENU }, { "play_pause", K_PLAYPAUSE },
    { "ff", K_FF }, { "rw", K_RW }, { "info", K_INFO }, { "captions", K_CAPTIONS },
    { "del", K_DEL }, { "enter", K_ENTER }
};

/* HubCommandRouter.NAMES */
static const char *const CMD_NAMES[] = {
    "play_pause", "play", "pause", "live", "next", "previous", "close", "watch", "quality",
    "chat", "chat_layout", "volume", "chat_message", "notify", "replay", "audio_only"
};

KeyCode remote_key_code(const char *name)
{
    if (!name) return K_NONE;
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++)
        if (!strcmp(KEYS[i].name, name)) return KEYS[i].code;
    return K_NONE;
}

/* Gson JsonElement.getAsString: 0 = ok, -1 = it throws (object, array of size != 1, null) */
static int g_str(const Sj *v, const char **out)
{
    if (!v) return -1;
    switch (v->type) {
    case SJ_STR: *out = v->str ? v->str : ""; return 0;
    case SJ_NUM: *out = v->str ? v->str : "0"; return 0;
    case SJ_BOOL: *out = v->num ? "true" : "false"; return 0;
    case SJ_ARR: return sj_len(v) == 1 ? g_str(sj_at(v, 0), out) : -1;
    default: return -1;
    }
}

/* ---- main thread: the press or the text, only while ShrugTV is in front ---- */

static void press_main(void *ud)
{
    KeyCode c = (KeyCode)(intptr_t)ud;
    if (!app_foreground()) return;
    keys_inject(c, KS_COMPANION);
    app_emit(EV_REMOTE_KEY, (int)c, NULL, NULL);
}

static void text_main(void *ud)
{
    char *t = ud;
    if (app_foreground()) {
        keys_inject_text(t, KS_COMPANION);
        app_emit(EV_REMOTE_TEXT, 0, t, free);   /* informational: the text itself goes to the top screen's text() */
        return;
    }
    free(t);
}

/* KeyInjector.press: 0 = a known name */
int remote_press(const char *name)
{
    KeyCode c = remote_key_code(name);
    if (c == K_NONE) return -1;
    app_post(press_main, (void *)(intptr_t)c);
    return 0;
}

/* KeyInjector.typeText after text.take(MAX_TEXT); empty text is ignored */
void remote_type(const char *utf8)
{
    if (!utf8 || !*utf8) return;
    char *t = malloc(strlen(utf8) + 1);
    if (!t) return;
    strcpy(t, utf8);
    utf8_truncate_u16(t, MAX_TEXT);
    app_post(text_main, t);
}

/* ---- the message handlers (httpd thread) ---- */

REGISTER_WS("key", remote_ws_key);
void remote_ws_key(struct WsConn *conn_, const struct Sj *msg_)
{
    (void)conn_;
    const char *k;
    if (!msg_ || g_str(sj_get(msg_, "k"), &k) != 0) return;     /* o.get("k")?.asString */
    remote_press(k);
}

REGISTER_WS("text", remote_ws_text);
void remote_ws_text(struct WsConn *conn_, const struct Sj *msg_)
{
    (void)conn_;
    const char *s;
    if (!msg_ || g_str(sj_get(msg_, "s"), &s) != 0) return;
    remote_type(s);
}

typedef struct { unsigned ws; int no; char text[]; } ChatMsgIn;

static void chat_main(void *ud)
{
    ChatMsgIn *m = ud;
    chat_panel_send(m->text, m->ws, m->no);
    free(m);
}

static void chat_message(struct WsConn *conn, int no, const char *text)
{
    const char *code = !pref_bool(PREF_pref_companion_chat) ? "off" : !ws_device(conn)[0] ? "pair" : NULL;
    if (code) {
        char d[64];
        snprintf(d, sizeof d, "{\"n\":%d,\"ok\":false,\"code\":\"%s\"}", no, code);
        LOGI(TAG, "chat message from the phone refused: %s", code);
        ws_send(conn, "chat_sent", d);
        return;
    }
    ChatMsgIn *m = malloc(sizeof *m + strlen(text) + 1);
    if (!m) return;
    m->ws = ws_id(conn);
    m->no = no;
    strcpy(m->text, text);
    app_post(chat_main, m);
}

REGISTER_WS("cmd", remote_ws_cmd);
void remote_ws_cmd(struct WsConn *conn_, const struct Sj *msg_)
{
    const char *name, *payload = "";
    if (!msg_ || g_str(sj_get(msg_, "name"), &name) != 0) return;
    int known = 0;
    for (size_t i = 0; i < sizeof CMD_NAMES / sizeof *CMD_NAMES; i++) known |= !strcmp(name, CMD_NAMES[i]);
    if (!known) return;
    const Sj *p = sj_get(msg_, "payload");
    if (p && p->type != SJ_NULL && g_str(p, &payload) != 0) {
        LOGD(TAG, "message: payload of %s is not a string", name);
        return;
    }
    if (!strcmp(name, "chat_message")) {
        chat_message(conn_, (int)sj_ll(msg_, "n", 0), payload);
        return;
    }
    hub_dispatch(name, payload);
}

#ifdef SHRUG_DESKTOP
/* ---- testdrive: a phone message without the network, and a screen that records what arrives ---- */

/* phone <json>: handled as if it came over the WebSocket ({"t":"key","k":"del"}) */
REGISTER_TD("phone", td_phone);
int td_phone(const char *td_args_)
{
    char *argv[2], buf[2048];
    if (td_args(td_args_ ? td_args_ : "", argv, 2, buf, sizeof buf) < 1) return 1;
    Sj *o = sj_parse(argv[0]);
    if (!o || o->type != SJ_OBJ) { sj_free(o); return 1; }
    const char *t = sj_str(o, "t");
    if (!strcmp(t, "key")) remote_ws_key(NULL, o);
    else if (!strcmp(t, "text")) remote_ws_text(NULL, o);
    else if (!strcmp(t, "cmd")) remote_ws_cmd(NULL, o);
    sj_free(o);
    return 0;
}

typedef struct { int n; } ProbeSt;
static int probe_keys[K__N], probe_texts, probe_u16;

static void probe_enter(Screen *s, const void *arg)
{
    (void)s; (void)arg;
    memset(probe_keys, 0, sizeof probe_keys);
    probe_texts = probe_u16 = 0;
}

static int probe_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if (k->act != KA_DOWN || k->src != KS_COMPANION) return 1;
    probe_keys[k->code]++;
    char m[40];
    snprintf(m, sizeof m, "probe_%s", key_name(k->code));
    td_metric(m, probe_keys[k->code]);
    if (k->code == K_BACK) nav_pop();
    return 1;
}

static void probe_text(Screen *s, const char *utf8)
{
    (void)s;
    probe_texts++;
    probe_u16 += utf16_len(utf8, -1);
    td_metric("probe_texts", probe_texts);
    td_metric("probe_text_u16", probe_u16);
}

static void probe_draw(Screen *s) { (void)s; }

static const ScreenDef probe_def = { "dev_remote_probe", sizeof(ProbeSt), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
                                     probe_enter, NULL, NULL, NULL, probe_key, probe_text, NULL, probe_draw,
                                     NULL, NULL };

/* remote_probe: pushes a screen that counts the phone's keys (metrics probe_<key>) and text (probe_text_u16) */
REGISTER_TD("remote_probe", td_remote_probe);
int td_remote_probe(const char *td_args_)
{
    (void)td_args_;
    nav_push(&probe_def, NULL);
    return 0;
}
#endif
