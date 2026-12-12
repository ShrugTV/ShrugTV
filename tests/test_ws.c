/* LINK: httpd.c pairing.c static.c companion_assets_gen.c crypto.c jw.c utf.c unicode_tables.c */
/* Tests for src/companion/ws.c (P15): the RFC 6455 accept key and frame codec, and the WebSocket cases of Android's
 * CompanionServerTest on a real port of 127.0.0.1 (state to a paired phone, 1008 for others and for a foreign origin,
 * ends when unpaired, wrong types keep it open, alive sign of life, pings outlive the read timeout, stopping ends the
 * socket), plus REGISTER_WS dispatch, the 10/s rate limit, the 2 000-unit cut, ws_send_to/ws_broadcast/ws_close_id.
 * python tools/build.py test --pkg P15 --only test_ws */
#include "fixtures/P15/client.h"

/* A free port: Windows lets nothing else bind over it (SO_EXCLUSIVEADDRUSE), so the first one that starts is ours. */
static int PORT;
static void start_server(void)
{
    for (PORT = 28785; PORT < 28805; PORT++)
        if (httpd_start(PORT) == 0) return;
    printf("no free port");
    exit(1);
}

void httpd__set_timing(unsigned idle, unsigned ping, unsigned pong, unsigned defer);
int  ws__accept_value(const char *key, char *out, size_t n);
unsigned char *ws__frame(int opcode, const void *payload, size_t n, size_t *len);
long ws__parse(unsigned char *b, size_t n, int *fin, int *opcode, unsigned char **payload, size_t *plen);

/* ---- handlers of other packages, as REGISTER_WS would list them ---- */

static volatile unsigned last_id;
static volatile int opens, closes, keys, texts;
static char last_key[256], last_text[4096];

static void on_open(WsConn *c, const Sj *msg)
{
    (void)msg;
    opens++;
    last_id = ws_id(c);
    ws_send(c, "state", "{\"status\":\"idle\"}");
}
static void on_close(WsConn *c, const Sj *msg) { (void)c; CHECK(msg == NULL); closes++; }
static void on_key(WsConn *c, const Sj *msg)
{
    (void)c;
    keys++;
    snprintf(last_key, sizeof last_key, "%s", sj_str(msg, "k"));   /* "" for a key that is not a string */
}
static void on_text(WsConn *c, const Sj *msg)
{
    texts++;
    snprintf(last_text, sizeof last_text, "%s", sj_str(msg, "s"));
    snprintf(last_key, sizeof last_key, "%s", ws_device(c));
}

const RegWs reg_ws[] = {
    { "_open", on_open }, { "_close", on_close }, { "key", on_key }, { "text", on_text }, { NULL, NULL }
};
const int reg_n_ws = 4;
const RegHttp reg_http[] = { { NULL, NULL, 0, NULL } };
const int reg_n_http = 0;

static char cookie_[256];
static const char *paired_cookie(void)
{
    char tok[33], pin[7], path[64], v[512];
    pairing__new_offer(tok, pin);
    snprintf(path, sizeof path, "/p/%s", tok);
    Res r;
    get(PORT, path, "", &r);
    hdr_of(&r, "Set-Cookie", v, sizeof v);
    res_free(&r);
    char *semi = strchr(v, ';');
    if (semi) *semi = 0;
    snprintf(cookie_, sizeof cookie_, "Cookie: %s\r\n", v);
    return cookie_;
}

static void codec(void)
{
    char acc[64];
    CHECKI(ws__accept_value("dGhlIHNhbXBsZSBub25jZQ==", acc, sizeof acc), 0);
    CHECKS(acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");               /* RFC 6455 1.3 */
    size_t len;
    unsigned char *f = ws__frame(1, "Hello", 5, &len);
    CHECKI((long long)len, 7);
    CHECK(f[0] == 0x81 && f[1] == 5 && !memcmp(f + 2, "Hello", 5));
    free(f);
    char big[300];
    memset(big, 'x', sizeof big);
    f = ws__frame(1, big, sizeof big, &len);
    CHECK(len == 304 && f[1] == 126 && f[2] == 1 && f[3] == 44);
    free(f);
    char *huge = calloc(1, 70000);
    f = ws__frame(2, huge, 70000, &len);
    CHECK(len == 70010 && f[1] == 127 && f[7] == 1 && f[8] == 0x11 && f[9] == 0x70);
    free(f);
    free(huge);
    /* RFC 6455 5.7: a masked "Hello" from a client */
    unsigned char m[] = { 0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58 };
    int fin, op;
    unsigned char *p;
    size_t pl;
    CHECKI(ws__parse(m, sizeof m, &fin, &op, &p, &pl), (long)sizeof m);
    CHECK(fin && op == 1 && pl == 5 && !memcmp(p, "Hello", 5));
    unsigned char part[] = { 0x01, 0x03, 'H', 'e', 'l' };      /* unmasked first fragment */
    CHECKI(ws__parse(part, sizeof part, &fin, &op, &p, &pl), 5);
    CHECK(!fin && op == 1 && pl == 3);
    CHECKI(ws__parse(m, 6, &fin, &op, &p, &pl), 0);            /* incomplete */
    unsigned char toobig[] = { 0x81, 0xFF, 0, 0, 0, 0, 0, 1, 0, 0 };
    CHECKI(ws__parse(toobig, sizeof toobig, &fin, &op, &p, &pl), -2);
    unsigned char badctl[] = { 0x09, 0x00 };                   /* fragmented ping */
    CHECKI(ws__parse(badctl, sizeof badctl, &fin, &op, &p, &pl), -1);
    unsigned char rsv[] = { 0xC1, 0x00 };
    CHECKI(ws__parse(rsv, sizeof rsv, &fin, &op, &p, &pl), -1);
}

static Wsc w, w2;

static void paired_and_refused(void)
{
    set_pref(PREF_pref_companion_require_pin, 1);
    /* `websocket sends the state to a paired phone and closes for others` */
    const char *ck = paired_cookie();
    char msg[4096];
    int o0 = opens;
    CHECKI(ws_open(&w, PORT, ck), 0);
    CHECK(ws_wait_text(&w, "\"t\":\"state\"", msg, sizeof msg));
    CHECKS(msg, "{\"t\":\"state\",\"d\":{\"status\":\"idle\"}}");
    CHECKI(opens, o0 + 1);
    ws_send_raw(&w, 8, "\x03\xe8", 2, 1);                      /* close 1000 */
    CHECKI(ws_next(&w, msg, sizeof msg), 8);
    CHECKI(w.code, 1000);
    ws_end(&w);
    Sleep(100);
    CHECKI(closes, opens);

    CHECKI(ws_open(&w, PORT, ""), 0);
    CHECKI(ws_next(&w, msg, sizeof msg), 8);
    CHECKI(w.code, 1008);
    CHECKS(msg + 2, "not paired");
    ws_end(&w);

    /* `websocket refuses a foreign origin and takes the own one` */
    char extra[512];
    snprintf(extra, sizeof extra, "%sOrigin: http://evil.example\r\n", ck);
    CHECKI(ws_open(&w, PORT, extra), 0);
    CHECKI(ws_next(&w, msg, sizeof msg), 8);
    CHECKI(w.code, 1008);
    ws_end(&w);
    snprintf(extra, sizeof extra, "%sOrigin: http://127.0.0.1:%d\r\n", ck, PORT);
    CHECKI(ws_open(&w, PORT, extra), 0);
    CHECKI(ws_next(&w, msg, sizeof msg), 1);
    ws_end(&w);
    CHECKI(ws_open(&w, PORT, ck), 0);                          /* not a browser: no Origin */
    CHECKI(ws_next(&w, msg, sizeof msg), 1);
    ws_end(&w);

    /* `an open websocket ends when the phone is no longer paired` */
    CHECKI(ws_open(&w, PORT, ck), 0);
    CHECKI(ws_next(&w, msg, sizeof msg), 1);
    pairing__disconnect_all();
    pairing__device_clear();
    ws_text(&w, "{\"t\":\"key\",\"k\":\"up\"}");
    int k0 = keys;
    int got;
    while ((got = ws_next(&w, msg, sizeof msg)) == 1 || got == 9) { }
    CHECKI(got, 8);
    CHECKI(w.code, 1008);
    CHECKI(keys, k0);                                           /* the key of an unpaired phone did nothing */
    ws_end(&w);
}

static void messages(void)
{
    set_pref(PREF_pref_companion_require_pin, 0);
    char msg[4096];
    CHECKI(ws_open(&w, PORT, ""), 0);
    CHECKI(ws_next(&w, msg, sizeof msg), 1);
    /* `wrong types in websocket messages do not end the connection` */
    int k0 = keys;
    ws_text(&w, "{\"t\":[\"x\"],\"k\":5}");
    ws_text(&w, "{\"t\":\"key\",\"k\":{\"a\":1}}");
    ws_text(&w, "{\"t\":\"text\",\"s\":{\"a\":1}}");
    ws_text(&w, "{\"t\":\"chat\",\"on\":\"maybe\"}");
    ws_text(&w, "not json");
    ws_text(&w, "[1,2]");
    ws_text(&w, "{\"t\":\"_open\"}");                          /* pseudo types never come from the phone */
    Sleep(300);
    CHECKI(keys, k0 + 1);
    CHECKS(last_key, "");
    CHECKI(opens, opens);
    set_timeout(w.s, 1500);
    CHECKI(ws_next(&w, msg, sizeof msg), -1);                   /* nothing, and still open after 1.5 s */
    set_timeout(w.s, 5000);
    Sleep(1100);                                                /* a fresh rate window */
    ws_text(&w, "{\"t\":\"key\",\"k\":\"left\"}");
    Sleep(200);
    CHECKS(last_key, "left");
    CHECKI(keys, k0 + 2);

    /* 10 messages per second, more are dropped */
    Sleep(1100);
    k0 = keys;
    for (int i = 0; i < 15; i++) ws_text(&w, "{\"t\":\"key\",\"k\":\"down\"}");
    Sleep(300);
    CHECKI(keys, k0 + 10);

    /* a fragmented message, cut to 2 000 UTF-16 units before parsing: an over-long one is broken JSON then */
    Sleep(1100);
    int t0 = texts;
    ws_send_raw(&w, 1, "{\"t\":\"te", 8, 0);
    ws_send_raw(&w, 0, "xt\",\"s\":\"ab\xC3\xA4\"}", 16, 1);
    Sleep(200);
    CHECKI(texts, t0 + 1);
    CHECKS(last_text, "ab\xC3\xA4");
    CHECKS(last_key, "");                                        /* ws_device: not paired, PIN off */
    char *longmsg = malloc(3000);
    snprintf(longmsg, 3000, "{\"t\":\"text\",\"s\":\"");
    size_t at = strlen(longmsg);
    while (at < 2100) longmsg[at++] = 'x';
    memcpy(longmsg + at, "\"}", 3);
    ws_text(&w, longmsg);
    longmsg[1980] = 0;
    strcat(longmsg, "\"}");                                      /* 1 982 units: parsed */
    ws_text(&w, longmsg);
    free(longmsg);
    Sleep(200);
    CHECKI(texts, t0 + 2);

    /* sends from other threads */
    unsigned id = last_id;
    CHECKI(ws_send_to(id, "settings", "{\"key\":\"pref_skin\"}"), 0);
    CHECK(ws_wait_text(&w, "settings", msg, sizeof msg));
    CHECKS(msg, "{\"t\":\"settings\",\"d\":{\"key\":\"pref_skin\"}}");
    CHECKI(ws_send_to(999999, "x", "{}"), -1);
    CHECKI(ws_send_to(0, "x", "{}"), -1);
    CHECKI(ws_open(&w2, PORT, ""), 0);
    CHECKI(ws_next(&w2, msg, sizeof msg), 1);
    unsigned id2 = last_id;
    CHECK(id2 > id);
    ws_broadcast("event", "{\"event_type\":\"raid\"}");
    CHECK(ws_wait_text(&w, "\"t\":\"event\"", NULL, 0));
    CHECK(ws_wait_text(&w2, "\"t\":\"event\"", NULL, 0));
    ws_close_id(id2, 1008, "not paired");
    CHECKI(ws_next(&w2, msg, sizeof msg), 8);
    CHECKI(w2.code, 1008);
    ws_end(&w2);
    Sleep(200);
    CHECKI(ws_send_to(id2, "x", "{}"), -1);                     /* closed ids are never reused */

    /* a frame over 64 000 bytes ends it with 1009 */
    char *huge = malloc(65000);
    memset(huge, ' ', 65000);
    ws_send_raw(&w, 1, huge, 65000, 1);
    free(huge);
    int got;
    while ((got = ws_next(&w, msg, sizeof msg)) == 1 || got == 9) { }
    CHECKI(got, 8);
    CHECKI(w.code, 1009);
    ws_end(&w);
}

static void timing(void)
{
    set_pref(PREF_pref_companion_require_pin, 0);
    /* `the server sends a sign of life the browser can see`: alive within 3 s at a 300 ms interval */
    httpd__set_timing(1000, 300, 0, 0);
    char msg[4096];
    CHECKI(ws_open(&w, PORT, ""), 0);
    DWORD t0 = GetTickCount();
    CHECK(ws_wait_text(&w, "\"t\":\"alive\"", msg, sizeof msg));
    CHECKS(msg, "{\"t\":\"alive\",\"d\":{}}");
    CHECK(GetTickCount() - t0 < 3000);
    /* `an open WebSocket outlives the read timeout because the pings are answered` (ws_next answers them) */
    int pings = 0;
    t0 = GetTickCount();
    while (GetTickCount() - t0 < 3000) {
        int op = ws_next(&w, msg, sizeof msg);
        if (op < 0 || op == 8) break;
        pings += op == 9;
    }
    CHECK(GetTickCount() - t0 >= 3000);
    CHECK(pings >= 5);
    ws_text(&w, "{}");
    ws_end(&w);
    /* a phone that never answers the pings is dropped after the pong timeout */
    httpd__set_timing(0, 200, 800, 0);
    CHECKI(ws_open(&w, PORT, ""), 0);
    t0 = GetTickCount();
    char buf[4096];
    int k;
    while ((k = recv(w.s, buf, sizeof buf, 0)) > 0) { }         /* reads frames without answering */
    DWORD took = GetTickCount() - t0;
    CHECK(took >= 700 && took < 4000);
    ws_end(&w);
    httpd__set_timing(60000, 20000, 60000, 0);

    /* `stopping the server ends open websockets` and the port is free again at once */
    CHECKI(ws_open(&w, PORT, ""), 0);
    CHECKI(ws_next(&w, msg, sizeof msg), 1);
    int c0 = closes;
    httpd_stop();
    CHECKI(ws_next(&w, msg, sizeof msg), -1);
    CHECKI(closes, c0 + 1);
    ws_end(&w);
    CHECKI(httpd_start(PORT), 0);
    CHECKI(code_of(PORT, "/", ""), 200);
    /* a plain GET of /ws is no upgrade: a file that does not exist */
    CHECKI(code_of(PORT, "/ws", ""), 404);
}

int main(void)
{
    fk_init();
    net_init();
    prefs_defaults();
    pairing__reset();
    codec();
    start_server();
    paired_and_refused();
    messages();
    timing();
    httpd_stop();
    printf("test_ws: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
