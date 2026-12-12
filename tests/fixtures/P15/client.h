/* A small blocking HTTP/1.1 and WebSocket client on 127.0.0.1 for the P15 server tests (test_httpd.c, test_ws.c),
 * standing in for OkHttp of Android's CompanionServerTest. Include after fakes.h. */
#ifndef P15_CLIENT_H
#define P15_CLIENT_H

#include "fakes.h"

typedef struct Res {
    int code;
    char head[8192];
    unsigned char *body;
    size_t body_len;
} Res;

static P15_UNUSED void res_free(Res *r) { free(r->body); memset(r, 0, sizeof *r); }

static P15_UNUSED void net_init(void)
{
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
}

static P15_UNUSED SOCKET dial(int port, int timeout_ms)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { closesocket(s); return INVALID_SOCKET; }
    DWORD t = (DWORD)timeout_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof t);
    return s;
}

static P15_UNUSED int send_all(SOCKET s, const void *b, size_t n)
{
    const char *p = b;
    while (n) {
        int k = send(s, p, (int)n, 0);
        if (k <= 0) return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

/* The value of a header in r->head (case-insensitive name), "" when absent; one static buffer per call site. */
static P15_UNUSED const char *hdr_of(const Res *r, const char *name, char *out, size_t n)
{
    out[0] = 0;
    size_t l = strlen(name);
    for (const char *p = strstr(r->head, "\r\n"); p; p = strstr(p + 2, "\r\n")) {
        const char *line = p + 2;
        if (!_strnicmp(line, name, l) && line[l] == ':') {
            const char *v = line + l + 1;
            while (*v == ' ') v++;
            const char *e = strstr(v, "\r\n");
            size_t vl = e ? (size_t)(e - v) : strlen(v);
            if (vl >= n) vl = n - 1;
            memcpy(out, v, vl);
            out[vl] = 0;
            return out;
        }
    }
    return out;
}

/* Reads one response from s (head + Content-Length body). 0 = ok, -1 = closed/timeout before a full answer. */
static P15_UNUSED int read_res(SOCKET s, Res *r)
{
    memset(r, 0, sizeof *r);
    char buf[200000];
    size_t have = 0;
    char *end = NULL;
    while (!end) {
        int k = recv(s, buf + have, (int)(sizeof buf - 1 - have), 0);
        if (k <= 0) return -1;
        have += (size_t)k;
        buf[have] = 0;
        end = strstr(buf, "\r\n\r\n");
    }
    size_t hl = (size_t)(end - buf) + 4;
    memcpy(r->head, buf, hl < sizeof r->head ? hl : sizeof r->head - 1);
    r->code = atoi(buf + 9);
    char v[64];
    size_t cl = (size_t)atol(hdr_of(r, "Content-Length", v, sizeof v));
    while (have - hl < cl) {
        int k = recv(s, buf + have, (int)(sizeof buf - 1 - have), 0);
        if (k <= 0) return -1;
        have += (size_t)k;
    }
    r->body = malloc(cl + 1);
    memcpy(r->body, buf + hl, cl);
    r->body[cl] = 0;
    r->body_len = cl;
    return 0;
}

/* One request on a fresh connection. extra = more header lines, each ending in "\r\n" (may be ""); host NULL = the
 * default "127.0.0.1:<port>", "" = no Host header. */
static P15_UNUSED int http_req(int port, const char *method, const char *path, const char *host, const char *extra,
                               const char *body, size_t body_len, Res *r)
{
    SOCKET s = dial(port, 5000);
    if (s == INVALID_SOCKET) { memset(r, 0, sizeof *r); return -1; }
    char head[4096], hostline[300] = "";
    if (!host) snprintf(hostline, sizeof hostline, "Host: 127.0.0.1:%d\r\n", port);
    else if (*host) snprintf(hostline, sizeof hostline, "Host: %s\r\n", host);
    char cl[64] = "";
    if (body) snprintf(cl, sizeof cl, "Content-Length: %lu\r\n", (unsigned long)body_len);
    snprintf(head, sizeof head, "%s %s HTTP/1.1\r\n%s%s%sConnection: close\r\n\r\n", method, path, hostline, extra ? extra : "", cl);
    send_all(s, head, strlen(head));
    if (body && body_len) send_all(s, body, body_len);
    int rc = read_res(s, r);
    closesocket(s);
    return rc;
}

static P15_UNUSED int get(int port, const char *path, const char *extra, Res *r)
{
    return http_req(port, "GET", path, NULL, extra, NULL, 0, r);
}

static P15_UNUSED int code_of(int port, const char *path, const char *extra)
{
    Res r;
    get(port, path, extra, &r);
    int c = r.code;
    res_free(&r);
    return c;
}

/* ---- WebSocket ---- */

typedef struct Wsc { SOCKET s; unsigned char buf[200000]; size_t have; int code; } Wsc;

/* Opens ws://127.0.0.1:<port>/ws with the extra headers; 101 -> 0. */
static P15_UNUSED int ws_open(Wsc *w, int port, const char *extra)
{
    memset(w, 0, sizeof *w);
    w->s = dial(port, 5000);
    if (w->s == INVALID_SOCKET) return -1;
    char head[2048];
    snprintf(head, sizeof head, "GET /ws HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n%s\r\n", port, extra ? extra : "");
    send_all(w->s, head, strlen(head));
    char *end = NULL;
    while (!end) {
        int k = recv(w->s, (char *)w->buf + w->have, (int)(sizeof w->buf - 1 - w->have), 0);
        if (k <= 0) return -1;
        w->have += (size_t)k;
        w->buf[w->have] = 0;
        end = strstr((char *)w->buf, "\r\n\r\n");
    }
    int ok = !strncmp((char *)w->buf, "HTTP/1.1 101", 12) && strstr((char *)w->buf, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    size_t hl = (size_t)(end - (char *)w->buf) + 4;
    memmove(w->buf, w->buf + hl, w->have - hl);
    w->have -= hl;
    return ok ? 0 : -1;
}

static P15_UNUSED void ws_send_raw(Wsc *w, int opcode, const void *p, size_t n, int fin)
{
    unsigned char f[70000];
    size_t at = 0;
    f[at++] = (unsigned char)((fin ? 0x80 : 0) | opcode);
    if (n < 126) f[at++] = (unsigned char)(0x80 | n);
    else if (n <= 0xFFFF) { f[at++] = 0x80 | 126; f[at++] = (unsigned char)(n >> 8); f[at++] = (unsigned char)n; }
    else { f[at++] = 0x80 | 127; for (int i = 0; i < 8; i++) f[at++] = (unsigned char)((unsigned long long)n >> (56 - 8 * i)); }
    unsigned char mask[4] = { 0x12, 0x34, 0x56, 0x78 };
    memcpy(f + at, mask, 4);
    at += 4;
    for (size_t i = 0; i < n && at < sizeof f; i++) f[at++] = ((const unsigned char *)p)[i] ^ mask[i & 3];
    send_all(w->s, f, at);
}

static P15_UNUSED void ws_text(Wsc *w, const char *s) { ws_send_raw(w, 1, s, strlen(s), 1); }

/* Next frame from the server within the socket timeout: 1 = text in out, 8 = close (w->code), 9 = ping (answered),
 * 10 = pong, -1 = connection ended. */
static P15_UNUSED int ws_next(Wsc *w, char *out, size_t n)
{
    for (;;) {
        if (w->have >= 2) {
            size_t len = w->buf[1] & 0x7F, at = 2;
            if (len == 126 && w->have >= 4) { len = (size_t)w->buf[2] << 8 | w->buf[3]; at = 4; }
            else if (len == 126) goto more;
            if (len == 127) goto more;          /* the server never sends that much here */
            if (w->have >= at + len) {
                int op = w->buf[0] & 0x0F;
                if (op == 8) w->code = len >= 2 ? (w->buf[at] << 8 | w->buf[at + 1]) : 1005;
                if (out && n) {
                    size_t c = len < n - 1 ? len : n - 1;
                    memcpy(out, w->buf + at, c);
                    out[c] = 0;
                }
                if (op == 9) ws_send_raw(w, 10, w->buf + at, len, 1);
                memmove(w->buf, w->buf + at + len, w->have - at - len);
                w->have -= at + len;
                return op;
            }
        }
    more:;
        int k = recv(w->s, (char *)w->buf + w->have, (int)(sizeof w->buf - w->have), 0);
        if (k <= 0) return -1;
        w->have += (size_t)k;
    }
}

/* Waits for a text frame containing needle (pings answered on the way); 1 = got it, 0 = closed (w->code) or timeout. */
static P15_UNUSED int ws_wait_text(Wsc *w, const char *needle, char *out, size_t n)
{
    char tmp[8192];
    for (;;) {
        int op = ws_next(w, tmp, sizeof tmp);
        if (op < 0 || op == 8) return 0;
        if (op == 1 && strstr(tmp, needle)) { if (out) snprintf(out, n, "%s", tmp); return 1; }
    }
}

static P15_UNUSED void ws_end(Wsc *w)
{
    if (w->s != INVALID_SOCKET) closesocket(w->s);
    w->s = INVALID_SOCKET;
}

static P15_UNUSED void set_timeout(SOCKET s, int ms)
{
    DWORD t = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof t);
}

#endif
