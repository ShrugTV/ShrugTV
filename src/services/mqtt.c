/*
 * MQTT bridge to Home Assistant (P33; login_misc.md 8, companion.md 4 /api/mqtt; Android ha/MqttBridge.kt and
 * ha/MqttSettings.kt). Same topics, discovery and commands as the Android app, so Home Assistant sees the LG like the
 * Fire TV. The pure parts (settings derivations, discovery JSON, followed list, state JSON) are in ha.c.
 *
 * Threads (ARCHITECTURE.md 2, "mqtt ... as httpd"):
 *  - main: settings (the password moves into priv/mqtt.json, the field keeps the mask), start/stop, the 1.5 s restart
 *    after a pref_mqtt_* change, the 120 s linger after the app went to the background (EV_FOREGROUND), hub events
 *    (EV_HUB_EVENT from hub.c) and the followed-channels list (a JP_IDLE job, built in its done()).
 *  - one bridge thread per start(): a small MQTT 3.1.1 client over a plain TCP socket (CONNECT with Last Will,
 *    PUBLISH QoS 1, SUBSCRIBE, UNSUBSCRIBE, PINGREQ, reconnect 1..60 s doubling) and MqttBridge's session: owner check,
 *    orphan removal, online, discovery, state, commands to hub_dispatch, the state collector (1 s debounce, interval
 *    while something plays), the outgoing queue. The UI thread never waits on the network; stop() only sets a flag,
 *    the thread says goodbye (offline, DISCONNECT) and ends by itself.
 *  - httpd: mqtt_info_json for GET /api/mqtt (api_mqtt.c) copies the settings through app_call_sync.
 * Every publish is QoS 1 and fire-and-forget like HiveMQ's async client: a PUBACK is consumed, nothing is resent; a
 * publish while not connected is dropped.
 *
 * Deviations, all invisible in Home Assistant (docs/arch/P33.md): ssl:// is not supported yet (status
 * "error: ..."); the device hash is a random id kept in priv/mqtt.json instead of SHA-256(ANDROID_ID); the model name
 * comes from /var/run/nyx/device_info.json (assumption, TV check).
 */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#endif

#include "app.h"
#include "account.h"
#include "crypto.h"
#include "events.h"
#include "hub.h"
#include "jobs.h"
#include "jw.h"
#include "log.h"
#include "netstat.h"
#include "clock.h"
#include "model.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "tr.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
/* Winsock is opened at run time like in chat.c and httpd.c: the PC build links no extra import library. */
#define MQ_WS_FUNCS(X) X(WSAStartup) X(WSAGetLastError) X(socket) X(connect) X(send) X(recv) X(closesocket) \
    X(setsockopt) X(getsockopt) X(getaddrinfo) X(freeaddrinfo) X(WSAPoll) X(ioctlsocket) X(shutdown)
#define MQ_WS_FIELD(f) __typeof__(&f) f;
static struct { MQ_WS_FUNCS(MQ_WS_FIELD) } mws;
static int net_load(void)
{
    static volatile LONG state;   /* 0 not tried, 1 ok, 2 failed */
    if (state == 0) {
        HMODULE h = LoadLibraryA("ws2_32.dll");
        int ok = h != NULL;
#define MQ_WS_FIND(f) if (ok && !(*(FARPROC *)&mws.f = GetProcAddress(h, #f))) ok = 0;
        MQ_WS_FUNCS(MQ_WS_FIND)
        WSADATA wsa;
        if (ok && mws.WSAStartup(MAKEWORD(2, 2), &wsa)) ok = 0;
        state = ok ? 1 : 2;
    }
    return state == 1 ? 0 : -1;
}
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define S_SEND(s, b, n) mws.send((s), (const char *)(b), (int)(n), 0)
#define S_RECV(s, b, n) mws.recv((s), (char *)(b), (int)(n), 0)
#define S_CLOSE(s) mws.closesocket(s)
static int poll_in(sock_t s, int ms)
{
    WSAPOLLFD p = { s, POLLRDNORM, 0 };
    int r = mws.WSAPoll(&p, 1, ms);
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}
static int poll_out(sock_t s, int ms)
{
    WSAPOLLFD p = { s, POLLWRNORM, 0 };
    int r = mws.WSAPoll(&p, 1, ms);
    if (r > 0 && (p.revents & (POLLERR | POLLHUP))) return -1;
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}
static void set_blocking(sock_t s, int on) { u_long v = on ? 0 : 1; mws.ioctlsocket(s, FIONBIO, &v); }
static int connect_pending(void) { int e = mws.WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
static SRWLOCK mx_ = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&mx_); }
static void unlock(void) { ReleaseSRWLockExclusive(&mx_); }
static uint64_t mono_ms(void) { return GetTickCount64(); }
static void nap(unsigned ms) { Sleep(ms); }
static DWORD WINAPI thread_entry(LPVOID ud);
static int thread_spawn(void *ud)
{
    HANDLE h = CreateThread(NULL, 0, thread_entry, ud, 0, NULL);
    if (!h) return -1;
    CloseHandle(h);
    return 0;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
static int net_load(void) { return 0; }
typedef int sock_t;
#define BAD_SOCK (-1)
#define S_SEND(s, b, n) send((s), (b), (n), MSG_NOSIGNAL)
#define S_RECV(s, b, n) recv((s), (b), (n), 0)
#define S_CLOSE(s) close(s)
static int poll_in(sock_t s, int ms)
{
    struct pollfd p = { s, POLLIN, 0 };
    int r = poll(&p, 1, ms);
    if (r < 0 && errno == EINTR) return 0;
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}
static int poll_out(sock_t s, int ms)
{
    struct pollfd p = { s, POLLOUT, 0 };
    int r = poll(&p, 1, ms);
    if (r < 0 && errno == EINTR) return 0;
    if (r > 0 && (p.revents & (POLLERR | POLLHUP))) return -1;
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}
static void set_blocking(sock_t s, int on)
{
    int f = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? (f & ~O_NONBLOCK) : (f | O_NONBLOCK));
}
static int connect_pending(void) { return errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EINTR; }
static pthread_mutex_t mx_ = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&mx_); }
static void unlock(void) { pthread_mutex_unlock(&mx_); }
static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}
static void nap(unsigned ms) { struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }
static void *thread_entry(void *ud);
static int thread_spawn(void *ud)
{
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&t, &a, thread_entry, ud);
    pthread_attr_destroy(&a);
    return r ? -1 : 0;
}
#endif

/* ---- ha.c (P33 has no header of its own; cr_P33.md 1) ---- */
enum { HA_INFO = 1, HA_AVATAR = 2, HA_PREVIEW = 4, HA_EVENTS = 8, HA_FOLLOWED = 16, HA_CONTROLS = 32, HA_ALL = 63 };
typedef struct HaDisc {
    char device_id[64], device_name[128], model[96], sw_version[40];
    int commands;
    char topic_prefix[72], discovery_prefix[72];
    unsigned groups;
    char base[144], node_id[80];
    char owner_topic[160], discovery_root[176], availability_topic[176], state_topic[160], event_topic[160];
    char followed_topic[160], command_wildcard[160];
} HaDisc;
typedef struct HaFollowItem {
    const char *login, *name, *game, *title;
    long long viewers;
    int favorite;
} HaFollowItem;
typedef void (*HaConfigFn)(const char *topic, const char *payload, void *ud);
void ha_normalise_url(const char *raw, char *out, size_t n);
int  ha_url_usable(const char *url);
void ha_topic_prefix(const char *raw, char *out, size_t n);
void ha_discovery_prefix(const char *raw, char *out, size_t n);
void ha_device_id_from(const char *name, const char *hash, char *out, size_t n);
void ha_disc_init(HaDisc *d, const char *device_id, const char *device_name, const char *model, const char *sw_version,
                  int commands, const char *topic_prefix, const char *discovery_prefix, unsigned groups);
int  ha_disc_configs(const HaDisc *d, const char (*qualities)[40], int n_qualities, HaConfigFn fn, void *ud);
void ha_disc_counts_json(const HaDisc *d, JsonW *w);
char *ha_followed_build(const HaFollowItem *live, int n_live, const HaFollowItem *followed, int n_followed,
                        long long now_ms);
int  ha_state_json(const HubState *s, long long now_ms, const char *app_version, JsonW *w);
int  ha_state_active(const HubState *s);

/* ---- this file's functions used by api_mqtt.c and tests/test_mqtt.c ---- */
int  mqtt_info_json(JsonW *w);
const char *mqtt_status_text(char *buf, size_t n);
void mqtt_start(void);
void mqtt_stop(void);
int  mqtt_running(void);

#define TAG "MqttBridge"
#define MASK "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"
#define LINGER_MS 120000u
#define RESTART_MS 1500u
#define FOLLOWED_INTERVAL_MS 60000u
#define KEEP_ALIVE_S 30
#define CONNECT_TIMEOUT_MS 10000u
#define DEFAULT_INTERVAL_S 60
#define EV_HUB_EVENT EV_PKG(16, 0)   /* hub.c: data = the event JSON {"event_type":..., ...} (freed by the bus) */
#define MAX_PACKET (1u << 20)
#define OUTQ_MAX 64

/* timing, shortened by the tests (mqtt__set_timing) */
static unsigned owner_wait_ms = 1500, debounce_ms = 1000, reconnect_first_ms = 1000, reconnect_max_ms = 60000;
static unsigned tick_ms = 250;

/* ------------------------------------------------------------------------------------------- settings */

typedef struct MqttCfg {
    int enabled, usable, tls, commands, interval_s;
    char url[300], host[256], user[160], password[256];
    int port;
    char device_id[64], device_name[128], model[96], hash[16];
    char topic_prefix[72], discovery_prefix[72];
    unsigned groups;
} MqttCfg;

/* priv/mqtt.json (never exported): the password, obfuscated like auth.json; the device hash; the device ids taken
 * because another TV uses the name (MqttBridge.idFor, "id_for_<prefix>/<id>"). Main thread only. */
static struct {
    int loaded;
    char password[256];
    char hash[16];
    int n_ids;
    char id_key[8][160], id_val[8][64];
} sec;

#define OBF_KEY "ShrugTV/mqtt/v1"

static void keystream_xor(const unsigned char nonce[16], unsigned char *d, size_t n)
{
    unsigned char in[sizeof OBF_KEY - 1 + 16 + 4], ks[32];
    memcpy(in, OBF_KEY, sizeof OBF_KEY - 1);
    memcpy(in + sizeof OBF_KEY - 1, nonce, 16);
    for (size_t off = 0, blk = 0; off < n; off += 32, blk++) {
        unsigned char *c = in + sizeof OBF_KEY - 1 + 16;
        c[0] = (unsigned char)(blk >> 24); c[1] = (unsigned char)(blk >> 16); c[2] = (unsigned char)(blk >> 8); c[3] = (unsigned char)blk;
        sha256(in, sizeof in, ks);
        for (size_t i = 0; i < 32 && off + i < n; i++) d[off + i] ^= ks[i];
    }
}

static void sec_save(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kint(&w, "v", 1);
    jw_kstr(&w, "hash", sec.hash);
    if (sec.password[0]) {
        unsigned char nonce[16], d[256];
        size_t n = strlen(sec.password);
        if (rand_bytes(nonce, sizeof nonce) != 0) for (int i = 0; i < 16; i++) nonce[i] = (unsigned char)(rand() & 255);
        memcpy(d, sec.password, n);
        keystream_xor(nonce, d, n);
        char nb[32], db[400];
        base64_enc(nonce, sizeof nonce, nb, sizeof nb);
        base64_enc(d, n, db, sizeof db);
        jw_kstr(&w, "n", nb);
        jw_kstr(&w, "d", db);
    }
    jw_key(&w, "ids");
    jw_obj(&w);
    for (int i = 0; i < sec.n_ids; i++) jw_kstr(&w, sec.id_key[i], sec.id_val[i]);
    jw_end(&w);
    jw_end(&w);
    if (!w.oom && priv_write("mqtt", jw_cstr(&w)) != 0) LOGE(TAG, "could not store the MQTT settings");
    jw_free(&w);
}

static void sec_load(void)
{
    if (sec.loaded) return;
    sec.loaded = 1;
    char *t = NULL;
    if (priv_read("mqtt", &t) == 0 && t) {
        Sj *o = sj_parse(t);
        if (o) {
            snprintf(sec.hash, sizeof sec.hash, "%s", sj_str(o, "hash"));
            unsigned char nonce[16], d[300];
            int nn = base64_dec(sj_str(o, "n"), nonce, sizeof nonce);
            int dn = base64_dec(sj_str(o, "d"), d, sizeof d - 1);
            if (nn == 16 && dn > 0 && dn < (int)sizeof sec.password) {
                keystream_xor(nonce, d, (size_t)dn);
                memcpy(sec.password, d, (size_t)dn);
                sec.password[dn] = 0;
            }
            Sj *ids = sj_get(o, "ids");
            if (ids && ids->type == SJ_OBJ) {
                for (int i = 0; i < sj_len(ids) && sec.n_ids < 8; i++) {
                    const Sj *m = sj_at(ids, i);
                    if (!m || !m->key || m->type != SJ_STR) continue;
                    snprintf(sec.id_key[sec.n_ids], sizeof sec.id_key[0], "%s", m->key);
                    snprintf(sec.id_val[sec.n_ids], sizeof sec.id_val[0], "%s", m->str ? m->str : "");
                    sec.n_ids++;
                }
            }
            sj_free(o);
        }
    }
    free(t);
    int hex = strlen(sec.hash) == 8;
    for (int i = 0; hex && i < 8; i++) hex = (sec.hash[i] >= '0' && sec.hash[i] <= '9') || (sec.hash[i] >= 'a' && sec.hash[i] <= 'f');
    if (!hex) {
        /* MqttSettings.deviceHash: 4 bytes as 8 hex characters; webOS has no ANDROID_ID, so a random id kept here */
        unsigned char r[4];
        if (rand_bytes(r, sizeof r) != 0) for (int i = 0; i < 4; i++) r[i] = (unsigned char)(rand() & 255);
        hex_lower(r, 4, sec.hash);
        sec_save();
    }
}

static const char *sec_id_for(const char *key)
{
    for (int i = 0; i < sec.n_ids; i++) if (!strcmp(sec.id_key[i], key)) return sec.id_val[i];
    return NULL;
}

static void sec_set_id(const char *key, const char *val)
{
    int at = -1;
    for (int i = 0; i < sec.n_ids; i++) if (!strcmp(sec.id_key[i], key)) at = i;
    if (at < 0) at = sec.n_ids < 8 ? sec.n_ids++ : 7;
    snprintf(sec.id_key[at], sizeof sec.id_key[0], "%s", key);
    snprintf(sec.id_val[at], sizeof sec.id_val[0], "%s", val);
    sec_save();
}

/* Build.MODEL: the TV's model from nyx (assumption until the TV check, P37), "PC" in the PC build */
static const char *model_name(void)
{
    static char model[96];
    if (model[0]) return model;
#ifdef SHRUG_WINDOWS
    snprintf(model, sizeof model, "Windows PC");   /* */
#else
    snprintf(model, sizeof model, "%s", app_is_tv() ? "webOS TV" : "PC");
#endif
    if (!app_is_tv()) return model;
    FILE *f = fopen("/var/run/nyx/device_info.json", "rb");
    if (!f) return model;
    char buf[4096];
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = 0;
    Sj *j = sj_parse(buf);
    static const char *const KEYS[] = { "model_name", "modelName", "device_name" };
    for (int i = 0; j && i < 3; i++)
        if (*sj_str(j, KEYS[i])) { snprintf(model, sizeof model, "%s", sj_str(j, KEYS[i])); break; }
    sj_free(j);
    return model;
}

static void trim_copy(const char *in, char *out, size_t n)
{
    while (*in == ' ' || (*in >= 9 && *in <= 13)) in++;
    snprintf(out, n, "%s", in);
    size_t l = strlen(out);
    while (l && (out[l - 1] == ' ' || (out[l - 1] >= 9 && out[l - 1] <= 13))) out[--l] = 0;
}

/* host and port of a normalised URL (java.net.URI): "tcp://h:1883", "ssl://[::1]:8883" */
static void url_host_port(const char *url, int tls, char *host, size_t hn, int *port)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *end;
    if (*p == '[') {
        end = strchr(p, ']');
        if (!end) end = p + strlen(p);
        snprintf(host, hn, "%.*s", (int)(end - p - 1), p + 1);
        p = *end ? end + 1 : end;
    } else {
        end = p + strcspn(p, ":/?#");
        snprintf(host, hn, "%.*s", (int)(end - p), p);
        p = end;
    }
    int v = 0;
    if (*p == ':') for (p++; *p >= '0' && *p <= '9' && v < 100000; p++) v = v * 10 + (*p - '0');
    *port = v > 0 && v < 65536 ? v : tls ? 8883 : 1883;
}

/* MqttSettings.load without its side effect (main thread): the password comes from priv/mqtt.json */
static void cfg_read(MqttCfg *c)
{
    char raw[512];
    memset(c, 0, sizeof *c);
    sec_load();
    c->enabled = pref_bool(PREF_pref_mqtt_enabled);
    pref_str_copy(PREF_pref_mqtt_url, raw, sizeof raw);
    ha_normalise_url(raw, c->url, sizeof c->url);
    c->usable = c->enabled && ha_url_usable(c->url);
    c->tls = !strncmp(c->url, "ssl://", 6);
    url_host_port(c->url, c->tls, c->host, sizeof c->host, &c->port);
    pref_str_copy(PREF_pref_mqtt_user, raw, sizeof raw);
    trim_copy(raw, c->user, sizeof c->user);
    snprintf(c->password, sizeof c->password, "%s", sec.password);
    snprintf(c->hash, sizeof c->hash, "%s", sec.hash);
    snprintf(c->model, sizeof c->model, "%s", model_name());
    char name[256];
    pref_str_copy(PREF_pref_mqtt_device_name, raw, sizeof raw);
    trim_copy(raw, name, sizeof name);
    ha_device_id_from(name, c->hash, c->device_id, sizeof c->device_id);
    if (name[0]) snprintf(c->device_name, sizeof c->device_name, "%s", name);
    else snprintf(c->device_name, sizeof c->device_name, "ShrugTV %s", c->model);
    c->commands = pref_bool(PREF_pref_mqtt_commands);
    pref_str_copy(PREF_pref_mqtt_topic_prefix, raw, sizeof raw);
    ha_topic_prefix(raw, c->topic_prefix, sizeof c->topic_prefix);
    pref_str_copy(PREF_pref_mqtt_discovery_prefix, raw, sizeof raw);
    ha_discovery_prefix(raw, c->discovery_prefix, sizeof c->discovery_prefix);
    long long iv = pref_int(PREF_pref_mqtt_interval);
    c->interval_s = (int)(iv < 5 ? 5 : iv > 3600 ? 3600 : iv);
    c->groups = HA_CONTROLS;   /* switched by "Allow control from Home Assistant" */
    if (pref_bool(PREF_pref_mqtt_entities_info)) c->groups |= HA_INFO;
    if (pref_bool(PREF_pref_mqtt_entities_avatar)) c->groups |= HA_AVATAR;
    if (pref_bool(PREF_pref_mqtt_entities_preview)) c->groups |= HA_PREVIEW;
    if (pref_bool(PREF_pref_mqtt_entities_events)) c->groups |= HA_EVENTS;
    if (pref_bool(PREF_pref_mqtt_entities_followed)) c->groups |= HA_FOLLOWED;
}

/* MqttSettings.load: a newly typed password replaces the stored one, the mask means "unchanged", an empty field
 * removes it (main thread) */
static void cfg_load(MqttCfg *c)
{
    sec_load();
    char typed[256];
    pref_str_copy(PREF_pref_mqtt_password, typed, sizeof typed);
    if (typed[0] && strcmp(typed, MASK)) {
        snprintf(sec.password, sizeof sec.password, "%s", typed);
        sec_save();
        pref_set_str(PREF_pref_mqtt_password, MASK);
    } else if (!typed[0] && sec.password[0]) {
        sec.password[0] = 0;
        sec_save();
    }
    cfg_read(c);
}

static void override_key(const MqttCfg *c, char *out, size_t n) { snprintf(out, n, "id_for_%s/%s", c->topic_prefix, c->device_id); }

/* ------------------------------------------------------------------------------------- shared state */

typedef struct OutMsg { struct OutMsg *next; char *topic, *payload; int retain; } OutMsg;

typedef struct Bridge {
    unsigned gen;
    int stop;                     /* under mx */
    int connected;                /* under mx */
    MqttCfg cfg;
    HaDisc disc;
    OutMsg *outq, *outq_tail;     /* under mx */
    int n_outq;
} Bridge;

static struct {
    Bridge *cur;                  /* the running bridge, NULL = stopped */
    unsigned gen;
    int threads;
    char status[200];
    long long last_publish_ms, connected_since_ms;
    int have_cfg, have_disc, have_orphaned;
    MqttCfg cfg;                  /* settings of the last start */
    HaDisc disc, orphaned;
    char *followed_sig;           /* FollowedList.signature of the last followed message, NULL = none */
} g = { .status = "off" };

static void set_status_locked(const char *s) { snprintf(g.status, sizeof g.status, "%s", s); }

const char *mqtt_status_text(char *buf, size_t n)
{
    lock();
    snprintf(buf, n, "%s", g.status);
    unlock();
    return buf;
}

int mqtt_running(void)
{
    lock();
    int r = g.cur != NULL;
    unlock();
    return r;
}

/* queue a publish for the current bridge (any thread); dropped while it is not connected (MqttBridge.publish) */
static void enqueue_locked(Bridge *b, const char *topic, const char *payload, int retain)
{
    if (!b || !b->connected || b->n_outq >= OUTQ_MAX) return;
    OutMsg *m = calloc(1, sizeof *m);
    if (!m) return;
    m->topic = strdup(topic);
    m->payload = strdup(payload ? payload : "");
    m->retain = retain;
    if (!m->topic || !m->payload) { free(m->topic); free(m->payload); free(m); return; }
    if (b->outq_tail) b->outq_tail->next = m;
    else b->outq = m;
    b->outq_tail = m;
    b->n_outq++;
}

static void outq_free(OutMsg *m)
{
    while (m) {
        OutMsg *n = m->next;
        free(m->topic);
        free(m->payload);
        free(m);
        m = n;
    }
}

/* ---------------------------------------------------------------------------------- MQTT 3.1.1 codec */

typedef struct { unsigned char *p; size_t n, cap; int oom; } MqBuf;

static void b_put(MqBuf *b, const void *d, size_t n)
{
    if (b->oom) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) cap *= 2;
        unsigned char *p = realloc(b->p, cap);
        if (!p) { b->oom = 1; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void b_u8(MqBuf *b, unsigned v) { unsigned char c = (unsigned char)v; b_put(b, &c, 1); }
static void b_u16(MqBuf *b, unsigned v) { unsigned char c[2] = { (unsigned char)(v >> 8), (unsigned char)v }; b_put(b, c, 2); }
static void b_bin(MqBuf *b, const void *d, size_t n) { b_u16(b, (unsigned)n); b_put(b, d, n); }
static void b_str(MqBuf *b, const char *s) { b_bin(b, s, strlen(s)); }
static void b_free(MqBuf *b) { free(b->p); memset(b, 0, sizeof *b); }

/* fixed header + remaining length + body into out (out is reset); 0 = ok */
static int frame(MqBuf *out, unsigned hdr, const MqBuf *body)
{
    out->n = 0;
    b_u8(out, hdr);
    size_t rem = body ? body->n : 0;
    do {
        unsigned d = rem % 128;
        rem /= 128;
        b_u8(out, rem ? d | 128 : d);
    } while (rem);
    if (body && body->n) b_put(out, body->p, body->n);
    return out->oom || (body && body->oom) ? -1 : 0;
}

int mqtt__enc_connect(MqBuf *out, const char *client_id, const char *user, const char *password, const char *will_topic,
                      const char *will_payload, unsigned keep_alive)
{
    MqBuf b = { 0 };
    b_str(&b, "MQTT");
    b_u8(&b, 4);                                   /* 3.1.1 */
    unsigned flags = 0x02;                         /* clean session */
    if (will_topic) flags |= 0x04 | 0x08 | 0x20;   /* will, QoS 1, retained */
    int has_user = user && *user;
    if (has_user) flags |= 0x80;
    if (has_user && password && *password) flags |= 0x40;   /* HiveMQ simpleAuth: a password only with a user */
    b_u8(&b, flags);
    b_u16(&b, keep_alive);
    b_str(&b, client_id);
    if (will_topic) { b_str(&b, will_topic); b_str(&b, will_payload ? will_payload : ""); }
    if (has_user) b_str(&b, user);
    if (flags & 0x40) b_str(&b, password);
    int r = frame(out, 0x10, &b);
    b_free(&b);
    return r;
}

int mqtt__enc_publish(MqBuf *out, const char *topic, const void *payload, size_t n, int qos, int retain, unsigned pid)
{
    MqBuf b = { 0 };
    b_str(&b, topic);
    if (qos > 0) b_u16(&b, pid);
    b_put(&b, payload, n);
    int r = frame(out, 0x30 | (unsigned)(qos << 1) | (retain ? 1u : 0u), &b);
    b_free(&b);
    return r;
}

int mqtt__enc_subscribe(MqBuf *out, unsigned pid, const char *filter, int qos)
{
    MqBuf b = { 0 };
    b_u16(&b, pid);
    b_str(&b, filter);
    b_u8(&b, (unsigned)qos);
    int r = frame(out, 0x82, &b);
    b_free(&b);
    return r;
}

int mqtt__enc_unsubscribe(MqBuf *out, unsigned pid, const char *filter)
{
    MqBuf b = { 0 };
    b_u16(&b, pid);
    b_str(&b, filter);
    int r = frame(out, 0xA2, &b);
    b_free(&b);
    return r;
}

int mqtt__enc_simple(MqBuf *out, unsigned hdr, int with_pid, unsigned pid)
{
    MqBuf b = { 0 };
    if (with_pid) b_u16(&b, pid);
    int r = frame(out, hdr, &b);
    b_free(&b);
    return r;
}

/* One packet at p[0..n): its total length, 0 = incomplete, -1 = malformed. */
long mqtt__frame(const unsigned char *p, size_t n, unsigned *hdr, size_t *body_off, size_t *body_len)
{
    if (n < 2) return 0;
    size_t rem = 0, mul = 1, i = 1;
    for (;; i++) {
        if (i > 4) return -1;
        if (i >= n) return 0;
        rem += (size_t)(p[i] & 127) * mul;
        mul *= 128;
        if (!(p[i] & 128)) break;
    }
    if (rem > MAX_PACKET) return -1;
    if (n < i + 1 + rem) return 0;
    *hdr = p[0];
    *body_off = i + 1;
    *body_len = rem;
    return (long)(i + 1 + rem);
}

/* PUBLISH body: topic (into topic, NUL-terminated, cut to tn-1), packet id (QoS > 0), payload range. 0 = ok. */
int mqtt__dec_publish(unsigned hdr, const unsigned char *b, size_t n, char *topic, size_t tn, unsigned *pid,
                      const unsigned char **payload, size_t *plen)
{
    if (n < 2) return -1;
    size_t tl = ((size_t)b[0] << 8) | b[1];
    if (2 + tl > n) return -1;
    size_t c = tl < tn - 1 ? tl : tn - 1;
    memcpy(topic, b + 2, c);
    topic[c] = 0;
    size_t off = 2 + tl;
    *pid = 0;
    if ((hdr >> 1) & 3) {
        if (off + 2 > n) return -1;
        *pid = ((unsigned)b[off] << 8) | b[off + 1];
        off += 2;
    }
    *payload = b + off;
    *plen = n - off;
    return 0;
}

/* ------------------------------------------------------------------------------------- the session */

typedef struct {
    Bridge *b;
    sock_t s;
    unsigned char *rx;
    size_t rx_n, rx_cap;
    unsigned next_pid;
    uint64_t last_tx, last_rx, ping_sent;
    char cause[160];
    /* owner check */
    const char *wait_topic;
    char wait_value[200];
    int wait_got;
    unsigned wait_puback;
    int puback_seen;
} Sess;

static int stopped(Bridge *b)
{
    lock();
    int s = b->stop;
    unlock();
    return s;
}

static void status_if_current(Bridge *b, const char *s)
{
    lock();
    if (g.cur == b) set_status_locked(s);
    unlock();
}

static unsigned pid_next(Sess *x)
{
    if (++x->next_pid > 65535) x->next_pid = 1;
    return x->next_pid;
}

static int send_all(Sess *x, const MqBuf *f)
{
    if (f->oom) return -1;
    size_t off = 0;
    while (off < f->n) {
        int w = poll_out(x->s, 5000);
        if (w <= 0) { snprintf(x->cause, sizeof x->cause, "send timed out"); return -1; }
        long r = (long)S_SEND(x->s, f->p + off, f->n - off);
        if (r <= 0) { snprintf(x->cause, sizeof x->cause, "connection closed while sending"); return -1; }
        off += (size_t)r;
    }
    x->last_tx = mono_ms();
    return 0;
}

static int publish(Sess *x, const char *topic, const char *payload, int retain)
{
    MqBuf f = { 0 };
    unsigned pid = pid_next(x);
    int r = mqtt__enc_publish(&f, topic, payload, strlen(payload), 1, retain, pid);
    if (r == 0) r = send_all(x, &f);
    b_free(&f);
    if (r == 0) {
        lock();
        g.last_publish_ms = wall_ms();
        unlock();
    }
    return r == 0 ? (int)pid : -1;
}

/* HubCommandRouter.NAMES */
static int known_command(const char *name)
{
    static const char *const N[] = { "play_pause", "play", "pause", "live", "next", "previous", "close", "watch",
                                     "quality", "chat", "chat_layout", "volume", "chat_message", "notify", "replay",
                                     "audio_only" };
    for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (!strcmp(name, N[i])) return 1;
    return 0;
}

static int handle_packet(Sess *x, unsigned hdr, const unsigned char *body, size_t n)
{
    unsigned type = hdr >> 4;
    if (type == 3) {                               /* PUBLISH */
        char topic[256];
        unsigned pid;
        const unsigned char *pl;
        size_t pln;
        if (mqtt__dec_publish(hdr, body, n, topic, sizeof topic, &pid, &pl, &pln)) {
            snprintf(x->cause, sizeof x->cause, "malformed PUBLISH");
            return -1;
        }
        if (((hdr >> 1) & 3) == 1) {
            MqBuf f = { 0 };
            mqtt__enc_simple(&f, 0x40, 1, pid);
            int r = send_all(x, &f);
            b_free(&f);
            if (r) return -1;
        }
        if (x->wait_topic && !strcmp(topic, x->wait_topic)) {
            size_t c = pln < sizeof x->wait_value - 1 ? pln : sizeof x->wait_value - 1;
            memcpy(x->wait_value, pl, c);
            x->wait_value[c] = 0;
            x->wait_got = 1;
            return 0;
        }
        /* commands: <base>/cmd/<name> with a known name (MqttBridge: only while commands are on) */
        Bridge *b = x->b;
        size_t bl = strlen(b->disc.base);
        if (!b->cfg.commands || strncmp(topic, b->disc.base, bl) || strncmp(topic + bl, "/cmd/", 5)) return 0;
        const char *name = strrchr(topic, '/') + 1;
        if (!known_command(name)) return 0;
        char *p = malloc(pln + 1);
        if (!p) return 0;
        memcpy(p, pl, pln);
        p[pln] = 0;
        utf8_truncate_u16(p, 2000);                /* String(payload).take(2_000) */
        hub_dispatch(name, p);
        free(p);
        return 0;
    }
    if (type == 4 && n >= 2) {                     /* PUBACK */
        unsigned pid = ((unsigned)body[0] << 8) | body[1];
        if (x->wait_puback && pid == x->wait_puback) x->puback_seen = 1;
        return 0;
    }
    if (type == 13) { x->ping_sent = 0; return 0; }   /* PINGRESP */
    return 0;                                      /* SUBACK, UNSUBACK, CONNACK repeats: nothing to do */
}

/* reads what is there (waits up to ms) and handles every complete packet; -1 = the connection is gone */
static int pump(Sess *x, int ms)
{
    int r = poll_in(x->s, ms);
    if (r < 0) { snprintf(x->cause, sizeof x->cause, "socket error"); return -1; }
    if (r == 0) return 0;
    if (x->rx_cap - x->rx_n < 4096) {
        size_t cap = x->rx_cap ? x->rx_cap * 2 : 8192;
        if (cap > MAX_PACKET + 8192) { snprintf(x->cause, sizeof x->cause, "packet too large"); return -1; }
        unsigned char *p = realloc(x->rx, cap);
        if (!p) { snprintf(x->cause, sizeof x->cause, "out of memory"); return -1; }
        x->rx = p;
        x->rx_cap = cap;
    }
    long got = (long)S_RECV(x->s, x->rx + x->rx_n, x->rx_cap - x->rx_n);
    if (got <= 0) { snprintf(x->cause, sizeof x->cause, "the broker closed the connection"); return -1; }
    x->rx_n += (size_t)got;
    x->last_rx = mono_ms();
    for (;;) {
        unsigned hdr;
        size_t off, len;
        long f = mqtt__frame(x->rx, x->rx_n, &hdr, &off, &len);
        if (f < 0) { snprintf(x->cause, sizeof x->cause, "malformed packet"); return -1; }
        if (f == 0) break;
        if (handle_packet(x, hdr, x->rx + off, len)) return -1;
        memmove(x->rx, x->rx + f, x->rx_n - (size_t)f);
        x->rx_n -= (size_t)f;
    }
    return 0;
}

/* DISCONNECT, then a graceful close: half-close and read until the broker closes too (at most 500 ms). A plain close
 * with unread bytes (SUBACK, PUBACK, a retained message) makes the stack send a RST, and a broker that sees the reset
 * before it read the DISCONNECT publishes the Last Will - on the owner check's path that would be the other TV's
 * availability topic (seen in test_mqtt on Windows). */
static void disconnect(Sess *x)
{
    MqBuf f = { 0 };
    mqtt__enc_simple(&f, 0xE0, 0, 0);
    send_all(x, &f);
    b_free(&f);
#ifdef _WIN32
    mws.shutdown(x->s, SD_SEND);
#else
    shutdown(x->s, SHUT_WR);
#endif
    unsigned char sink[512];
    uint64_t end = mono_ms() + 500;
    while (mono_ms() < end) {
        int r = poll_in(x->s, 50);
        if (r < 0) break;
        if (r == 0) continue;
        if (S_RECV(x->s, sink, sizeof sink) <= 0) break;
    }
}

/* TCP connect with a timeout that a stop interrupts; then CONNECT and CONNACK. BAD_SOCK on failure (cause set). */
static sock_t open_connection(Bridge *b, Sess *x)
{
    MqttCfg *c = &b->cfg;
    if (net_load()) { snprintf(x->cause, sizeof x->cause, "no network library"); return BAD_SOCK; }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port[8];
    snprintf(port, sizeof port, "%d", c->port);
#ifdef _WIN32
    int gai = mws.getaddrinfo(c->host, port, &hints, &res);
#else
    int gai = getaddrinfo(c->host, port, &hints, &res);
#endif
    if (gai || !res) { snprintf(x->cause, sizeof x->cause, "unknown host %s", c->host); return BAD_SOCK; }
    sock_t s = BAD_SOCK;
    uint64_t deadline = mono_ms() + CONNECT_TIMEOUT_MS;
    snprintf(x->cause, sizeof x->cause, "connection refused");
    for (struct addrinfo *a = res; a && s == BAD_SOCK && !stopped(b); a = a->ai_next) {
#ifdef _WIN32
        sock_t t = mws.socket(a->ai_family, a->ai_socktype, a->ai_protocol);
#else
        sock_t t = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
#endif
        if (t == BAD_SOCK) continue;
        set_blocking(t, 0);
#ifdef _WIN32
        int r = mws.connect(t, a->ai_addr, (int)a->ai_addrlen);
#else
        int r = connect(t, a->ai_addr, a->ai_addrlen);
#endif
        if (r != 0 && !connect_pending()) { S_CLOSE(t); continue; }
        int ok = r == 0;
        while (!ok && !stopped(b) && mono_ms() < deadline) {
            int w = poll_out(t, 100);
            if (w < 0) break;
            if (w == 0) continue;
            int err = 0;
            socklen_t el = sizeof err;
#ifdef _WIN32
            mws.getsockopt(t, SOL_SOCKET, SO_ERROR, (char *)&err, &el);
#else
            getsockopt(t, SOL_SOCKET, SO_ERROR, &err, &el);
#endif
            if (err) break;
            ok = 1;
        }
        if (!ok) {
            if (mono_ms() >= deadline) snprintf(x->cause, sizeof x->cause, "connect timed out");
            S_CLOSE(t);
            continue;
        }
        set_blocking(t, 1);
        int one = 1;
#ifdef _WIN32
        mws.setsockopt(t, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
#else
        setsockopt(t, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#endif
        s = t;
    }
#ifdef _WIN32
    mws.freeaddrinfo(res);
#else
    freeaddrinfo(res);
#endif
    if (s == BAD_SOCK) return BAD_SOCK;

    /* CONNECT: client id with the device hash (two TVs of the same name must not kick each other off) */
    x->s = s;
    char cid[128];
    snprintf(cid, sizeof cid, "shrugtv-%s-%s", b->disc.device_id, c->hash);
    MqBuf f = { 0 };
    mqtt__enc_connect(&f, cid, c->user, c->password, b->disc.availability_topic, "offline", KEEP_ALIVE_S);
    int r = send_all(x, &f);
    b_free(&f);
    if (r) { S_CLOSE(s); return BAD_SOCK; }
    /* CONNACK within the connect timeout */
    unsigned char ack[4];
    size_t got = 0;
    while (got < 4 && !stopped(b) && mono_ms() < deadline) {
        int w = poll_in(s, 100);
        if (w < 0) break;
        if (w == 0) continue;
        long k = (long)S_RECV(s, ack + got, 4 - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    if (got < 4 || ack[0] != 0x20 || ack[1] != 2) {
        snprintf(x->cause, sizeof x->cause, got < 4 && mono_ms() >= deadline ? "no answer from the broker" :
                 "the broker closed the connection");
        S_CLOSE(s);
        return BAD_SOCK;
    }
    if (ack[3] != 0) {
        static const char *const RC[] = { "", "unacceptable protocol version", "identifier rejected",
                                          "server unavailable", "bad user name or password", "not authorized" };
        snprintf(x->cause, sizeof x->cause, "connection refused: %s", ack[3] < 6 ? RC[ack[3]] : "unknown reason");
        S_CLOSE(s);
        return BAD_SOCK;
    }
    x->last_rx = mono_ms();
    return s;
}

/* the retained message on topic, or "" when there is none within owner_wait_ms (MqttBridge.readRetained) */
static int read_retained(Sess *x, const char *topic, char *out, size_t n)
{
    out[0] = 0;
    x->wait_topic = topic;
    x->wait_got = 0;
    MqBuf f = { 0 };
    int r = mqtt__enc_subscribe(&f, pid_next(x), topic, 1);
    if (!r) r = send_all(x, &f);
    uint64_t end = mono_ms() + owner_wait_ms;
    while (!r && !x->wait_got && mono_ms() < end && !stopped(x->b)) r = pump(x, 50);
    if (!r) {
        mqtt__enc_unsubscribe(&f, pid_next(x), topic);
        r = send_all(x, &f);
    }
    b_free(&f);
    x->wait_topic = NULL;
    if (x->wait_got) snprintf(out, n, "%s", x->wait_value);
    return r;
}

typedef struct { Sess *x; int err; } PubCtx;
static void pub_config(const char *topic, const char *payload, void *ud)
{
    PubCtx *p = ud;
    if (!p->err && publish(p->x, topic, payload, 1) < 0) p->err = 1;
}

/* orphan removal publishes an empty payload on every config topic of the old discovery */
static void pub_empty(const char *topic, const char *payload, void *ud)
{
    (void)payload;
    PubCtx *p = ud;
    if (!p->err && publish(p->x, topic, "", 1) < 0) p->err = 1;
}

static int publish_discovery(Sess *x, const HubState *hs)
{
    Bridge *b = x->b;
    PubCtx p = { x, 0 };
    ha_disc_configs(&b->disc, (const char (*)[40])hs->qualities, hs->n_qualities, pub_config, &p);
    lock();
    free(g.followed_sig);                          /* followedSignature = null: the next list goes out again */
    g.followed_sig = NULL;
    unlock();
    /* group off: also remove a message of an earlier run that is still retained on the broker */
    if (!p.err && !(b->cfg.groups & HA_FOLLOWED) && publish(x, b->disc.followed_topic, "", 1) < 0) p.err = 1;
    return p.err ? -1 : 0;
}

static int publish_state(Sess *x, const HubState *hs)
{
    JsonW w;
    jw_init(&w, 0);
    ha_state_json(hs, wall_ms(), app_version(), &w);
    int r = w.oom ? 0 : publish(x, x->b->disc.state_topic, jw_cstr(&w), 1) < 0 ? -1 : 0;
    jw_free(&w);
    return r;
}

static int same_qualities(const HubState *a, const HubState *b)
{
    if (a->n_qualities != b->n_qualities) return 0;
    for (int i = 0; i < a->n_qualities && i < 16; i++) if (strcmp(a->qualities[i], b->qualities[i])) return 0;
    return 1;
}

static void request_followed(void *ud);

/* the main thread's part of "the owner check found another TV" (MqttBridge.claimAndPublish) */
typedef struct { unsigned gen; char key[160], id[64]; } Taken;
static void owner_taken(void *ud)
{
    Taken *t = ud;
    lock();
    int current = g.gen == t->gen;                 /* no start since (the thread itself has ended already) */
    unlock();
    if (current) {
        sec_set_id(t->key, t->id);
        lock();
        g.have_disc = 0;                           /* discovery = null; orphaned = null */
        g.have_orphaned = 0;
        unlock();
        mqtt_stop();
        mqtt_start();
    }
    free(t);
}

/* 0 = stopped (goodbye sent), 1 = connection lost, 2 = the device id belongs to another TV */
static int session(Sess *x, int *collectors, uint64_t *next_interval, uint64_t *next_followed)
{
    Bridge *b = x->b;
    char owner[200];
    if (read_retained(x, b->disc.owner_topic, owner, sizeof owner)) return stopped(b) ? 0 : 1;
    if (owner[0] && strcmp(owner, b->cfg.hash) && !strcmp(b->disc.device_id, b->cfg.device_id)) {
        /* another TV already uses this name: switch to "<id>_<hash>" and reconnect, so the Last Will points to our
         * own topics; nothing was sent on the other TV's topics */
        Taken *t = calloc(1, sizeof *t);
        if (t) {
            t->gen = b->gen;
            override_key(&b->cfg, t->key, sizeof t->key);
            snprintf(t->id, sizeof t->id, "%s_%.4s", b->cfg.device_id, b->cfg.hash);
            LOGW(TAG, "Device id %s belongs to another TV, using %s", b->cfg.device_id, t->id);
            app_post(owner_taken, t);
        }
        disconnect(x);
        return 2;
    }
    if (publish(x, b->disc.owner_topic, b->cfg.hash, 1) < 0) return 1;
    HaDisc old;
    int have_old = 0;
    lock();
    if (g.have_orphaned && g.cur == b) { old = g.orphaned; have_old = 1; g.have_orphaned = 0; }
    unlock();
    if (have_old) {
        /* new device id or prefixes: remove the old entities (no orphans in HA) */
        PubCtx p = { x, 0 };
        ha_disc_configs(&old, NULL, 0, pub_empty, &p);
        if (p.err || publish(x, old.state_topic, "", 1) < 0 || publish(x, old.availability_topic, "", 1) < 0 ||
            publish(x, old.owner_topic, "", 1) < 0) return 1;
    }
    if (publish(x, b->disc.availability_topic, "online", 1) < 0) return 1;
    HubState hs, seen, sent;
    hub_get(&hs);
    if (publish_discovery(x, &hs)) return 1;
    HubState qual = hs;
    if (b->cfg.commands) {
        /* without a callback: commands go to handle_packet, also after a reconnect */
        MqBuf f = { 0 };
        int r = mqtt__enc_subscribe(&f, pid_next(x), b->disc.command_wildcard, 1);
        if (!r) r = send_all(x, &f);
        b_free(&f);
        if (r) return 1;
    }
    if (publish_state(x, &hs)) return 1;
    seen = sent = hs;
    uint64_t now = mono_ms(), changed_at = now;
    lock();
    b->connected = 1;
    unlock();
    if (!*collectors) {
        /* MqttBridge.startCollectors: once per start(), not per reconnect */
        *collectors = 1;
        *next_interval = now + (uint64_t)b->cfg.interval_s * 1000u;
        *next_followed = now;
    }
    for (;;) {
        if (stopped(b)) {
            /* clean goodbye; the Last Will only fires on an unclean disconnect */
            int pid = publish(x, b->disc.availability_topic, "offline", 1);
            if (pid > 0) {
                x->wait_puback = (unsigned)pid;
                x->puback_seen = 0;
                uint64_t end = mono_ms() + 2000;
                while (!x->puback_seen && mono_ms() < end && pump(x, 50) == 0) {}
            }
            disconnect(x);
            return 0;
        }
        if (pump(x, (int)tick_ms)) return 1;
        now = mono_ms();

        /* state: on every snapshot change, debounced (StateFlow.debounce(1_000)); the discovery again when the
         * quality list changed */
        hub_get(&hs);
        if (memcmp(&hs, &seen, sizeof hs)) { seen = hs; changed_at = now; }
        if (memcmp(&seen, &sent, sizeof seen) && now - changed_at >= debounce_ms) {
            if (!same_qualities(&seen, &qual)) {
                if (publish_discovery(x, &seen)) return 1;
                qual = seen;
            }
            if (publish_state(x, &seen)) return 1;
            sent = seen;
        }
        /* uptime and VOD position move without a state change */
        if (now >= *next_interval) {
            *next_interval = now + (uint64_t)b->cfg.interval_s * 1000u;
            if (ha_state_active(&hs) && publish_state(x, &hs)) return 1;
        }
        /* followed channels: once a minute (the main thread checks the group) */
        if (now >= *next_followed) {
            *next_followed = now + FOLLOWED_INTERVAL_MS;
            unsigned *gen = malloc(sizeof *gen);
            if (gen) { *gen = b->gen; app_post(request_followed, gen); }
        }
        /* events and followed lists from the main thread */
        lock();
        OutMsg *q = b->outq;
        b->outq = b->outq_tail = NULL;
        b->n_outq = 0;
        unlock();
        for (OutMsg *m = q; m; m = m->next)
            if (publish(x, m->topic, m->payload, m->retain) < 0) { outq_free(q); return 1; }
        outq_free(q);
        /* keep-alive: a PINGREQ when nothing went out for 30 s; no answer within another 30 s = lost */
        if (x->ping_sent && now - x->ping_sent > KEEP_ALIVE_S * 1000u) {
            snprintf(x->cause, sizeof x->cause, "no answer to the keep-alive");
            return 1;
        }
        if (!x->ping_sent && now - x->last_tx >= KEEP_ALIVE_S * 1000u) {
            MqBuf f = { 0 };
            mqtt__enc_simple(&f, 0xC0, 0, 0);
            int r = send_all(x, &f);
            b_free(&f);
            if (r) return 1;
            x->ping_sent = now;
        }
    }
}

/* 1 = the network came back while it waited (netstat.h): reconnect now, the backoff starts over */
static int wait_or_stop(Bridge *b, unsigned ms)
{
    uint64_t end = mono_ms() + ms;
    unsigned ng = netstat_gen();
    while (!stopped(b) && mono_ms() < end && netstat_gen() == ng) nap(50);
    return netstat_gen() != ng;
}

static void run(Bridge *b)
{
    int ever = 0, collectors = 0;
    uint64_t next_interval = 0, next_followed = 0;
    unsigned delay = reconnect_first_ms;
    Sess x;
    memset(&x, 0, sizeof x);
    x.b = b;
    while (!stopped(b)) {
        x.rx_n = 0;
        x.ping_sent = 0;
        x.cause[0] = 0;
        sock_t s = open_connection(b, &x);
        if (s == BAD_SOCK) {
            if (stopped(b)) break;
            char st[200];
            snprintf(st, sizeof st, "%s%s", ever ? "connection lost: " : "cannot connect: ", x.cause);
            status_if_current(b, st);
            LOGW(TAG, "%s", st);
            if (wait_or_stop(b, delay)) delay = reconnect_first_ms;
            else delay = delay * 2 > reconnect_max_ms ? reconnect_max_ms : delay * 2;
            continue;
        }
        ever = 1;
        delay = reconnect_first_ms;
        lock();
        if (g.cur == b) {
            set_status_locked("connected");
            g.connected_since_ms = wall_ms();
        }
        unlock();
        LOGI(TAG, "Connected to %s", b->cfg.url);
        int r = session(&x, &collectors, &next_interval, &next_followed);
        lock();
        b->connected = 0;
        outq_free(b->outq);
        b->outq = b->outq_tail = NULL;
        b->n_outq = 0;
        unlock();
        S_CLOSE(x.s);
        if (r != 1) break;
        char st[200];
        snprintf(st, sizeof st, "connection lost: %s", x.cause[0] ? x.cause : "?");
        status_if_current(b, st);
        LOGW(TAG, "%s", st);
        if (wait_or_stop(b, delay)) delay = reconnect_first_ms;
        else delay = delay * 2 > reconnect_max_ms ? reconnect_max_ms : delay * 2;
    }
    free(x.rx);
}

#ifdef _WIN32
static DWORD WINAPI thread_entry(LPVOID ud)
#else
static void *thread_entry(void *ud)
#endif
{
    Bridge *b = ud;
    run(b);
    lock();
    if (g.cur == b) g.cur = NULL;
    outq_free(b->outq);
    g.threads--;
    unlock();
    free(b);
    return 0;
}

/* ----------------------------------------------------------------------------------- main thread */

static AppTimer restart_timer, linger_timer;
static int followed_busy;

void mqtt_start(void)
{
    lock();
    int running = g.cur != NULL;
    unlock();
    if (running) return;
    MqttCfg c;
    cfg_load(&c);
    if (!c.usable) {
        lock();
        set_status_locked(c.enabled ? "no broker address" : "off");
        g.cfg = c;
        g.have_cfg = 1;
        unlock();
        return;
    }
    /* the device id: the one from the name, or "<id>_<hash>" if another TV already uses that name */
    char key[160];
    override_key(&c, key, sizeof key);
    const char *id = sec_id_for(key);
    HaDisc d;
    ha_disc_init(&d, id ? id : c.device_id, c.device_name, c.model, app_version(), c.commands, c.topic_prefix,
                 c.discovery_prefix, c.groups);
    lock();
    /* new device id or prefixes: the old entities are removed after connecting (no orphans in HA) */
    if (g.have_disc && (strcmp(g.disc.base, d.base) || strcmp(g.disc.discovery_root, d.discovery_root))) {
        g.orphaned = g.disc;
        g.have_orphaned = 1;
    }
    g.disc = d;
    g.have_disc = 1;
    g.cfg = c;
    g.have_cfg = 1;
    unlock();
    if (c.tls) {
        /* not built yet (login_misc.md 8.7 "kann"): Android would connect with the system's TLS config */
        lock();
        set_status_locked("error: ssl:// (TLS) is not supported on webOS yet, use tcp://");
        unlock();
        LOGW(TAG, "MQTT start failed: ssl:// is not supported");
        return;
    }
    Bridge *b = calloc(1, sizeof *b);
    if (!b) return;
    b->cfg = c;
    b->disc = d;
    lock();
    b->gen = ++g.gen;
    g.cur = b;
    g.threads++;
    set_status_locked("connecting");
    unlock();
    if (thread_spawn(b)) {
        lock();
        g.cur = NULL;
        g.threads--;
        set_status_locked("error: no thread");
        unlock();
        free(b);
    }
}

void mqtt_stop(void)
{
    if (linger_timer) app_timer_cancel(linger_timer);
    linger_timer = 0;
    lock();
    Bridge *b = g.cur;
    g.cur = NULL;
    if (b) {
        b->stop = 1;                               /* the thread says goodbye and ends by itself */
        set_status_locked("off");
    }
    unlock();
}

static void restart(void *ud)
{
    (void)ud;
    restart_timer = 0;
    mqtt_stop();
    mqtt_start();
}

/* any pref_mqtt_* change restarts the bridge 1.5 s later; replacing a typed password by the mask is our own write */
static void on_pref(const char *key, void *ud)
{
    (void)ud;
    if (!key || strncmp(key, "pref_mqtt_", 10)) return;
    if (!strcmp(key, "pref_mqtt_password")) {
        char v[64];
        pref_str_copy(PREF_pref_mqtt_password, v, sizeof v);
        if (!strcmp(v, MASK)) return;
    }
    if (restart_timer) app_timer_cancel(restart_timer);
    restart_timer = app_timer(RESTART_MS, restart, NULL);
}

static void linger_over(void *ud)
{
    (void)ud;
    linger_timer = 0;
    if (!app_foreground()) mqtt_stop();
}

/* ProcessLifecycleOwner onStart/onStop: connected in front and 120 s after */
static void on_foreground(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (linger_timer) app_timer_cancel(linger_timer);
    linger_timer = 0;
    if (a) {
        if (!mqtt_running()) mqtt_start();
    } else {
        linger_timer = app_timer(LINGER_MS, linger_over, NULL);
    }
}

/* every hub event goes to <base>/event (not retained); followed_live refreshes the followed list at once */
static void on_hub_event(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)ud;
    const char *json = data;
    if (!json) return;
    lock();
    Bridge *b = g.cur;
    unsigned gen = b ? b->gen : 0;
    if (b) enqueue_locked(b, b->disc.event_topic, json, 0);
    unlock();
    if (gen && strstr(json, "\"event_type\":\"followed_live\"")) {
        unsigned *p = malloc(sizeof *p);
        if (p) { *p = gen; request_followed(p); }
    }
}

/* ---- followed channels (MqttBridge.publishFollowed) ---- */

typedef struct { unsigned gen; ItemList live, all; int failed; } FollowJob;

static void followed_run(void *ud)
{
    FollowJob *j = ud;
    if (!acc_signed_in()) return;                  /* without a login both lists stay empty */
    TapiOpts o = { NETP_BACKGROUND, 0, 0 };
    if (tw_followed_live(&o, &j->live) < 0 || tw_followed_channels(&o, &j->all) < 0) j->failed = 1;
}

static int to_items(const ItemList *l, HaFollowItem *out)
{
    int n = 0;
    for (int i = 0; i < l->n; i++) {
        const Item *m = &l->v[i];
        if (!m->login[0]) continue;                /* items without a login are left out */
        HaFollowItem *f = &out[n++];
        f->login = m->login;
        f->name = m->name[0] ? m->name : m->login;
        f->game = m->game;
        f->title = m->title;
        f->viewers = m->viewers;
        f->favorite = m->favorite || (m->user_id[0] && fav_has(m->user_id));
    }
    return n;
}

static void followed_done(void *ud, int dropped)
{
    FollowJob *j = ud;
    followed_busy = 0;
    if (!dropped && !j->failed) {
        HaFollowItem *live = calloc((size_t)j->live.n + 1, sizeof *live);
        HaFollowItem *all = calloc((size_t)j->all.n + 1, sizeof *all);
        if (live && all) {
            int nl = to_items(&j->live, live), nf = to_items(&j->all, all);
            char *sig = ha_followed_build(live, nl, all, nf, 0);
            lock();
            Bridge *b = g.cur;
            int current = b && b->gen == j->gen && (b->cfg.groups & HA_FOLLOWED);
            /* without a login or a network both lists are empty: keep what HA has instead of wiping it */
            int keep = !nl && !nf && g.followed_sig;
            if (current && !keep && sig && (!g.followed_sig || strcmp(sig, g.followed_sig))) {
                free(g.followed_sig);
                g.followed_sig = sig;
                sig = NULL;
                char *msg = ha_followed_build(live, nl, all, nf, wall_ms());
                if (msg) enqueue_locked(b, b->disc.followed_topic, msg, 1);
                free(msg);
            }
            unlock();
            free(sig);
        }
        free(live);
        free(all);
    }
    items_free(&j->live);
    items_free(&j->all);
    free(j);
}

static void request_followed(void *ud)
{
    unsigned gen = *(unsigned *)ud;
    free(ud);
    lock();
    Bridge *b = g.cur;
    int current = b && b->gen == gen;
    unsigned groups = current ? b->cfg.groups : 0;
    if (current && !(groups & HA_FOLLOWED) && g.followed_sig) {
        /* group switched off: the retained message goes away with the sensors */
        enqueue_locked(b, b->disc.followed_topic, "", 1);
        free(g.followed_sig);
        g.followed_sig = NULL;
    }
    unlock();
    if (!current || !(groups & HA_FOLLOWED) || followed_busy) return;
    FollowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->gen = gen;
    followed_busy = 1;
    if (!jobs_submit(JP_IDLE, 0, "mqtt_followed", followed_run, followed_done, j)) {
        followed_busy = 0;
        free(j);
    }
}

/* ---- settings action and /api/mqtt ---- */

/* "Connection status": hint "MQTT: <status>" (SettingsActions) */
REGISTER_ACTION("pref_mqtt_status", mqtt_action_status);
int mqtt_action_status(const char *akey_, char *msg_, size_t msg_n_)
{
    (void)akey_;
    char st[200];
    mqtt_status_text(st, sizeof st);
    TRF(msg_, msg_n_, S_settings_mqtt_status_value, TA_S(st));
    return 1;
}

typedef struct {
    MqttCfg cfg;
    HaDisc disc;
    char status[200];
    long long last_publish_ms, connected_since_ms;
} InfoSnap;

static void info_fill(void *ud)
{
    InfoSnap *s = ud;
    lock();
    int have = g.have_cfg;
    if (have) s->cfg = g.cfg;
    unlock();
    if (!have) cfg_read(&s->cfg);                  /* settings ?: MqttSettings.load(context) */
    lock();
    if (g.have_disc) s->disc = g.disc;
    else ha_disc_init(&s->disc, s->cfg.device_id, s->cfg.device_name, s->cfg.model, app_version(), s->cfg.commands,
                      s->cfg.topic_prefix, s->cfg.discovery_prefix, s->cfg.groups);
    snprintf(s->status, sizeof s->status, "%s", g.status);
    s->last_publish_ms = g.last_publish_ms;
    s->connected_since_ms = g.connected_since_ms;
    unlock();
}

/* MqttBridge.info: connection, broker, topics and entity counts (GET /api/mqtt); any thread */
int mqtt_info_json(JsonW *w)
{
    InfoSnap *s = calloc(1, sizeof *s);
    if (!s) return -1;
    if (app_is_main_thread()) info_fill(s);
    else if (app_call_sync(info_fill, s, 5000) != 0) { free(s); return -1; }
    long long now = wall_ms();
    int connected = !strcmp(s->status, "connected");
    jw_obj(w);
    jw_kstr(w, "status", s->status);
    jw_kbool(w, "connected", connected);
    jw_kbool(w, "enabled", s->cfg.enabled);
    jw_kstr(w, "broker", s->cfg.url);
    jw_kbool(w, "tls", s->cfg.tls);
    jw_kstr(w, "device_id", s->disc.device_id);
    if (strcmp(s->disc.device_id, s->cfg.device_id)) jw_kbool(w, "name_taken", 1);
    jw_kstr(w, "device_name", s->cfg.device_name);
    jw_kstr(w, "state_topic", s->disc.state_topic);
    jw_kstr(w, "command_topic", s->disc.command_wildcard);
    jw_kstr(w, "discovery_prefix", s->cfg.discovery_prefix);
    if (s->last_publish_ms > 0) jw_kint(w, "last_publish_s", (now - s->last_publish_ms) / 1000);
    if (s->connected_since_ms > 0 && connected) jw_kint(w, "connected_s", (now - s->connected_since_ms) / 1000);
    jw_key(w, "counts");
    ha_disc_counts_json(&s->disc, w);
    jw_end(w);
    free(s);
    return w->oom ? -1 : 0;
}

/* ---- start-up and quit ---- */

static void first_start(void *ud)
{
    (void)ud;
    if (app_foreground() && !mqtt_running()) mqtt_start();
}

/* After the companion and the hub. The first start waits 500 ms so the app start does not share its first frames
 * with the settings read and the thread start (Android starts the bridge on its IO dispatcher at process start). */
REGISTER_INIT(mqtt_init, INIT_SERVICES + 70);
int mqtt_init(void)
{
    prefs_listen("pref_mqtt_", on_pref, NULL);
    app_listen(EV_FOREGROUND, on_foreground, NULL);
    app_listen(EV_HUB_EVENT, on_hub_event, NULL);
    app_timer(500, first_start, NULL);
    return 0;
}

/* a clean goodbye (offline, DISCONNECT) if the broker answers quickly; else the Last Will does it */
REGISTER_QUIT(mqtt_quit, INIT_SERVICES + 70);
void mqtt_quit(void)
{
    mqtt_stop();
    for (int i = 0; i < 40; i++) {
        lock();
        int t = g.threads;
        unlock();
        if (!t) break;
        nap(25);
    }
}

/* ---- testdrive (PC build) ---- */
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
/* p33_is <status prefix> [threads=<n>]: the bridge's status starts with the prefix (quoted words allowed) */
REGISTER_TD("p33_is", td_p33_is);
int td_p33_is(const char *td_args_)
{
    char buf[256], st[200];
    char *argv[2];
    int n = td_args(td_args_, argv, 2, buf, sizeof buf);
    if (n < 1) { td_fail("p33_is <status prefix> [threads=<n>]"); return 1; }
    mqtt_status_text(st, sizeof st);
    td_log("mqtt status '%s', %d bridge thread(s)", st, g.threads);
    if (strncmp(st, argv[0], strlen(argv[0]))) { td_fail("p33_is: status is '%s', not '%s...'", st, argv[0]); return 1; }
    if (n > 1 && !strncmp(argv[1], "threads=", 8)) {
        lock();
        int t = g.threads;
        unlock();
        if (t != atoi(argv[1] + 8)) { td_fail("p33_is: %d bridge thread(s), not %s", t, argv[1] + 8); return 1; }
    }
    return 0;
}
#endif

/* ---- tests ---- */
void mqtt__set_timing(unsigned owner_wait, unsigned debounce, unsigned reconnect_first, unsigned reconnect_max,
                      unsigned tick)
{
    owner_wait_ms = owner_wait;
    debounce_ms = debounce;
    reconnect_first_ms = reconnect_first;
    reconnect_max_ms = reconnect_max;
    tick_ms = tick;
}

int mqtt__threads(void)
{
    lock();
    int t = g.threads;
    unlock();
    return t;
}

void mqtt__reset(void)
{
    lock();
    g.have_cfg = g.have_disc = g.have_orphaned = 0;
    free(g.followed_sig);
    g.followed_sig = NULL;
    g.last_publish_ms = g.connected_since_ms = 0;
    set_status_locked("off");
    unlock();
    memset(&sec, 0, sizeof sec);
    followed_busy = 0;
}
