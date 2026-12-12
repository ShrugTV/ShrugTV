/* CONTRACT v1 - owner: P00b, implemented by P07 (net.c exists); replay/record by P00a in src/sys/netreplay.c (wave 0).
 * Destination: src/sys/net.h. HTTP(S) through the TV's own libcurl, opened at run time (dlopen).
 * The old plain mutex becomes a priority gate: when the running request ends, the waiting request with the best
 * NetPrio goes next (FIFO within a priority). Requests take a warm CURL easy handle from one process-wide pool
 * (keep-alive, TLS session, CA store; a handle that talked to the same host recently first, up to four hosts per
 * handle) and share one DNS cache and TLS session cache (CURLSH, no shared connections), so
 * short-lived threads start warm too.
 * True parallel TLS stays an experiment behind SHRUG_NET_PARALLEL until measured on the TV. */
#ifndef SHRUG_NET_H
#define SHRUG_NET_H

#include <stddef.h>

typedef struct {
    char *data;     /* zero-terminated */
    size_t len;
    long status;    /* HTTP status, 0 = no answer */
} Buf;

typedef enum { NETP_PLAY = 0, NETP_PREFETCH = 1, NETP_VISIBLE = 2, NETP_IMAGE = 3, NETP_BACKGROUND = 4 } NetPrio;

typedef struct {
    NetPrio prio;
    long timeout_ms;                /* 0 = 10 000 */
    const char *const *headers;     /* NULL-terminated "Name: value" list, or NULL */
    const char *body;               /* NULL = GET (unless method says otherwise) */
    const char *method;             /* NULL = GET/POST by body; "DELETE", "PATCH", "PUT" */
    long max_bytes;                 /* 0 = unlimited */
} NetOpts;

/* Loads libcurl; ca_file is the CA bundle shipped with the app (NULL: the library's default). 0 = ok. */
int  net_init(const char *ca_file);
/* 0 = an answer came (any status). Thread-safe; blocks the calling worker. */
int  net_request_ex(const char *url, const NetOpts *o, Buf *out);
/* Legacy form: NETP_VISIBLE, 10 s. headers: NULL-terminated list. */
int  net_request(const char *url, const char *const *headers, const char *body, Buf *out);
void buf_free(Buf *b);
void net_escape(const char *s, char *out, size_t n);           /* percent-encoding */
/* PC test mode: SHRUG_NET_REPLAY=<dir> answers from recorded files keyed by method+URL+body hash;
 * SHRUG_NET_RECORD=<dir> records them (bodies and status only: no request headers, so no token lands on disk;
 * query values named token/sig/client_id are replaced by "REDACTED" in the key). */
/* Implemented in netreplay.c (P00a); on the TV build both are no-ops (net_replaying() = 0). */
void net_set_replay(const char *dir, int record);
int  net_replaying(void);
/* Internal hooks between net.c (calls them; P00b adds the two calls when moving net.c in wave 0, P07 keeps them)
 * and netreplay.c (P00a). lookup: 1 = answered from the recording (*out filled, the network is not touched).
 * store: called after a real answer while recording. Both return/do nothing unless net_set_replay() was called. */
int  netreplay_lookup(const char *url, const NetOpts *o, Buf *out);
void netreplay_store(const char *url, const NetOpts *o, const Buf *in);
/* v1 append: a URL as it may stand in the log, host and the start of the path without scheme,
 * query or fragment, at most 60 characters (playlist and segment paths are signed). Any thread. */
void net_log_url(const char *url, char *out, size_t n);
/* v1 append: net_request_ex that a caller can abort from another thread. cancel NULL = plain
 * net_request_ex. Once *cancel != 0 the request ends early: before the gate, right after it, on every received block
 * and from libcurl's progress callback (at least once a second while it waits). Returns -1 with status 0 then. */
int  net_request_cancel(const char *url, const NetOpts *o, const volatile int *cancel, Buf *out);

#endif
