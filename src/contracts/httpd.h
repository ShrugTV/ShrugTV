/* CONTRACT v1 - owner: P00b, implemented by P15 (companion transport). Destination: src/contracts/httpd.h.
 * LAN server on port 8765 for the unchanged companion web app (companion.md 1-3, 5): one poll loop thread for HTTP
 * and WebSocket, the request gate (private peers, allowed Host, same origin), cookies, keep-alive 60 s, bodies
 * <= 64 000 bytes (411 for chunked without length), static files with ETag/gzip from gen/companion_assets, and the
 * WebSocket protocol (ping 20 s, 1008 close, 10 msg/s rate limit, 500 ms auth recheck).
 * Routes come from REGISTER_HTTP in the file of the package that owns the data; WS message types from REGISTER_WS.
 * Handlers run on the httpd thread: read state through thread-safe getters (hub_get, pref getters, store copies via
 * app_call_sync) and never touch SDL. JSON only through jw.h.
 * A handler never blocks the poll loop on the network: routes that ask Twitch (find tab, /api/stats lookups, 8 s
 * timeouts) call http_defer(), queue a JP_BACKGROUND job and answer from its done() (or any thread) with
 * http_defer_json/_err; the poll loop keeps serving keys, WS pings and other requests meanwhile.
 * v1 notes (P15, cr_P15.md 2), what the transport already does:
 * - Every /api/ request passes Android's authorisation first (!pref_companion_require_pin || session || remembered
 *   device), whatever the flags; failing -> 401 {"error":"not paired"}.
 * - A body over 64 000 bytes reaches the handler as body == NULL with body_len = the declared length (the route
 *   answers Android's 400 {"error":"too large"}); it is drained up to 1 000 000 bytes. A chunked body is decoded (up
 *   to 64 000 bytes).
 * - Method "*" in REGISTER_HTTP takes every method (the route checks it, as Android does); a path registered only for
 *   other methods answers 405 {"error":"method"}; an unknown /api/ path 404 {"error":"unknown"}.
 * - /p/<token>, POST /api/pin, the page's files, /manifest.json and the cookie renewal of /api/state for a
 *   remembered device (renewCookie) are served by httpd.c itself.
 * - pair_devices writes the array of /api/devices ([{id,name,paired,seen}], last seen first); pair_forget restarts
 *   the server 500 ms later (Companion.restart); pair_offer returns -1 without a running server or LAN address. */
#ifndef SHRUG_HTTPD_H
#define SHRUG_HTTPD_H

#include <stddef.h>

struct JsonW;

/* REGISTER_HTTP flags */
enum {
    HTTP_AUTH        = 1,     /* a real pairing (session or remembered device) even with the PIN off, the rule of
                                 /api/log (else 401 {"error":"not paired"}) */
    HTTP_SAME_ORIGIN = 2,     /* every method except GET: Origin absent or http://<Host> (else 403 {"error":"origin"}) */
    HTTP_BODY_JSON   = 4,     /* body must parse as JSON (else 400 {"error":"bad json"}) */
    HTTP_PREFIX      = 8      /* path matches as a prefix ("/api/category/") */
};

/* REGISTER_HTTP handler return values */
enum { HTTP_DONE = 0, HTTP_DEFERRED = 1 };

typedef struct HttpReq {
    const char *method, *path, *query;
    const char *host, *origin, *cookie, *accept_lang, *accept_enc, *if_none_match, *user_agent;   /* cookie: the
                                                                         whole Cookie header */
    const char *body;
    size_t body_len;
    char peer[48];
    int peer_private;
    char device_id[64];           /* the remembered device's 12-hex id, "session" for a QR/PIN session, "" when not
                                     paired (also when allowed because the PIN is off) */
} HttpReq;

typedef struct HttpResp HttpResp;   /* opaque; filled through the helpers below */

int  httpd_start(int port);         /* REGISTER_INIT of the companion when pref_companion_enabled; 0 = listening */
void httpd_stop(void);              /* linger 120 s after the app went to the background (login_misc-29) */
int  httpd_running(void);
const char *http_query(const HttpReq *r, const char *name, char *buf, size_t n);   /* URL-decoded, NULL = absent */
const char *http_path_tail(const HttpReq *r, const char *prefix);                  /* for HTTP_PREFIX routes */

void http_status(HttpResp *o, int code);
void http_header(HttpResp *o, const char *name, const char *value);
void http_body(HttpResp *o, const void *data, size_t n, const char *content_type);
void http_json(HttpResp *o, int code, struct JsonW *w);      /* application/json; charset=utf-8, no-store; takes w */
void http_err(HttpResp *o, int code, const char *error);     /* {"error":"..."} exactly */
void http_set_cookie(HttpResp *o, const char *cookie);

/* Deferred answers. http_defer() inside the handler (which then returns HTTP_DEFERRED) detaches the response; exactly
 * one of the completions below must follow, from any thread. If the client went away meanwhile the completion only
 * frees. The server answers 503 {"error":"timeout"} itself after 15 s and ignores a later completion. */
typedef struct HttpDefer HttpDefer;
HttpDefer *http_defer(HttpResp *o);
void http_defer_json(HttpDefer *d, int code, struct JsonW *w);   /* takes w */
void http_defer_err(HttpDefer *d, int code, const char *error);

/* Pairing (companion.md 2): offer with PIN, sessions, tries, trusted devices (priv/companion_devices.json).
 * Any thread (own mutex): the pair/devices screens call these on the main thread, the gate reads them on httpd. */
int  pair_offer(char *pin, size_t pin_n, char *url, size_t url_n);   /* new offer, valid 2 min */
void pair_cancel(void);
int  pair_devices(struct JsonW *w);                                  /* for the devices screen and /api/devices */
int  pair_forget(const char *device_id);                             /* NULL = forget all */
int  pair_lan_url(char *out, size_t n);                              /* "http://192.168.0.x:8765/" */

/* ---- WebSocket ----
 * A WsConn pointer is valid only inside the REGISTER_WS handler that received it (httpd thread). Code that sends later
 * or from another thread (chat mirror subscriptions, hub state) keeps ws_id() and uses ws_send_to(); an id of a closed
 * socket is never reused and makes ws_send_to return -1. */
typedef struct WsConn WsConn;
int  ws_send(WsConn *c, const char *type, const char *json_payload);   /* {"t":type,"d":payload}; handler only */
unsigned ws_id(const WsConn *c);                                       /* > 0, unique for the process lifetime */
int  ws_send_to(unsigned id, const char *type, const char *json_payload);   /* any thread; -1 = closed/unknown */
void ws_broadcast(const char *type, const char *json_payload);         /* all authorised sockets; any thread */
void ws_close(WsConn *c, int code, const char *reason);                /* handler only */
void ws_close_id(unsigned id, int code, const char *reason);           /* any thread (device forgotten) */
const char *ws_device(const WsConn *c);                                /* handler only */

/* v1 append (P15, cr_P15.md 1). Handler only (httpd thread, during the call). */
int http_body_chunked(const HttpReq *r);   /* body came chunked without Content-Length: the settings routes answer
                                              411 {"error":"length required"} (CompanionServer.settings) */
int http_same_origin(const HttpReq *r);    /* CompanionServer.sameOrigin: Host allowed and Origin absent or exactly
                                              http://<Host> */

#endif
