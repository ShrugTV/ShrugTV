/* LAN server of the companion on port 8765 (P15; docs/parity/companion.md 1-3, 5): one thread runs a poll loop for
 * HTTP/1.1 and the WebSocket /ws, as CompanionServer.kt (Ktor CIO) does on Android:
 *   - gate of every HTTP request: private peer (else 403 text "LAN only"), Host = localhost or a private IP literal
 *     (else 403 "host"), /p/<token> and POST /api/pin pair, /api/... needs authorisation (401 {"error":"not paired"}),
 *     everything else is a file of the page (static.c)
 *   - keep-alive, a connection without traffic is closed after 60 s; bodies up to 64 000 bytes (a longer one reaches
 *     the handler as body NULL with its length, and is drained up to 1 000 000 bytes); chunked bodies are decoded
 *   - routes of other packages come from REGISTER_HTTP (reg_http); deferred answers (http_defer) end with 503
 *     {"error":"timeout"} after 15 s
 * Handlers run on this thread. Other threads reach it only through the queue below (deferred answers, ws_send_to,
 * ws_broadcast, ws_close_id, restarts) and a UDP wake-up socket on 127.0.0.1.
 * On the PC the server binds 127.0.0.1 unless SHRUG_COMPANION_LAN=1 (no firewall prompt for a test build); on the TV
 * 0.0.0.0 (whether webOS lets a native app take LAN connections is companion-16, P37). */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#endif

#include "httpd.h"

#include "app.h"
#include "events.h"
#include "jw.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "utf.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
/* Winsock is opened at run time like in chat.c: the PC build links no extra import library. */
#define WS_FUNCS(X) X(WSAStartup) X(WSAGetLastError) X(socket) X(bind) X(listen) X(accept) X(recv) X(send) \
    X(closesocket) X(setsockopt) X(getsockname) X(ioctlsocket) X(WSAPoll) X(connect) X(sendto) X(recvfrom)
#define WS_FIELD(f) __typeof__(&f) f;
static struct { WS_FUNCS(WS_FIELD) } wsl;
static int ws_load(void)
{
    static int loaded;
    if (!loaded) {
        HMODULE h = LoadLibraryA("ws2_32.dll");
        if (!h) return -1;
#define WS_FIND(f) if (!(*(FARPROC *)&wsl.f = GetProcAddress(h, #f))) return -1;
        WS_FUNCS(WS_FIND)
        WSADATA wsa;
        if (wsl.WSAStartup(MAKEWORD(2, 2), &wsa)) return -1;
        loaded = 1;
    }
    return 0;
}
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define S_SOCKET wsl.socket
#define S_BIND wsl.bind
#define S_LISTEN wsl.listen
#define S_ACCEPT wsl.accept
#define S_RECV wsl.recv
#define S_SEND(s, b, n) wsl.send((s), (const char *)(b), (int)(n), 0)
#define S_CLOSE wsl.closesocket
#define S_SETSOCKOPT wsl.setsockopt
#define S_GETSOCKNAME wsl.getsockname
#define S_CONNECT wsl.connect
#define S_SENDTO wsl.sendto
#define S_RECVFROM wsl.recvfrom
typedef WSAPOLLFD pollfd_t;
#define S_POLL(f, n, t) wsl.WSAPoll((f), (ULONG)(n), (t))
static int would_block(void) { int e = wsl.WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINTR; }
static void set_nonblock(sock_t s) { u_long on = 1; wsl.ioctlsocket(s, FIONBIO, &on); }
static SRWLOCK qlock_ = SRWLOCK_INIT;
static void qlock(void) { AcquireSRWLockExclusive(&qlock_); }
static void qunlock(void) { ReleaseSRWLockExclusive(&qlock_); }
static HANDLE thread_h;
static DWORD WINAPI thread_main(LPVOID ud);
static int thread_start(void) { thread_h = CreateThread(NULL, 0, thread_main, NULL, 0, NULL); return thread_h ? 0 : -1; }
static int thread_join(unsigned ms)
{
    if (!thread_h) return 0;
    if (WaitForSingleObject(thread_h, ms) != WAIT_OBJECT_0) { CloseHandle(thread_h); thread_h = NULL; return -1; }
    CloseHandle(thread_h);
    thread_h = NULL;
    return 0;
}
uint64_t httpd__mono_ms(void) { return GetTickCount64(); }
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
static int ws_load(void) { return 0; }
typedef int sock_t;
#define BAD_SOCK (-1)
#define S_SOCKET socket
#define S_BIND bind
#define S_LISTEN listen
#define S_ACCEPT accept
#define S_RECV recv
#define S_SEND(s, b, n) send((s), (b), (n), MSG_NOSIGNAL)
#define S_CLOSE close
#define S_SETSOCKOPT setsockopt
#define S_GETSOCKNAME getsockname
#define S_CONNECT connect
#define S_SENDTO sendto
#define S_RECVFROM recvfrom
typedef struct pollfd pollfd_t;
#define S_POLL(f, n, t) poll((f), (nfds_t)(n), (t))
static int would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static void set_nonblock(sock_t s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
static pthread_mutex_t qlock_ = PTHREAD_MUTEX_INITIALIZER;
static void qlock(void) { pthread_mutex_lock(&qlock_); }
static void qunlock(void) { pthread_mutex_unlock(&qlock_); }
static pthread_t thread_t_;
static int thread_alive;
static volatile int thread_exited;
static void *thread_main(void *ud);
static int thread_start(void)
{
    thread_exited = 0;
    if (pthread_create(&thread_t_, NULL, thread_main, NULL)) return -1;
    thread_alive = 1;
    return 0;
}
static void sleep_ms(unsigned ms) { struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }
static int thread_join(unsigned ms)
{
    if (!thread_alive) return 0;
    for (unsigned waited = 0; !thread_exited && waited < ms; waited += 10) sleep_ms(10);
    if (!thread_exited) { pthread_detach(thread_t_); thread_alive = 0; return -1; }
    pthread_join(thread_t_, NULL);
    thread_alive = 0;
    return 0;
}
uint64_t httpd__mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}
#endif

/* Byte order without the socket library's helpers (Winsock is loaded at run time). */
static uint16_t h2n16(uint16_t v) { unsigned char b[2] = { (unsigned char)(v >> 8), (unsigned char)v }; uint16_t r; memcpy(&r, b, 2); return r; }
static uint32_t h2n32(uint32_t v)
{
    unsigned char b[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v };
    uint32_t r;
    memcpy(&r, b, 4);
    return r;
}
static uint32_t n2h32(uint32_t v)
{
    unsigned char b[4];
    memcpy(b, &v, 4);
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* pairing.c */
int  pairing__init(void);
int  pairing__redeem_token(const char *token, const char *ua, char *sid_out);
int  pairing__redeem_pin(const char *pin, const char *ua, const char *ip, char *sid_out);
int  pairing__session_valid(const char *sid);
int  pairing__device_add(const char *ua, const char *ip, char key_out[65], char id_out[13]);
int  pairing__device_find(const char *key, const char *ip, char id_out[13]);
void pairing__disconnect_all(void);
int  pairing__offer_expired_now(void);
void pairing__phone_label(const char *ua, char *out, size_t n);
/* ws.c */
typedef struct WsConn WsConn;
int     ws__accept_value(const char *key, char *out, size_t n);
WsConn *ws__new(unsigned conn_id, const char *sid, const char *ip, int basics);
void    ws__start(WsConn *c);
size_t  ws__input(WsConn *c, unsigned char *b, size_t n);
int     ws__tick(WsConn *c, uint64_t now);
int     ws__opened(const WsConn *c);
void    ws__close(WsConn *c, int code, const char *reason);
void    ws__free(WsConn *c);
/* static.c */
int static__serve(const HttpReq *r, HttpResp *o);

#define COOKIE "shrugtv_sid"
#define MAX_BODY 64000u             /* MAX_SETTINGS_BODY: the largest body a handler gets */
#define MAX_DRAIN 1000000u          /* unread bytes thrown away after an answer */
#define MAX_HEAD 16384u
#define MAX_CONNS 64
#define PIN_BODY_U16 2000           /* readBody(call) limit */

static unsigned idle_ms = 60000;     /* CompanionServer.readTimeoutMs */
static unsigned ping_ms = 20000;     /* CompanionServer.pingIntervalMs */
static unsigned pong_ms = 60000;     /* Ktor WebSockets timeoutMillis */
static unsigned defer_ms = 15000;    /* httpd.h: 503 {"error":"timeout"} after 15 s */

unsigned httpd__ping_ms(void) { return ping_ms; }
unsigned httpd__pong_timeout_ms(void) { return pong_ms; }
/* Tests (CompanionServerTest sets the ping interval and read timeout short). 0 keeps a value. */
void httpd__set_timing(unsigned idle, unsigned ping, unsigned pong, unsigned defer)
{
    if (defer) defer_ms = defer;
    if (idle) idle_ms = idle;
    if (ping) ping_ms = ping;
    if (pong) pong_ms = pong;
}

/* ---- request gate (CompanionServer companion object) ---- */

static int starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

/* Kotlin toIntOrNull on a whole string: optional sign, digits only, fits an Int. */
static int to_int_or_null(const char *s, size_t n, long *out)
{
    size_t i = 0;
    int neg = 0;
    if (n && (s[0] == '+' || s[0] == '-')) { neg = s[0] == '-'; i = 1; }
    if (i == n) return 0;
    long long v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (s[i] - '0');
        if (v > 2147483648LL) return 0;
    }
    *out = (long)(neg ? -v : v);
    return neg ? 1 : v <= 2147483647LL;
}

/* isPrivateAddress: LAN, loopback and link-local only (textual tests, as on Android). */
int httpd__private_address(const char *ip)
{
    if (!ip || !*ip) return 0;
    const char *a = starts(ip, "::ffff:") ? ip + 7 : ip;
    if (starts(a, "10.") || starts(a, "192.168.") || starts(a, "127.") || starts(a, "169.254.")) return 1;
    if (starts(a, "172.")) {
        const char *p = a + 4, *e = strchr(p, '.');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        long v;
        return to_int_or_null(p, n, &v) && v >= 16 && v <= 31;
    }
    char l[64];
    size_t n = strlen(a);
    if (n >= sizeof l) n = sizeof l - 1;
    for (size_t i = 0; i < n; i++) l[i] = (char)((a[i] >= 'A' && a[i] <= 'Z') ? a[i] + 32 : a[i]);
    l[n] = 0;
    return !strcmp(l, "::1") || starts(l, "fe80:") || starts(l, "fc") || starts(l, "fd");
}

/* IPV4_HOST = \d{1,3}(\.\d{1,3}){3}, whole string. */
static int ipv4_literal(const char *s)
{
    for (int part = 0; part < 4; part++) {
        int d = 0;
        while (*s >= '0' && *s <= '9') { s++; d++; }
        if (d < 1 || d > 3) return 0;
        if (part < 3) { if (*s != '.') return 0; s++; }
    }
    return *s == 0;
}

/* isAllowedHost: localhost or a private IP literal (DNS rebinding guard). */
int httpd__allowed_host(const char *host)
{
    if (!host) return 0;
    const char *t = host;
    while (*t == ' ' || *t == '\t' || *t == '\n' || *t == '\r' || *t == '\f' || *t == '\v') t++;
    if (!*t) return 0;
    char name[256];
    size_t n;
    if (host[0] == '[') {
        const char *e = strchr(host, ']');
        n = e ? (size_t)(e - host - 1) : strlen(host) - 1;
        if (n >= sizeof name) return 0;
        memcpy(name, host + 1, n);
    } else {
        const char *e = strrchr(host, ':');
        n = e ? (size_t)(e - host) : strlen(host);
        if (n >= sizeof name) return 0;
        memcpy(name, host, n);
    }
    name[n] = 0;
    if (!strcasecmp(name, "localhost")) return 1;
    return (ipv4_literal(name) || strchr(name, ':')) && httpd__private_address(name);
}

/* sameOrigin: Host allowed and Origin absent or exactly http://<Host>. */
int httpd__same_origin(const char *host, const char *origin)
{
    if (!httpd__allowed_host(host)) return 0;
    if (!origin) return 1;
    return !strncmp(origin, "http://", 7) && !strcmp(origin + 7, host);
}

static int remember_on(void) { return pref_bool(PREF_pref_companion_remember); }

/* authorised = !requirePin || session valid || (remember && device key found). device gets the pairing of the request
 * whatever the PIN switch says: the remembered device's 12-hex id, "session" for a QR/PIN session, "" for none. */
int httpd__authorised(const char *sid, const char *ip, char *device, size_t n)
{
    char id[13] = "";
    int session = pairing__session_valid(sid);
    int dev = !session && remember_on() && pairing__device_find(sid, ip, id);
    if (device && n) snprintf(device, n, "%s", session ? "session" : dev ? id : "");
    return !pref_bool(PREF_pref_companion_require_pin) || session || dev;
}

/* ---- shared state ---- */

typedef struct Buf { unsigned char *p; size_t len, cap; } Buf;

static int buf_add(Buf *b, const void *d, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->len + n + 1) cap *= 2;
        unsigned char *p = realloc(b->p, cap);
        if (!p) return -1;
        b->p = p;
        b->cap = cap;
    }
    if (n) memcpy(b->p + b->len, d, n);
    b->len += n;
    b->p[b->len] = 0;
    return 0;
}

static void buf_drop(Buf *b, size_t n)
{
    if (n >= b->len) { b->len = 0; if (b->p) b->p[0] = 0; return; }
    memmove(b->p, b->p + n, b->len - n);
    b->len -= n;
    b->p[b->len] = 0;
}

static int buf_addf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int buf_addf(Buf *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    return buf_add(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

struct HttpDefer {
    unsigned conn_id;
    uint64_t started;
    int keep_alive;
    int abandoned;                  /* timed out or the connection went: a completion only frees */
};

struct HttpResp {
    int status;
    char ctype[96];
    unsigned char *body;
    size_t body_len;
    Buf hdrs;
    HttpDefer *defer;
};

enum { C_HTTP, C_WAIT, C_WS };

typedef struct Conn {
    unsigned id;
    sock_t s;
    char peer[48];
    int peer_private;
    uint64_t last_in;
    Buf in, out;
    int state;
    int close_after;                /* close once out is written */
    size_t drain;                   /* body bytes still to throw away */
    HttpDefer *defer;
    WsConn *ws;
    struct Conn *next;
} Conn;

enum { Q_FRAME, Q_CLOSE, Q_DEFER, Q_RESTART };

typedef struct QItem {
    int kind;
    unsigned conn_id;               /* Q_FRAME: 0 = every open WebSocket */
    unsigned char *data;
    size_t len;
    int code;
    char reason[124];
    HttpDefer *defer;
    struct QItem *next;
} QItem;

static volatile int running, stopping, thread_busy;
static int port_ = 8765;
static int loopback_only;
static sock_t lsock = BAD_SOCK, wsock = BAD_SOCK;
static struct sockaddr_in wake_addr;
static Conn *conns;
static unsigned next_id = 1;
static QItem *q_head, *q_tail;
static unsigned ws_open_ids[MAX_CONNS];
static int n_ws_open;
static uint64_t restart_at;

static void wake(void)
{
    if (wsock != BAD_SOCK) S_SENDTO(wsock, "w", 1, 0, (struct sockaddr *)&wake_addr, sizeof wake_addr);
}

static void enqueue(QItem *it)
{
    qlock();
    if (!running) {
        qunlock();
        free(it->data);
        free(it->defer);
        free(it);
        return;
    }
    if (q_tail) q_tail->next = it;
    else q_head = it;
    q_tail = it;
    wake();                         /* under the lock: the thread closes wsock under it when it ends */
    qunlock();
}

int httpd__ws_alive(unsigned id)
{
    int ok = 0;
    qlock();
    for (int i = 0; i < n_ws_open; i++) ok |= ws_open_ids[i] == id;
    qunlock();
    return ok;
}

static void ws_ids_set(unsigned id, int open)
{
    qlock();
    int at = -1;
    for (int i = 0; i < n_ws_open; i++) if (ws_open_ids[i] == id) at = i;
    if (open && at < 0 && n_ws_open < MAX_CONNS) ws_open_ids[n_ws_open++] = id;
    if (!open && at >= 0) ws_open_ids[at] = ws_open_ids[--n_ws_open];
    qunlock();
}

int httpd__post_frame(unsigned conn_id, unsigned char *frame, size_t n)
{
    QItem *it = calloc(1, sizeof *it);
    if (!it) { free(frame); return -1; }
    it->kind = Q_FRAME;
    it->conn_id = conn_id;
    it->data = frame;
    it->len = n;
    enqueue(it);
    return 0;
}

int httpd__post_close(unsigned conn_id, int code, const char *reason)
{
    QItem *it = calloc(1, sizeof *it);
    if (!it) return -1;
    it->kind = Q_CLOSE;
    it->conn_id = conn_id;
    it->code = code;
    snprintf(it->reason, sizeof it->reason, "%s", reason ? reason : "");
    enqueue(it);
    return 0;
}

/* Companion.restart after a device was removed: every connection ends and every session with it (stop() calls
 * pairing.disconnectAll); phones still allowed reconnect by themselves. 500 ms later, so the answer gets out. */
void httpd__restart_soon(void)
{
    QItem *it = calloc(1, sizeof *it);
    if (!it) return;
    it->kind = Q_RESTART;
    enqueue(it);
}

int httpd__port(void) { return port_; }

static Conn *conn_by_id(unsigned id)
{
    for (Conn *c = conns; c; c = c->next)
        if (c->id == id) return c;
    return NULL;
}

void httpd__conn_send(unsigned conn_id, const void *b, size_t n)
{
    Conn *c = conn_by_id(conn_id);
    if (c) buf_add(&c->out, b, n);
}

void httpd__conn_close_after_write(unsigned conn_id)
{
    Conn *c = conn_by_id(conn_id);
    if (c) c->close_after = 1;
}

/* ---- LAN address (Companion.lanAddress) ---- */

/* The IPv4 address the system would send LAN traffic from: a UDP socket "connected" to a TEST-NET address (RFC 5737;
 * connect on UDP sends nothing) names the source address of the default route. Without network it fails, as Android
 * has no address then. A server bound to loopback (PC test build default) answers 127.0.0.1. */
int httpd__lan_ipv4(char *out, size_t n)
{
    if (loopback_only && running) { snprintf(out, n, "127.0.0.1"); return 0; }
    if (ws_load() != 0) return -1;
    sock_t s = S_SOCKET(AF_INET, SOCK_DGRAM, 0);
    if (s == BAD_SOCK) return -1;
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = h2n16(9);
    to.sin_addr.s_addr = h2n32(0xC0000201u);           /* 192.0.2.1 */
    int ok = -1;
    if (S_CONNECT(s, (struct sockaddr *)&to, sizeof to) == 0) {
        struct sockaddr_in me;
        socklen_t ml = sizeof me;
        if (S_GETSOCKNAME(s, (struct sockaddr *)&me, &ml) == 0) {
            uint32_t a = n2h32(me.sin_addr.s_addr);
            if (a && (a >> 24) != 127) {
                snprintf(out, n, "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
                ok = 0;
            }
        }
    }
    S_CLOSE(s);
    return ok;
}

/* ---- answers ---- */

static const char *reason_of(int code)
{
    switch (code) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 204: return "No Content";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default: return "Status";
    }
}

void http_status(HttpResp *o, int code) { if (o) o->status = code; }

void http_header(HttpResp *o, const char *name, const char *value)
{
    if (!o || !name || !value) return;
    /* no header injection from a value */
    if (strpbrk(name, "\r\n:") || strpbrk(value, "\r\n")) return;
    buf_add(&o->hdrs, name, strlen(name));
    buf_add(&o->hdrs, ": ", 2);
    buf_add(&o->hdrs, value, strlen(value));
    buf_add(&o->hdrs, "\r\n", 2);
}

void http_body(HttpResp *o, const void *data, size_t n, const char *content_type)
{
    if (!o) return;
    free(o->body);
    o->body = NULL;
    o->body_len = 0;
    if (n) {
        o->body = malloc(n);
        if (o->body) { memcpy(o->body, data, n); o->body_len = n; }
    }
    snprintf(o->ctype, sizeof o->ctype, "%s", content_type ? content_type : "");
}

/* CompanionServer.json: application/json; charset=utf-8 and Cache-Control: no-store. */
static void json_take(HttpResp *o, int code, char *s, size_t n)
{
    http_status(o, code);
    free(o->body);
    o->body = (unsigned char *)s;
    o->body_len = s ? n : 0;
    snprintf(o->ctype, sizeof o->ctype, "application/json; charset=utf-8");
    http_header(o, "Cache-Control", "no-store");
}

void http_json(HttpResp *o, int code, struct JsonW *w)
{
    if (!o) { jw_free(w); return; }
    size_t n = 0;
    char *s = w ? jw_take(w, &n) : NULL;
    if (w) jw_free(w);
    json_take(o, code, s, n);
}

static char *err_json(const char *error, size_t *n)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "error", error ? error : "");
    jw_end(&w);
    char *s = jw_take(&w, n);
    jw_free(&w);
    return s;
}

void http_err(HttpResp *o, int code, const char *error)
{
    if (!o) return;
    size_t n = 0;
    char *s = err_json(error, &n);
    json_take(o, code, s, n);
}

void http_set_cookie(HttpResp *o, const char *cookie) { http_header(o, "Set-Cookie", cookie); }

static void resp_free(HttpResp *o)
{
    free(o->body);
    free(o->hdrs.p);
    memset(o, 0, sizeof *o);
}

static void serialize(Buf *out, HttpResp *o, int keep_alive)
{
    int code = o->status ? o->status : 200;
    buf_addf(out, "HTTP/1.1 %d %s\r\n", code, reason_of(code));
    if (o->ctype[0]) buf_addf(out, "Content-Type: %s\r\n", o->ctype);
    buf_addf(out, "Content-Length: %lu\r\n", (unsigned long)o->body_len);
    if (o->hdrs.len) buf_add(out, o->hdrs.p, o->hdrs.len);
    if (!keep_alive) buf_add(out, "Connection: close\r\n", 19);
    buf_add(out, "\r\n", 2);
    if (o->body_len) buf_add(out, o->body, o->body_len);
}

static void text_reply(HttpResp *o, int code, const char *text)
{
    http_status(o, code);
    http_body(o, text, strlen(text), "text/plain; charset=utf-8");
}

/* ---- deferred answers ---- */

static unsigned cur_conn;              /* the connection whose handler runs (httpd thread only) */
static int cur_keep_alive;

HttpDefer *http_defer(HttpResp *o)
{
    if (!o || o->defer || !cur_conn) return NULL;
    HttpDefer *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->conn_id = cur_conn;
    d->keep_alive = cur_keep_alive;
    d->started = httpd__mono_ms();
    o->defer = d;
    return d;
}

static void defer_finish(HttpDefer *d, HttpResp *o)
{
    Buf b = { 0 };
    serialize(&b, o, d->keep_alive);
    resp_free(o);
    QItem *it = calloc(1, sizeof *it);
    if (!it) { free(b.p); return; }   /* d leaks rather than being freed twice */
    it->kind = Q_DEFER;
    it->defer = d;
    it->data = b.p;
    it->len = b.len;
    enqueue(it);
}

void http_defer_json(HttpDefer *d, int code, struct JsonW *w)
{
    if (!d) { jw_free(w); return; }
    HttpResp o;
    memset(&o, 0, sizeof o);
    http_json(&o, code, w);
    defer_finish(d, &o);
}

void http_defer_err(HttpDefer *d, int code, const char *error)
{
    if (!d) return;
    HttpResp o;
    memset(&o, 0, sizeof o);
    http_err(&o, code, error);
    defer_finish(d, &o);
}

/* ---- queries ---- */

const char *http_query(const HttpReq *r, const char *name, char *buf, size_t n)
{
    if (!r || !r->query || !name || !buf || !n) return NULL;
    size_t l = strlen(name);
    for (const char *p = r->query; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
        if (strncmp(p, name, l) || (p[l] != '=' && p[l] != '&' && p[l] != 0)) continue;
        const char *v = p[l] == '=' ? p + l + 1 : p + l;
        size_t o = 0;
        for (; *v && *v != '&' && o + 1 < n; v++) {
            if (*v == '+') buf[o++] = ' ';
            else if (*v == '%' && isxdigit((unsigned char)v[1]) && isxdigit((unsigned char)v[2])) {
                char hex[3] = { v[1], v[2], 0 };
                buf[o++] = (char)strtol(hex, NULL, 16);
                v += 2;
            } else buf[o++] = *v;
        }
        buf[o] = 0;
        return buf;
    }
    return NULL;
}

const char *http_path_tail(const HttpReq *r, const char *prefix)
{
    size_t l = prefix ? strlen(prefix) : 0;
    return r && r->path && prefix && !strncmp(r->path, prefix, l) ? r->path + l : NULL;
}

/* Requested as appends to httpd.h (docs/arch/archive/cr_P15.md 1): what a handler cannot see in HttpReq. */
static const HttpReq *cur_req;
static int cur_chunked;

/* The body came chunked without Content-Length (Android's settings routes answer 411 {"error":"length required"}). */
int http_body_chunked(const HttpReq *r) { return r && r == cur_req && cur_chunked; }

/* CompanionServer.sameOrigin: Host allowed and Origin absent or exactly http://<Host>. */
int http_same_origin(const HttpReq *r) { return r && httpd__same_origin(r->host, r->origin); }

/* ---- request parsing ---- */

typedef struct Parsed {
    char *block;                    /* copy of the head, split in place */
    char *method, *target, *version;
    char *path_raw, *query;
    char *host, *origin, *cookie, *accept_lang, *accept_enc, *if_none_match, *user_agent;
    char *content_length, *transfer_encoding, *connection, *upgrade, *ws_key;
    int has_host, has_origin;
} Parsed;

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* decodeURLPart: %XX decoded ('+' stays); a broken escape keeps the raw path (the catch on Android). */
static void url_decode_path(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (const char *p = in; *p && o + 1 < n; p++) {
        if (*p == '%') {
            int a = hexv((unsigned char)p[1]), b = a >= 0 ? hexv((unsigned char)p[2]) : -1;
            if (a < 0 || b < 0) { snprintf(out, n, "%s", in); return; }
            out[o++] = (char)(a * 16 + b);
            p += 2;
        } else out[o++] = *p;
    }
    out[o] = 0;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
    return s;
}

/* Splits the head (request line + headers, CRLF or LF) in place. 0 = ok. The first of duplicate headers counts. */
static int parse_head(char *block, Parsed *p)
{
    memset(p, 0, sizeof *p);
    p->block = block;
    char *line = block, *next;
    int first = 1;
    for (; line && *line; line = next) {
        char *nl = strchr(line, '\n');
        next = nl ? nl + 1 : NULL;
        if (nl) { *nl = 0; if (nl > line && nl[-1] == '\r') nl[-1] = 0; }
        if (first) {
            first = 0;
            char *sp1 = strchr(line, ' ');
            if (!sp1) return -1;
            *sp1 = 0;
            char *sp2 = strchr(sp1 + 1, ' ');
            if (!sp2) return -1;
            *sp2 = 0;
            p->method = line;
            p->target = sp1 + 1;
            p->version = sp2 + 1;
            if (!*p->method || p->target[0] != '/' || strncmp(p->version, "HTTP/1.", 7)) return -1;
            continue;
        }
        if (!*line) break;
        char *colon = strchr(line, ':');
        if (!colon) return -1;
        *colon = 0;
        char *name = trim(line), *value = trim(colon + 1);
#define HDR(field, hname) if (!strcasecmp(name, hname)) { if (!p->field) p->field = value; continue; }
        HDR(host, "Host")
        HDR(origin, "Origin")
        HDR(cookie, "Cookie")
        HDR(accept_lang, "Accept-Language")
        HDR(accept_enc, "Accept-Encoding")
        HDR(if_none_match, "If-None-Match")
        HDR(user_agent, "User-Agent")
        HDR(content_length, "Content-Length")
        HDR(transfer_encoding, "Transfer-Encoding")
        HDR(connection, "Connection")
        HDR(upgrade, "Upgrade")
        HDR(ws_key, "Sec-WebSocket-Key")
#undef HDR
    }
    if (!p->method) return -1;
    p->path_raw = p->target;
    char *q = strchr(p->target, '?');
    if (q) { *q = 0; p->query = q + 1; }
    return 0;
}

/* The shrugtv_sid value of a Cookie header (raw: the ids are URL-safe); the last one wins like Ktor's map. */
static void cookie_value(const char *header, char *out, size_t n)
{
    out[0] = 0;
    for (const char *p = header; p && *p;) {
        while (*p == ' ' || *p == ';') p++;
        const char *semi = strchr(p, ';');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        size_t cl = strlen(COOKIE);
        if (len > cl && !strncmp(p, COOKIE, cl) && p[cl] == '=') {
            size_t vl = len - cl - 1;
            while (vl && p[cl + 1 + vl - 1] == ' ') vl--;
            if (vl >= n) vl = n - 1;
            memcpy(out, p + cl + 1, vl);
            out[vl] = 0;
        }
        p = semi ? semi + 1 : NULL;
    }
}

static int has_token(const char *v, const char *token)
{
    if (!v) return 0;
    size_t l = strlen(token);
    for (const char *p = v; *p; p++)
        if (!strncasecmp(p, token, l)) return 1;
    return 0;
}

static void cookie_header(char *out, size_t n, const char *value, int persistent)
{
    snprintf(out, n, COOKIE "=%s; Path=/; HttpOnly; SameSite=Strict%s", value, persistent ? "; Max-Age=31536000" : "");
}

/* ---- dispatch ---- */

static void phone_paired(const char *ua)
{
    /* Companion.onPaired reads Phone.userAgent, which Pairing.pair cut to 120 chars */
    char cut[512], label[192];
    snprintf(cut, sizeof cut, "%s", ua ? ua : "");
    utf8_truncate_u16(cut, 120);
    pairing__phone_label(cut, label, sizeof label);
    char *data = strdup(label);
    /* Nobody controls the TV unnoticed: the companion app (P30) shows companion_phone_connected with this label */
    app_emit(EV_COMPANION, 1, data, data ? free : NULL);
}

/* pairedCookie: a remembered device gets a long-lived key, otherwise the session id. */
static void paired_cookie(HttpResp *o, const char *sid, const char *ua, const char *ip)
{
    char c[160];
    if (remember_on()) {
        char key[65], id[13];
        pairing__device_add(ua, ip, key, id);
        cookie_header(c, sizeof c, key, 1);
    } else cookie_header(c, sizeof c, sid, 0);
    http_set_cookie(o, c);
}

static const RegHttp *find_route(const char *method, const char *path, int *path_known)
{
    const RegHttp *any = NULL;
    *path_known = 0;
    for (int i = 0; i < reg_n_http; i++) {
        const RegHttp *h = &reg_http[i];
        if (!h->path || !h->fn) continue;
        int match = (h->flags & HTTP_PREFIX) ? !strncmp(path, h->path, strlen(h->path)) : !strcmp(path, h->path);
        if (!match) continue;
        *path_known = 1;
        if (h->method && (!strcmp(h->method, method))) return h;
        if (!h->method || !*h->method || !strcmp(h->method, "*")) any = h;
    }
    return any;
}

/* Runs one request; returns HTTP_DEFERRED when the answer comes later, else o is filled. */
static int handle(Conn *c, HttpReq *r, const Parsed *p, HttpResp *o, char *sid)
{
    if (!httpd__private_address(c->peer)) { text_reply(o, 403, "LAN only"); return HTTP_DONE; }
    if (!httpd__allowed_host(r->host)) { text_reply(o, 403, "host"); return HTTP_DONE; }
    const char *uri = r->path;
    const char *ua = r->user_agent ? r->user_agent : "";
    if (starts(uri, "/p/")) {
        char new_sid[49];
        http_status(o, 303);
        http_body(o, "", 0, "text/html; charset=utf-8");
        if (pairing__redeem_token(uri + 3, ua, new_sid)) {
            phone_paired(ua);
            http_header(o, "Location", "/");
            paired_cookie(o, new_sid, ua, c->peer);
        } else http_header(o, "Location", "/?expired=1");
        return HTTP_DONE;
    }
    if (!strcmp(uri, "/api/pin") && !strcmp(p->method, "POST")) {
        char *body = malloc(r->body_len + 1);
        const char *pin = NULL;
        Sj *o_ = NULL;
        if (body && r->body) {
            memcpy(body, r->body, r->body_len);
            body[r->body_len] = 0;
            utf8_truncate_u16(body, PIN_BODY_U16);
            o_ = sj_parse(body);
            if (o_ && o_->type == SJ_OBJ) {
                Sj *v = sj_get(o_, "pin");
                if (v && (v->type == SJ_STR || v->type == SJ_NUM)) pin = v->str;
                else if (v && v->type == SJ_BOOL) pin = v->num != 0 ? "true" : "false";
            }
        }
        char new_sid[49];
        JsonW w;
        jw_init(&w, 0);
        jw_obj(&w);
        if (pin && pairing__redeem_pin(pin, ua, c->peer, new_sid)) {
            phone_paired(ua);
            jw_kbool(&w, "ok", 1);
            jw_end(&w);
            http_json(o, 200, &w);
            paired_cookie(o, new_sid, ua, c->peer);
        } else {
            jw_kbool(&w, "ok", 0);
            jw_end(&w);
            http_json(o, 401, &w);
        }
        sj_free(o_);
        free(body);
        return HTTP_DONE;
    }
    if (starts(uri, "/api/")) {
        if (!httpd__authorised(sid, c->peer, r->device_id, sizeof r->device_id)) {
            http_err(o, 401, "not paired");
            return HTTP_DONE;
        }
        int known;
        const RegHttp *h = find_route(p->method, uri, &known);
        if (!h) {
            if (known) http_err(o, 405, "method");
            else http_err(o, 404, "unknown");
            return HTTP_DONE;
        }
        if ((h->flags & HTTP_AUTH) && !r->device_id[0]) { http_err(o, 401, "not paired"); return HTTP_DONE; }
        if ((h->flags & HTTP_SAME_ORIGIN) && strcmp(p->method, "GET") && !httpd__same_origin(r->host, r->origin)) {
            http_err(o, 403, "origin");
            return HTTP_DONE;
        }
        if (h->flags & HTTP_BODY_JSON) {
            Sj *j = r->body ? sj_parse_n(r->body, r->body_len) : NULL;
            if (!j) { http_err(o, 400, "bad json"); return HTTP_DONE; }
            sj_free(j);
        }
        int res = h->fn(r, o);
        if (res == HTTP_DEFERRED && o->defer) return HTTP_DEFERRED;
        /* renewCookie: a remembered device that opens the page gets its key renewed (sliding 90 days) */
        if (!strcmp(uri, "/api/state") && remember_on() && pairing__device_find(sid, c->peer, NULL)) {
            char ck[160];
            cookie_header(ck, sizeof ck, sid, 1);
            http_set_cookie(o, ck);
        }
        return HTTP_DONE;
    }
    return static__serve(r, o);
}

static void conn_free(Conn *c)
{
    if (c->ws) {
        ws_ids_set(c->id, 0);
        ws__free(c->ws);
    }
    if (c->defer) {
        qlock();
        c->defer->abandoned = 1;
        qunlock();
    }
    if (c->s != BAD_SOCK) S_CLOSE(c->s);
    free(c->in.p);
    free(c->out.p);
    free(c);
}

/* Upgrade on /ws (CompanionServer webSocket("/ws")): 101, then the checks of PhoneSocket in ws__start. */
static int try_upgrade(Conn *c, const Parsed *p, const char *sid)
{
    if (strcmp(p->path_raw, "/ws") || !has_token(p->upgrade, "websocket") || !p->ws_key) return 0;
    char acc[64];
    if (ws__accept_value(p->ws_key, acc, sizeof acc) != 0) return 0;
    buf_addf(&c->out, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Accept: %s\r\n\r\n", acc);
    int basics = httpd__private_address(c->peer) && httpd__allowed_host(p->host) &&
                 (!p->origin || (p->host && !strncmp(p->origin, "http://", 7) && !strcmp(p->origin + 7, p->host)));
    c->state = C_WS;
    c->ws = ws__new(c->id, sid, c->peer, basics);
    if (!c->ws) { c->close_after = 1; return 1; }
    ws_ids_set(c->id, 1);
    ws__start(c->ws);
    if (!ws__opened(c->ws)) ws_ids_set(c->id, 0);
    return 1;
}

/* Decodes a chunked body at b[0..n): returns the bytes the body takes (0 = incomplete, -1 = broken); *out gets up to
 * MAX_BODY + 1 decoded bytes. */
static long dechunk(const unsigned char *b, size_t n, Buf *out)
{
    size_t at = 0;
    out->len = 0;
    for (;;) {
        const unsigned char *nl = memchr(b + at, '\n', n - at);
        if (!nl) return n - at > 64 ? -1 : 0;
        unsigned long sz = 0;
        int digits = 0;
        for (const unsigned char *q = b + at; q < nl && hexv(*q) >= 0; q++, digits++) {
            sz = sz * 16 + (unsigned long)hexv(*q);
            if (sz > MAX_DRAIN) return -1;
        }
        if (!digits) return -1;
        at = (size_t)(nl - b) + 1;
        if (sz == 0) {                                 /* trailers until an empty line */
            for (;;) {
                const unsigned char *e = memchr(b + at, '\n', n - at);
                if (!e) return 0;
                size_t ll = (size_t)(e - (b + at));
                at = (size_t)(e - b) + 1;
                if (ll == 0 || (ll == 1 && b[at - 2] == '\r')) return (long)at;
            }
        }
        if (n - at < sz + 1) return 0;
        if (out->len <= MAX_BODY) buf_add(out, b + at, sz);
        at += sz;
        if (b[at] == '\r') { if (n - at < 2) return 0; at++; }
        if (b[at] != '\n') return -1;
        at++;
    }
}

/* Takes as many complete requests from c->in as possible (one while a deferred answer is pending). */
static void process_http(Conn *c)
{
    while (c->state == C_HTTP && !c->close_after) {
        if (c->drain) {
            size_t k = c->in.len < c->drain ? c->in.len : c->drain;
            buf_drop(&c->in, k);
            c->drain -= k;
            if (c->drain) return;
        }
        if (!c->in.len) return;
        unsigned char *end = NULL;
        size_t head_len = 0;
        for (size_t i = 0; i + 1 < c->in.len; i++) {
            if (c->in.p[i] == '\n' && c->in.p[i + 1] == '\n') { end = c->in.p + i; head_len = i + 2; break; }
            if (i + 3 < c->in.len && !memcmp(c->in.p + i, "\r\n\r\n", 4)) { end = c->in.p + i; head_len = i + 4; break; }
        }
        if (!end) {
            if (c->in.len > MAX_HEAD) {
                HttpResp o = { 0 };
                text_reply(&o, 431, "too large");
                serialize(&c->out, &o, 0);
                resp_free(&o);
                c->close_after = 1;
            }
            return;
        }
        char *block = malloc(head_len + 1);
        if (!block) { c->close_after = 1; return; }
        memcpy(block, c->in.p, head_len);
        block[head_len] = 0;
        Parsed p;
        if (parse_head(block, &p) != 0) {
            free(block);
            HttpResp o = { 0 };
            text_reply(&o, 400, "bad request");
            serialize(&c->out, &o, 0);
            resp_free(&o);
            c->close_after = 1;
            return;
        }
        /* body */
        Buf chunked = { 0 };
        const unsigned char *body = NULL;
        size_t body_len = 0, used = head_len, drain = 0;
        int too_large = 0, must_close = 0;
        int is_chunked = p.transfer_encoding && has_token(p.transfer_encoding, "chunked");
        if (p.content_length) {
            char *e;
            unsigned long long cl = strtoull(p.content_length, &e, 10);
            if (*e || p.content_length[0] == '-') { free(block); c->close_after = 1; return; }
            if (cl > MAX_BODY) {
                too_large = 1;
                body_len = (size_t)cl;
                size_t have = c->in.len - head_len;
                size_t take = have < cl ? have : (size_t)cl;
                used += take;
                drain = (size_t)cl - take;
                if (cl > (unsigned long long)MAX_DRAIN + MAX_BODY) must_close = 1;   /* after the answer */
            } else {
                if (c->in.len - head_len < cl) { free(block); return; }      /* wait for the rest */
                body = c->in.p + head_len;
                body_len = (size_t)cl;
                used += (size_t)cl;
            }
        } else if (is_chunked) {
            long k = dechunk(c->in.p + head_len, c->in.len - head_len, &chunked);
            if (k == 0) {
                free(block);
                free(chunked.p);
                if (c->in.len - head_len > MAX_DRAIN + MAX_BODY) c->close_after = 1;
                return;
            }
            if (k < 0) { free(block); free(chunked.p); c->close_after = 1; return; }
            used += (size_t)k;
            if (chunked.len > MAX_BODY) { too_large = 1; body_len = chunked.len; }
            else { body = chunked.p ? chunked.p : (const unsigned char *)""; body_len = chunked.len; }
        }
        int keep_alive = strcmp(p.version, "HTTP/1.0") ? !has_token(p.connection, "close")
                                                       : has_token(p.connection, "keep-alive");
        char sid[160];
        cookie_value(p.cookie, sid, sizeof sid);
        /* copy the body out of c->in before it moves */
        char *body_copy = NULL;
        if (body && !too_large) {
            body_copy = malloc(body_len + 1);
            if (body_copy) { memcpy(body_copy, body, body_len); body_copy[body_len] = 0; }
        }
        free(chunked.p);
        buf_drop(&c->in, used);
        c->drain = drain;
        if (try_upgrade(c, &p, sid)) {
            free(body_copy);
            free(block);
            if (c->in.len && c->ws) {
                size_t k = ws__input(c->ws, c->in.p, c->in.len);
                if (k == (size_t)-1) c->in.len = 0;
                else buf_drop(&c->in, k);
            }
            return;
        }
        char path[2048];
        url_decode_path(p.path_raw, path, sizeof path);
        if (!path[0]) snprintf(path, sizeof path, "/");
        HttpReq r;
        memset(&r, 0, sizeof r);
        r.method = p.method;
        r.path = path;
        r.query = p.query;
        r.host = p.host;
        r.origin = p.origin;
        r.cookie = p.cookie;
        r.accept_lang = p.accept_lang;
        r.accept_enc = p.accept_enc;
        r.if_none_match = p.if_none_match;
        r.user_agent = p.user_agent;
        r.body = body_copy;
        r.body_len = too_large ? body_len : (body_copy ? body_len : 0);
        snprintf(r.peer, sizeof r.peer, "%s", c->peer);
        r.peer_private = c->peer_private;
        HttpResp o;
        memset(&o, 0, sizeof o);
        cur_conn = c->id;
        cur_keep_alive = keep_alive && !must_close;
        cur_req = &r;
        cur_chunked = is_chunked && !p.content_length;
        int res = handle(c, &r, &p, &o, sid);
        cur_conn = 0;
        cur_req = NULL;
        if (res == HTTP_DEFERRED && o.defer) {
            c->state = C_WAIT;
            c->defer = o.defer;
            resp_free(&o);
        } else {
            if (o.defer) { qlock(); o.defer->abandoned = 1; qunlock(); }
            serialize(&c->out, &o, keep_alive && !must_close);
            resp_free(&o);
            if (!keep_alive || must_close) c->close_after = 1;
        }
        free(body_copy);
        free(block);
    }
}

/* ---- queue processing ---- */

static void restart_now(void)
{
    /* Companion.restart = stop + start: connections end, sessions and the offer go (stop -> disconnectAll) */
    pairing__disconnect_all();
    for (Conn *c = conns; c; c = c->next) {
        c->close_after = 1;
        c->out.len = 0;
    }
}

static void process_queue(void)
{
    qlock();
    QItem *it = q_head;
    q_head = q_tail = NULL;
    qunlock();
    while (it) {
        QItem *nx = it->next;
        if (it->kind == Q_FRAME) {
            for (Conn *c = conns; c; c = c->next)
                if (c->ws && ws__opened(c->ws) && (!it->conn_id || c->id == it->conn_id)) buf_add(&c->out, it->data, it->len);
        } else if (it->kind == Q_CLOSE) {
            Conn *c = conn_by_id(it->conn_id);
            if (c && c->ws) { ws__close(c->ws, it->code, it->reason); ws_ids_set(c->id, 0); }
        } else if (it->kind == Q_DEFER) {
            HttpDefer *d = it->defer;
            Conn *c = conn_by_id(d->conn_id);
            int abandoned;
            qlock();
            abandoned = d->abandoned;
            qunlock();
            if (!abandoned && c && c->defer == d && c->state == C_WAIT) {
                buf_add(&c->out, it->data, it->len);
                c->defer = NULL;
                c->state = C_HTTP;
                if (!d->keep_alive) c->close_after = 1;
            }
            free(d);
        } else if (it->kind == Q_RESTART) {
            restart_at = httpd__mono_ms() + 500;
        }
        free(it->data);
        free(it);
        it = nx;
    }
}

/* ---- the loop ---- */

static void accept_all(void)
{
    for (;;) {
        struct sockaddr_storage sa;
        socklen_t sl = sizeof sa;
        sock_t s = S_ACCEPT(lsock, (struct sockaddr *)&sa, &sl);
        if (s == BAD_SOCK) return;
        int n = 0;
        for (Conn *c = conns; c; c = c->next) n++;
        if (n >= MAX_CONNS) { S_CLOSE(s); continue; }
        set_nonblock(s);
        Conn *c = calloc(1, sizeof *c);
        if (!c) { S_CLOSE(s); continue; }
        c->s = s;
        c->id = next_id++;
        if (sa.ss_family == AF_INET) {
            uint32_t a = n2h32(((struct sockaddr_in *)&sa)->sin_addr.s_addr);
            snprintf(c->peer, sizeof c->peer, "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
        }
        c->peer_private = httpd__private_address(c->peer);
        c->last_in = httpd__mono_ms();
        c->next = conns;
        conns = c;
    }
}

static void read_conn(Conn *c)
{
    unsigned char tmp[16384];
    for (;;) {
        int k = (int)S_RECV(c->s, (char *)tmp, sizeof tmp, 0);
        if (k > 0) {
            c->last_in = httpd__mono_ms();
            if (c->close_after) continue;               /* answered and closing: ignore the rest */
            buf_add(&c->in, tmp, (size_t)k);
            if (c->in.len > MAX_DRAIN + MAX_BODY + MAX_HEAD) { c->close_after = 1; c->in.len = 0; }
            continue;
        }
        if (k == 0 || !would_block()) { c->close_after = 3; c->out.len = 0; }   /* peer closed or error */
        return;
    }
}

static void write_conn(Conn *c)
{
    while (c->out.len) {
        int k = (int)S_SEND(c->s, c->out.p, c->out.len);
        if (k > 0) { buf_drop(&c->out, (size_t)k); continue; }
        if (k < 0 && would_block()) return;
        c->close_after = 3;
        c->out.len = 0;
        return;
    }
}

static void loop(void)
{
    pollfd_t fds[MAX_CONNS + 2];
    Conn *map[MAX_CONNS + 2];
    while (!stopping) {
        int n = 0;
        fds[n].fd = lsock; fds[n].events = POLLIN; fds[n].revents = 0; map[n++] = NULL;
        fds[n].fd = wsock; fds[n].events = POLLIN; fds[n].revents = 0; map[n++] = NULL;
        int busy = 0;
        for (Conn *c = conns; c && n < MAX_CONNS + 2; c = c->next) {
            fds[n].fd = c->s;
            fds[n].events = (short)(POLLIN | (c->out.len ? POLLOUT : 0));
            fds[n].revents = 0;
            map[n++] = c;
            busy |= c->ws != NULL || c->state == C_WAIT;
        }
        int timeout = busy || restart_at || ping_ms < 1000 ? 100 : 1000;
        int r = S_POLL(fds, n, timeout);
        if (stopping) break;
        if (r > 0) {
            if (fds[1].revents & POLLIN) {
                char b[64];
                while (S_RECVFROM(wsock, b, sizeof b, 0, NULL, NULL) > 0) { }
            }
            if (fds[0].revents & POLLIN) accept_all();
            for (int i = 2; i < n; i++) {
                Conn *c = map[i];
                if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) read_conn(c);
            }
        }
        process_queue();
        uint64_t now = httpd__mono_ms();
        if (restart_at && now >= restart_at) { restart_at = 0; restart_now(); }
        if (pairing__offer_expired_now()) app_emit(EV_COMPANION, 0, NULL, NULL);
        for (Conn *c = conns; c; c = c->next) {
            if (c->close_after == 3) continue;
            if (c->state == C_HTTP) process_http(c);
            else if (c->state == C_WS && c->ws) {
                if (c->in.len) {
                    size_t k = ws__input(c->ws, c->in.p, c->in.len);
                    if (k == (size_t)-1) c->in.len = 0;
                    else buf_drop(&c->in, k);
                }
                if (!ws__opened(c->ws)) ws_ids_set(c->id, 0);
                if (ws__tick(c->ws, now)) c->close_after = 3;
                if (!ws__opened(c->ws) && !c->close_after) {
                    /* closing: the close frame is out; end when the phone answered or after 1 s (ws__tick) */
                }
            } else if (c->state == C_WAIT && c->defer && now - c->defer->started > defer_ms) {
                qlock();
                c->defer->abandoned = 1;
                int keep = c->defer->keep_alive;
                qunlock();
                c->defer = NULL;
                c->state = C_HTTP;
                HttpResp o;
                memset(&o, 0, sizeof o);
                http_err(&o, 503, "timeout");
                serialize(&c->out, &o, keep);
                resp_free(&o);
                if (!keep) c->close_after = 1;
            }
            if (c->state != C_WS && c->state != C_WAIT && now - c->last_in > idle_ms) c->close_after = 3;
        }
        for (Conn *c = conns; c; c = c->next)
            if (c->out.len && c->close_after != 3) write_conn(c);
        for (Conn **pc = &conns; *pc;) {
            Conn *c = *pc;
            if (c->close_after == 3 || (c->close_after && !c->out.len)) { *pc = c->next; conn_free(c); }
            else pc = &c->next;
        }
    }
}

static void close_socket(sock_t *s)
{
    if (*s != BAD_SOCK) S_CLOSE(*s);
    *s = BAD_SOCK;
}

/* The thread owns the connections and both sockets and frees them when it ends (also when httpd_stop gave up waiting). */
static void loop_end(void)
{
    while (conns) {
        Conn *c = conns;
        conns = c->next;
        conn_free(c);
    }
    close_socket(&lsock);
    qlock();
    close_socket(&wsock);
    QItem *it = q_head;
    q_head = q_tail = NULL;
    qunlock();
    while (it) {
        QItem *nx = it->next;
        free(it->data);
        if (it->kind == Q_DEFER) free(it->defer);
        free(it);
        it = nx;
    }
}

#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID ud)
{
    (void)ud;
    loop();
    loop_end();
    thread_busy = 0;
    return 0;
}
#else
static void *thread_main(void *ud)
{
    (void)ud;
    loop();
    loop_end();
    thread_busy = 0;
    thread_exited = 1;
    return NULL;
}
#endif

int httpd_start(int port)
{
    if (running) return 0;
    if (thread_busy) { LOGW("Companion", "the old server thread has not ended yet"); return -1; }
    if (ws_load() != 0) { LOGW("Companion", "no sockets"); return -1; }
#ifdef SHRUG_DESKTOP
    /* build.py drive gives every app instance it runs side by side its own port */
    const char *pe = getenv("SHRUG_COMPANION_PORT");
    if (pe && atoi(pe) > 0) port = atoi(pe);
#endif
    port_ = port;
#if defined(SHRUG_WINDOWS)
    /* the Windows app is paired with a phone like the TV: all interfaces; the installer opens
     * the port for private networks. SHRUG_COMPANION_LAN=0 keeps it on this PC. */
    const char *lan = getenv("SHRUG_COMPANION_LAN");
    loopback_only = lan && *lan == '0';
#elif defined(SHRUG_DESKTOP)
    const char *lan = getenv("SHRUG_COMPANION_LAN");
    loopback_only = !(lan && *lan == '1');
#else
    loopback_only = 0;
#endif
    lsock = S_SOCKET(AF_INET, SOCK_STREAM, 0);
    if (lsock == BAD_SOCK) return -1;
    int on = 1;
#ifdef _WIN32
    /* Windows' SO_REUSEADDR would let the bind succeed over another program's listener (the PC tests met adb on a
     * port); exclusive use makes a taken port fail like on Linux. TIME_WAIT never blocks a bind there. */
    S_SETSOCKOPT(lsock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on);
#else
    S_SETSOCKOPT(lsock, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);    /* Ktor reuseAddress = true */
#endif
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = h2n16((unsigned short)port);
    sa.sin_addr.s_addr = h2n32(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
    if (S_BIND(lsock, (struct sockaddr *)&sa, sizeof sa) != 0 || S_LISTEN(lsock, 16) != 0) {
        LOGW("Companion", "cannot listen on port %d", port);
        close_socket(&lsock);
        return -1;
    }
    set_nonblock(lsock);
    wsock = S_SOCKET(AF_INET, SOCK_DGRAM, 0);
    memset(&wake_addr, 0, sizeof wake_addr);
    wake_addr.sin_family = AF_INET;
    wake_addr.sin_addr.s_addr = h2n32(INADDR_LOOPBACK);
    socklen_t wl = sizeof wake_addr;
    if (wsock == BAD_SOCK || S_BIND(wsock, (struct sockaddr *)&wake_addr, sizeof wake_addr) != 0 ||
        S_GETSOCKNAME(wsock, (struct sockaddr *)&wake_addr, &wl) != 0) {
        close_socket(&wsock);
        close_socket(&lsock);
        return -1;
    }
    set_nonblock(wsock);
    stopping = 0;
    qlock();
    running = 1;
    qunlock();
    restart_at = 0;
    thread_busy = 1;
    if (thread_start() != 0) {
        thread_busy = 0;
        qlock();
        running = 0;
        qunlock();
        close_socket(&wsock);
        close_socket(&lsock);
        return -1;
    }
    LOGI("Companion", "Listening on port %d%s", port, loopback_only ? " (127.0.0.1)" : "");
    return 0;
}

/* Stops listening and ends every connection; sessions and the offer end with it (Companion.stop). A handler that waits
 * in app_call_sync gives up after its own timeout; the join waits 3 s at most and then leaves the thread to end. */
void httpd_stop(void)
{
    if (!running) return;
    qlock();
    running = 0;
    n_ws_open = 0;
    qunlock();
    stopping = 1;
    qlock();
    wake();
    qunlock();
    if (thread_join(3000) != 0) LOGW("Companion", "server thread did not stop in time");
    pairing__disconnect_all();
}

int httpd_running(void) { return running; }

/* ---- lifecycle (Companion.init / prefListener) ---- */

static void apply_enabled(void *ud)
{
    (void)ud;
    if (pref_bool(PREF_pref_companion_enabled)) httpd_start(8765);
    else httpd_stop();
}

/* Posted, not run in the listener: a phone that switches the companion off sets the pref inside an app_call_sync of
 * the httpd thread (P14's /api/settings), and httpd_stop joining that thread there would wait its 3 s and leave the
 * thread running (the next start then fails). apply_enabled reads the switch again, so quick toggles end right. */
static void on_enabled(const char *key, void *ud)
{
    (void)key;
    (void)ud;
    app_post(apply_enabled, NULL);
}

REGISTER_INIT(companion_init, INIT_SERVICES + 50);
int companion_init(void)
{
    pairing__init();
    prefs_listen("pref_companion_enabled", on_enabled, NULL);
    if (pref_bool(PREF_pref_companion_enabled)) httpd_start(8765);
    return 0;
}

REGISTER_QUIT(companion_quit, INIT_SERVICES + 50);
void companion_quit(void)
{
    httpd_stop();
}
