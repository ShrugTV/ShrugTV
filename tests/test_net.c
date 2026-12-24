/* NEEDS-CONTRACT: net.h app.h */
/*
 * Unit test of src/sys/net.c (P07): the priority gate (best NetPrio next, FIFO within a priority, nobody overtakes a
 * handed-over turn; with several slots images/background keep the last slot free), the TLS check, the replay hook bypassing gate and network, net_request_ex through a real libcurl on file://
 * URLs (max_bytes, the reused handle, GET/POST options), the pool of warm handles (host key, same host first, else the
 * oldest that is not a kept playback handle, the cap; a request on a new thread takes the parked handle instead of a cold one),
 * net_request_cancel (an abort before the request and while a silent server keeps it waiting),
 * net_escape, the failure kinds (net_classify, net_last_error, the report to the status service,
 *), the wait a 429 asks for (net_wait_header, Buf.wait_s), the size limit
 * without max_bytes and where a redirect may lead.
 */
#define SDL_MAIN_HANDLED
#include "net.h"
#include "app.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
static void sleep_ms(int ms) { Sleep(ms); }
static unsigned long now_ms(void) { return (unsigned long)GetTickCount64(); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
static void sleep_ms(int ms) { usleep(ms * 1000); }
static unsigned long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long)t.tv_sec * 1000UL + (unsigned long)(t.tv_nsec / 1000000);
}
#define SOCKET int
#define closesocket close
#endif
#include "log_stub.h"   /* the area log as no-ops */

static int failures;
void *net_curl_fn(const char *name);      /* net.c, not in net.h */

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- fakes around net.c ---- */
static PerfStats perf;
PerfStats *app_perf_mut(void) { return &perf; }
static pthread_mutex_t perf_lock = PTHREAD_MUTEX_INITIALIZER;
void app_perf_add(Uint64 *c, Uint64 n) { pthread_mutex_lock(&perf_lock); *c += n; pthread_mutex_unlock(&perf_lock); }
static int replay_on, lookups, stores;
int netreplay_lookup(const char *url, const NetOpts *o, Buf *out)
{
    (void)o;
    lookups++;
    if (!replay_on) return 0;
    out->data = strdup(url);
    out->len = strlen(url);
    out->status = 203;
    return 1;
}
void netreplay_store(const char *url, const NetOpts *o, const Buf *in) { (void)url; (void)o; (void)in; stores++; }
NetErr netreplay_miss_kind(void) { return NETE_OFFLINE; }
/* the status service (netstat.c) as a recorder */
static int reports;
static NetErr last_report = NETE_CANCEL;
void netstat_report(NetErr k, unsigned epoch) { (void)epoch; reports++; last_report = k; }
unsigned netstat_epoch(void) { return 7; }

/* hooks of net.c that are not in net.h */
int  net_gate_enter(NetPrio prio);
void net_gate_leave(int turn);
void net_gate_counts(int *busy, int *play);
void net_format_request(char *out, size_t n, const char *url, int prio, unsigned gate_ms, unsigned total_ms,
                        long status, int rc, long conns, unsigned ttfb_ms, size_t bytes);
int  net_gate_waiting(void);
void net_gate_slots(int n);
int  net_tls_parallel_ok(const char *ssl);
void net_host_key(const char *url, char *out, size_t n);
void *net_pool_take(const char *host);
void *net_pool_put(void *h, const char *host, int play);
int  net_pool_size(void);
const char *net_redirects(const char *url);

/* ---- gate order ---- */
static pthread_mutex_t order_lock = PTHREAD_MUTEX_INITIALIZER;
static char order[64];

typedef struct { NetPrio prio; char tag; } GateArg;

static void *gate_user(void *p)
{
    GateArg *a = p;
    int turn = net_gate_enter(a->prio);
    pthread_mutex_lock(&order_lock);
    size_t n = strlen(order);
    order[n] = a->tag;
    order[n + 1] = 0;
    pthread_mutex_unlock(&order_lock);
    sleep_ms(5);
    net_gate_leave(turn);
    return NULL;
}

static void test_gate(void)
{
    /* the main thread holds the turn; six requests queue up one after another, then the turn is released */
    static GateArg args[] = {
        { NETP_BACKGROUND, 'b' }, { NETP_IMAGE, 'i' }, { NETP_VISIBLE, 'v' }, { NETP_VISIBLE, 'w' },
        { NETP_PREFETCH, 'f' }, { NETP_PLAY, 'p' },
    };
    pthread_t t[6];
    order[0] = 0;
    int held = net_gate_enter(NETP_VISIBLE);
    for (int i = 0; i < 6; i++) {
        pthread_create(&t[i], NULL, gate_user, &args[i]);
        for (int k = 0; k < 200 && net_gate_waiting() < i + 1; k++) sleep_ms(2);   /* queued in this order */
    }
    CHECK(net_gate_waiting() == 6);
    net_gate_leave(held);
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    CHECK(!strcmp(order, "pfvwib"));
    if (strcmp(order, "pfvwib")) printf("  gate order %s, expected pfvwib\n", order);
    CHECK(net_gate_waiting() == 0);

    /* a free gate is taken at once, and released for the next one */
    net_gate_leave(net_gate_enter(NETP_BACKGROUND));
    net_gate_leave(net_gate_enter(NETP_PLAY));
    int busy = -1, play = -1;
    net_gate_counts(&busy, &play);
    CHECK(busy == 0 && play == 0);
}

/* ---- a play request does not wait behind more than the request in flight ---- */
static void test_play_overtakes(void)
{
    static GateArg bg[4] = { { NETP_BACKGROUND, '1' }, { NETP_BACKGROUND, '2' }, { NETP_IMAGE, '3' }, { NETP_IMAGE, '4' } };
    static GateArg play = { NETP_PLAY, 'P' };
    pthread_t t[5];
    order[0] = 0;
    int held = net_gate_enter(NETP_IMAGE);   /* "in flight" */
    for (int i = 0; i < 4; i++) {
        pthread_create(&t[i], NULL, gate_user, &bg[i]);
        for (int k = 0; k < 200 && net_gate_waiting() < i + 1; k++) sleep_ms(2);
    }
    pthread_create(&t[4], NULL, gate_user, &play);
    for (int k = 0; k < 200 && net_gate_waiting() < 5; k++) sleep_ms(2);
    net_gate_leave(held);
    for (int i = 0; i < 5; i++) pthread_join(t[i], NULL);
    CHECK(order[0] == 'P');
    CHECK(!strcmp(order, "P3412"));
}

/* ---- several slots: low requests fill all but one, the rest goes at once ---- */
static int in_flight, max_in_flight;
static volatile int release_all;

static void *slot_user(void *p)
{
    GateArg *a = p;
    int turn = net_gate_enter(a->prio);
    pthread_mutex_lock(&order_lock);
    size_t n = strlen(order);
    order[n] = a->tag;
    order[n + 1] = 0;
    if (++in_flight > max_in_flight) max_in_flight = in_flight;
    pthread_mutex_unlock(&order_lock);
    while (!release_all) sleep_ms(1);
    pthread_mutex_lock(&order_lock);
    in_flight--;
    pthread_mutex_unlock(&order_lock);
    net_gate_leave(turn);
    return NULL;
}

static void test_slots(void)
{
    net_gate_slots(3);
    /* 3 slots, images/background at most 2: the main thread holds one BACKGROUND turn, 'a' takes the second */
    static GateArg bg[4] = { { NETP_BACKGROUND, 'a' }, { NETP_BACKGROUND, 'b' }, { NETP_IMAGE, 'c' }, { NETP_BACKGROUND, 'd' } };
    static GateArg vis = { NETP_VISIBLE, 'V' };
    pthread_t t[5];
    order[0] = 0;
    in_flight = max_in_flight = 0;
    release_all = 0;
    int held = net_gate_enter(NETP_BACKGROUND);            /* low 1 of 2 */
    pthread_create(&t[0], NULL, slot_user, &bg[0]);         /* low 2 of 2: runs at once */
    for (int k = 0; k < 200 && !strchr(order, 'a'); k++) sleep_ms(2);
    CHECK(strchr(order, 'a') != NULL);
    for (int i = 1; i < 4; i++) {                           /* the last slot is not theirs: they wait */
        pthread_create(&t[i], NULL, slot_user, &bg[i]);
        for (int k = 0; k < 200 && net_gate_waiting() < i; k++) sleep_ms(2);
    }
    CHECK(net_gate_waiting() == 3);
    pthread_create(&t[4], NULL, slot_user, &vis);           /* the kept slot: no wait behind the low ones */
    for (int k = 0; k < 200 && !strchr(order, 'V'); k++) sleep_ms(2);
    CHECK(strchr(order, 'V') != NULL);
    CHECK(net_gate_waiting() == 3);
    net_gate_leave(held);                                   /* the freed low slot goes to the image, the best low */
    for (int k = 0; k < 200 && !strchr(order, 'c'); k++) sleep_ms(2);
    CHECK(net_gate_waiting() == 2);
    release_all = 1;
    for (int i = 0; i < 5; i++) pthread_join(t[i], NULL);
    CHECK(net_gate_waiting() == 0);
    CHECK(max_in_flight <= 3);                              /* a, V, c: the slots, never more */
    /* order: a, V, then the image before the two background requests */
    CHECK(order[0] == 'a' && order[1] == 'V' && order[2] == 'c');
    if (strlen(order) != 5) printf("  slot order %s\n", order);

    /* playback on top of full slots: three held, play and prefetch still go at once */
    int turns[5];
    turns[0] = net_gate_enter(NETP_VISIBLE);
    turns[1] = net_gate_enter(NETP_VISIBLE);
    turns[2] = net_gate_enter(NETP_VISIBLE);
    turns[3] = net_gate_enter(NETP_PLAY);
    turns[4] = net_gate_enter(NETP_PREFETCH);
    CHECK(net_gate_waiting() == 0);
    int busy = -1, play = -1;
    net_gate_counts(&busy, &play);
    CHECK(busy == 3 && play == 2);                          /* playback counts apart */
    for (int i = 0; i < 5; i++) net_gate_leave(turns[i]);
    CHECK(net_gate_waiting() == 0);

    /* a running stream takes no slot from the page: two pages slots held plus a segment in
     * flight, the third page request still goes at once (before, the segment filled the third slot) */
    turns[0] = net_gate_enter(NETP_VISIBLE);
    turns[1] = net_gate_enter(NETP_PLAY);
    turns[2] = net_gate_enter(NETP_VISIBLE);
    turns[3] = net_gate_enter(NETP_VISIBLE);
    CHECK(net_gate_waiting() == 0);
    net_gate_counts(&busy, &play);
    CHECK(busy == 3 && play == 1);
    for (int i = 0; i < 4; i++) net_gate_leave(turns[i]);
    net_gate_counts(&busy, &play);
    CHECK(busy == 0 && play == 0);
    net_gate_slots(1);
}

static void test_tls_check(void)
{
    CHECK(net_tls_parallel_ok("OpenSSL/3.2.3"));
    CHECK(net_tls_parallel_ok("OpenSSL/1.1.1w"));
    CHECK(!net_tls_parallel_ok("OpenSSL/1.0.2k"));
    CHECK(!net_tls_parallel_ok("OpenSSL/0.9.8zh"));
    CHECK(net_tls_parallel_ok("Schannel"));
    CHECK(net_tls_parallel_ok("OpenSSL/3.1.4 (Schannel)"));
    CHECK(net_tls_parallel_ok(NULL));
}

/* ---- replay hook ---- */
static void test_replay_hook(void)
{
    Buf b;
    replay_on = 1;
    int held = net_gate_enter(NETP_BACKGROUND);   /* a held gate must not block a replayed answer */
    NetOpts o = { NETP_IMAGE, 0, NULL, NULL, NULL, 0 };
    CHECK(net_request_ex("https://x.test/a", &o, &b) == 0);
    CHECK(b.status == 203 && b.data && !strcmp(b.data, "https://x.test/a"));
    buf_free(&b);
    CHECK(b.data == NULL && b.len == 0);
    CHECK(net_request("https://x.test/b", NULL, NULL, &b) == 0 && b.status == 203);
    buf_free(&b);
    net_gate_leave(held);
    replay_on = 0;
}

/* ---- the wait of a 429 ---- */
long net_wait_header(const char *line, size_t n, long long now_s);
static long wait_of(const char *line) { return net_wait_header(line, strlen(line), 1796061851LL); }

static void test_wait_header(void)
{
    CHECK(wait_of("Ratelimit-Reset: 1796061860\r\n") == 9);
    CHECK(wait_of("ratelimit-reset:1796061860\r\n") == 9);
    CHECK(wait_of("Ratelimit-Reset: 1796061800\r\n") == 1);      /* over already */
    CHECK(wait_of("Ratelimit-Reset: 1796999999\r\n") == 3600);
    CHECK(wait_of("Retry-After: 4\r\n") == 4);
    CHECK(wait_of("Retry-After: Wed, 21 Oct 2026 07:28:00 GMT\r\n") == 0);
    CHECK(wait_of("Ratelimit-Remaining: 799\r\n") == 0);
    CHECK(wait_of("Ratelimit-Reset") == 0);
    CHECK(wait_of("") == 0);
}

/* one connection, one 429 that resets in 7 s */
static void *limited_server(void *p)
{
    SOCKET s = *(SOCKET *)p, c = accept(s, NULL, NULL);
    char in[2048], out[256];
    recv(c, in, sizeof in, 0);
    snprintf(out, sizeof out, "HTTP/1.1 429 Too Many Requests\r\nRatelimit-Reset: %lld\r\nContent-Length: 2\r\n"
             "Connection: close\r\n\r\nno", (long long)time(NULL) + 7);
    send(c, out, (int)strlen(out), 0);
    closesocket(c);
    return NULL;
}

/* libcurl is loaded */
static void test_limited(void)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 4) != 0 ||
        getsockname(s, (struct sockaddr *)&a, &al) != 0) {
        printf("  skipped the 429 part: no local port\n");
        closesocket(s);
        return;
    }
    char url[64];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/helix/users", (int)ntohs(a.sin_port));
    pthread_t th;
    pthread_create(&th, NULL, limited_server, &s);
    Buf b;
    CHECK(net_request_ex(url, NULL, &b) == 0);
    pthread_join(th, NULL);
    CHECK(b.status == 429 && b.wait_s >= 5 && b.wait_s <= 7);
    CHECK(b.data && !strcmp(b.data, "no"));
    buf_free(&b);
    CHECK(b.wait_s == 0);
    closesocket(s);
}

/* ---- net_request_cancel ---- */
static volatile int cancel_flag;

static void *cancel_later(void *p)
{
    (void)p;
    sleep_ms(300);
    cancel_flag = 1;
    return NULL;
}

/* net_request_stream */
typedef struct { size_t n; char text[16]; int stop; } Taken;

static int take_piece(void *ud, const char *p, size_t n)
{
    Taken *t = ud;
    if (t->n + n < sizeof t->text) memcpy(t->text + t->n, p, n);
    t->n += n;
    return t->stop;
}


/* url: a readable file:// URL; libcurl is loaded */
static void test_cancel(const char *url)
{
    Buf b;
    NetOpts o = { NETP_PREFETCH, 8000, NULL, NULL, NULL, 0 };
    /* a flag that stays 0 changes nothing (the progress callback is on and must not end the transfer) */
    cancel_flag = 0;
    CHECK(net_request_cancel(url, &o, &cancel_flag, &b) == 0 && b.len == 10000);
    buf_free(&b);
    CHECK(net_request_cancel(url, &o, NULL, &b) == 0 && b.len == 10000);
    buf_free(&b);
    /* already set: no request at all */
    Uint64 before = perf.net_requests;
    cancel_flag = 1;
    CHECK(net_request_cancel(url, &o, &cancel_flag, &b) == -1);
    CHECK(b.status == 0 && b.data != NULL && b.len == 0);
    buf_free(&b);
    CHECK(perf.net_requests == before);
    /* set while it waits for an answer: a server that takes the connection and never answers (the kernel accepts it
     * into the backlog); without the abort it would wait the full 8 s */
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    socklen_t al = sizeof a;
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 4) != 0 ||
        getsockname(s, (struct sockaddr *)&a, &al) != 0) {
        printf("  skipped cancel part: no local port\n");
        closesocket(s);
        return;
    }
    char silent[64];
    snprintf(silent, sizeof silent, "http://127.0.0.1:%d/seg.ts", (int)ntohs(a.sin_port));
    cancel_flag = 0;
    pthread_t th;
    pthread_create(&th, NULL, cancel_later, NULL);
    unsigned long t0 = now_ms();
    CHECK(net_request_cancel(silent, &o, &cancel_flag, &b) == -1);
    unsigned long took = now_ms() - t0;
    pthread_join(th, NULL);
    printf("  aborted after %lu ms\n", took);
    CHECK(took >= 250 && took < 2500);            /* libcurl asks at least once a second */
    CHECK(b.status == 0);
    buf_free(&b);
    closesocket(s);

    /* the body in pieces: file:// has no status 200, so it stays in one; the server of test_redirects gives one */
    Taken t = { 0 };
    CHECK(net_request_stream(url, &o, &cancel_flag, take_piece, &t, &b) == -1);     /* the flag is still set */
    buf_free(&b);
    cancel_flag = 0;
    CHECK(net_request_stream(url, &o, &cancel_flag, take_piece, &t, &b) == 0 && b.len == 10000 && t.n == 0);
    buf_free(&b);
    /* the gate slot went back and the thread's handle works on */
    CHECK(net_gate_waiting() == 0);
    cancel_flag = 0;
    CHECK(net_request_cancel(url, &o, &cancel_flag, &b) == 0 && b.len == 10000);
    buf_free(&b);
}

/* ---- redirects ----
 * A server on this machine: /to/<url> answers 302 there, /quit ends it, every other path answers "here". */
static SOCKET redir_srv;
static volatile int redir_hits;

static void *redir_main(void *p)
{
    (void)p;
    for (int quit = 0; !quit;) {
        SOCKET c = accept(redir_srv, NULL, NULL);
        char q[1024] = "", a[1200];
        int n = 0, k;
        redir_hits++;
        while (!strstr(q, "\r\n\r\n") && n < (int)sizeof q - 1 && (k = recv(c, q + n, (int)sizeof q - 1 - n, 0)) > 0) q[n += k] = 0;
        quit = !strncmp(q, "GET /quit", 9);
        if (!strncmp(q, "GET /to/", 8))
            snprintf(a, sizeof a, "HTTP/1.1 302 Found\r\nLocation: %.*s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                     (int)strcspn(q + 8, " "), q + 8);
        else
            snprintf(a, sizeof a, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nhere");
        send(c, a, (int)strlen(a), 0);
        closesocket(c);
    }
    return NULL;
}

static void test_redirects(void)
{
    CHECK(!strcmp(net_redirects("https://gql.twitch.tv/gql"), "https"));
    CHECK(!strcmp(net_redirects("http://192.168.1.5:9000/live/x.m3u8"), "http,https"));
    redir_srv = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(redir_srv, (struct sockaddr *)&a, sizeof a) != 0 || listen(redir_srv, 4) != 0 ||
        getsockname(redir_srv, (struct sockaddr *)&a, &al) != 0) {
        printf("  skipped redirect part: no local port\n");
        closesocket(redir_srv);
        return;
    }
    int port = ntohs(a.sin_port);
    pthread_t th;
    pthread_create(&th, NULL, redir_main, NULL);
    char url[160];
    Buf b;
    NetOpts o = { NETP_VISIBLE, 3000, NULL, NULL, NULL, 0 };
    /* a playlist proxy that sends on */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/to/http://127.0.0.1:%d/x.m3u8", port, port);
    CHECK(net_request_ex(url, &o, &b) == 0 && b.status == 200 && b.len == 4 && !memcmp(b.data, "here", 4));
    buf_free(&b);
    CHECK(redir_hits == 2);
    /* libcurl's own rule would follow to ftp */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/to/ftp://127.0.0.1:%d/x", port, port);
    unsigned long t0 = now_ms();
    CHECK(net_request_ex(url, &o, &b) == -1 && now_ms() - t0 < 2000);
    buf_free(&b);
    CHECK(redir_hits == 3);
    /* the body in pieces (net_request_stream): past a redirect, and take can end it */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/to/http://127.0.0.1:%d/x.ts", port, port);
    Taken t = { 0 };
    CHECK(net_request_stream(url, &o, NULL, take_piece, &t, &b) == 0);
    CHECK(b.status == 200 && b.len == 0 && t.n == 4 && !strcmp(t.text, "here"));
    buf_free(&b);
    t.stop = 1;
    CHECK(net_request_stream(url, &o, NULL, take_piece, &t, &b) == -1);
    buf_free(&b);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/quit", port);
    CHECK(net_request_ex(url, &o, &b) == 0);
    buf_free(&b);
    pthread_join(th, NULL);
    closesocket(redir_srv);
}

/* ---- the pool of warm handles (fake handles: the pool never looks inside) ---- */
static void test_pool(void)
{
    char k[96];
    net_host_key("https://API.Twitch.tv/helix/users?id=1", k, sizeof k);
    CHECK(!strcmp(k, "https://api.twitch.tv"));
    net_host_key("http://127.0.0.1:18430/live.mp4", k, sizeof k);
    CHECK(!strcmp(k, "http://127.0.0.1:18430"));
    net_host_key("https://usher.ttvnw.net?x=1", k, sizeof k);
    CHECK(!strcmp(k, "https://usher.ttvnw.net"));
    net_host_key("no scheme", k, sizeof k);
    CHECK(!strcmp(k, ""));
    net_host_key("https://a-very-long-host.example", k, 9);
    CHECK(!strcmp(k, "https://"));                       /* never overruns */
    CHECK(net_pool_size() == 0 && net_pool_take("https://a") == NULL);
    static int h[30];
    CHECK(net_pool_put(&h[0], "https://a", 0) == NULL);
    CHECK(net_pool_put(&h[1], "https://b", 0) == NULL);
    CHECK(net_pool_put(&h[2], "https://a", 0) == NULL);
    CHECK(net_pool_take("https://a") == &h[2]);          /* the newest of that host */
    CHECK(net_pool_take("https://c") == &h[0]);          /* no such host: the oldest */
    CHECK(net_pool_take(NULL) == &h[1]);
    CHECK(net_pool_size() == 0);
    /* a playback handle parked just now: oldest, but never taken for another host (review) */
    CHECK(net_pool_put(&h[3], "https://edge", 1) == NULL);
    CHECK(net_pool_put(&h[4], "https://img", 0) == NULL);
    CHECK(net_pool_take("https://7tv") == &h[4]);        /* the oldest that is not kept */
    CHECK(net_pool_take("https://7tv") == NULL);         /* only the kept one left: the caller makes a new handle */
    CHECK(net_pool_take("https://edge") == &h[3]);       /* its own host still gets it */
    CHECK(net_pool_put(&h[3], "https://edge", 1) == NULL);
    int evicted = 0;
    for (int i = 4; i < 30; i++) {
        void *e = net_pool_put(&h[i], "https://x", 0);
        evicted += e != NULL;
        CHECK(e != &h[3]);                                /* the full pool evicts around the kept one */
    }
    CHECK(evicted > 0 && net_pool_size() == 27 - evicted && net_pool_size() == 16);   /* capped at 16 */
    CHECK(net_pool_take("https://x") == &h[29]);
    CHECK(net_pool_take("https://edge") == &h[3]);
    while (net_pool_take(NULL)) {}
    CHECK(net_pool_size() == 0);

    /* several hosts per handle: a handle that went from gql to an image host is still the one
     * for gql, before a handle that never talked to it */
    static int g[3];
    CHECK(net_pool_put(&g[0], "https://gql", 0) == NULL);
    CHECK(net_pool_take("https://img") == &g[0]);        /* the only one: lent to another host */
    CHECK(net_pool_put(&g[0], "https://img", 0) == NULL); /* back with both hosts, img newest */
    CHECK(net_pool_put(&g[1], "https://usher", 0) == NULL);
    CHECK(net_pool_take("https://gql") == &g[0]);        /* rank 1 beats the newer handle that never saw gql */
    CHECK(net_pool_put(&g[0], "https://gql", 0) == NULL); /* gql, img */
    CHECK(net_pool_put(&g[2], "https://img", 0) == NULL);
    CHECK(net_pool_take("https://img") == &g[2]);        /* its last host beats an older entry in another list */
    CHECK(net_pool_put(&g[2], "https://img", 0) == NULL);
    /* the list keeps the newest POOL_HOSTS (4) hosts: after four others, gql is gone from g[0] */
    const char *other[4] = { "https://h1", "https://h2", "https://h3", "https://h4" };
    while (net_pool_take(NULL)) {}
    CHECK(net_pool_put(&g[0], "https://a1", 0) == NULL);
    for (int i = 0; i < 4; i++) {
        CHECK(net_pool_take(other[i]) == &g[0]);
        CHECK(net_pool_put(&g[0], other[i], 0) == NULL);
    }
    CHECK(net_pool_put(&g[1], "https://b1", 0) == NULL);
    CHECK(net_pool_take("https://a1") == &g[0]);         /* not remembered any more: the oldest by fallback */
    CHECK(net_pool_put(&g[0], "https://h4", 0) == NULL);
    CHECK(net_pool_take("https://h1") == &g[0]);         /* h1..h4 still are */
    CHECK(net_pool_put(&g[0], "https://h1", 0) == NULL);
    /* a kept playback handle goes only to the host of its last request, even if another one is in its list */
    CHECK(net_pool_take("https://b1") == &g[1]);
    CHECK(net_pool_put(&g[1], "https://edge", 1) == NULL);   /* b1, then edge (playback) */
    CHECK(net_pool_take("https://b1") == &g[0]);         /* not the kept one: the fallback */
    CHECK(net_pool_take("https://edge") == &g[1]);
    while (net_pool_take(NULL)) {}
    CHECK(net_pool_size() == 0);
}

/* ---- the log line: bytes and time to the first byte after the URL ---- */
static void test_format(void)
{
    char line[200];
    net_format_request(line, sizeof line, "https://gql.twitch.tv/gql?x=1", 2, 3, 250, 200, 0, 1, 180, 4321);
    CHECK(!strcmp(line, "net 250 ms (gate 3) p2 200 gql.twitch.tv/gql +conn ttfb 180 4321 B"));
    net_format_request(line, sizeof line, "https://cdn.frankerfacez.com/a", 4, 0, 5000, 0, 28, 0, 0, 0);
    CHECK(!strcmp(line, "net 5000 ms (gate 0) p4 curl 28 cdn.frankerfacez.com/a ttfb 0 0 B"));
}

static Buf thread_buf;
static int thread_rc;
static void *request_on_thread(void *url)
{
    NetOpts o = { NETP_VISIBLE, 2000, NULL, NULL, NULL, 0 };
    thread_rc = net_request_ex(url, &o, &thread_buf);
    return NULL;
}

/* ---- real libcurl on file:// (no network) ---- */
static void test_classify(void)
{
    CHECK(net_classify(0, 200) == NETE_OK);
    CHECK(net_classify(0, 304) == NETE_OK);
    CHECK(net_classify(0, 404) == NETE_HTTP);
    CHECK(net_classify(0, 503) == NETE_SERVER);
    CHECK(net_classify(0, 0) == NETE_OTHER);
    CHECK(net_classify(6, 0) == NETE_DNS);
    CHECK(net_classify(7, 0) == NETE_OFFLINE);
    CHECK(net_classify(28, 0) == NETE_TIMEOUT);
    CHECK(net_classify(56, 0) == NETE_UNSTABLE);
    CHECK(net_classify(52, 0) == NETE_UNSTABLE);
    CHECK(net_classify(60, 0) == NETE_TLS);
    CHECK(net_classify(35, 0) == NETE_TLS);
    CHECK(net_classify(42, 0) == NETE_CANCEL);
    CHECK(net_classify(37, 0) == NETE_OTHER);
    CHECK(!strcmp(net_err_name(NETE_DNS), "dns") && !strcmp(net_err_name(NETE_OTHER), "other"));
    /* a replay answer reports its kind: 203 is an answer */
    replay_on = 1;
    int before = reports;
    Buf b;
    CHECK(net_request_ex("https://example.test/x", NULL, &b) == 0);
    buf_free(&b);
    CHECK(reports == before + 1 && last_report == NETE_OK && net_last_error() == NETE_OK);
    replay_on = 0;
}

static void test_curl_file(void)
{
    char path[512], url[600];
#ifdef _WIN32
    char tmp[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(path, sizeof path, "%sshrug_test_net_%lu.txt", tmp, (unsigned long)GetCurrentProcessId());
    for (char *c = path; *c; c++) if (*c == '\\') *c = '/';
    snprintf(url, sizeof url, "file:///%s", path);
#else
    snprintf(path, sizeof path, "/tmp/shrug_test_net_%d.txt", (int)getpid());
    snprintf(url, sizeof url, "file://%s", path);
#endif
    FILE *f = fopen(path, "wb");
    if (!f) { printf("  skipped curl part: no temp file\n"); return; }
    for (int i = 0; i < 1000; i++) fputs("0123456789", f);
    fclose(f);
    net_start(NULL);                 /* on a thread; whoever needs libcurl waits for it */
    if (!net_curl_fn("curl_easy_init")) {
        printf("  skipped curl part: no libcurl on this machine\n");
        remove(path);
        return;
    }
    Uint64 before = perf.net_requests;
    int stores_before = stores;
    Buf b;
    NetOpts o = { NETP_VISIBLE, 2000, NULL, NULL, NULL, 0 };
    CHECK(net_request_ex(url, &o, &b) == 0);
    CHECK(b.len == 10000 && b.data && b.data[10000] == 0 && !memcmp(b.data, "0123456789", 10));
    buf_free(&b);
    /* same thread again: the reused handle must not keep the old options (max_bytes now set) */
    o.max_bytes = 4096;
    CHECK(net_request_ex(url, &o, &b) == -1);
    CHECK(b.data != NULL && b.len <= 4096);
    buf_free(&b);
    o.max_bytes = 10000;
    CHECK(net_request_ex(url, &o, &b) == 0 && b.len == 10000);
    buf_free(&b);
    CHECK(net_request(url, NULL, NULL, &b) == 0 && b.len == 10000);
    buf_free(&b);
    CHECK(net_request_ex("file:///no/such/file/here.txt", NULL, &b) == -1);
    buf_free(&b);
    CHECK(net_last_error() == NETE_OTHER);                  /* curl 37: no network kind */
    net_clear_error();
    CHECK(net_last_error() == NETE_OK);
    CHECK(last_report == NETE_OTHER);
    CHECK(perf.net_requests == before + 5);
    CHECK(stores - stores_before == 3);          /* only complete answers are recorded */
    /* one handle served all of them (parked after each), and a short-lived thread takes it instead of a cold one */
    CHECK(net_pool_size() == 1);
    pthread_t th;
    pthread_create(&th, NULL, request_on_thread, url);
    pthread_join(th, NULL);
    CHECK(thread_rc == 0 && thread_buf.len == 10000);
    buf_free(&thread_buf);
    CHECK(net_pool_size() == 1);
    test_cancel(url);
    test_redirects();
    /* without max_bytes at most NET_MAX_BYTES */
    f = fopen(path, "wb");
    if (f && fseek(f, NET_MAX_BYTES, SEEK_SET) == 0 && fputc('x', f) == 'x' && fclose(f) == 0) {
        o.max_bytes = 0;
        CHECK(net_request_ex(url, &o, &b) == -1 && b.len <= (size_t)NET_MAX_BYTES && net_last_error() == NETE_OTHER);
        buf_free(&b);
        o.max_bytes = NET_MAX_MEDIA;
        CHECK(net_request_ex(url, &o, &b) == 0 && b.len == (size_t)NET_MAX_BYTES + 1);
        buf_free(&b);
    }
    test_limited();
    remove(path);
}

static void test_escape(void)
{
    char out[64];
    net_escape("a b/\xc3\xa4~-_.", out, sizeof out);
    CHECK(!strcmp(out, "a%20b%2F%C3%A4~-_."));
    net_escape("abcdefgh", out, 6);   /* never overruns: stops while 4 bytes are left */
    CHECK(strlen(out) < 6);
}

static void test_log_url(void)
{
    char out[64];
    net_log_url("https://usher.ttvnw.net/api/channel/hls/x.m3u8?sig=abc&token=def", out, sizeof out);
    CHECK(!strcmp(out, "usher.ttvnw.net/api/channel/hls/x.m3u8"));
    net_log_url("https://euc12.playlist.ttvnw.net/v1/playlist/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA.m3u8", out,
                sizeof out);
    CHECK(strlen(out) == 60 && !strstr(out, ".m3u8"));   /* a signed path is cut */
    net_log_url("http://127.0.0.1:18430/live.mp4#x", out, 8);
    CHECK(!strcmp(out, "127.0.0"));                      /* never overruns */
    net_log_url(NULL, out, sizeof out);
    CHECK(!strcmp(out, ""));
}

int main(void)
{
    test_gate();
    test_play_overtakes();
    test_slots();
    test_tls_check();
    test_replay_hook();
    test_escape();
    test_log_url();
    test_pool();
    test_format();
    test_classify();
    test_wait_header();
    test_curl_file();
    printf("test_net: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
