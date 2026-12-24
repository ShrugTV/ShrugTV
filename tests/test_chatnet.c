/*
 * Unit test of src/chat/chatnet.c: which ports are tried and when the chat may be read in plain
 * text. libcurl is a fake that answers each port with the scripted CURLcodes and writes down the order.
 */
#include "chatnet.h"

#include <curl/curl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log_stub.h"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* ---- libcurl ---- */
typedef struct { int port, tls; } Fake;
static struct { int port, rc[4], n, used; } script[4];      /* the last code of a port repeats */
static char tried[200];                                     /* "443s 80p " in the order of the attempts */
static int open_handles, http1, no_alpn;
static const char *incoming[8];
static int n_in, at_in;
static char sent[200];
static int send_step;

static CURL *f_init(void) { open_handles++; return calloc(1, sizeof(Fake)); }
static void f_cleanup(CURL *c) { open_handles--; free(c); }
static CURLcode f_setopt(CURL *c, CURLoption o, ...)
{
    va_list ap;
    va_start(ap, o);
    if (o == CURLOPT_URL) {
        const char *u = va_arg(ap, const char *);
        Fake *f = (Fake *)c;
        f->tls = !strncmp(u, "https://irc.chat.twitch.tv:", 27);
        f->port = atoi(u + (f->tls ? 27 : 26));
    } else if (o == CURLOPT_HTTP_VERSION) {
        http1 = va_arg(ap, long) == CURL_HTTP_VERSION_1_1;
    } else if (o == CURLOPT_SSL_ENABLE_ALPN) {
        no_alpn = va_arg(ap, long) == 0;
    }
    va_end(ap);
    return CURLE_OK;
}
static CURLcode f_perform(CURL *c)
{
    Fake *f = (Fake *)c;
    size_t k = strlen(tried);
    snprintf(tried + k, sizeof tried - k, "%d%c ", f->port, f->tls ? 's' : 'p');
    for (int i = 0; i < 4; i++)
        if (script[i].port == f->port) {
            int u = script[i].used < script[i].n - 1 ? script[i].used++ : script[i].n - 1;
            return (CURLcode)script[i].rc[u];
        }
    return CURLE_COULDNT_CONNECT;
}
static CURLcode f_getinfo(CURL *c, CURLINFO i, ...)
{
    (void)c;
    va_list ap;
    va_start(ap, i);
    if (i == CURLINFO_ACTIVESOCKET) *va_arg(ap, curl_socket_t *) = 5;
    va_end(ap);
    return CURLE_OK;
}
/* takes 3 bytes at a time, says "again" first */
static CURLcode f_send(CURL *c, const void *b, size_t n, size_t *k)
{
    (void)c;
    if (send_step++ == 0) return CURLE_AGAIN;
    *k = n < 3 ? n : 3;
    strncat(sent, b, *k);
    return CURLE_OK;
}
static CURLcode f_recv(CURL *c, void *b, size_t n, size_t *k)
{
    (void)c;
    (void)n;
    if (at_in >= n_in || !incoming[at_in]) { at_in++; return CURLE_AGAIN; }
    const char *s = incoming[at_in++];
    *k = strlen(s);
    memcpy(b, s, *k);
    return CURLE_OK;
}

void *net_curl_fn(const char *name);
void *net_curl_fn(const char *name)
{
#define F(s, f) if (!strcmp(name, s)) return (void *)f
    F("curl_easy_init", f_init);
    F("curl_easy_setopt", f_setopt);
    F("curl_easy_perform", f_perform);
    F("curl_easy_getinfo", f_getinfo);
    F("curl_easy_cleanup", f_cleanup);
    F("curl_easy_send", f_send);
    F("curl_easy_recv", f_recv);
    return NULL;
}
const char *net_ca_path(void);
const char *net_ca_path(void) { return "ca.pem"; }

/* ---- */
static int stop_after = 1000;      /* attempts until the chat is left */
static int stopped(void *ud)
{
    (void)ud;
    int n = 0;
    for (const char *p = tried; *p; p++) n += *p == ' ';
    return n >= stop_after;
}

/* results of the ports 443, 6697, 80, 6667: up to four codes each, -1 ends them */
static void set(int i, int port, const int *rc)
{
    script[i].port = port;
    script[i].n = script[i].used = 0;
    while (script[i].n < 4 && rc[script[i].n] >= 0) { script[i].rc[script[i].n] = rc[script[i].n]; script[i].n++; }
}
#define SCRIPT(a, b, c, d) do { int x0[] = a, x1[] = b, x2[] = c, x3[] = d; \
    set(0, 443, x0); set(1, 6697, x1); set(2, 80, x2); set(3, 6667, x3); tried[0] = 0; } while (0)
#define R(...) { __VA_ARGS__, -1 }

int main(void)
{
    ChatNet *n;

    /* TLS on 443, nothing else is touched */
    SCRIPT(R(0), R(0), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(n && chatnet_secure(n) && chatnet_port(n) == 443 && !strcmp(tried, "443s "));
    CHECK(http1 && no_alpn);
    chatnet_close(n);
    CHECK(open_handles == 0);

    /* 443 refused: 6697, and next time that one first */
    SCRIPT(R(7), R(0), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(n && chatnet_secure(n) && chatnet_port(n) == 6697 && !strcmp(tried, "443s 6697s "));
    chatnet_close(n);
    tried[0] = 0;
    n = chatnet_open(stopped, NULL);
    CHECK(n && !strcmp(tried, "6697s "));
    /* it answered, but no chat came: the other port goes first again */
    chatnet_wrong_port(n);
    chatnet_close(n);
    SCRIPT(R(0), R(0), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(n && !strcmp(tried, "443s "));
    chatnet_close(n);

    /* no network: no name, no port answers */
    SCRIPT(R(6), R(6), R(0), R(0));
    CHECK(!chatnet_open(stopped, NULL) && !strcmp(tried, "443s "));
    SCRIPT(R(28), R(28), R(28), R(7));
    CHECK(!chatnet_open(stopped, NULL) && !strcmp(tried, "443s 6697s 80p 6667p "));

    /* a certificate that does not verify (51, 60) or no CA bundle (77): never plain text, although port 80 answers */
    SCRIPT(R(60), R(35), R(0), R(0));
    CHECK(!chatnet_open(stopped, NULL) && !strchr(tried, 'p'));
    SCRIPT(R(7), R(60), R(0), R(0));
    CHECK(!chatnet_open(stopped, NULL) && !strcmp(tried, "443s 6697s "));
    SCRIPT(R(77), R(77), R(0), R(0));
    CHECK(!chatnet_open(stopped, NULL) && !strchr(tried, 'p'));
    CHECK(open_handles == 0);

    /* TLS fails while port 80 answers, and fails again: plain text, said so by chatnet_secure */
    SCRIPT(R(35), R(7), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(n && !chatnet_secure(n) && chatnet_port(n) == 80 && !strcmp(tried, "443s 6697s 80p 443s 6697s "));
    CHECK(open_handles == 1);
    chatnet_close(n);
    /* the next connection starts with TLS again */
    SCRIPT(R(0), R(0), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(n && chatnet_secure(n) && !strcmp(tried, "443s "));
    chatnet_close(n);

    /* the network came back in between: port 80 answers, and then TLS does too */
    SCRIPT(R(7, 0), R(7), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(n && chatnet_secure(n) && !strcmp(tried, "443s 6697s 80p 443s "));
    CHECK(open_handles == 1);
    chatnet_close(n);
    /* ... or a certificate error does: no plain text */
    SCRIPT(R(7, 60), R(7), R(0), R(0));
    CHECK(!chatnet_open(stopped, NULL) && open_handles == 0);

    /* the channel is left meanwhile: no further attempt, nothing stays open */
    SCRIPT(R(7), R(7), R(0), R(0));
    stop_after = 1;
    CHECK(!chatnet_open(stopped, NULL) && !strcmp(tried, "443s ") && open_handles == 0);
    tried[0] = 0;
    stop_after = 3;
    CHECK(!chatnet_open(stopped, NULL) && !strcmp(tried, "443s 6697s 80p ") && open_handles == 0);
    stop_after = 1000;

    /* the stream: partial writes, nothing within the time, data, the end */
    SCRIPT(R(0), R(0), R(0), R(0));
    n = chatnet_open(stopped, NULL);
    CHECK(chatnet_send(n, "JOIN #chan\r\n") == 0 && !strcmp(sent, "JOIN #chan\r\n"));
    char buf[32];
    const char *in[] = { NULL, "one", "two", NULL, NULL, "" };
    memcpy(incoming, in, sizeof in);
    n_in = 6;
    CHECK(chatnet_recv(n, buf, sizeof buf, 1) == 3 && !memcmp(buf, "one", 3));
    CHECK(chatnet_recv(n, buf, sizeof buf, 1) == 3 && !memcmp(buf, "two", 3));
    CHECK(chatnet_recv(n, buf, sizeof buf, 1) == 0);
    CHECK(chatnet_recv(n, buf, sizeof buf, 1) == -1);
    chatnet_close(n);
    CHECK(open_handles == 0);

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
