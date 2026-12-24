/*
 * The line to Twitch's chat server (chatnet.h). Until 3.8.0 chat.c opened a plain TCP socket to
 * port 80: whoever sits on the way saw which channel runs and could write lines into the chat.
 *
 * Transport: libcurl's raw connection (CURLOPT_CONNECT_ONLY + curl_easy_send/curl_easy_recv), as the event sockets of
 * sevenws.c; the libcurl and the CA bundle are net.c's, so certificates are checked like everywhere else in the app.
 *
 * Ports: 443 first. The home network refused 6667 and 6697 for the TV and let 80 and 443 through (2026-12-11,
 *). Twitch documents 6697 for IRC over TLS, so it is the second one. The documented WebSocket
 * (irc-ws.chat.twitch.tv:443) needs one more round trip for its upgrade: measured from the PC on 2026-12-22, to the end
 * of the JOIN 760-840 ms on 443, 1,220 ms over the WebSocket, 590-630 ms in plain text on port 80. The server resumes
 * no TLS session, so every connection pays the full handshake (two round trips of 180 ms).
 */
#include "chatnet.h"
#include "log.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#endif

#define HOST "irc.chat.twitch.tv"
#define CONNECT_MS 8000L        /* TCP and TLS together, per attempt */
#define SEND_WAIT_MS 10000

static const int TLS_PORTS[] = { 443, 6697 }, PLAIN_PORTS[] = { 80, 6667 };
enum { NPORTS = 2 };
static int tls_first;           /* index of the TLS port that worked last */

struct ChatNet {
    CURL *c;
    curl_socket_t fd;
    int port, tls;
};

/* libcurl of net.c (not part of net.h) */
void *net_curl_fn(const char *name);
const char *net_ca_path(void);

static struct {
    CURL *(*init)(void);
    CURLcode (*setopt)(CURL *, CURLoption, ...);
    CURLcode (*perform)(CURL *);
    CURLcode (*getinfo)(CURL *, CURLINFO, ...);
    void (*cleanup)(CURL *);
    CURLcode (*send)(CURL *, const void *, size_t, size_t *);
    CURLcode (*recv)(CURL *, void *, size_t, size_t *);
} K;

static int curl_ready(void)
{
    if (K.recv) return 1;
    *(void **)&K.init = net_curl_fn("curl_easy_init");
    *(void **)&K.setopt = net_curl_fn("curl_easy_setopt");
    *(void **)&K.perform = net_curl_fn("curl_easy_perform");
    *(void **)&K.getinfo = net_curl_fn("curl_easy_getinfo");
    *(void **)&K.cleanup = net_curl_fn("curl_easy_cleanup");
    *(void **)&K.send = net_curl_fn("curl_easy_send");
    if (!K.init || !K.setopt || !K.perform || !K.getinfo || !K.cleanup || !K.send) return 0;
    *(void **)&K.recv = net_curl_fn("curl_easy_recv");
    return K.recv != NULL;
}

#ifdef _WIN32
typedef int (WSAAPI *PollFn)(WSAPOLLFD *, ULONG, INT);
static void wait_sock(curl_socket_t fd, int out, int ms)
{
    static PollFn poll_fn;
    if (!poll_fn) {
        HMODULE h = LoadLibraryA("ws2_32.dll");
        if (h) *(FARPROC *)&poll_fn = GetProcAddress(h, "WSAPoll");
    }
    WSAPOLLFD p;
    memset(&p, 0, sizeof p);
    p.fd = fd;
    p.events = out ? POLLWRNORM : POLLRDNORM;
    if (!poll_fn || poll_fn(&p, 1, ms) < 0) Sleep((DWORD)(ms > 50 ? 50 : ms));
}
#else
static void wait_sock(curl_socket_t fd, int out, int ms)
{
    struct pollfd p;
    memset(&p, 0, sizeof p);
    p.fd = fd;
    p.events = out ? POLLOUT : POLLIN;
    poll(&p, 1, ms);
}
#endif

static ChatNet *open_port(int port, int tls, int *rc)
{
    *rc = CURLE_FAILED_INIT;
    ChatNet *n = curl_ready() ? calloc(1, sizeof *n) : NULL;
    if (!n) return NULL;
    n->c = K.init();
    if (!n->c) {
        free(n);
        return NULL;
    }
    n->port = port;
    n->tls = tls;
    n->fd = CURL_SOCKET_BAD;
    char url[64];
    snprintf(url, sizeof url, "%s://%s:%d/", tls ? "https" : "http", HOST, port);
    K.setopt(n->c, CURLOPT_URL, url);
    K.setopt(n->c, CURLOPT_CONNECT_ONLY, 1L);
    /* no protocol by ALPN: this is IRC, and the h2 path of the TV's libcurl 8.7.1 crashed */
    K.setopt(n->c, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    K.setopt(n->c, CURLOPT_SSL_ENABLE_ALPN, 0L);
    K.setopt(n->c, CURLOPT_NOSIGNAL, 1L);
    K.setopt(n->c, CURLOPT_CONNECTTIMEOUT_MS, CONNECT_MS);
    const char *ca = net_ca_path();
    if (ca && *ca) K.setopt(n->c, CURLOPT_CAINFO, ca);
    *rc = (int)K.perform(n->c);
    if (*rc == CURLE_OK && K.getinfo(n->c, CURLINFO_ACTIVESOCKET, &n->fd) == CURLE_OK && n->fd != CURL_SOCKET_BAD)
        return n;
    if (*rc == CURLE_OK) *rc = CURLE_COULDNT_CONNECT;
    fprintf(stderr, "chat: port %d failed (curl %d)\n", port, *rc);
    chatnet_close(n);
    return NULL;
}

/* What a failed TLS attempt says about plain text (CURLcode values, as in net_classify). The name did not resolve: the
 * network is down. The certificate does not verify (51, 60, 83, 90, 91) or the CA bundle is missing (77): somebody else
 * may be answering in Twitch's place, or the clock is wrong; plain text would hand over exactly what TLS just refused. */
static int may_go_plain(int rc)
{
    switch (rc) {
    case 5: case 6: case 51: case 60: case 77: case 83: case 90: case 91: return 0;
    default: return rc != 0;
    }
}

/* The TLS ports, the one that worked last first; *rc is the first reason that rules plain text out, else the last */
static ChatNet *open_tls(int *rc, int (*stopped)(void *ud), void *ud)
{
    int first = tls_first;
    *rc = 0;
    for (int i = 0; i < NPORTS && !stopped(ud); i++) {
        int k = (first + i) % NPORTS, r;
        ChatNet *n = open_port(TLS_PORTS[k], 1, &r);
        if (n) {
            tls_first = k;
            return n;
        }
        *rc = r;
        if (!may_go_plain(r)) return NULL;
    }
    return NULL;
}

ChatNet *chatnet_open(int (*stopped)(void *ud), void *ud)
{
#ifndef _WIN32
    /* a write to a line that has just dropped must not end the app: a libcurl that leaves the socket to OpenSSL writes
     * without MSG_NOSIGNAL (this is the chat's own thread) */
    sigset_t pipe_sig;
    sigemptyset(&pipe_sig);
    sigaddset(&pipe_sig, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_sig, NULL);
#endif
    int rc, why;
    ChatNet *n = open_tls(&rc, stopped, ud), *plain = NULL;
    if (n || !may_go_plain(rc)) return n;
    /* TLS or the network? A plain port that answers proves that the network and the server are there. */
    for (int i = 0; i < NPORTS && !plain && !stopped(ud); i++) plain = open_port(PLAIN_PORTS[i], 0, &why);
    if (!plain) return NULL;
    n = open_tls(&rc, stopped, ud);
    if (n || !may_go_plain(rc) || stopped(ud)) {     /* the network had only just come back, or nobody waits any more */
        chatnet_close(plain);
        return n;
    }
    LOGA(LA_CHAT, LOG_WARN, "chat: TLS to " HOST " fails (curl %d) while port %d answers: reading the chat UNENCRYPTED",
         rc, plain->port);
    return plain;
}

int chatnet_port(const ChatNet *n) { return n->port; }
int chatnet_secure(const ChatNet *n) { return n->tls; }

void chatnet_wrong_port(const ChatNet *n)
{
    if (n->tls && n->port == TLS_PORTS[tls_first]) tls_first = (tls_first + 1) % NPORTS;
}

int chatnet_send(ChatNet *n, const char *text)
{
    size_t len = strlen(text);
    int waited = 0;
    while (len) {
        size_t k = 0;
        CURLcode rc = K.send(n->c, text, len, &k);
        if (rc == CURLE_AGAIN) {
            if (waited >= SEND_WAIT_MS) return -1;
            wait_sock(n->fd, 1, 200);
            waited += 200;
            continue;
        }
        if (rc != CURLE_OK) return -1;
        text += k;
        len -= k;
    }
    return 0;
}

int chatnet_recv(ChatNet *n, char *buf, int cap, int ms)
{
    /* first what TLS has decrypted already: the socket is quiet then */
    for (int i = 0; i < 2; i++) {
        size_t k = 0;
        CURLcode rc = K.recv(n->c, buf, (size_t)cap, &k);
        if (rc == CURLE_OK) return k ? (int)k : -1;
        if (rc != CURLE_AGAIN) return -1;
        if (!i) wait_sock(n->fd, 0, ms);
    }
    return 0;
}

void chatnet_close(ChatNet *n)
{
    if (!n) return;
    K.cleanup(n->c);
    free(n);
}
