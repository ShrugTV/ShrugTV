/* LINK: ha.c jw.c utf.c unicode_tables.c crypto.c */
/* Tests for src/services/mqtt.c and ha.c (P33): Android's HaDiscoveryTest, FollowedListTest and MqttBridgeTest
 * ported, the discovery and state JSON byte for byte, the MQTT 3.1.1 packets, and the bridge end to end against a small
 * MQTT broker inside this test on 127.0.0.1 (CONNECT/Last Will, retained messages, wildcards, QoS 1, takeover of a
 * client id). Never against the homelab broker: no discovery topics there.
 * python tools/build.py test --pkg P33 --only test_mqtt */
#define SDL_MAIN_HANDLED
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

#include "app.h"
#include "account.h"
#include "events.h"
#include "hub.h"
#include "jobs.h"
#include "jw.h"
#include "model.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "tapi.h"
#include "tr.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif
unsigned netstat_gen(void);
unsigned netstat_gen(void) { return 0; }   /* the network status service (netstat.c): never back */

/* ---- ha.c and mqtt.c (no header; cr_P33.md 1) ---- */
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
void ha_topic_prefix(const char *raw, char *out, size_t n);
void ha_discovery_prefix(const char *raw, char *out, size_t n);
void ha_device_id_from(const char *name, const char *hash, char *out, size_t n);
void ha_disc_init(HaDisc *d, const char *device_id, const char *device_name, const char *model, const char *sw_version,
                  int commands, const char *topic_prefix, const char *discovery_prefix, unsigned groups);
int  ha_disc_configs(const HaDisc *d, const char (*qualities)[40], int n_qualities, HaConfigFn fn, void *ud);
void ha_disc_counts_json(const HaDisc *d, JsonW *w);
int  ha_disc_count(const HaDisc *d, unsigned group);
char *ha_followed_build(const HaFollowItem *live, int n_live, const HaFollowItem *followed, int n_followed,
                        long long now_ms);
int  ha_state_json(const HubState *s, long long now_ms, const char *app_version, JsonW *w);

typedef struct { unsigned char *p; size_t n, cap; int oom; } MqBuf;
int  mqtt__enc_connect(MqBuf *out, const char *client_id, const char *user, const char *password, const char *will_topic,
                       const char *will_payload, unsigned keep_alive);
int  mqtt__enc_publish(MqBuf *out, const char *topic, const void *payload, size_t n, int qos, int retain, unsigned pid);
int  mqtt__enc_subscribe(MqBuf *out, unsigned pid, const char *filter, int qos);
long mqtt__frame(const unsigned char *p, size_t n, unsigned *hdr, size_t *body_off, size_t *body_len);
int  mqtt__dec_publish(unsigned hdr, const unsigned char *b, size_t n, char *topic, size_t tn, unsigned *pid,
                       const unsigned char **payload, size_t *plen);
int  mqtt_info_json(JsonW *w);
const char *mqtt_status_text(char *buf, size_t n);
void mqtt_start(void);
void mqtt_stop(void);
int  mqtt_running(void);
int  mqtt_init(void);
void mqtt_quit(void);
int  mqtt_action_status(const char *akey_, char *msg_, size_t msg_n_);
void mqtt__set_timing(unsigned owner_wait, unsigned debounce, unsigned reconnect_first, unsigned reconnect_max,
                      unsigned tick);
int  mqtt__threads(void);
void mqtt__reset(void);

#define MASK "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"
#define EV_HUB_EVENT EV_PKG(16, 0)

/* ------------------------------------------------------------------------------------------ helpers */

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fflush(stdout); } } while (0)
#define CHECK_STR(a, b) do { checks++; const char *a_ = (a), *b_ = (b); if (!a_ || strcmp(a_, b_)) { fails++; \
    printf("FAIL %s:%d:\n  got  %s\n  want %s\n", __FILE__, __LINE__, a_ ? a_ : "(null)", b_); fflush(stdout); } } while (0)

#ifdef _WIN32
typedef CRITICAL_SECTION TMutex;
static void tm_init(TMutex *m) { InitializeCriticalSection(m); }
static void tm_lock(TMutex *m) { EnterCriticalSection(m); }
static void tm_unlock(TMutex *m) { LeaveCriticalSection(m); }
static void tsleep(unsigned ms) { Sleep(ms); }
static uint64_t tmono(void) { return GetTickCount64(); }
static DWORD main_tid;
static void mark_main(void) { main_tid = GetCurrentThreadId(); }
static int on_main(void) { return GetCurrentThreadId() == main_tid; }
#else
typedef pthread_mutex_t TMutex;
static void tm_init(TMutex *m) { pthread_mutex_init(m, NULL); }
static void tm_lock(TMutex *m) { pthread_mutex_lock(m); }
static void tm_unlock(TMutex *m) { pthread_mutex_unlock(m); }
static void tsleep(unsigned ms) { struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }
static uint64_t tmono(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000); }
static pthread_t main_tid;
static void mark_main(void) { main_tid = pthread_self(); }
static int on_main(void) { return pthread_equal(pthread_self(), main_tid); }
#endif

/* ------------------------------------------------------------------------------------------ fakes */

static TMutex fk_mx;
static HubState fk_hub;
static int fk_fg = 1;

/* main-thread queue (app_post) and timers on a fake clock */
typedef struct { void (*fn)(void *); void *ud; } Post;
static Post fk_posts[256];
static int fk_n_posts;
typedef struct { int id; uint64_t due; void (*fn)(void *); void *ud; } Timer;
static Timer fk_timers[32];
static int fk_n_timers, fk_timer_ids;
static uint64_t fk_clock;

int app_is_main_thread(void) { return on_main(); }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); fails++; }
const char *app_version(void) { return "1.61.1"; }
int app_is_tv(void) { return 0; }
int app_foreground(void) { return fk_fg; }
void app_post(void (*fn)(void *ud), void *ud)
{
    tm_lock(&fk_mx);
    if (fk_n_posts < 256) fk_posts[fk_n_posts++] = (Post){ fn, ud };
    tm_unlock(&fk_mx);
}
int app_call_sync(void (*fn)(void *ud), void *ud, Uint32 timeout_ms) { (void)fn; (void)ud; (void)timeout_ms; return -1; }
AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud)
{
    if (fk_n_timers == 32) return 0;
    fk_timers[fk_n_timers++] = (Timer){ ++fk_timer_ids, fk_clock + delay_ms, fn, ud };
    return fk_timer_ids;
}
void app_timer_cancel(AppTimer t)
{
    for (int i = 0; i < fk_n_timers; i++)
        if (fk_timers[i].id == t) { fk_timers[i] = fk_timers[--fk_n_timers]; return; }
}
static int timer_armed(Uint32 delay) { for (int i = 0; i < fk_n_timers; i++) if (fk_timers[i].due - fk_clock == delay) return 1; return 0; }
typedef struct { int ev; AppListener fn; } Listen;
static Listen fk_listen[8];
static int fk_n_listen;
int app_listen(int ev, AppListener fn, void *ud) { (void)ud; fk_listen[fk_n_listen++] = (Listen){ ev, fn }; return fk_n_listen; }
static void emit(int ev, int a, void *data)
{
    for (int i = 0; i < fk_n_listen; i++) if (fk_listen[i].ev == ev) fk_listen[i].fn(ev, a, data, NULL);
}

/* runs the posted calls and the due timers on the main thread */
static void pump_main(void)
{
    for (;;) {
        tm_lock(&fk_mx);
        if (!fk_n_posts) { tm_unlock(&fk_mx); break; }
        Post p = fk_posts[0];
        memmove(fk_posts, fk_posts + 1, (size_t)(--fk_n_posts) * sizeof *fk_posts);
        tm_unlock(&fk_mx);
        p.fn(p.ud);
    }
    for (int i = 0; i < fk_n_timers;) {
        if (fk_timers[i].due <= fk_clock) {
            Timer t = fk_timers[i];
            fk_timers[i] = fk_timers[--fk_n_timers];
            t.fn(t.ud);
            i = 0;
        } else {
            i++;
        }
    }
}
static void advance(uint64_t ms) { fk_clock += ms; pump_main(); }

int64_t wall_ms(void) { return 1700000000000LL + (int64_t)tmono(); }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
void td_fail(const char *fmt, ...) { (void)fmt; }
void td_log(const char *fmt, ...) { (void)fmt; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }

void hub_get(HubState *out)
{
    tm_lock(&fk_mx);
    *out = fk_hub;
    tm_unlock(&fk_mx);
}
static void hub_set(const HubState *s)
{
    tm_lock(&fk_mx);
    fk_hub = *s;
    tm_unlock(&fk_mx);
}
static char fk_cmds[32][160];
static int fk_n_cmds;
void hub_dispatch(const char *name, const char *payload_json)
{
    tm_lock(&fk_mx);
    if (fk_n_cmds < 32) snprintf(fk_cmds[fk_n_cmds++], 160, "%s %s", name, payload_json);
    tm_unlock(&fk_mx);
}
static int n_cmds(void) { tm_lock(&fk_mx); int n = fk_n_cmds; tm_unlock(&fk_mx); return n; }

/* prefs: the MQTT keys as text */
static char fk_pref[PREF__N][300];
static PrefListener fk_pref_fn;
static int fk_pref_sets;
int pref_bool(PrefId id) { return id >= 0 && id < PREF__N && !strcmp(fk_pref[id], "true"); }
void pref_str_copy(PrefId id, char *out, size_t n) { snprintf(out, n, "%s", id >= 0 && id < PREF__N ? fk_pref[id] : ""); }
long long pref_int(PrefId id) { return id >= 0 && id < PREF__N ? atoll(fk_pref[id]) : 0; }
static const char *pref_key(PrefId id)
{
    static const struct { PrefId id; const char *k; } K[] = {
        { PREF_pref_mqtt_password, "pref_mqtt_password" }, { PREF_pref_mqtt_url, "pref_mqtt_url" },
        { PREF_pref_mqtt_device_name, "pref_mqtt_device_name" }, { PREF_pref_mqtt_enabled, "pref_mqtt_enabled" },
        { PREF_pref_mqtt_entities_followed, "pref_mqtt_entities_followed" }, { PREF_pref_mqtt_commands, "pref_mqtt_commands" }
    };
    for (size_t i = 0; i < sizeof K / sizeof *K; i++) if (K[i].id == id) return K[i].k;
    return "pref_other";
}
void pref_set_str(PrefId id, const char *v)
{
    snprintf(fk_pref[id], sizeof fk_pref[id], "%s", v);
    fk_pref_sets++;
    if (fk_pref_fn) fk_pref_fn(pref_key(id), NULL);
}
static void set_pref(PrefId id, const char *v) { pref_set_str(id, v); }
int prefs_listen(const char *key_prefix, PrefListener fn, void *ud) { (void)key_prefix; (void)ud; fk_pref_fn = fn; return 1; }

/* private files in memory */
static char *fk_priv;
int priv_read(const char *name, char **json) { *json = strcmp(name, "mqtt") || !fk_priv ? NULL : strdup(fk_priv); return *json ? 0 : -1; }
int priv_write(const char *name, const char *json)
{
    if (strcmp(name, "mqtt")) return -1;
    free(fk_priv);
    fk_priv = strdup(json);
    return 0;
}

/* account, followed lists, favourites, jobs */
static int fk_signed_in = 1, fk_follow_calls;
int acc_signed_in(void) { return fk_signed_in; }
static void add_item(ItemList *l, const char *login, const char *name, const char *game, const char *title, long long v, int fav)
{
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->v = realloc(l->v, (size_t)l->cap * sizeof *l->v); }
    Item *it = &l->v[l->n++];
    memset(it, 0, sizeof *it);
    snprintf(it->login, sizeof it->login, "%s", login);
    snprintf(it->name, sizeof it->name, "%s", name);
    snprintf(it->game, sizeof it->game, "%s", game);
    snprintf(it->title, sizeof it->title, "%s", title);
    snprintf(it->user_id, sizeof it->user_id, "%d", 100 + l->n);
    it->viewers = v;
    it->favorite = (unsigned)fav;
}
int tw_followed_live(const TapiOpts *o, ItemList *out)
{
    (void)o;
    fk_follow_calls++;
    add_item(out, "papaplatte", "Papaplatte", "Just Chatting", "Heute wird gezockt", 12000, 1);
    return 0;
}
int tw_followed_channels(const TapiOpts *o, ItemList *out)
{
    (void)o;
    add_item(out, "papaplatte", "Papaplatte", "", "", 0, 1);
    add_item(out, "bonjwa", "Bonjwa", "", "", 0, 0);
    add_item(out, "", "no login", "", "", 0, 0);
    return 0;
}
void items_free(ItemList *l) { free(l->v); memset(l, 0, sizeof *l); }
int fav_has(const char *user_id) { (void)user_id; return 0; }
Job *jobs_submit(JobPrio p, unsigned group, const char *dedupe_tag, JobRun run, JobDone done, void *ud)
{
    (void)p; (void)group; (void)dedupe_tag;
    run(ud);
    done(ud, 0);
    return (Job *)1;
}

/* strings */
const char *tr(StrId id) { return id == S_settings_mqtt_status_value ? "MQTT: %1$s" : "?"; }
int tr_format(char *out, size_t n, const char *tmpl, const TrArg *a, int na)
{
    const char *p = strstr(tmpl, "%1$s");
    if (!p || na < 1) return snprintf(out, n, "%s", tmpl);
    return snprintf(out, n, "%.*s%s%s", (int)(p - tmpl), tmpl, a[0].s, p + 4);
}

/* ------------------------------------------------------------------------------------ a small broker */

#ifdef _WIN32
typedef SOCKET bsock;
#define BCLOSE closesocket
#define BBAD INVALID_SOCKET
typedef WSAPOLLFD bpollfd;
#define BPOLL(f, n, t) WSAPoll((f), (ULONG)(n), (t))
static HANDLE broker_thread;
#else
typedef int bsock;
#define BCLOSE close
#define BBAD (-1)
typedef struct pollfd bpollfd;
#define BPOLL(f, n, t) poll((f), (nfds_t)(n), (t))
static pthread_t broker_thread;
#endif

typedef struct { bsock s; char id[128]; char will_topic[200], will_msg[64]; int will, closing; unsigned char *rx; size_t n, cap;
                 char subs[8][200]; int n_subs; char user[64], pass[64]; } BClient;
typedef struct { char topic[256]; char *payload; } BMsg;
static struct {
    TMutex mx;
    bsock lst;
    int port, running, stop_req, refuse_rc;
    BClient c[8];
    int n;
    BMsg retained[128];
    int n_ret;
    BMsg last[256];                /* last payload seen per topic (the Android test's "received" map) */
    int n_last;
    int publishes;                 /* every PUBLISH from a client */
    char kick_id[128];
    int kick;
} br;

static void bm_set(BMsg *arr, int *n, int max, const char *topic, const char *payload, int remove_empty)
{
    for (int i = 0; i < *n; i++)
        if (!strcmp(arr[i].topic, topic)) {
            free(arr[i].payload);
            if (remove_empty && !*payload) { arr[i] = arr[--*n]; return; }
            arr[i].payload = strdup(payload);
            return;
        }
    if ((remove_empty && !*payload) || *n == max) return;
    snprintf(arr[*n].topic, sizeof arr[*n].topic, "%s", topic);
    arr[*n].payload = strdup(payload);
    ++*n;
}

static int topic_match(const char *filter, const char *topic)
{
    for (;;) {
        if (*filter == '#') return 1;
        if (*filter == '+') {
            filter++;
            while (*topic && *topic != '/') topic++;
            continue;
        }
        if (!*filter || !*topic) return !*filter && !*topic;
        if (*filter != *topic) {
            /* "a/#" also matches "a" */
            return !*topic && filter[0] == '/' && filter[1] == '#';
        }
        filter++;
        topic++;
    }
}

static void bsend(BClient *c, const MqBuf *f) { if (c->s != BBAD) send(c->s, (const char *)f->p, (int)f->n, 0); }

static void deliver(const char *topic, const char *payload, size_t n, int retain)
{
    for (int i = 0; i < br.n; i++) {
        BClient *c = &br.c[i];
        if (c->closing) continue;
        for (int k = 0; k < c->n_subs; k++)
            if (topic_match(c->subs[k], topic)) {
                MqBuf f = { 0 };
                mqtt__enc_publish(&f, topic, payload, n, 0, retain, 0);
                bsend(c, &f);
                free(f.p);
                break;
            }
    }
}

/* a publish into the broker (from a client or the test) */
static void b_publish(const char *topic, const char *payload, size_t n, int retain, int from_client)
{
    char *p = malloc(n + 1);
    memcpy(p, payload, n);
    p[n] = 0;
    if (from_client) br.publishes++;
    bm_set(br.last, &br.n_last, 256, topic, p, 0);
    if (retain) bm_set(br.retained, &br.n_ret, 128, topic, p, 1);
    deliver(topic, p, n, 0);
    free(p);
}

static void drop_client(int i, int with_will)
{
    BClient *c = &br.c[i];
    if (with_will && c->will) b_publish(c->will_topic, c->will_msg, strlen(c->will_msg), 1, 0);
    if (c->s != BBAD) BCLOSE(c->s);
    free(c->rx);
    br.c[i] = br.c[--br.n];
}

static size_t rd16(const unsigned char *p) { return ((size_t)p[0] << 8) | p[1]; }
static void rdstr(const unsigned char *p, size_t len, char *out, size_t n) { size_t c = len < n - 1 ? len : n - 1; memcpy(out, p, c); out[c] = 0; }

/* 0 = keep, 1 = clean DISCONNECT, -1 = protocol error */
static int b_handle(int ci, unsigned hdr, const unsigned char *b, size_t n)
{
    BClient *c = &br.c[ci];
    unsigned type = hdr >> 4;
    MqBuf f = { 0 };
    if (type == 1) {                                   /* CONNECT */
        size_t o = 2 + rd16(b);
        unsigned flags = b[o + 1];
        o += 4;
        size_t l = rd16(b + o);
        rdstr(b + o + 2, l, c->id, sizeof c->id);
        o += 2 + l;
        if (flags & 4) {
            l = rd16(b + o); rdstr(b + o + 2, l, c->will_topic, sizeof c->will_topic); o += 2 + l;
            l = rd16(b + o); rdstr(b + o + 2, l, c->will_msg, sizeof c->will_msg); o += 2 + l;
            c->will = 1;
        }
        if (flags & 0x80) { l = rd16(b + o); rdstr(b + o + 2, l, c->user, sizeof c->user); o += 2 + l; }
        if (flags & 0x40) { l = rd16(b + o); rdstr(b + o + 2, l, c->pass, sizeof c->pass); o += 2 + l; }
        (void)n;
        unsigned char ack[4] = { 0x20, 2, 0, (unsigned char)br.refuse_rc };
        send(c->s, (const char *)ack, 4, 0);
        if (br.refuse_rc) return -1;
        /* a second connection with the same client id takes the session over: the old one goes, with its will */
        for (int i = 0; i < br.n; i++)
            if (i != ci && !strcmp(br.c[i].id, c->id) && !br.c[i].closing) br.c[i].closing = 2;
        return 0;
    }
    if (type == 3) {                                   /* PUBLISH */
        char topic[256];
        unsigned pid;
        const unsigned char *pl;
        size_t pln;
        if (mqtt__dec_publish(hdr, b, n, topic, sizeof topic, &pid, &pl, &pln)) return -1;
        if ((hdr >> 1) & 3) {
            unsigned char ack[4] = { 0x40, 2, (unsigned char)(pid >> 8), (unsigned char)pid };
            send(c->s, (const char *)ack, 4, 0);
        }
        b_publish(topic, (const char *)pl, pln, hdr & 1, 1);
        return 0;
    }
    if (type == 8) {                                   /* SUBSCRIBE */
        unsigned pid = (unsigned)rd16(b);
        size_t l = rd16(b + 2);
        char filter[200];
        rdstr(b + 4, l, filter, sizeof filter);
        if (c->n_subs < 8) snprintf(c->subs[c->n_subs++], 200, "%s", filter);
        unsigned char ack[5] = { 0x90, 3, (unsigned char)(pid >> 8), (unsigned char)pid, 1 };
        send(c->s, (const char *)ack, 5, 0);
        for (int i = 0; i < br.n_ret; i++)
            if (topic_match(filter, br.retained[i].topic)) {
                mqtt__enc_publish(&f, br.retained[i].topic, br.retained[i].payload, strlen(br.retained[i].payload), 0, 1, 0);
                bsend(c, &f);
            }
        free(f.p);
        return 0;
    }
    if (type == 10) {                                  /* UNSUBSCRIBE */
        unsigned pid = (unsigned)rd16(b);
        size_t l = rd16(b + 2);
        char filter[200];
        rdstr(b + 4, l, filter, sizeof filter);
        for (int k = 0; k < c->n_subs; k++)
            if (!strcmp(c->subs[k], filter)) { memmove(c->subs[k], c->subs[k + 1], (size_t)(c->n_subs - k - 1) * 200); c->n_subs--; break; }
        unsigned char ack[4] = { 0xB0, 2, (unsigned char)(pid >> 8), (unsigned char)pid };
        send(c->s, (const char *)ack, 4, 0);
        return 0;
    }
    if (type == 12) { unsigned char r[2] = { 0xD0, 0 }; send(c->s, (const char *)r, 2, 0); return 0; }
    if (type == 14) return 1;                          /* DISCONNECT: no will */
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI broker_main(LPVOID ud)
#else
static void *broker_main(void *ud)
#endif
{
    (void)ud;
    for (;;) {
        bpollfd fds[9];
        tm_lock(&br.mx);
        if (br.stop_req) { tm_unlock(&br.mx); break; }
        if (br.kick) {
            for (int i = 0; i < br.n; i++) if (!strcmp(br.c[i].id, br.kick_id)) br.c[i].closing = 2;
            br.kick = 0;
        }
        for (int i = 0; i < br.n;) { if (br.c[i].closing == 2) drop_client(i, 1); else i++; }
        int n = br.n;
        fds[0].fd = br.lst; fds[0].events = POLLIN; fds[0].revents = 0;
        for (int i = 0; i < n; i++) { fds[i + 1].fd = br.c[i].s; fds[i + 1].events = POLLIN; fds[i + 1].revents = 0; }
        tm_unlock(&br.mx);
        int r = BPOLL(fds, n + 1, 20);
        if (r <= 0) continue;
        tm_lock(&br.mx);
        if (fds[0].revents & POLLIN) {
            bsock s = accept(br.lst, NULL, NULL);
            if (s != BBAD && br.n < 8) { memset(&br.c[br.n], 0, sizeof br.c[0]); br.c[br.n++].s = s; }
            else if (s != BBAD) BCLOSE(s);
        }
        for (int i = n - 1; i >= 0; i--) {
            if (!(fds[i + 1].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            BClient *c = &br.c[i];
            if (c->cap - c->n < 4096) { c->cap = c->cap ? c->cap * 2 : 8192; c->rx = realloc(c->rx, c->cap); }
            int got = recv(c->s, (char *)c->rx + c->n, (int)(c->cap - c->n), 0);
            if (got <= 0) { drop_client(i, 1); continue; }
            c->n += (size_t)got;
            int gone = 0;
            for (;;) {
                unsigned hdr;
                size_t off, len;
                long f = mqtt__frame(c->rx, c->n, &hdr, &off, &len);
                if (f <= 0) break;
                int h = b_handle(i, hdr, c->rx + off, len);
                c = &br.c[i];
                if (h) { drop_client(i, h < 0); gone = 1; break; }
                memmove(c->rx, c->rx + f, c->n - (size_t)f);
                c->n -= (size_t)f;
            }
            (void)gone;
        }
        tm_unlock(&br.mx);
    }
    tm_lock(&br.mx);
    while (br.n) drop_client(0, 0);
    BCLOSE(br.lst);
    tm_unlock(&br.mx);
    return 0;
}

static int broker_start(int port)
{
    bsock s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    a.sin_port = htons((unsigned short)port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) { BCLOSE(s); return -1; }
    socklen_t al = sizeof a;
    getsockname(s, (struct sockaddr *)&a, &al);
    tm_lock(&br.mx);
    br.lst = s;
    br.port = ntohs(a.sin_port);
    br.stop_req = 0;
    br.running = 1;
    for (int i = 0; i < br.n_ret; i++) free(br.retained[i].payload);
    for (int i = 0; i < br.n_last; i++) free(br.last[i].payload);
    br.n_ret = br.n_last = br.publishes = 0;
    tm_unlock(&br.mx);
#ifdef _WIN32
    broker_thread = CreateThread(NULL, 0, broker_main, NULL, 0, NULL);
#else
    pthread_create(&broker_thread, NULL, broker_main, NULL);
#endif
    return br.port;
}

static void broker_stop(void)
{
    tm_lock(&br.mx);
    br.stop_req = 1;
    tm_unlock(&br.mx);
#ifdef _WIN32
    WaitForSingleObject(broker_thread, 5000);
    CloseHandle(broker_thread);
#else
    pthread_join(broker_thread, NULL);
#endif
    br.running = 0;
}

/* received[topic] of the Android test; NULL when nothing came on it */
static char *got(const char *topic)
{
    static char out[16384];
    char *r = NULL;
    tm_lock(&br.mx);
    for (int i = 0; i < br.n_last; i++)
        if (!strcmp(br.last[i].topic, topic)) { snprintf(out, sizeof out, "%s", br.last[i].payload); r = out; }
    tm_unlock(&br.mx);
    return r;
}
static int got_eq(const char *topic, const char *v) { const char *g = got(topic); return g && !strcmp(g, v); }
static int got_has(const char *topic, const char *part) { const char *g = got(topic); return g && strstr(g, part); }
static int any_topic(const char *prefix, const char *part)
{
    int r = 0;
    tm_lock(&br.mx);
    for (int i = 0; i < br.n_last; i++)
        if (!strncmp(br.last[i].topic, prefix, strlen(prefix)) && (!part || strstr(br.last[i].topic, part))) r = 1;
    tm_unlock(&br.mx);
    return r;
}
static void forget_received(void)
{
    tm_lock(&br.mx);
    for (int i = 0; i < br.n_last; i++) free(br.last[i].payload);
    br.n_last = 0;
    tm_unlock(&br.mx);
}
static void inject(const char *topic, const char *payload, int retain)
{
    tm_lock(&br.mx);
    b_publish(topic, payload, strlen(payload), retain, 0);
    tm_unlock(&br.mx);
}
static int publishes(void) { tm_lock(&br.mx); int n = br.publishes; tm_unlock(&br.mx); return n; }
static void kick(const char *id) { tm_lock(&br.mx); snprintf(br.kick_id, sizeof br.kick_id, "%s", id); br.kick = 1; tm_unlock(&br.mx); }
static int client_ids(char *first, size_t n)
{
    tm_lock(&br.mx);
    int c = br.n;
    if (c && first) snprintf(first, n, "%s|%s|%s", br.c[0].id, br.c[0].user, br.c[0].pass);
    tm_unlock(&br.mx);
    return c;
}

#define WAIT(what, ms, cond) do { uint64_t end_ = tmono() + (ms); int ok_ = 0; \
    while (tmono() < end_) { pump_main(); if (cond) { ok_ = 1; break; } tsleep(10); } \
    checks++; if (!ok_) { fails++; printf("FAIL %s:%d: timeout: %s\n", __FILE__, __LINE__, what); fflush(stdout); } } while (0)

static void status(char *out) { mqtt_status_text(out, 200); }
static int status_is(const char *s) { char b[200]; status(b); return !strcmp(b, s); }
static int status_starts(const char *s) { char b[200]; status(b); return !strncmp(b, s, strlen(s)); }

static void wait_threads_gone(void)
{
    WAIT("bridge thread ended", 5000, mqtt__threads() == 0);
}

/* the Android test's setUp: broker, prefs, a playing snapshot */
static void setup(void)
{
    mqtt__reset();
    for (int i = 0; i < PREF__N; i++) fk_pref[i][0] = 0;
    snprintf(fk_pref[PREF_pref_mqtt_enabled], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_url], 300, "127.0.0.1:%d", br.port);
    snprintf(fk_pref[PREF_pref_mqtt_device_name], 300, "Testzimmer");
    snprintf(fk_pref[PREF_pref_mqtt_commands], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_topic_prefix], 300, "shrugtv");
    snprintf(fk_pref[PREF_pref_mqtt_discovery_prefix], 300, "homeassistant");
    snprintf(fk_pref[PREF_pref_mqtt_interval], 300, "60");
    snprintf(fk_pref[PREF_pref_mqtt_entities_info], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_entities_avatar], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_entities_preview], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_entities_events], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_entities_followed], 300, "false");
    HubState s;
    memset(&s, 0, sizeof s);
    s.status = HUB_PLAYING;
    snprintf(s.name, sizeof s.name, "Papaplatte");
    snprintf(s.login, sizeof s.login, "papaplatte");
    snprintf(s.qualities[0], 40, "Auto");
    snprintf(s.qualities[1], 40, "720p60");
    s.n_qualities = 2;
    s.volume = -1;
    s.behind_live_s = -1;
    s.position_s = s.duration_s = -1;
    hub_set(&s);
    tm_lock(&fk_mx);
    fk_n_cmds = 0;
    tm_unlock(&fk_mx);
    fk_n_timers = 0;
    forget_received();
}

static void teardown(void)
{
    mqtt_stop();
    wait_threads_gone();
}

/* ------------------------------------------------------------------------- HaDiscoveryTest (ported) */

typedef struct { char topic[64][200]; char *payload[64]; int n; } Configs;
static void collect(const char *topic, const char *payload, void *ud)
{
    Configs *c = ud;
    if (c->n == 64) return;
    snprintf(c->topic[c->n], 200, "%s", topic);
    c->payload[c->n++] = strdup(payload);
}
static void configs_free(Configs *c) { for (int i = 0; i < c->n; i++) free(c->payload[i]); c->n = 0; }
static const char *config_of(const Configs *c, const char *part)
{
    for (int i = 0; i < c->n; i++) if (strstr(c->topic[i], part)) return c->payload[i];
    return NULL;
}

static void disc(HaDisc *d, const char *id, const char *name, int commands, const char *tp, const char *dp, unsigned groups)
{
    ha_disc_init(d, id, name, "AFTKA", "1.9.2", commands, tp, dp, groups);
}

static void discovery_tests(void)
{
    HaDisc d;
    Configs c = { 0 };
    char q[3][40] = { "Auto", "1080p60 (source)", "720p60" };
    disc(&d, "wohnzimmer", "Wohnzimmer", 1, "shrugtv", "homeassistant", HA_ALL);
    int n = ha_disc_configs(&d, (const char (*)[40])q, 3, collect, &c);
    CHECK(n == 22 && c.n == 22);
    /* every entity has device, unique id and availability */
    char ids[64][120];
    int n_ids = 0, unique = 1, shape = 1;
    for (int i = 0; i < c.n; i++) {
        if (strncmp(c.topic[i], "homeassistant/", 14) || !strstr(c.topic[i], "/shrugtv_wohnzimmer/") ||
            strcmp(c.topic[i] + strlen(c.topic[i]) - 7, "/config")) shape = 0;
        Sj *o = sj_parse(c.payload[i]);
        if (!o) { shape = 0; continue; }
        const char *uid = sj_str(o, "unique_id");
        for (int k = 0; k < n_ids; k++) if (!strcmp(ids[k], uid)) unique = 0;
        snprintf(ids[n_ids++], 120, "%s", uid);
        if (strcmp(sj_str(o, "availability_topic"), "shrugtv/wohnzimmer/availability")) shape = 0;
        if (strncmp(uid, "shrugtv_wohnzimmer_", 19)) shape = 0;
        Sj *dev = sj_get(o, "device");
        if (!dev || strcmp(sj_at(sj_get(dev, "identifiers"), 0)->str, "shrugtv_wohnzimmer")) shape = 0;
        sj_free(o);
    }
    CHECK(shape && unique);
    /* byte for byte as Gson writes HaDiscovery's first entity, plus the attribute "error" */
    CHECK_STR(c.payload[0],
              "{\"name\":\"Status\",\"unique_id\":\"shrugtv_wohnzimmer_status\",\"availability_topic\":"
              "\"shrugtv/wohnzimmer/availability\",\"device\":{\"identifiers\":[\"shrugtv_wohnzimmer\"],\"name\":"
              "\"Wohnzimmer\",\"manufacturer\":\"ShrugTV\",\"model\":\"AFTKA\",\"sw_version\":\"1.9.2\"},\"state_topic\":"
              "\"shrugtv/wohnzimmer/state\",\"value_template\":\"{{ value_json.status }}\",\"device_class\":\"enum\","
              "\"options\":[\"idle\",\"buffering\",\"playing\",\"paused\",\"ended\",\"error\"],\"icon\":"
              "\"mdi:television-play\",\"json_attributes_topic\":\"shrugtv/wohnzimmer/state\","
              "\"json_attributes_template\":\"{{ {'error': value_json.error | default('')} | tojson }}\"}");
    CHECK_STR(c.topic[0], "homeassistant/sensor/shrugtv_wohnzimmer/status/config");
    CHECK(strstr(config_of(&c, "/sensor/shrugtv_wohnzimmer/channel/"),
                 "\"value_template\":\"{{ value_json.channel if value_json.channel else 'none' }}\"") != NULL);
    CHECK(strstr(config_of(&c, "/number/shrugtv_wohnzimmer/volume/"),
                 "\"command_topic\":\"shrugtv/wohnzimmer/cmd/volume\",\"min\":0,\"max\":100,\"step\":5,\"mode\":\"slider\","
                 "\"unit_of_measurement\":\"%\"}") != NULL);
    CHECK(strstr(config_of(&c, "/text/shrugtv_wohnzimmer/watch/"), "\"pattern\":\"^[A-Za-z0-9_]{1,25}$\"") != NULL);
    configs_free(&c);

    /* quality select lists the stream qualities */
    char q2[2][40] = { "Auto", "720p60" };
    ha_disc_configs(&d, (const char (*)[40])q2, 2, collect, &c);
    CHECK(strstr(config_of(&c, "/select/shrugtv_wohnzimmer/quality/"),
                 "\"command_topic\":\"shrugtv/wohnzimmer/cmd/quality\",\"options\":[\"Auto\",\"720p60\"]}") != NULL);
    configs_free(&c);
    ha_disc_configs(&d, NULL, 0, collect, &c);
    CHECK(strstr(config_of(&c, "/select/shrugtv_wohnzimmer/quality/"), "\"options\":[\"Auto\"]") != NULL);
    configs_free(&c);

    /* without commands the controls are removed */
    disc(&d, "wohnzimmer", "Wohnzimmer", 0, "shrugtv", "homeassistant", HA_ALL);
    ha_disc_configs(&d, NULL, 0, collect, &c);
    int buttons = 0, all_empty = 1;
    for (int i = 0; i < c.n; i++)
        if (strstr(c.topic[i], "/button/") || strstr(c.topic[i], "/switch/") || strstr(c.topic[i], "/text/")) {
            buttons++;
            if (c.payload[i][0]) all_empty = 0;
        }
    CHECK(buttons == 8 && all_empty);
    CHECK(config_of(&c, "/sensor/shrugtv_wohnzimmer/status/")[0] != 0);
    configs_free(&c);

    /* prefixes move every topic */
    disc(&d, "tv", "TV", 1, "home/media", "ha", HA_ALL);
    CHECK_STR(d.state_topic, "home/media/tv/state");
    CHECK_STR(d.command_wildcard, "home/media/tv/cmd/#");
    ha_disc_configs(&d, NULL, 0, collect, &c);
    int moved = 1;
    for (int i = 0; i < c.n; i++)
        if (strncmp(c.topic[i], "ha/", 3) || !strstr(c.payload[i], "\"availability_topic\":\"home/media/tv/availability\"")) moved = 0;
    CHECK(moved);
    configs_free(&c);

    /* switched off groups are removed, counts cover all entities */
    disc(&d, "tv", "TV", 1, NULL, NULL, HA_INFO | HA_CONTROLS);
    n = ha_disc_configs(&d, NULL, 0, collect, &c);
    int off = 1;
    for (int i = 0; i < c.n; i++) if ((strstr(c.topic[i], "/image/") || strstr(c.topic[i], "/event/")) && c.payload[i][0]) off = 0;
    CHECK(off && config_of(&c, "/sensor/shrugtv_tv/status/")[0]);
    CHECK(ha_disc_count(&d, HA_INFO) == 6 && ha_disc_count(&d, HA_AVATAR) == 1 && ha_disc_count(&d, HA_PREVIEW) == 1 &&
          ha_disc_count(&d, HA_EVENTS) == 1 && ha_disc_count(&d, HA_FOLLOWED) == 2 && ha_disc_count(&d, HA_CONTROLS) == 11);
    CHECK(ha_disc_count(&d, 0) == n);
    JsonW w;
    jw_init(&w, 0);
    ha_disc_counts_json(&d, &w);
    CHECK_STR(jw_cstr(&w), "{\"info\":6,\"avatar\":1,\"preview\":1,\"events\":1,\"followed\":2,\"controls\":11}");
    jw_free(&w);
    configs_free(&c);

    /* followed channels are two sensors on their own topic and go away with the group */
    disc(&d, "tv", "TV", 1, NULL, NULL, HA_ALL);
    CHECK_STR(d.followed_topic, "shrugtv/tv/followed");
    ha_disc_configs(&d, NULL, 0, collect, &c);
    const char *live = config_of(&c, "/sensor/shrugtv_tv/live_channels/");
    CHECK(strstr(live, "shrugtv/tv/followed") && strstr(live, "live_count") && strstr(live, "value_json.live"));
    const char *all = config_of(&c, "/sensor/shrugtv_tv/followed_channels/");
    CHECK(strstr(all, "followed_count") && strstr(all, "value_json.followed"));
    configs_free(&c);
    disc(&d, "tv", "TV", 1, NULL, NULL, HA_ALL & ~HA_FOLLOWED);
    ha_disc_configs(&d, NULL, 0, collect, &c);
    CHECK(!config_of(&c, "live_channels")[0] && !config_of(&c, "followed_channels")[0]);
    configs_free(&c);

    /* channel picture and stream preview switch separately */
    disc(&d, "tv", "TV", 1, NULL, NULL, HA_ALL & ~HA_PREVIEW);
    ha_disc_configs(&d, NULL, 0, collect, &c);
    CHECK(config_of(&c, "/image/shrugtv_tv/avatar/")[0] && !config_of(&c, "/image/shrugtv_tv/preview/")[0]);
    configs_free(&c);

    /* discovery ids never collide with other devices of the same name */
    disc(&d, "wohnzimmer", "Wohnzimmer", 1, NULL, NULL, HA_ALL);
    CHECK_STR(d.node_id, "shrugtv_wohnzimmer");
    CHECK_STR(d.state_topic, "shrugtv/wohnzimmer/state");
    disc(&d, "shrugtv_ab12cd34", "x", 1, NULL, NULL, HA_ALL);
    CHECK_STR(d.node_id, "shrugtv_ab12cd34");
    CHECK_STR(d.discovery_root, "homeassistant/+/shrugtv_ab12cd34");
    CHECK_STR(d.owner_topic, "shrugtv/shrugtv_ab12cd34/owner");
}

static void settings_tests(void)
{
    char o[300];
#define ID(name, want) do { ha_device_id_from((name), "ab12", o, sizeof o); CHECK_STR(o, want); } while (0)
    ID("Wohnzimmer TV", "wohnzimmer_tv");
    ID("K\xC3\xBC" "che", "kueche");
    ID("  ", "shrugtv_ab12");
    ID(NULL, "shrugtv_ab12");
    ID("\xC3\x84rger \xC3\x96l \xC3\x9C" "ber Stra\xC3\x9F" "e", "aerger_oel_ueber_strasse");
    ID("--Caf\xC3\xA9 #1--", "caf_1");
    ID("abcdefghijklmnopqrstuvwxyz0123456789", "abcdefghijklmnopqrstuvwxyz012345");
#define URL(raw, want) do { ha_normalise_url((raw), o, sizeof o); CHECK_STR(o, want); } while (0)
    URL("192.168.0.10", "tcp://192.168.0.10:1883");
    URL("broker.lan:1884", "tcp://broker.lan:1884");
    URL("mqtt://broker.lan", "tcp://broker.lan:1883");
    URL("mqtts://broker.lan", "ssl://broker.lan:8883");
    URL("ssl://x:8883", "ssl://x:8883");
    URL(" ", "");
#define TP(raw, want) do { ha_topic_prefix((raw), o, sizeof o); CHECK_STR(o, want); } while (0)
    TP(" home/tv ", "home/tv");
    TP("#", "shrugtv");
    TP("a/+/b", "shrugtv");
    TP("/lead", "shrugtv");
    TP("", "shrugtv");
    TP("zigbee2mqtt", "shrugtv");
    TP("Tasmota/tv", "shrugtv");
    TP("homeassistant", "shrugtv");
    TP("trail/", "shrugtv");
    TP("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "shrugtv");   /* 65 characters */
    ha_discovery_prefix("ha", o, sizeof o);
    CHECK_STR(o, "ha");
    ha_discovery_prefix("ha/#", o, sizeof o);
    CHECK_STR(o, "homeassistant");
    ha_discovery_prefix(NULL, o, sizeof o);
    CHECK_STR(o, "homeassistant");
}

/* --------------------------------------------------------------------------- FollowedListTest (ported) */

static char logins[2000][24], names[2000][24], titles[2000][40];
static HaFollowItem fitem(int i, int live)
{
    snprintf(logins[i], 24, "channel%d", i);
    snprintf(names[i], 24, "Channel %d", i);
    snprintf(titles[i], 40, "A long stream title number %d", i);
    HaFollowItem f = { logins[i], names[i], live ? "Just Chatting" : "", live ? titles[i] : "", live ? 100 + i : 0, 0 };
    return f;
}

static void followed_tests(void)
{
    HaFollowItem live[200], fol[1500];
    /* live and followed lists carry only what is needed and mark who is live */
    live[0] = fitem(1, 1);
    fol[0] = fitem(1, 0);
    fol[1] = fitem(2, 0);
    char *j = ha_followed_build(live, 1, fol, 2, 42);
    CHECK_STR(j, "{\"updated\":42,\"live_count\":1,\"followed_count\":2,\"live\":[{\"login\":\"channel1\",\"name\":"
                 "\"Channel 1\",\"game\":\"Just Chatting\",\"title\":\"A long stream title number 1\",\"viewers\":101}],"
                 "\"followed\":[{\"login\":\"channel1\",\"name\":\"Channel 1\",\"live\":true},{\"login\":\"channel2\","
                 "\"name\":\"Channel 2\",\"live\":false}]}");
    free(j);
    /* favourites are marked in both lists, others carry no flag */
    live[0].favorite = 1;
    live[1] = fitem(2, 1);
    fol[0].favorite = 1;
    fol[2] = fitem(3, 0);
    j = ha_followed_build(live, 2, fol, 3, 1);
    Sj *o = sj_parse(j);
    Sj *l = sj_get(o, "live"), *f = sj_get(o, "followed");
    CHECK(sj_bool(sj_at(l, 0), "favorite", 0) && !sj_has(sj_at(l, 1), "favorite"));
    CHECK(sj_bool(sj_at(f, 0), "favorite", 0) && !sj_has(sj_at(f, 2), "favorite"));
    sj_free(o);
    free(j);
    /* 70 followed channels with 10 live fit with room to spare and nothing is left out */
    for (int i = 0; i < 10; i++) live[i] = fitem(i + 1, 1);
    for (int i = 0; i < 70; i++) fol[i] = fitem(i + 1, 0);
    j = ha_followed_build(live, 10, fol, 70, 1);
    CHECK(strlen(j) < 6000);
    o = sj_parse(j);
    CHECK(sj_len(sj_get(o, "followed")) == 70);
    CHECK_STR(sj_str(sj_at(sj_get(o, "live"), 0), "title"), "A long stream title number 1");
    sj_free(o);
    free(j);
    /* a huge list stays below the attribute limit and keeps the true counts */
    for (int i = 0; i < 200; i++) live[i] = fitem(i + 1, 1);
    for (int i = 0; i < 1500; i++) fol[i] = fitem(i + 1, 0);
    j = ha_followed_build(live, 200, fol, 1500, 1);
    CHECK(strlen(j) <= 14000);
    o = sj_parse(j);
    CHECK(sj_num(o, "followed_count") == 1500 && sj_num(o, "live_count") == 200 && sj_len(sj_get(o, "live")) > 0);
    sj_free(o);
    free(j);
    /* titles get shorter before any channel is dropped */
    for (int i = 0; i < 60; i++) live[i] = fitem(i + 1, 1);
    for (int i = 0; i < 100; i++) fol[i] = fitem(i + 1, 0);
    j = ha_followed_build(live, 60, fol, 100, 1);
    CHECK(strlen(j) <= 14000);
    o = sj_parse(j);
    CHECK(sj_len(sj_get(o, "live")) == 60 && sj_len(sj_get(o, "followed")) == 100);
    sj_free(o);
    free(j);
    /* the signature ignores the time (build with now = 0) */
    live[0] = fitem(1, 1);
    fol[0] = fitem(1, 0);
    char *a = ha_followed_build(live, 1, fol, 1, 0), *b = ha_followed_build(live, 1, fol, 1, 0), *c = ha_followed_build(NULL, 0, fol, 1, 0);
    CHECK(!strcmp(a, b) && strcmp(a, c));
    free(a); free(b); free(c);
}

static void state_json_tests(void)
{
    HubState s;
    memset(&s, 0, sizeof s);
    s.volume = -1;
    s.position_s = s.duration_s = -1;
    JsonW w;
    jw_init(&w, 0);
    ha_state_json(&s, 0, "1.61.1", &w);
    /* PlaybackSnapshot.IDLE.toJson: explicit nulls, volume 100, no companion members */
    CHECK_STR(jw_cstr(&w), "{\"status\":\"idle\",\"kind\":\"none\",\"channel\":null,\"login\":null,\"user_id\":null,"
                           "\"title\":null,\"category\":null,\"viewers\":0,\"uptime_min\":null,\"language\":null,"
                           "\"avatar_url\":null,\"thumbnail_url\":null,\"quality\":null,\"qualities\":[],\"behind_live_s\":0,"
                           "\"vod_id\":null,\"vod_position_s\":null,\"vod_length_s\":null,\"chat_visible\":false,"
                           "\"chat_layout\":null,\"multiview\":false,\"volume\":100,\"audio_only\":false,\"followed\":false,"
                           "\"favorite\":false,\"app_version\":\"1.61.1\"}");
    jw_free(&w);
    s.status = HUB_PLAYING;
    snprintf(s.login, sizeof s.login, "papaplatte");
    snprintf(s.name, sizeof s.name, "Papaplatte");
    s.started_at_ms = 1000;
    s.viewers = 12000;
    s.favorite = 1;
    snprintf(s.qualities[0], 40, "Auto");
    s.n_qualities = 1;
    jw_init(&w, 0);
    ha_state_json(&s, 1000 + 61 * 60000LL, "1.61.1", &w);
    CHECK(strstr(jw_cstr(&w), "\"status\":\"playing\",\"kind\":\"live\",\"channel\":\"Papaplatte\",\"login\":\"papaplatte\"") != NULL);
    CHECK(strstr(jw_cstr(&w), "\"viewers\":12000,\"uptime_min\":61,") != NULL);
    CHECK(strstr(jw_cstr(&w), "\"qualities\":[\"Auto\"]") != NULL);
    CHECK(strstr(jw_cstr(&w), "\"favorite\":true,\"app_version\":\"1.61.1\"}") != NULL);
    jw_free(&w);
    /* a failure's cause after app_version, absent above */
    s.status = HUB_ERROR;
    snprintf(s.error, sizeof s.error, "geo");
    jw_init(&w, 0);
    ha_state_json(&s, 0, "1.61.1", &w);
    CHECK(strstr(jw_cstr(&w), "\"status\":\"error\",") != NULL);
    CHECK(strstr(jw_cstr(&w), "\"app_version\":\"1.61.1\",\"error\":\"geo\"}") != NULL);
    jw_free(&w);
}

/* ------------------------------------------------------------------------------------- the packets */

static void codec_tests(void)
{
    MqBuf f = { 0 };
    mqtt__enc_connect(&f, "c1", "u", "p", "t/a", "offline", 30);
    static const unsigned char want[] = {
        0x10, 34, 0, 4, 'M', 'Q', 'T', 'T', 4, 0xEE, 0, 30, 0, 2, 'c', '1', 0, 3, 't', '/', 'a',
        0, 7, 'o', 'f', 'f', 'l', 'i', 'n', 'e', 0, 1, 'u', 0, 1, 'p' };
    CHECK(f.n == sizeof want && !memcmp(f.p, want, sizeof want));
    /* a password without a user is not sent (HiveMQ simpleAuth needs the user) */
    mqtt__enc_connect(&f, "c1", "", "p", NULL, NULL, 30);
    CHECK(f.p[9] == 0x02);
    /* remaining length over 127 takes two bytes; the frame parser waits for the whole packet */
    char big[300];
    memset(big, 'x', sizeof big);
    mqtt__enc_publish(&f, "a/b", big, sizeof big, 1, 1, 7);
    CHECK(f.p[0] == 0x33 && f.p[1] == ((2 + 3 + 2 + 300) & 127 | 128) && f.p[2] == (2 + 3 + 2 + 300) >> 7);
    unsigned hdr;
    size_t off, len;
    CHECK(mqtt__frame(f.p, 2, &hdr, &off, &len) == 0);
    CHECK(mqtt__frame(f.p, f.n - 1, &hdr, &off, &len) == 0);
    CHECK(mqtt__frame(f.p, f.n, &hdr, &off, &len) == (long)f.n && off == 3 && len == 307);
    char topic[64];
    unsigned pid;
    const unsigned char *pl;
    size_t pln;
    CHECK(mqtt__dec_publish(hdr, f.p + off, len, topic, sizeof topic, &pid, &pl, &pln) == 0);
    CHECK(!strcmp(topic, "a/b") && pid == 7 && pln == 300 && pl[0] == 'x');
    static const unsigned char bad[] = { 0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0x01 };
    CHECK(mqtt__frame(bad, sizeof bad, &hdr, &off, &len) == -1);
    mqtt__enc_subscribe(&f, 1, "x/#", 1);
    static const unsigned char sub[] = { 0x82, 8, 0, 1, 0, 3, 'x', '/', '#', 1 };
    CHECK(f.n == sizeof sub && !memcmp(f.p, sub, sizeof sub));
    free(f.p);
}

/* --------------------------------------------------------------------------- MqttBridgeTest (ported) */

static void announces_publishes_and_takes_commands(void)
{
    setup();
    mqtt_start();
    WAIT("online", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    WAIT("discovery", 3000, got("homeassistant/sensor/shrugtv_testzimmer/status/config") != NULL);
    WAIT("state", 3000, got_has("shrugtv/testzimmer/state", "Papaplatte"));
    WAIT("quality select", 3000, got_has("homeassistant/select/shrugtv_testzimmer/quality/config", "720p60"));
    CHECK(got_has("shrugtv/testzimmer/owner", "") && strlen(got("shrugtv/testzimmer/owner")) == 8);
    /* the CONNECT: client id with the device hash, no user */
    char ids[300];
    CHECK(client_ids(ids, sizeof ids) == 1);
    char want[64];
    snprintf(want, sizeof want, "shrugtv-testzimmer-%s||", got("shrugtv/testzimmer/owner"));
    CHECK_STR(ids, want);

    inject("shrugtv/testzimmer/cmd/play_pause", "PRESS", 0);
    inject("shrugtv/testzimmer/cmd/watch", "Bonjwa", 0);
    inject("shrugtv/testzimmer/cmd/unknown", "x", 0);
    inject("shrugtv/testzimmer/cmd/watch", "not a login!", 0);
    WAIT("commands", 3000, n_cmds() >= 3);
    tsleep(100);
    CHECK(n_cmds() == 3);
    CHECK_STR(fk_cmds[0], "play_pause PRESS");
    CHECK_STR(fk_cmds[1], "watch Bonjwa");
    CHECK_STR(fk_cmds[2], "watch not a login!");   /* hub_parse (P16) drops it, as HubCommandRouter */
    CHECK(status_is("connected"));

    /* a state change goes out after the debounce, a quality change re-sends the discovery */
    HubState s;
    hub_get(&s);
    snprintf(s.qualities[2], 40, "480p");
    s.n_qualities = 3;
    s.status = HUB_PAUSED;
    hub_set(&s);
    WAIT("paused state", 3000, got_has("shrugtv/testzimmer/state", "\"status\":\"paused\""));
    WAIT("new qualities", 3000, got_has("homeassistant/select/shrugtv_testzimmer/quality/config", "480p"));

    /* a hub event goes to the event topic */
    emit(EV_HUB_EVENT, 0, "{\"event_type\":\"raid\",\"from\":\"a\",\"to\":\"b\"}");
    WAIT("event", 3000, got_eq("shrugtv/testzimmer/event", "{\"event_type\":\"raid\",\"from\":\"a\",\"to\":\"b\"}"));

    /* /api/mqtt (MqttBridge.info) */
    JsonW w;
    jw_init(&w, 0);
    CHECK(mqtt_info_json(&w) == 0);
    Sj *o = sj_parse(jw_cstr(&w));
    CHECK_STR(sj_str(o, "status"), "connected");
    CHECK(sj_bool(o, "connected", 0) && sj_bool(o, "enabled", 0) && !sj_bool(o, "tls", 1) && !sj_has(o, "name_taken"));
    char broker[64];
    snprintf(broker, sizeof broker, "tcp://127.0.0.1:%d", br.port);
    CHECK_STR(sj_str(o, "broker"), broker);
    CHECK_STR(sj_str(o, "device_id"), "testzimmer");
    CHECK_STR(sj_str(o, "device_name"), "Testzimmer");
    CHECK_STR(sj_str(o, "state_topic"), "shrugtv/testzimmer/state");
    CHECK_STR(sj_str(o, "command_topic"), "shrugtv/testzimmer/cmd/#");
    CHECK_STR(sj_str(o, "discovery_prefix"), "homeassistant");
    CHECK(sj_has(o, "last_publish_s") && sj_has(o, "connected_s"));
    CHECK(sj_num(sj_get(o, "counts"), "controls") == 11);
    sj_free(o);
    jw_free(&w);
    char msg[200];
    CHECK(mqtt_action_status("pref_mqtt_status", msg, sizeof msg) == 1);
    CHECK_STR(msg, "MQTT: connected");

    mqtt_stop();
    CHECK(status_is("off"));
    WAIT("offline", 3000, got_eq("shrugtv/testzimmer/availability", "offline"));
    wait_threads_gone();
    CHECK(client_ids(NULL, 0) == 0);                 /* a clean DISCONNECT */
    teardown();
}

static void last_will_when_the_connection_breaks(void)
{
    setup();
    mqtt_start();
    WAIT("online", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    char ids[300];
    ids[0] = 0;
    client_ids(ids, sizeof ids);
    if (strchr(ids, '|')) *strchr(ids, '|') = 0;
    kick(ids);                                       /* the broker drops the bridge without a DISCONNECT */
    WAIT("Last Will", 3000, got_eq("shrugtv/testzimmer/availability", "offline"));
    WAIT("connection lost", 3000, status_starts("connection lost: "));
    /* the bridge reconnects by itself and announces the TV again */
    WAIT("online again", 5000, got_eq("shrugtv/testzimmer/availability", "online") && status_is("connected"));
    teardown();
}

static void reconnects_after_the_broker_restarts(void)
{
    setup();
    mqtt_start();
    WAIT("online", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    int port = br.port;
    broker_stop();
    WAIT("connection lost", 3000, status_starts("connection lost"));
    CHECK(broker_start(port) == port);
    /* the new broker keeps nothing: online, discovery and state must come again */
    WAIT("online again", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    WAIT("discovery again", 3000, got("homeassistant/sensor/shrugtv_testzimmer/status/config") != NULL);
    WAIT("state again", 3000, got_has("shrugtv/testzimmer/state", "Papaplatte"));
    CHECK(status_is("connected"));
    /* commands work again, each exactly once (no second subscription left from the first connection) */
    inject("shrugtv/testzimmer/cmd/play_pause", "PRESS", 0);
    WAIT("command after reconnect", 3000, n_cmds() >= 1);
    tsleep(300);
    CHECK(n_cmds() == 1);
    teardown();
}

static void a_taken_name_gets_a_code(void)
{
    setup();
    char *saved = fk_priv ? strdup(fk_priv) : NULL;
    /* another TV called "Testzimmer" is already on the broker */
    inject("shrugtv/testzimmer/owner", "othertv1", 1);
    inject("shrugtv/testzimmer/availability", "online", 1);
    forget_received();
    mqtt_start();
    WAIT("restart under the new id", 5000, any_topic("shrugtv/testzimmer_", "/state"));
    char id[64], topic[128];
    JsonW w;
    jw_init(&w, 0);
    mqtt_info_json(&w);
    Sj *o = sj_parse(jw_cstr(&w));
    snprintf(id, sizeof id, "%s", sj_str(o, "device_id"));
    CHECK(!strncmp(id, "testzimmer_", 11) && strlen(id) == 15 && sj_bool(o, "name_taken", 0));
    sj_free(o);
    jw_free(&w);
    snprintf(topic, sizeof topic, "shrugtv/%s/state", id);
    WAIT("state under the new id", 3000, got_has(topic, "Papaplatte"));
    CHECK(got("shrugtv/testzimmer/availability") == NULL);      /* the other TV's topics are not touched */
    CHECK(!any_topic("homeassistant/", "/shrugtv_testzimmer/"));
    snprintf(topic, sizeof topic, "homeassistant/sensor/shrugtv_%s/status/config", id);
    CHECK(got(topic) != NULL);
    CHECK(fk_priv && strstr(fk_priv, "\"id_for_shrugtv/testzimmer\""));
    mqtt_stop();
    wait_threads_gone();
    CHECK(got("shrugtv/testzimmer/availability") == NULL);
    /* cleanup for the next test: the other TV leaves */
    inject("shrugtv/testzimmer/owner", "", 1);
    inject("shrugtv/testzimmer/availability", "", 1);
    teardown();
    free(fk_priv);
    fk_priv = saved;                                 /* without the override for the next tests */
}

/* ------------------------------------------------------------------------------------- P33 extras */

static void settings_and_restart(void)
{
    setup();
    char st[200];
    /* switched off: no connection, status off; no address: "no broker address" */
    snprintf(fk_pref[PREF_pref_mqtt_enabled], 300, "false");
    mqtt_start();
    CHECK(!mqtt_running() && status_is("off"));
    snprintf(fk_pref[PREF_pref_mqtt_enabled], 300, "true");
    snprintf(fk_pref[PREF_pref_mqtt_url], 300, " ");
    mqtt_start();
    CHECK(!mqtt_running() && status_is("no broker address"));
    snprintf(fk_pref[PREF_pref_mqtt_url], 300, "ssl://127.0.0.1:%d", br.port);
    mqtt_start();
    status(st);
    CHECK(!mqtt_running() && !strncmp(st, "error: ", 7));
    /* a refused login */
    snprintf(fk_pref[PREF_pref_mqtt_url], 300, "mqtt://127.0.0.1:%d", br.port);
    br.refuse_rc = 4;
    mqtt_start();
    WAIT("refused", 3000, status_is("cannot connect: connection refused: bad user name or password"));
    mqtt_stop();
    wait_threads_gone();
    br.refuse_rc = 0;
    /* nobody listening */
    snprintf(fk_pref[PREF_pref_mqtt_url], 300, "127.0.0.1:1");
    mqtt_start();
    WAIT("cannot connect", 5000, status_starts("cannot connect: "));
    mqtt_stop();
    wait_threads_gone();

    /* the password moves into priv/mqtt.json, the field keeps the mask; our own mask write does not restart */
    snprintf(fk_pref[PREF_pref_mqtt_url], 300, "127.0.0.1:%d", br.port);
    snprintf(fk_pref[PREF_pref_mqtt_user], 300, " homeuser ");
    fk_n_timers = 0;
    set_pref(PREF_pref_mqtt_password, "geheim");
    CHECK(timer_armed(1500));
    advance(1500);
    CHECK_STR(fk_pref[PREF_pref_mqtt_password], MASK);
    CHECK(fk_n_timers == 0);                         /* the mask write armed no second restart */
    CHECK(fk_priv && !strstr(fk_priv, "geheim"));
    WAIT("online with a login", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    char ids[300];
    client_ids(ids, sizeof ids);
    CHECK(strstr(ids, "|homeuser|geheim") != NULL);
    /* a new device name restarts the bridge 1.5 s later and removes the old entities */
    set_pref(PREF_pref_mqtt_device_name, "Wohnzimmer TV");
    CHECK(timer_armed(1500));
    advance(1500);
    WAIT("new id online", 5000, got_eq("shrugtv/wohnzimmer_tv/availability", "online"));
    WAIT("old entities removed", 3000, got_eq("homeassistant/sensor/shrugtv_testzimmer/status/config", "") &&
         got_eq("shrugtv/testzimmer/state", "") && got_eq("shrugtv/testzimmer/owner", ""));
    /* the stored password survives a restart of the process: read back from priv/mqtt.json */
    mqtt_stop();
    wait_threads_gone();
    mqtt__reset();
    mqtt_start();
    WAIT("online again", 5000, client_ids(ids, sizeof ids) == 1 && strstr(ids, "|homeuser|geheim"));
    /* an empty field removes the password */
    mqtt_stop();
    wait_threads_gone();
    snprintf(fk_pref[PREF_pref_mqtt_password], 300, "%s", "");
    mqtt_start();
    WAIT("online without a password", 5000, client_ids(ids, sizeof ids) == 1 && strstr(ids, "|homeuser|") &&
         !strstr(ids, "geheim"));
    teardown();
}

static void linger_and_followed(void)
{
    setup();
    fk_n_timers = 0;
    mqtt_start();
    WAIT("online", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    /* followed group off: the retained message is emptied with the discovery */
    WAIT("followed emptied", 3000, got_eq("shrugtv/testzimmer/followed", ""));
    CHECK(fk_follow_calls == 0);
    /* background: 120 s linger, back in front cancels it */
    emit(EV_FOREGROUND, 0, NULL);
    CHECK(timer_armed(120000));
    fk_fg = 1;
    emit(EV_FOREGROUND, 1, NULL);
    CHECK(fk_n_timers == 0 && mqtt_running());
    fk_fg = 0;
    emit(EV_FOREGROUND, 0, NULL);
    advance(120000);
    CHECK(!mqtt_running() && status_is("off"));
    WAIT("offline after the linger", 3000, got_eq("shrugtv/testzimmer/availability", "offline"));
    wait_threads_gone();
    fk_fg = 1;
    emit(EV_FOREGROUND, 1, NULL);
    CHECK(mqtt_running());
    WAIT("online in front", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    mqtt_stop();
    wait_threads_gone();

    /* followed group on: the two lists as one retained message; unchanged lists are not sent again */
    snprintf(fk_pref[PREF_pref_mqtt_entities_followed], 300, "true");
    forget_received();
    mqtt_start();
    WAIT("followed list", 5000, got_has("shrugtv/testzimmer/followed", "\"live_count\":1,\"followed_count\":2"));
    CHECK(got_has("shrugtv/testzimmer/followed", "{\"login\":\"papaplatte\",\"name\":\"Papaplatte\",\"game\":"
                  "\"Just Chatting\",\"title\":\"Heute wird gezockt\",\"viewers\":12000,\"favorite\":true}"));
    CHECK(got_has("shrugtv/testzimmer/followed", "{\"login\":\"bonjwa\",\"name\":\"Bonjwa\",\"live\":false}"));
    CHECK(got_has("homeassistant/sensor/shrugtv_testzimmer/live_channels/config", "live_count"));
    int before = publishes(), calls = fk_follow_calls;
    emit(EV_HUB_EVENT, 0, "{\"event_type\":\"followed_live\",\"channel\":\"Bonjwa\"}");
    WAIT("event", 3000, got_has("shrugtv/testzimmer/event", "followed_live"));
    tsleep(200);
    CHECK(fk_follow_calls == calls + 1);             /* followed_live refreshes the list at once ... */
    CHECK(publishes() == before + 1);                /* ... which is unchanged: only the event went out */
    teardown();
}

static void quit_says_goodbye(void)
{
    setup();
    mqtt_start();
    WAIT("online", 5000, got_eq("shrugtv/testzimmer/availability", "online"));
    mqtt_quit();
    CHECK(mqtt__threads() == 0);
    CHECK(got_eq("shrugtv/testzimmer/availability", "offline"));
    teardown();
}

int main(void)
{
    mark_main();
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    tm_init(&fk_mx);
    tm_init(&br.mx);
    discovery_tests();
    settings_tests();
    followed_tests();
    state_json_tests();
    codec_tests();
    mqtt__set_timing(300, 100, 100, 400, 20);
    mqtt_init();                                     /* prefs, EV_FOREGROUND and EV_HUB_EVENT listeners */
    fk_n_timers = 0;
    if (broker_start(0) <= 0) {
        printf("FAIL: no local test broker\n");
        return 1;
    }
    announces_publishes_and_takes_commands();
    last_will_when_the_connection_breaks();
    reconnects_after_the_broker_restarts();
    a_taken_name_gets_a_code();
    settings_and_restart();
    linger_and_followed();
    quit_says_goodbye();
    broker_stop();
    printf("test_mqtt: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
