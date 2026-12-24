/* LINK: utf.c unicode_tables.c */
/* Tests for src/services/remote.c (P16, companion-9): the WebSocket messages "key", "text" and "cmd" of the phone page
 * as CompanionServer.Session.handle and KeyInjector.kt treat them: the 14 key names (del is not Back, play_pause is
 * the page's name), Gson's asString for "k"/"s"/"name"/"payload", the 200-unit text cut, nothing while the app is in
 * the background, the command list; a chat message only from a paired phone and never without an answer.
 * python tools/build.py test --pkg P16 --only test_remote */
#define SDL_MAIN_HANDLED
#include "app.h"
#include "chatpanel.h"
#include "events.h"
#include "httpd.h"
#include "keys.h"
#include "scr.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct WsConn;
void remote_ws_key(struct WsConn *c, const struct Sj *m);
void remote_ws_text(struct WsConn *c, const struct Sj *m);
void remote_ws_cmd(struct WsConn *c, const struct Sj *m);
KeyCode remote_key_code(const char *name);

/* ---- fakes ---- */
static int fk_fg = 1, fk_chat = 1;
static KeyCode fk_keys[32];
static KeySource fk_srcs[32];
static int fk_n_keys, fk_ev_keys, fk_ev_texts;
static char fk_text[2048];
static int fk_n_texts;
static char fk_cmd[64], fk_payload[2048];
static int fk_n_cmds;
static const char *fk_device = "";
static char fk_answer[256], fk_chat_text[2048];
static int fk_n_answers, fk_n_chats, fk_chat_no;
static unsigned fk_chat_ws;

void app_post(void (*fn)(void *ud), void *ud) { fn(ud); }   /* the main thread runs it at once */
int app_foreground(void) { return fk_fg; }
void keys_inject(KeyCode c, KeySource src) { fk_srcs[fk_n_keys] = src; fk_keys[fk_n_keys++] = c; }
void keys_inject_text(const char *utf8, KeySource src)
{
    (void)src;
    snprintf(fk_text, sizeof fk_text, "%s", utf8);
    fk_n_texts++;
}
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    (void)a;
    if (ev == EV_REMOTE_KEY) fk_ev_keys++;
    if (ev == EV_REMOTE_TEXT) fk_ev_texts++;
    if (free_fn) free_fn(data);
}
void hub_dispatch(const char *name, const char *payload)
{
    snprintf(fk_cmd, sizeof fk_cmd, "%s", name);
    snprintf(fk_payload, sizeof fk_payload, "%s", payload);
    fk_n_cmds++;
}
int pref_bool(PrefId id) { return id == PREF_pref_companion_chat ? fk_chat : 0; }
const char *ws_device(const WsConn *c) { (void)c; return fk_device; }
unsigned ws_id(const WsConn *c) { (void)c; return 77; }
int ws_send(WsConn *c, const char *type, const char *json)
{
    (void)c;
    snprintf(fk_answer, sizeof fk_answer, "%s %s", type, json);
    fk_n_answers++;
    return 0;
}
void chat_panel_send(const char *text, unsigned ws, int no)
{
    snprintf(fk_chat_text, sizeof fk_chat_text, "%s", text);
    fk_chat_ws = ws;
    fk_chat_no = no;
    fk_n_chats++;
}
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
void td_metric(const char *name, double v) { (void)name; (void)v; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }
Screen *nav_push(const ScreenDef *d, const void *arg) { (void)d; (void)arg; return NULL; }
void nav_pop(void) { }
const char *key_name(KeyCode c) { (void)c; return "x"; }

/* ---- helpers ---- */
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void msg(void (*fn)(struct WsConn *, const struct Sj *), const char *json)
{
    Sj *o = sj_parse(json);
    if (!o) { printf("bad json in test: %s\n", json); fails++; return; }
    fn(NULL, o);
    sj_free(o);
}

static void keys(void)
{
    static const struct { const char *n; KeyCode c; } want[] = {
        { "up", K_UP }, { "down", K_DOWN }, { "left", K_LEFT }, { "right", K_RIGHT }, { "ok", K_OK },
        { "back", K_BACK }, { "menu", K_MENU }, { "play_pause", K_PLAYPAUSE }, { "ff", K_FF }, { "rw", K_RW },
        { "info", K_INFO }, { "captions", K_CAPTIONS }, { "del", K_DEL }, { "enter", K_ENTER }
    };
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) CHECK(remote_key_code(want[i].n) == want[i].c);
    /* the key layer's own names that the page never sends are not accepted */
    CHECK(remote_key_code("playpause") == K_NONE);
    CHECK(remote_key_code("red") == K_NONE);
    CHECK(remote_key_code("1") == K_NONE);
    CHECK(remote_key_code("OK") == K_NONE);
    CHECK(remote_key_code(NULL) == K_NONE);

    fk_n_keys = 0;
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":\"del\"}");
    CHECK(fk_n_keys == 1 && fk_keys[0] == K_DEL && fk_keys[0] != K_BACK && fk_srcs[0] == KS_COMPANION);
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":\"back\"}");
    CHECK(fk_n_keys == 2 && fk_keys[1] == K_BACK);
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":\"play_pause\"}");
    CHECK(fk_n_keys == 3 && fk_keys[2] == K_PLAYPAUSE);
    CHECK(fk_ev_keys == 3);
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":\"jump\"}");                 /* unknown: ignored */
    msg(remote_ws_key, "{\"t\":\"key\"}");
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":null}");
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":{\"x\":1}}");               /* asString throws: ignored */
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":[\"ok\"]}");                /* one-element array: "ok" */
    CHECK(fk_n_keys == 4 && fk_keys[3] == K_OK);
    /* in the background nothing is pressed (no resumed activity) */
    fk_fg = 0;
    msg(remote_ws_key, "{\"t\":\"key\",\"k\":\"ok\"}");
    CHECK(fk_n_keys == 4);
    fk_fg = 1;
}

static void text(void)
{
    fk_n_texts = 0;
    msg(remote_ws_text, "{\"t\":\"text\",\"s\":\"Gr\xC3\xBC\xC3\x9F" "e \xF0\x9F\x8E\x89\"}");
    CHECK(fk_n_texts == 1 && !strcmp(fk_text, "Gr\xC3\xBC\xC3\x9F" "e \xF0\x9F\x8E\x89") && fk_ev_texts == 1);
    msg(remote_ws_text, "{\"t\":\"text\",\"s\":\"\"}");                  /* empty: ignored */
    msg(remote_ws_text, "{\"t\":\"text\"}");
    CHECK(fk_n_texts == 1);
    msg(remote_ws_text, "{\"t\":\"text\",\"s\":12.50}");                 /* a number as its text */
    CHECK(fk_n_texts == 2 && !strcmp(fk_text, "12.50"));
    /* cut to 200 UTF-16 units, an emoji pair is never split */
    char big[1200] = "{\"t\":\"text\",\"s\":\"";
    for (int i = 0; i < 199; i++) strcat(big, "a");
    strcat(big, "\xF0\x9F\x98\x80zz\"}");
    msg(remote_ws_text, big);
    CHECK(fk_n_texts == 3 && utf16_len(fk_text, -1) == 199 && strlen(fk_text) == 199);
    char big2[1200] = "{\"t\":\"text\",\"s\":\"";
    for (int i = 0; i < 300; i++) strcat(big2, "b");
    strcat(big2, "\"}");
    msg(remote_ws_text, big2);
    CHECK(fk_n_texts == 4 && strlen(fk_text) == 200);
    fk_fg = 0;
    msg(remote_ws_text, "{\"t\":\"text\",\"s\":\"x\"}");
    CHECK(fk_n_texts == 4);
    fk_fg = 1;
}

static void cmds(void)
{
    fk_n_cmds = 0;
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"volume\",\"payload\":\"55\"}");
    CHECK(fk_n_cmds == 1 && !strcmp(fk_cmd, "volume") && !strcmp(fk_payload, "55"));
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"live\"}");             /* missing payload = "" */
    CHECK(fk_n_cmds == 2 && !strcmp(fk_cmd, "live") && !fk_payload[0]);
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"close\",\"payload\":null}");
    CHECK(fk_n_cmds == 3 && !fk_payload[0]);
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"volume\",\"payload\":40}");
    CHECK(fk_n_cmds == 4 && !strcmp(fk_payload, "40"));
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"watch\",\"payload\":\"{\\\"vod_id\\\":5}\"}");
    CHECK(fk_n_cmds == 5 && !strcmp(fk_payload, "{\"vod_id\":5}"));
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"watch\",\"payload\":{\"vod_id\":5}}");   /* object: dropped */
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"key\",\"payload\":\"ok\"}");            /* not a command */
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"watchVod\",\"payload\":\"1\"}");
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"payload\":\"1\"}");
    CHECK(fk_n_cmds == 5);
}

/*: in the user's name, so only from a paired phone; every message has an answer */
static void chat(void)
{
    static const char HI[] = "{\"t\":\"cmd\",\"name\":\"chat_message\",\"payload\":\"hi\",\"n\":4}";
    fk_n_cmds = 0;
    fk_device = "";                                                      /* the page is open without a pairing */
    msg(remote_ws_cmd, HI);
    CHECK(fk_n_chats == 0 && fk_n_answers == 1);
    CHECK(!strcmp(fk_answer, "chat_sent {\"n\":4,\"ok\":false,\"code\":\"pair\"}"));
    fk_device = "0123456789ab";                                          /* a remembered phone */
    msg(remote_ws_cmd, HI);
    CHECK(fk_n_chats == 1 && !strcmp(fk_chat_text, "hi") && fk_chat_ws == 77 && fk_chat_no == 4 && fk_n_answers == 1);
    fk_device = "session";                                               /* paired just now, not remembered */
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"chat_message\",\"payload\":\"no number\"}");
    CHECK(fk_n_chats == 2 && fk_chat_no == 0);
    fk_chat = 0;                                                         /* pref_companion_chat off */
    msg(remote_ws_cmd, HI);
    CHECK(fk_n_chats == 2 && fk_n_answers == 2);
    CHECK(!strcmp(fk_answer, "chat_sent {\"n\":4,\"ok\":false,\"code\":\"off\"}"));
    CHECK(fk_n_cmds == 0);                                               /* never through the hub, which cannot answer */
    msg(remote_ws_cmd, "{\"t\":\"cmd\",\"name\":\"chat\",\"payload\":\"OFF\"}");     /* other commands still pass */
    CHECK(fk_n_cmds == 1);
    fk_chat = 1;
}

int main(void)
{
    keys();
    text();
    cmds();
    chat();
    printf("test_remote: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
