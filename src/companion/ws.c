/* WebSocket /ws of the companion (P15; docs/parity/companion.md 5, RFC 6455), as CompanionServer.PhoneSocket and Ktor
 * WebSockets run it on Android:
 *   - after the upgrade the socket is checked (private peer, allowed Host, Origin absent or http://<Host>, authorised);
 *     failing -> close 1008 "not paired"; the same check runs every 500 ms and before every message
 *   - server ping frame every 20 s, the pong must come within 60 s; an application message {"t":"alive","d":{}} every
 *     20 s (the browser sees no pings)
 *   - frames from the phone up to 64 000 bytes (else close 1009), messages cut to 2 000 UTF-16 units before parsing,
 *     at most 10 messages per second (more are dropped), invalid JSON ignored
 *   - a message {"t":"<type>",...} goes to the REGISTER_WS handler of that type; "_open" after the socket was found
 *     authorised, "_close" (msg NULL) before it is freed
 * Everything here runs on the httpd thread except ws_send_to, ws_broadcast and ws_close_id (any thread, queued). */
#include "httpd.h"

#include "crypto.h"
#include "jw.h"
#include "log.h"
#include "reg.h"
#include "sj.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* httpd.c internals (P15 owns no private header) */
void     httpd__conn_send(unsigned conn_id, const void *b, size_t n);        /* httpd thread */
void     httpd__conn_close_after_write(unsigned conn_id);                   /* httpd thread */
int      httpd__post_frame(unsigned conn_id, unsigned char *frame, size_t n); /* any thread; takes frame; 0 = 0k */
int      httpd__post_close(unsigned conn_id, int code, const char *reason);  /* any thread */
int      httpd__ws_alive(unsigned conn_id);                                  /* any thread */
int      httpd__authorised(const char *sid, const char *ip, char *device, size_t n);
uint64_t httpd__mono_ms(void);
unsigned httpd__ping_ms(void);
unsigned httpd__pong_timeout_ms(void);

#define MAX_FRAME 64000u            /* CompanionServer.MAX_FRAME */
#define MAX_MESSAGE_U16 2000        /* message.take(2_000) */
#define RATE_PER_S 10

enum { OP_CONT = 0, OP_TEXT = 1, OP_BIN = 2, OP_CLOSE = 8, OP_PING = 9, OP_PONG = 10 };

struct WsConn {
    unsigned id;
    char sid[128], ip[48];
    int basics;                     /* peer private, Host allowed, Origin absent or own (PhoneSocket.basics) */
    char device[64];
    int opened, closing, gone;
    uint64_t closing_since;
    unsigned char *frag;            /* a fragmented message being collected */
    size_t frag_len;
    int frag_op;
    uint64_t win_start;
    int win_count;
    uint64_t last_check, last_alive, last_ping, pong_wait;
};

/* ---- codec ---- */

/* Sec-WebSocket-Accept: base64(SHA-1(key + GUID)). 0 = ok. */
int ws__accept_value(const char *key, char *out, size_t n)
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char buf[256];
    if (!key || strlen(key) + sizeof guid > sizeof buf) return -1;
    snprintf(buf, sizeof buf, "%s%s", key, guid);
    unsigned char d[20];
    sha1(buf, strlen(buf), d);
    return base64_enc(d, 20, out, n) < 0 ? -1 : 0;
}

/* A server frame (never masked): FIN set. Returns a malloc'ed frame of *len bytes. */
unsigned char *ws__frame(int opcode, const void *payload, size_t n, size_t *len)
{
    size_t head = n < 126 ? 2 : n <= 0xFFFF ? 4 : 10;
    unsigned char *f = malloc(head + n + 1);
    if (!f) return NULL;
    f[0] = (unsigned char)(0x80 | (opcode & 0x0F));
    if (n < 126) f[1] = (unsigned char)n;
    else if (n <= 0xFFFF) { f[1] = 126; f[2] = (unsigned char)(n >> 8); f[3] = (unsigned char)n; }
    else {
        f[1] = 127;
        for (int i = 0; i < 8; i++) f[2 + i] = (unsigned char)((uint64_t)n >> (56 - 8 * i));
    }
    if (n) memcpy(f + head, payload, n);
    *len = head + n;
    return f;
}

/* Parses one frame at b[0..n). Returns the bytes it takes, 0 = incomplete, -1 = protocol error, -2 = too big.
 * The payload is unmasked in place (b must be writable); *payload points into b. */
long ws__parse(unsigned char *b, size_t n, int *fin, int *opcode, unsigned char **payload, size_t *plen)
{
    if (n < 2) return 0;
    *fin = (b[0] & 0x80) != 0;
    *opcode = b[0] & 0x0F;
    if (b[0] & 0x70) return -1;                      /* no extension was negotiated */
    int masked = (b[1] & 0x80) != 0;
    uint64_t len = b[1] & 0x7F;
    size_t at = 2;
    if (len == 126) {
        if (n < 4) return 0;
        len = ((uint64_t)b[2] << 8) | b[3];
        at = 4;
    } else if (len == 127) {
        if (n < 10) return 0;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | b[2 + i];
        at = 10;
    }
    if (*opcode >= 8 && (len > 125 || !*fin)) return -1;   /* control frames: short and never fragmented */
    if (len > MAX_FRAME) return -2;
    unsigned char mask[4] = { 0, 0, 0, 0 };
    if (masked) {
        if (n < at + 4) return 0;
        memcpy(mask, b + at, 4);
        at += 4;
    }
    if (n < at + len) return 0;
    if (masked)
        for (size_t i = 0; i < len; i++) b[at + i] ^= mask[i & 3];
    *payload = b + at;
    *plen = (size_t)len;
    return (long)(at + len);
}

/* ---- sending ---- */

static void send_frame(WsConn *c, int opcode, const void *p, size_t n)
{
    size_t len;
    unsigned char *f = ws__frame(opcode, p, n, &len);
    if (!f) return;
    httpd__conn_send(c->id, f, len);
    free(f);
}

/* {"t":type,"d":payload} as Gson writes JsonObject().apply { addProperty("t", type); add("d", data) }. */
static char *envelope(const char *type, const char *payload, size_t *len)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "t", type ? type : "");
    jw_key(&w, "d");
    jw_raw(&w, payload && *payload ? payload : "{}");
    jw_end(&w);
    char *s = jw_take(&w, len);
    jw_free(&w);
    return s;
}

int ws_send(WsConn *c, const char *type, const char *json_payload)
{
    if (!c || c->closing || c->gone) return -1;
    size_t n;
    char *s = envelope(type, json_payload, &n);
    if (!s) return -1;
    send_frame(c, OP_TEXT, s, n);
    free(s);
    return 0;
}

unsigned ws_id(const WsConn *c) { return c ? c->id : 0; }

const char *ws_device(const WsConn *c) { return c ? c->device : ""; }

static unsigned char *text_frame(const char *type, const char *payload, size_t *len)
{
    size_t n;
    char *s = envelope(type, payload, &n);
    if (!s) return NULL;
    unsigned char *f = ws__frame(OP_TEXT, s, n, len);
    free(s);
    return f;
}

int ws_send_to(unsigned id, const char *type, const char *json_payload)
{
    if (!id || !httpd__ws_alive(id)) return -1;
    size_t len;
    unsigned char *f = text_frame(type, json_payload, &len);
    if (!f) return -1;
    return httpd__post_frame(id, f, len);
}

void ws_broadcast(const char *type, const char *json_payload)
{
    size_t len;
    unsigned char *f = text_frame(type, json_payload, &len);
    if (f) httpd__post_frame(0, f, len);
}

void ws__close(WsConn *c, int code, const char *reason)
{
    if (!c || c->closing || c->gone) return;
    unsigned char p[125];
    size_t rl = reason ? strlen(reason) : 0;
    if (rl > 123) rl = 123;
    p[0] = (unsigned char)(code >> 8);
    p[1] = (unsigned char)code;
    if (rl) memcpy(p + 2, reason, rl);
    send_frame(c, OP_CLOSE, p, 2 + rl);
    c->closing = 1;
    c->closing_since = httpd__mono_ms();
}

void ws_close(WsConn *c, int code, const char *reason) { ws__close(c, code, reason); }

void ws_close_id(unsigned id, int code, const char *reason)
{
    if (id) httpd__post_close(id, code, reason);
}

/* ---- lifecycle (called by httpd.c) ---- */

static void dispatch(WsConn *c, const char *type, const Sj *msg)
{
    for (int i = 0; i < reg_n_ws; i++)
        if (reg_ws[i].type && !strcmp(reg_ws[i].type, type) && reg_ws[i].fn) reg_ws[i].fn(c, msg);
}

static int authorised_now(WsConn *c)
{
    char dev[64] = "";
    int ok = c->basics && httpd__authorised(c->sid, c->ip, dev, sizeof dev);
    if (ok) snprintf(c->device, sizeof c->device, "%s", dev);
    return ok;
}

WsConn *ws__new(unsigned conn_id, const char *sid, const char *ip, int basics)
{
    WsConn *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->id = conn_id;
    snprintf(c->sid, sizeof c->sid, "%s", sid ? sid : "");
    snprintf(c->ip, sizeof c->ip, "%s", ip ? ip : "");
    c->basics = basics;
    uint64_t now = httpd__mono_ms();
    c->last_check = c->last_alive = c->last_ping = now;
    return c;
}

/* Right after the 101 answer: not allowed -> 1008 "not paired"; else "_open" (the state push of P30 sits there). */
void ws__start(WsConn *c)
{
    if (!authorised_now(c)) {
        ws__close(c, 1008, "not paired");
        return;
    }
    c->opened = 1;
    dispatch(c, "_open", NULL);
}

static void on_message(WsConn *c, const unsigned char *p, size_t n)
{
    if (!authorised_now(c)) return;
    /* Max. 10 messages per second and phone */
    uint64_t now = httpd__mono_ms();
    if (now - c->win_start > 1000) { c->win_start = now; c->win_count = 0; }
    if (++c->win_count > RATE_PER_S) return;
    char *text = malloc(n + 1);
    if (!text) return;
    memcpy(text, p, n);
    text[n] = 0;
    utf8_truncate_u16(text, MAX_MESSAGE_U16);
    Sj *o = sj_parse(text);
    free(text);
    if (!o) return;
    /* o.get("t")?.asString: only an object; a string type is dispatched (no handler is named like a number) */
    if (o->type == SJ_OBJ) {
        Sj *t = sj_get(o, "t");
        if (t && t->type == SJ_STR && t->str && t->str[0] != '_') dispatch(c, t->str, o);
    }
    sj_free(o);
}

/* Bytes from the phone; returns how many were used, or (size_t)-1 when the connection has to end at once. */
size_t ws__input(WsConn *c, unsigned char *b, size_t n)
{
    size_t used = 0;
    while (used < n && !c->gone) {
        int fin, op;
        unsigned char *p;
        size_t pl;
        long r = ws__parse(b + used, n - used, &fin, &op, &p, &pl);
        if (r == 0) break;
        if (r < 0) {
            ws__close(c, r == -2 ? 1009 : 1002, r == -2 ? "too big" : "protocol error");
            c->gone = 1;
            httpd__conn_close_after_write(c->id);
            return (size_t)-1;
        }
        used += (size_t)r;
        if (op == OP_PING) { if (!c->closing) send_frame(c, OP_PONG, p, pl); continue; }
        if (op == OP_PONG) { c->pong_wait = 0; continue; }
        if (op == OP_CLOSE) {
            if (!c->closing) {
                /* echo the code (RFC 6455 5.5.1) */
                send_frame(c, OP_CLOSE, p, pl >= 2 ? 2 : 0);
                c->closing = 1;
            }
            c->gone = 1;
            httpd__conn_close_after_write(c->id);
            break;
        }
        if (c->closing) continue;
        if (op == OP_TEXT || op == OP_BIN) {
            if (c->frag) { free(c->frag); c->frag = NULL; c->frag_len = 0; }
            if (fin) { if (op == OP_TEXT) on_message(c, p, pl); continue; }
            c->frag = malloc(pl ? pl : 1);
            if (!c->frag) continue;
            memcpy(c->frag, p, pl);
            c->frag_len = pl;
            c->frag_op = op;
        } else if (op == OP_CONT && c->frag) {
            if (c->frag_len + pl > MAX_FRAME) {
                ws__close(c, 1009, "too big");
                c->gone = 1;
                httpd__conn_close_after_write(c->id);
                return (size_t)-1;
            }
            unsigned char *m = realloc(c->frag, c->frag_len + pl + 1);
            if (!m) continue;
            c->frag = m;
            memcpy(c->frag + c->frag_len, p, pl);
            c->frag_len += pl;
            if (fin) {
                if (c->frag_op == OP_TEXT) on_message(c, c->frag, c->frag_len);
                free(c->frag);
                c->frag = NULL;
                c->frag_len = 0;
            }
        }
    }
    return used;
}

/* Every pass of the poll loop (at least every 100 ms while a socket is open). Returns 1 when the connection is to be
 * closed now (pong overdue, close handshake not answered). */
int ws__tick(WsConn *c, uint64_t now)
{
    if (c->gone) return 0;
    if (c->closing) return now - c->closing_since > 1000;   /* the phone did not answer the close frame */
    unsigned ping = httpd__ping_ms();
    unsigned check = ping < 500 ? ping : 500;
    if (now - c->last_check >= check) {
        c->last_check = now;
        if (!authorised_now(c)) { ws__close(c, 1008, "not paired"); return 0; }
        if (now - c->last_alive >= ping) {
            c->last_alive = now;
            /* The browser sees no pings, so a small message tells it the connection is alive */
            ws_send(c, "alive", "{}");
        }
    }
    if (now - c->last_ping >= ping) {
        c->last_ping = now;
        unsigned char data[8];
        for (int i = 0; i < 8; i++) data[i] = (unsigned char)(now >> (56 - 8 * i));
        send_frame(c, OP_PING, data, sizeof data);
        if (!c->pong_wait) c->pong_wait = now ? now : 1;
    }
    if (c->pong_wait && now - c->pong_wait > httpd__pong_timeout_ms()) return 1;
    return 0;
}

int ws__opened(const WsConn *c) { return c && c->opened && !c->closing && !c->gone; }

void ws__free(WsConn *c)
{
    if (!c) return;
    if (c->opened) dispatch(c, "_close", NULL);
    free(c->frag);
    free(c);
}
