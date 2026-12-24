/*
 * 7TV and BTTV event sockets (P36; chat-23, chat-24), as EmoteLiveUpdates.kt and SevenTvCosmetics.kt of the Android app.
 *
 *  - 7TV (wss://events.7tv.io/v3): on hello (op 1) subscribe emote_set.update (object_id = the channel's 7TV set),
 *    user.update (object_id = the channel's 7TV user) and, with cosmetics, cosmetic.*, entitlement.*, emote_set.* with
 *    the channel as context. Dispatches (op 0): cosmetic.create (PAINT/BADGE), entitlement.create/delete (a chatter's
 *    paint, badge, personal emote set by Twitch id), emote_set.update of the channel set (pushed/pulled/updated emotes
 *    -> emotes_channel_set), a personal set that changed (loaded again), user.update (7TV reloaded, socket anew).
 *    op 4 = reconnect. Reconnects after 5, 10, 20, 40, 80, 120 s; the counter resets on hello.
 *  - BTTV (wss://sockets.betterttv.net/ws): join_channel twitch:<id> on open; emote_create/emote_update/emote_delete
 *    of that channel. Same reconnect rule; the counter resets on open.
 *  - FFZ: reloaded every 5 minutes while the live chat runs (emotes_reload).
 *
 * Personal sets are loaded when their user first writes in the chat (sw_seen, called by the chat view), not at every
 * entitlement: a big channel announces 200+ sets in the first seconds (236 in 40 s on a 7TV channel context,
 * measured 2026-12-08), Android loads each of them. The row of that first message is laid out again when the set
 * arrives (emotes_changes), so what the viewer sees is the same.
 *
 * Transport: a WebSocket client (RFC 6455, text frames, ping/pong, fragments) over libcurl's raw connection
 * (CURLOPT_CONNECT_ONLY + curl_easy_send/curl_easy_recv), which every libcurl since 7.18 has, so neither the TV's
 * libcurl (8.7.1 on the C3) nor Git for Windows' needs its WebSocket API. The libcurl is the one net.c opened
 * (net_curl_fn). One thread per socket, outside the request gate of net.c (a socket would hold a slot for hours).
 * In the PC test mode (net replay or offline) nothing connects.
 *
 * The package owns no header (tools/packages.json): the block below is the module's interface; other files include
 * this file with SEVENWS_DECLS_ONLY defined (the DECLS scheme of docs/arch/P28.md).
 */
#ifndef SEVENWS_DECLS
#define SEVENWS_DECLS

#include <stddef.h>

struct Sj;

#define SW_STOPS 16

/* A 7TV name paint (SevenTvPaint): n == 1 is a solid colour */
typedef struct {
    int n;
    unsigned argb[SW_STOPS];
    float pos[SW_STOPS];
    float angle;                /* CSS degrees: 0 points up, 90 to the right */
    unsigned char radial, repeat;
    unsigned id;                /* hash of the paint id (cache key of painted names) */
} SwPaint;

/* Live updates of a live channel (main thread): channel_id = Twitch user id. paints/badges/personal: the 7TV
 * cosmetics settings (any of them on opens the cosmetic subscriptions). Again with the same values: nothing. */
void sw_start(const char *channel_id, int paints, int badges, int personal);
void sw_stop(void);
/* "Reload emotes": the sockets start anew (LiveChatClient.emotesReload -> startEmoteLive) */
void sw_restart(void);

/* Cosmetics of a chatter (any thread): 1 = known */
int  sw_paint(const char *twitch_user_id, SwPaint *out);
int  sw_badge_url(const char *twitch_user_id, char *out, size_t n);
/* A live message of this chatter is shown: loads the chatter's personal 7TV set the first time (main thread) */
void sw_seen(const char *twitch_user_id);

typedef struct {
    int connected_7tv, connected_bttv;      /* the socket is open now */
    long msgs_7tv, msgs_bttv;               /* messages handled since sw_start */
    int paints, badges, users, sets_loaded; /* cosmetics known */
    long emote_updates;                     /* channel emotes added, renamed or removed */
    int sets_kept;                          /* personal sets held now (loaded or loading; SETS_MAX) */
} SwStats;
void sw_stats(SwStats *out);

/* ---- pure parts (tests/test_sevenws.c) ---- */
unsigned sw_argb(long long rgba);                       /* 7TV packed RGBA (signed 32 bit) -> ARGB */
int  sw_parse_paint(const char *id, const struct Sj *data, SwPaint *out);   /* parsePaint; 0 = none */
int  sw_badge_file(const struct Sj *data, char *url, size_t n);   /* the badge picture as PNG; 0 = none */
int  sw_backoff_s(int attempt);                         /* 5, 10, 20, 40, 80, 120, 120 ... */
/* One 7TV / BTTV socket message (also used by the socket threads): returns the 7TV op (-1 = no JSON) / 1 = handled */
int  sw_7tv_message(const char *json);
int  sw_bttv_message(const char *json);
/* The subscriptions sent after hello, one JSON text per entry; returns how many */
int  sw_7tv_subscriptions(char out[][256], int max);
/* A personal set arrived (the loader thread calls it with the answer of 7tv.io/v3/emote-sets/<id>) */
void sw_personal_loaded(const char *set_id, const char *json);
/* State for the tests: the channel, the 7TV ids and the switches without starting a socket */
void sw_test_state(const char *channel_id, const char *set_id, const char *user7, int paints, int badges, int personal);
/* WebSocket frames, client side: a masked frame into out (returns its length, 0 = no room); parse one frame of buf
 * (returns the bytes it took, 0 = incomplete, -1 = bad) */
size_t sw_ws_frame(int opcode, const void *data, size_t n, const unsigned char mask[4], unsigned char *out, size_t cap);
long sw_ws_parse(const unsigned char *buf, size_t n, int *fin, int *opcode, const unsigned char **payload, size_t *len);
/* 1 when the HTTP answer of an upgrade request with this key accepts it (101 + Sec-WebSocket-Accept) */
int  sw_ws_accept_ok(const char *key, const char *response);

#endif

#ifndef SEVENWS_DECLS_ONLY

#include "app.h"
#include "crypto.h"
#include "emotes.h"
#include "log.h"
#include "net.h"
#include "netstat.h"
#include "sj.h"
#include "reg.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <poll.h>
#endif

#define SEVEN_HOST "events.7tv.io"
#define SEVEN_PATH "/v3"
#define BTTV_HOST "sockets.betterttv.net"
#define BTTV_PATH "/ws"
#define FFZ_RELOAD_MS (5 * 60 * 1000)
#define PING_MS 60000               /* OkHttp pingInterval(60 s) */
#define DEAD_MS 150000              /* nothing (7TV heartbeats every 48 s, a pong) for this long: reconnect */
#define MAX_MSG (4u << 20)          /* a personal set's emote_set.create carries the whole set */
#define IDS_WAIT_MS 8000            /* the emote loader fills the channel's 7TV ids */
/* Bounds for a long evening in a big channel: the maps only lost entries on entitlement.delete
 * and at a channel change. Loaded personal sets: 512 (the least recently used loaded one goes; it loads again only when
 * a chatter with it writes whose table emotes.c dropped as well, sw_seen); entitlements: 30 000 per kind (an arbitrary one goes; that chatter loses the paint or badge until 7TV
 * announces it again). Measured on the PC with "mem sim7tv": 80 B per entitlement, a 5-emote set 1 KB. */
#define SETS_MAX 512
#define USERS_MAX 30000

/* libcurl of net.c (not part of net.h) */
void *net_curl_fn(const char *name);
const char *net_ca_path(void);

/* ---- string-keyed map ---------------------------------------------------------------------------------------- */

typedef struct MapE { struct MapE *next; char *k; void *v; } MapE;
typedef struct { MapE **b; int cap, n; } Map;

static unsigned fnv1a(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static MapE **map_slot(Map *m, const char *k)
{
    if (!m->cap) return NULL;
    MapE **pp = &m->b[fnv1a(k) & (unsigned)(m->cap - 1)];
    while (*pp && strcmp((*pp)->k, k)) pp = &(*pp)->next;
    return pp;
}

static void *map_get(Map *m, const char *k)
{
    MapE **pp = map_slot(m, k);
    return pp && *pp ? (*pp)->v : NULL;
}

static void map_grow(Map *m)
{
    int cap = m->cap ? m->cap * 2 : 64;
    MapE **b = calloc((size_t)cap, sizeof *b);
    if (!b) return;
    for (int i = 0; i < m->cap; i++)
        for (MapE *e = m->b[i], *nx; e; e = nx) {
            nx = e->next;
            MapE **pp = &b[fnv1a(e->k) & (unsigned)(cap - 1)];
            e->next = *pp;
            *pp = e;
        }
    free(m->b);
    m->b = b;
    m->cap = cap;
}

/* v is owned by the map from here (freed with free); 0 = no memory, then v is gone and not in the map */
static int map_put(Map *m, const char *k, void *v)
{
    if (!v) return 0;
    if (m->n >= m->cap) map_grow(m);
    MapE **pp = map_slot(m, k);
    if (!pp) { free(v); return 0; }
    if (*pp) {
        free((*pp)->v);
        (*pp)->v = v;
        return 1;
    }
    MapE *e = calloc(1, sizeof *e);
    char *kk = strdup(k);
    if (!e || !kk) { free(e); free(kk); free(v); return 0; }
    e->k = kk;
    e->v = v;
    *pp = e;
    m->n++;
    return 1;
}

static void map_del(Map *m, const char *k)
{
    MapE **pp = map_slot(m, k);
    if (!pp || !*pp) return;
    MapE *e = *pp;
    *pp = e->next;
    free(e->k);
    free(e->v);
    free(e);
    m->n--;
}

static void map_clear(Map *m, void (*free_v)(void *))
{
    for (int i = 0; i < m->cap; i++)
        for (MapE *e = m->b[i], *nx; e; e = nx) {
            nx = e->next;
            if (free_v) free_v(e->v);
            else free(e->v);
            free(e->k);
            free(e);
        }
    free(m->b);
    memset(m, 0, sizeof *m);
}

/* drops one entry other than keep (a rotating bucket, so the same chain is not hit every time); with want_v, only an
 * entry whose value want_v accepts. Returns 1 when one went. */
static int map_evict(Map *m, const char *keep, int (*want_v)(const void *v), void (*free_v)(void *))
{
    static unsigned at;
    for (int k = 0; k < m->cap; k++) {
        MapE **pp = &m->b[(at + (unsigned)k) & (unsigned)(m->cap - 1)];
        for (; *pp; pp = &(*pp)->next) {
            MapE *e = *pp;
            if ((keep && !strcmp(e->k, keep)) || (want_v && !want_v(e->v))) continue;
            *pp = e->next;
            if (free_v) free_v(e->v);
            else free(e->v);
            free(e->k);
            free(e);
            m->n--;
            at += (unsigned)k + 1;
            return 1;
        }
    }
    return 0;
}

/* ---- state ----------------------------------------------------------------------------------------------------- */

typedef struct {
    int state;                  /* 0 = wanted, 1 = loading, 2 = loaded */
    unsigned used;              /* use tick (loaded, a chatter with it wrote): sets_make_room drops the smallest */
    EmoteList l;
} PSet;

static void pset_free(void *v)
{
    PSet *p = v;
    if (p) emote_list_free(&p->l);
    free(p);
}


/* the list at its exact size: the parser grows it in steps of 64 emotes, 13 KB for a set of 5 */
static void list_shrink(EmoteList *l)
{
    if (l->n == l->cap) return;
    if (!l->n) { emote_list_free(l); return; }
    Emote *v = realloc(l->v, (size_t)l->n * sizeof *v);
    if (v) { l->v = v; l->cap = l->n; }
}

static pthread_mutex_t S_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t S_cond = PTHREAD_COND_INITIALIZER;
static struct {
    unsigned gen;               /* bumps at every start/stop: threads of an older gen end and apply nothing */
    int running;
    char channel[32];
    int paints, badges, personal;
    char set_id[32], user7[32];
    Map paint;                  /* paint id -> SwPaint */
    Map badge;                  /* badge id -> url */
    Map u_paint, u_badge, u_set;    /* Twitch user id -> paint / badge / set id */
    Map sets;                   /* set id -> PSet */
    SwStats st;
    AppTimer ffz;
    unsigned set_tick;          /* PSet.used */
} S;

static int cosmetics(void) { return S.paints || S.badges || S.personal; }

/* S_lock held: before a new set enters S.sets. Drops the least recently used loaded set (a scan of 512 entries, only
 * when the map is full and a new set comes); a set still loading stays. */
static void sets_make_room(void)
{
    while (S.sets.n >= SETS_MAX) {
        MapE **victim = NULL;
        for (int i = 0; i < S.sets.cap; i++)
            for (MapE **pp = &S.sets.b[i]; *pp; pp = &(*pp)->next) {
                const PSet *p = (*pp)->v;
                if (p->state == 2 && (!victim || p->used < ((const PSet *)(*victim)->v)->used)) victim = pp;
            }
        if (!victim) return;
        MapE *e = *victim;
        *victim = e->next;
        pset_free(e->v);
        free(e->k);
        free(e);
        S.sets.n--;
    }
}

static char *dupstr(const char *s) { return strdup(s ? s : ""); }

/* ---- pure parts ---------------------------------------------------------------------------------------------- */

unsigned sw_argb(long long rgba)
{
    unsigned long long v = (unsigned long long)rgba & 0xFFFFFFFFull;
    unsigned a = (unsigned)(v & 0xFF);
    unsigned rgb = (unsigned)((v >> 8) & 0xFFFFFF);
    return a << 24 | rgb;
}

static int prim(const Sj *v) { return v && v->type != SJ_NULL && v->type != SJ_ARR && v->type != SJ_OBJ; }

int sw_parse_paint(const char *id, const Sj *d, SwPaint *out)
{
    memset(out, 0, sizeof *out);
    if (!d || d->type != SJ_OBJ) return 0;
    out->id = fnv1a(id ? id : "");
    const Sj *stops = sj_get(d, "stops");
    const char *fn = sj_str_or_null(d, "function");
    if (!fn) fn = "LINEAR_GRADIENT";
    int n = stops && stops->type == SJ_ARR ? sj_len(stops) : 0;
    if (n > 1 && strcmp(fn, "URL")) {
        if (n > SW_STOPS) n = SW_STOPS;
        for (int i = 0; i < n; i++) {
            const Sj *o = sj_at(stops, i);
            const Sj *c = sj_get(o, "color"), *at = sj_get(o, "at");
            out->argb[i] = sw_argb(c && c->type == SJ_NUM ? (long long)c->num : 0);
            float p = at && at->type == SJ_NUM ? (float)at->num : (float)i / (float)(n - 1);
            out->pos[i] = p < 0 ? 0 : p > 1 ? 1 : p;
        }
        out->n = n;
        const Sj *a = sj_get(d, "angle"), *r = sj_get(d, "repeat");
        out->angle = prim(a) && a->type == SJ_NUM ? (float)a->num : 90.0f;
        out->radial = !strcmp(fn, "RADIAL_GRADIENT");
        out->repeat = prim(r) && r->type == SJ_BOOL && r->num != 0;
        return 1;
    }
    /* image paints and single colours: the paint's colour (or the first stop) as a solid name colour */
    const Sj *c = sj_get(d, "color");
    if (!(prim(c) && c->type == SJ_NUM)) {
        const Sj *first = n > 0 || (stops && stops->type == SJ_ARR && sj_len(stops) > 0) ? sj_at(stops, 0) : NULL;
        c = first ? sj_get(first, "color") : NULL;
        if (!(c && c->type == SJ_NUM)) return 0;
    }
    out->n = 1;
    out->argb[0] = sw_argb((long long)c->num);
    out->angle = 90.0f;
    return 1;
}

int sw_badge_file(const Sj *d, char *url, size_t n)
{
    url[0] = 0;
    const Sj *host = sj_get(d, "host");
    if (host && host->type == SJ_OBJ) {
        const char *base = sj_str(host, "url");
        if (!*base) return 0;
        const Sj *files = sj_get(host, "files"), *pick = NULL;
        for (int i = 0; files && i < sj_len(files) && !pick; i++)
            if (!strcmp(sj_str(sj_at(files, i), "name"), "2x.webp")) pick = sj_at(files, i);
        for (int i = 0; files && i < sj_len(files) && !pick; i++)
            if (!strcmp(sj_str(sj_at(files, i), "format"), "WEBP")) pick = sj_at(files, i);
        if (!pick && files && sj_len(files) > 0) pick = sj_at(files, 0);
        /* the TV has no WebP: the PNG of the file's still ("2x.png", or "2x_static.png" of an animated badge;
         * measured on cdn.7tv.app 2026-12-08: the other one answers 404) */
        char name[64];
        const char *st = pick ? sj_str_or_null(pick, "static_name") : NULL;
        snprintf(name, sizeof name, "%s", st ? st : pick ? sj_str(pick, "name") : "2x.webp");
        if (!name[0]) snprintf(name, sizeof name, "2x.webp");
        char *dot = strrchr(name, '.');
        if (dot) *dot = 0;
        snprintf(url, n, "%s%s/%s.png", strncmp(base, "//", 2) ? "" : "https:", base, name);
        return 1;
    }
    const Sj *urls = sj_get(d, "urls");
    if (urls && urls->type == SJ_ARR && sj_len(urls) > 0) {
        const Sj *pick = NULL;
        for (int i = 0; i < sj_len(urls) && !pick; i++) {
            const Sj *u = sj_at(urls, i);
            const Sj *k = sj_at(u, 0);
            if (k && k->type == SJ_STR && !strcmp(k->str, "2")) pick = u;
        }
        if (!pick) pick = sj_at(urls, 0);
        const Sj *v = sj_at(pick, 1);
        if (v && v->type == SJ_STR) {
            snprintf(url, n, "%s", v->str);
            return url[0] != 0;
        }
    }
    return 0;
}

int sw_backoff_s(int attempt)
{
    if (attempt < 0) attempt = 0;
    if (attempt > 5) attempt = 5;
    int s = 5 << attempt;
    return s > 120 ? 120 : s;
}

/* ---- JSON writing of a parsed value (to hand one emote to emotes_parse_*) -------------------------------------- */

typedef struct { char *p; size_t n, cap; } Str;

static void str_add(Str *s, const char *t, size_t n)
{
    if (s->n + n + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 256;
        while (s->n + n + 1 > cap) cap *= 2;
        char *q = realloc(s->p, cap);
        if (!q) return;
        s->p = q;
        s->cap = cap;
    }
    memcpy(s->p + s->n, t, n);
    s->n += n;
    s->p[s->n] = 0;
}

static void str_cat(Str *s, const char *t) { str_add(s, t, strlen(t)); }

static void str_json_string(Str *s, const char *t)
{
    str_add(s, "\"", 1);
    for (; *t; t++) {
        unsigned char c = (unsigned char)*t;
        char e[8];
        if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = (char)c; str_add(s, e, 2); }
        else if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); str_add(s, e, 6); }
        else str_add(s, (const char *)&c, 1);
    }
    str_add(s, "\"", 1);
}

static void json_write(Str *s, const Sj *v)
{
    if (!v) { str_cat(s, "null"); return; }
    switch (v->type) {
    case SJ_NULL: str_cat(s, "null"); break;
    case SJ_BOOL: str_cat(s, v->num != 0 ? "true" : "false"); break;
    case SJ_NUM:
        if (v->str && v->str[0]) str_cat(s, v->str);
        else { char b[40]; snprintf(b, sizeof b, "%.17g", v->num); str_cat(s, b); }
        break;
    case SJ_STR: str_json_string(s, v->str ? v->str : ""); break;
    case SJ_ARR:
    case SJ_OBJ:
        str_add(s, v->type == SJ_ARR ? "[" : "{", 1);
        for (const Sj *c = v->child; c; c = c->next) {
            if (c != v->child) str_add(s, ",", 1);
            if (v->type == SJ_OBJ) {
                str_json_string(s, c->key ? c->key : "");
                str_add(s, ":", 1);
            }
            json_write(s, c);
        }
        str_add(s, v->type == SJ_ARR ? "]" : "}", 1);
        break;
    }
}

/* ---- channel emote edits (EmoteManager.sevenTvEmoteSet / sevenTvEmoteRemove / bttvEmoteSet / bttvEmoteRemove) ---- */

static void list_remove_at(EmoteList *l, int i)
{
    memmove(&l->v[i], &l->v[i + 1], (size_t)(l->n - i - 1) * sizeof *l->v);
    l->n--;
}

static void list_append(EmoteList *l, const Emote *e)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        Emote *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return;
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = *e;
}

/* value = a 7TV active emote; old_name: the name it had (renamed), NULL = new. Returns 1 when it was applied. */
static int seven_set_emote(const Sj *value, const char *old_name)
{
    Str s = { 0 };
    str_cat(&s, "{\"emotes\":[");
    json_write(&s, value);
    str_cat(&s, "]}");
    EmoteList one = { 0 };
    int ok = s.p && emotes_parse_7tv(s.p, &one) > 0;
    free(s.p);
    if (!ok) { emote_list_free(&one); return 0; }
    EmoteList l = { 0 };
    emotes_channel_get(EMOTES_7TV, &l);
    for (int i = l.n - 1; i >= 0; i--)
        if ((old_name && !strcmp(l.v[i].name, old_name)) || !strcmp(l.v[i].name, one.v[0].name)) list_remove_at(&l, i);
    list_append(&l, &one.v[0]);
    emotes_channel_set(EMOTES_7TV, &l);
    emote_list_free(&l);
    emote_list_free(&one);
    return 1;
}

static int seven_remove(const char *name)
{
    EmoteList l = { 0 };
    emotes_channel_get(EMOTES_7TV, &l);
    int gone = 0;
    for (int i = l.n - 1; i >= 0; i--)
        if (!strcmp(l.v[i].name, name)) { list_remove_at(&l, i); gone = 1; }
    emotes_channel_set(EMOTES_7TV, &l);
    emote_list_free(&l);
    return gone;
}

static int bttv_set_emote(const Sj *emote)
{
    const char *id = sj_str(emote, "id");
    if (!*id) return 0;
    EmoteList l = { 0 };
    emotes_channel_get(EMOTES_BTTV, &l);
    Str s = { 0 };
    str_cat(&s, "[");
    json_write(&s, emote);
    if (!sj_has(emote, "imageType")) {
        /* an update without imageType keeps the type of the emote with that id (bttvEmoteSet) */
        const char *type = "png";
        for (int i = 0; i < l.n; i++)
            if (!strcmp(l.v[i].id, id) && l.v[i].animated) type = "gif";
        if (s.n >= 2 && s.p[s.n - 1] == '}') {
            s.n--;
            s.p[s.n] = 0;
            str_cat(&s, emote->child ? ",\"imageType\":\"" : "\"imageType\":\"");
            str_cat(&s, type);
            str_cat(&s, "\"}");
        }
    }
    str_cat(&s, "]");
    EmoteList one = { 0 };
    int ok = s.p && emotes_parse_bttv(s.p, &one) > 0;
    free(s.p);
    if (ok) {
        for (int i = l.n - 1; i >= 0; i--)
            if (!strcmp(l.v[i].id, id)) list_remove_at(&l, i);
        for (int i = 0; i < one.n; i++) list_append(&l, &one.v[i]);
        emotes_channel_set(EMOTES_BTTV, &l);
    }
    emote_list_free(&one);
    emote_list_free(&l);
    return ok;
}

static int bttv_remove(const char *id)
{
    EmoteList l = { 0 };
    emotes_channel_get(EMOTES_BTTV, &l);
    int gone = 0;
    for (int i = l.n - 1; i >= 0; i--)
        if (!strcmp(l.v[i].id, id)) { list_remove_at(&l, i); gone = 1; }
    emotes_channel_set(EMOTES_BTTV, &l);
    emote_list_free(&l);
    return gone;
}

/* ---- personal sets ------------------------------------------------------------------------------------------- */

static void load_set_async(const char *set_id);

/* every user with this set gets its emotes (lock held: copies the user list first) */
static void apply_set_to_users(const char *set_id, const EmoteList *l)
{
    char (*users)[32] = NULL;
    int n = 0, cap = 0;
    pthread_mutex_lock(&S_lock);
    for (int i = 0; i < S.u_set.cap; i++)
        for (MapE *e = S.u_set.b[i]; e; e = e->next)
            if (!strcmp((const char *)e->v, set_id)) {
                if (n == cap) {
                    int more = cap ? cap * 2 : 8;
                    void *p = realloc(users, (size_t)more * sizeof *users);
                    if (!p) break;
                    users = p;
                    cap = more;
                }
                snprintf(users[n++], 32, "%s", e->k);
            }
    pthread_mutex_unlock(&S_lock);
    for (int i = 0; i < n; i++) emotes_personal_set(users[i], l);
    free(users);
}

void sw_personal_loaded(const char *set_id, const char *json)
{
    EmoteList l = { 0 };
    if (json) emotes_parse_7tv(json, &l);
    list_shrink(&l);
    pthread_mutex_lock(&S_lock);
    PSet *p = map_get(&S.sets, set_id);
    if (!p) {
        sets_make_room();
        p = calloc(1, sizeof *p);
        if (!map_put(&S.sets, set_id, p)) p = NULL;
    }
    int ok = p != NULL;
    if (p) {
        emote_list_free(&p->l);
        p->l = l;
        p->state = 2;
        p->used = ++S.set_tick;
        memset(&l, 0, sizeof l);
        S.st.sets_loaded++;
    }
    EmoteList copy = { 0 };
    if (p) {
        for (int i = 0; i < p->l.n; i++) list_append(&copy, &p->l.v[i]);
    }
    pthread_mutex_unlock(&S_lock);
    emote_list_free(&l);
    if (ok) apply_set_to_users(set_id, &copy);
    emote_list_free(&copy);
}

static int valid_set_id(const char *s)
{
    size_t n = strlen(s);
    if (n < 1 || n > 40) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9'))) return 0;
    return 1;
}

void sw_seen(const char *uid)
{
    if (!uid || !*uid) return;
    char set[48] = "";
    int load = 0, loaded = 0;
    pthread_mutex_lock(&S_lock);
    const char *s = S.personal ? map_get(&S.u_set, uid) : NULL;
    if (s) {
        snprintf(set, sizeof set, "%s", s);
        PSet *p = map_get(&S.sets, set);
        if (!p && valid_set_id(set)) {
            /* the set went (SETS_MAX) while emotes.c still holds this chatter's table: the emotes show, no new load */
            pthread_mutex_unlock(&S_lock);
            int known = emotes_personal_known(uid);
            pthread_mutex_lock(&S_lock);
            p = map_get(&S.sets, set);
            if (!p && !known && S.personal) {
                sets_make_room();
                p = calloc(1, sizeof *p);
                if (p) p->state = 1;
                load = map_put(&S.sets, set, p);
                if (!load) p = NULL;
            }
        }
        if (p && p->state == 2) p->used = ++S.set_tick;
        loaded = p && p->state == 2 && p->l.n;
    }
    pthread_mutex_unlock(&S_lock);
    if (load) load_set_async(set);
    /* loaded, but emotes.c dropped the chatter's table (PERSONAL_MAX): applied again */
    if (loaded && !emotes_personal_known(uid)) {
        EmoteList copy = { 0 };
        pthread_mutex_lock(&S_lock);
        PSet *p = map_get(&S.sets, set);
        for (int i = 0; p && p->state == 2 && i < p->l.n; i++) list_append(&copy, &p->l.v[i]);
        pthread_mutex_unlock(&S_lock);
        if (copy.n) emotes_personal_set(uid, &copy);
        emote_list_free(&copy);
    }
}

/* ---- 7TV messages -------------------------------------------------------------------------------------------- */

static const char *twitch_id_of(const Sj *user)
{
    const Sj *conns = sj_get(user, "connections");
    for (int i = 0; conns && i < sj_len(conns); i++) {
        const Sj *c = sj_at(conns, i);
        if (!strcmp(sj_str(c, "platform"), "TWITCH")) {
            const char *id = sj_str_or_null(c, "id");
            if (id) return id;
        }
    }
    return NULL;
}

static void on_cosmetic(const Sj *obj)
{
    if (!obj) return;
    const char *kind = sj_str(obj, "kind");
    const Sj *data = sj_get(obj, "data");
    if (!data || data->type != SJ_OBJ) return;
    const char *id = sj_str_or_null(data, "id");
    if (!id) id = sj_str_or_null(obj, "id");
    if (!id) return;
    if (!strcmp(kind, "PAINT")) {
        SwPaint *p = malloc(sizeof *p);
        if (p && sw_parse_paint(id, data, p)) {
            pthread_mutex_lock(&S_lock);
            map_put(&S.paint, id, p);
            S.st.paints = S.paint.n;
            pthread_mutex_unlock(&S_lock);
        } else {
            free(p);
        }
    } else if (!strcmp(kind, "BADGE")) {
        char url[200];
        if (sw_badge_file(data, url, sizeof url)) {
            pthread_mutex_lock(&S_lock);
            map_put(&S.badge, id, dupstr(url));
            S.st.badges = S.badge.n;
            pthread_mutex_unlock(&S_lock);
        }
    }
}

static void on_entitlement(const Sj *obj, int created)
{
    if (!obj) return;
    const char *kind = sj_str(obj, "kind");
    const char *ref = sj_str_or_null(obj, "ref_id");
    const char *uid = twitch_id_of(sj_get(obj, "user"));
    if (!ref || !uid) return;
    Map *m = !strcmp(kind, "PAINT") ? &S.u_paint : !strcmp(kind, "BADGE") ? &S.u_badge
           : !strcmp(kind, "EMOTE_SET") ? &S.u_set : NULL;
    if (!m) return;
    int set = m == &S.u_set, drop = 0;
    EmoteList copy = { 0 };
    pthread_mutex_lock(&S_lock);
    if (created) {
        if (m->n >= USERS_MAX && !map_get(m, uid)) map_evict(m, NULL, NULL, NULL);
        map_put(m, uid, dupstr(ref));
        if (set) {
            /* a set that is loaded already applies at once; else it loads when the user writes (sw_seen) */
            PSet *p = map_get(&S.sets, ref);
            if (p && p->state == 2)
                for (int i = 0; i < p->l.n; i++) list_append(&copy, &p->l.v[i]);
            else set = 0;
        }
    } else {
        const char *cur = map_get(m, uid);
        if (cur && !strcmp(cur, ref)) {
            map_del(m, uid);
            drop = set;
        }
        set = 0;
    }
    S.st.users = S.u_paint.n + S.u_badge.n + S.u_set.n;
    pthread_mutex_unlock(&S_lock);
    if (set) emotes_personal_set(uid, &copy);
    if (drop) emotes_personal_set(uid, NULL);
    emote_list_free(&copy);
}

static void emote_fields(const Sj *body, const char *kind, void (*fn)(const Sj *f))
{
    const Sj *arr = sj_get(body, kind);
    for (int i = 0; arr && arr->type == SJ_ARR && i < sj_len(arr); i++) {
        const Sj *f = sj_at(arr, i);
        if (f && f->type == SJ_OBJ && !strcmp(sj_str(f, "key"), "emotes")) fn(f);
    }
}

static void pushed(const Sj *f)
{
    const Sj *v = sj_get(f, "value");
    if (v && v->type == SJ_OBJ && seven_set_emote(v, NULL)) {
        LOGI("sevenws", "7TV new: %s", sj_str(v, "name"));
        S.st.emote_updates++;
    }
}

static void pulled(const Sj *f)
{
    const Sj *o = sj_get(f, "old_value");
    if (o && o->type == SJ_OBJ && *sj_str(o, "name")) {
        seven_remove(sj_str(o, "name"));
        LOGI("sevenws", "7TV gone: %s", sj_str(o, "name"));
        S.st.emote_updates++;
    }
}

static void updated(const Sj *f)
{
    const Sj *v = sj_get(f, "value"), *o = sj_get(f, "old_value");
    if (v && v->type == SJ_OBJ && o && o->type == SJ_OBJ && seven_set_emote(v, sj_str(o, "name"))) {
        LOGI("sevenws", "7TV renamed: %s -> %s", sj_str(o, "name"), sj_str(v, "name"));
        S.st.emote_updates++;
    }
}

static volatile int user_update;    /* the socket thread reconnects after a user.update */

static void dispatch(const Sj *d)
{
    const char *type = sj_str(d, "type");
    const Sj *body = sj_get(d, "body");
    if (!strcmp(type, "cosmetic.create")) {
        if (cosmetics()) on_cosmetic(sj_get(body, "object"));
        return;
    }
    if (!strcmp(type, "entitlement.create") || !strcmp(type, "entitlement.delete")) {
        if (cosmetics()) on_entitlement(sj_get(body, "object"), !strcmp(type, "entitlement.create"));
        return;
    }
    const char *set_id = sj_str_or_null(body, "id");
    if (!strncmp(type, "emote_set.", 10) && set_id) {
        char channel_set[32];
        pthread_mutex_lock(&S_lock);
        snprintf(channel_set, sizeof channel_set, "%s", S.set_id);
        PSet *p = map_get(&S.sets, set_id);
        int personal = p && p->state == 2;
        pthread_mutex_unlock(&S_lock);
        if (personal) {
            load_set_async(set_id);
            return;
        }
        /* Never apply another set's changes to the channel's emotes. Android also lets them through when the channel
         * has no 7TV set (channel_set empty), which puts chatters' personal emotes into the channel's list. */
        if (!channel_set[0] || strcmp(set_id, channel_set)) return;
    }
    if (!strcmp(type, "emote_set.update")) {
        emote_fields(body, "pushed", pushed);
        emote_fields(body, "pulled", pulled);
        emote_fields(body, "updated", updated);
    } else if (!strcmp(type, "user.update")) {
        LOGI("sevenws", "7TV user changed, reloading the set");
        emotes_reload(EMOTES_MASK(EMOTES_7TV));
        user_update = 1;
    }
}

int sw_7tv_message(const char *json)
{
    Sj *root = sj_parse(json);
    if (!root) return -1;
    const Sj *opv = sj_get(root, "op");
    int op = opv && opv->type == SJ_NUM ? (int)opv->num : -1;
    pthread_mutex_lock(&S_lock);
    S.st.msgs_7tv++;
    pthread_mutex_unlock(&S_lock);
    if (op == 0) dispatch(sj_get(root, "d"));
    sj_free(root);
    return op;
}

int sw_7tv_subscriptions(char out[][256], int max)
{
    char set[32], user7[32], ch[32];
    pthread_mutex_lock(&S_lock);
    snprintf(set, sizeof set, "%s", S.set_id);
    snprintf(user7, sizeof user7, "%s", S.user7);
    snprintf(ch, sizeof ch, "%s", S.channel);
    int cos = cosmetics();
    pthread_mutex_unlock(&S_lock);
    int n = 0;
    if (set[0] && n < max)
        snprintf(out[n++], 256, "{\"op\":35,\"d\":{\"type\":\"emote_set.update\",\"condition\":{\"object_id\":\"%s\"}}}", set);
    if (user7[0] && n < max)
        snprintf(out[n++], 256, "{\"op\":35,\"d\":{\"type\":\"user.update\",\"condition\":{\"object_id\":\"%s\"}}}", user7);
    static const char *const ctx[] = { "cosmetic.*", "entitlement.*", "emote_set.*" };
    for (int i = 0; cos && i < 3 && n < max; i++)
        snprintf(out[n++], 256,
                 "{\"op\":35,\"d\":{\"type\":\"%s\",\"condition\":{\"ctx\":\"channel\",\"platform\":\"TWITCH\","
                 "\"id\":\"%s\"}}}", ctx[i], ch);
    return n;
}

/* ---- BTTV messages ------------------------------------------------------------------------------------------- */

int sw_bttv_message(const char *json)
{
    Sj *root = sj_parse(json);
    if (!root) return -1;
    char want[48];
    pthread_mutex_lock(&S_lock);
    snprintf(want, sizeof want, "twitch:%s", S.channel);
    S.st.msgs_bttv++;
    pthread_mutex_unlock(&S_lock);
    const char *name = sj_str(root, "name");
    const Sj *data = sj_get(root, "data");
    int done = 0;
    if (data && data->type == SJ_OBJ && !strcmp(sj_str(data, "channel"), want)) {
        if (!strcmp(name, "emote_create") || !strcmp(name, "emote_update")) {
            const Sj *e = sj_get(data, "emote");
            if (e && e->type == SJ_OBJ && bttv_set_emote(e)) {
                LOGI("sevenws", "BTTV %s: %s", name, sj_str(e, "code"));
                done = 1;
            }
        } else if (!strcmp(name, "emote_delete")) {
            const char *id = sj_str(data, "emoteId");
            if (*id) {
                bttv_remove(id);
                LOGI("sevenws", "BTTV gone: %s", id);
                done = 1;
            }
        }
    }
    if (done) {
        pthread_mutex_lock(&S_lock);
        S.st.emote_updates++;
        pthread_mutex_unlock(&S_lock);
    }
    sj_free(root);
    return done;
}

/* ---- WebSocket frames ---------------------------------------------------------------------------------------- */

size_t sw_ws_frame(int opcode, const void *data, size_t n, const unsigned char mask[4], unsigned char *out, size_t cap)
{
    size_t h = 2 + 4 + (n < 126 ? 0 : n < 65536 ? 2 : 8);
    if (h + n > cap) return 0;
    size_t o = 0;
    out[o++] = (unsigned char)(0x80 | (opcode & 15));
    if (n < 126) {
        out[o++] = (unsigned char)(0x80 | n);
    } else if (n < 65536) {
        out[o++] = 0x80 | 126;
        out[o++] = (unsigned char)(n >> 8);
        out[o++] = (unsigned char)n;
    } else {
        out[o++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) out[o++] = (unsigned char)((unsigned long long)n >> (8 * i));
    }
    memcpy(out + o, mask, 4);
    o += 4;
    const unsigned char *d = data;
    for (size_t i = 0; i < n; i++) out[o + i] = d[i] ^ mask[i & 3];
    return o + n;
}

long sw_ws_parse(const unsigned char *b, size_t n, int *fin, int *opcode, const unsigned char **payload, size_t *len)
{
    if (n < 2) return 0;
    if (b[0] & 0x70) return -1;                 /* no extensions were negotiated */
    if (b[1] & 0x80) return -1;                 /* a server never masks */
    size_t o = 2;
    unsigned long long l = b[1] & 127;
    if (l == 126) {
        if (n < 4) return 0;
        l = (unsigned long long)b[2] << 8 | b[3];
        o = 4;
    } else if (l == 127) {
        if (n < 10) return 0;
        l = 0;
        for (int i = 0; i < 8; i++) l = l << 8 | b[2 + i];
        o = 10;
    }
    if (l > MAX_MSG) return -1;
    if (n - o < l) return 0;
    *fin = (b[0] & 0x80) != 0;
    *opcode = b[0] & 15;
    *payload = b + o;
    *len = (size_t)l;
    return (long)(o + l);
}

static int prefix_ci(const char *s, const char *pre)
{
    for (; *pre; s++, pre++) {
        char a = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s, b = *pre >= 'A' && *pre <= 'Z' ? (char)(*pre + 32) : *pre;
        if (a != b) return 0;
    }
    return 1;
}

int sw_ws_accept_ok(const char *key, const char *resp)
{
    if (strncmp(resp, "HTTP/1.1 101", 12) && strncmp(resp, "HTTP/1.0 101", 12)) return 0;
    char buf[128];
    unsigned char d[20];
    char want[64];
    snprintf(buf, sizeof buf, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    sha1(buf, strlen(buf), d);
    if (base64_enc(d, 20, want, sizeof want) < 0) return 0;
    for (const char *p = resp; *p; p++) {
        if ((p == resp || p[-1] == '\n') && prefix_ci(p, "Sec-WebSocket-Accept:")) {
            const char *v = p + 21;
            while (*v == ' ' || *v == '\t') v++;
            size_t k = strlen(want);
            return !strncmp(v, want, k) && (v[k] == '\r' || v[k] == '\n' || v[k] == ' ' || v[k] == 0);
        }
    }
    return 0;
}

/* ---- the transport (libcurl raw connection) ------------------------------------------------------------------ */

static struct {
    CURL *(*init)(void);
    CURLcode (*setopt)(CURL *, CURLoption, ...);
    CURLcode (*perform)(CURL *);
    CURLcode (*getinfo)(CURL *, CURLINFO, ...);
    void (*cleanup)(CURL *);
    CURLcode (*send)(CURL *, const void *, size_t, size_t *);
    CURLcode (*recv)(CURL *, void *, size_t, size_t *);
    int ok;
} K;

static pthread_once_t curl_once = PTHREAD_ONCE_INIT;

static void curl_load(void)
{
    *(void **)&K.init = net_curl_fn("curl_easy_init");
    *(void **)&K.setopt = net_curl_fn("curl_easy_setopt");
    *(void **)&K.perform = net_curl_fn("curl_easy_perform");
    *(void **)&K.getinfo = net_curl_fn("curl_easy_getinfo");
    *(void **)&K.cleanup = net_curl_fn("curl_easy_cleanup");
    *(void **)&K.send = net_curl_fn("curl_easy_send");
    *(void **)&K.recv = net_curl_fn("curl_easy_recv");
    K.ok = K.init && K.setopt && K.perform && K.getinfo && K.cleanup && K.send && K.recv;
}

/* The threads of both sockets ask, at the same time after a channel change */
static int curl_ready(void)
{
    pthread_once(&curl_once, curl_load);
    return K.ok;
}

#ifdef _WIN32
typedef int (WSAAPI *PollFn)(WSAPOLLFD *, ULONG, INT);
static PollFn poll_fn;
static int wait_sock(curl_socket_t fd, int out, int ms)
{
    if (!poll_fn) {
        HMODULE h = LoadLibraryA("ws2_32.dll");
        if (h) *(FARPROC *)&poll_fn = GetProcAddress(h, "WSAPoll");
        if (!poll_fn) { Sleep((DWORD)(ms > 50 ? 50 : ms)); return 1; }
    }
    WSAPOLLFD p;
    memset(&p, 0, sizeof p);
    p.fd = fd;
    p.events = out ? POLLWRNORM : POLLRDNORM;
    return poll_fn(&p, 1, ms);
}
#else
static int wait_sock(curl_socket_t fd, int out, int ms)
{
    struct pollfd p;
    memset(&p, 0, sizeof p);
    p.fd = fd;
    p.events = out ? POLLOUT : POLLIN;
    return poll(&p, 1, ms);
}
#endif

/* wall milliseconds (gettimeofday: clock_gettime is only in librt on the TV's glibc 2.12, see clock.c) */
static long long mono_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

typedef struct {
    CURL *c;
    curl_socket_t fd;
    unsigned char *in;              /* received, not parsed yet */
    size_t inn, incap;
    Str msg;                        /* a fragmented message being joined */
    int msg_op;
    long long last_rx, last_ping;
} Ws;

static int alive(unsigned gen)
{
    pthread_mutex_lock(&S_lock);
    int a = S.running && S.gen == gen;
    pthread_mutex_unlock(&S_lock);
    return a;
}

/* waits ms or until stopped, or until the network comes back (netstat.h,: checked every second
 * at most); 1 = still running */
static int nap(unsigned gen, int ms)
{
    unsigned ng = netstat_gen();
    pthread_mutex_lock(&S_lock);
    long long until = mono_ms() + ms;
    while (S.running && S.gen == gen && netstat_gen() == ng) {
        long long left = until - mono_ms();
        if (left <= 0) break;
        long long at = mono_ms() + (left > 1000 ? 1000 : left);
        struct timespec ts;
        ts.tv_sec = (time_t)(at / 1000);
        ts.tv_nsec = (long)(at % 1000) * 1000000L;
        pthread_cond_timedwait(&S_cond, &S_lock, &ts);
    }
    int a = S.running && S.gen == gen;
    pthread_mutex_unlock(&S_lock);
    return a;
}

static int ws_send_raw(Ws *w, const unsigned char *d, size_t n)
{
    size_t done = 0;
    long long until = mono_ms() + 10000;
    while (done < n) {
        size_t k = 0;
        CURLcode rc = K.send(w->c, d + done, n - done, &k);
        if (rc == CURLE_AGAIN) {
            if (mono_ms() > until) return -1;
            wait_sock(w->fd, 1, 200);
            continue;
        }
        if (rc != CURLE_OK) return -1;
        done += k;
    }
    return 0;
}

static int ws_send(Ws *w, int op, const char *text, size_t n)
{
    unsigned char mask[4];
    if (rand_bytes(mask, 4)) {
        unsigned r = (unsigned)mono_ms() * 2654435761u;
        memcpy(mask, &r, 4);
    }
    size_t cap = n + 14;
    unsigned char *f = malloc(cap);
    if (!f) return -1;
    size_t len = sw_ws_frame(op, text, n, mask, f, cap);
    int rc = len ? ws_send_raw(w, f, len) : -1;
    free(f);
    return rc;
}

static void ws_close(Ws *w)
{
    if (w->c) {
        static const unsigned char code[2] = { 0x03, 0xE8 };   /* 1000 */
        ws_send(w, 8, (const char *)code, 2);
        K.cleanup(w->c);
    }
    free(w->in);
    free(w->msg.p);
    memset(w, 0, sizeof *w);
}

/* 0 = connected and upgraded */
static int ws_connect(Ws *w, const char *host, const char *path, unsigned gen)
{
    memset(w, 0, sizeof *w);
    if (!curl_ready()) return -1;
    w->c = K.init();
    if (!w->c) return -1;
    char url[200];
    snprintf(url, sizeof url, "https://%s/", host);
    K.setopt(w->c, CURLOPT_URL, url);
    K.setopt(w->c, CURLOPT_CONNECT_ONLY, 1L);
    /* WebSocket needs HTTP/1.1. Left alone, libcurl picks HTTP/2 by ALPN where it has nghttp2 (the TV's 8.7.1 has),
     * our raw upgrade request then goes over an h2 connection, and 8.7.1 crashed in curl_easy_recv's h2 path within
     * seconds of a channel start (SIGSEGV). */
    K.setopt(w->c, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    K.setopt(w->c, CURLOPT_NOSIGNAL, 1L);
    K.setopt(w->c, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    const char *ca = net_ca_path();
    if (ca && *ca) K.setopt(w->c, CURLOPT_CAINFO, ca);
    if (K.perform(w->c) != CURLE_OK || !alive(gen)) { ws_close(w); return -1; }
    curl_socket_t fd = CURL_SOCKET_BAD;
    if (K.getinfo(w->c, CURLINFO_ACTIVESOCKET, &fd) != CURLE_OK || fd == CURL_SOCKET_BAD) { ws_close(w); return -1; }
    w->fd = fd;
    unsigned char raw[16];
    char key[32], req[512];
    if (rand_bytes(raw, sizeof raw)) for (int i = 0; i < 16; i++) raw[i] = (unsigned char)(mono_ms() >> (i & 7));
    base64_enc(raw, sizeof raw, key, sizeof key);
    int n = snprintf(req, sizeof req,
                     "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nUser-Agent: ShrugTV-webOS\r\n\r\n",
                     path, host, key);
    if (ws_send_raw(w, (const unsigned char *)req, (size_t)n)) { ws_close(w); return -1; }
    /* the answer's head; bytes after it are the first frames */
    char head[4096];
    size_t hn = 0;
    long long until = mono_ms() + 10000;
    for (;;) {
        size_t k = 0;
        CURLcode rc = K.recv(w->c, head + hn, sizeof head - 1 - hn, &k);
        if (rc == CURLE_AGAIN) {
            if (mono_ms() > until || !alive(gen)) { ws_close(w); return -1; }
            wait_sock(w->fd, 0, 200);
            continue;
        }
        if (rc != CURLE_OK || k == 0) { ws_close(w); return -1; }
        hn += k;
        head[hn] = 0;
        char *end = strstr(head, "\r\n\r\n");
        if (end) {
            *end = 0;
            if (!sw_ws_accept_ok(key, head)) {
                LOGW("sevenws", "%s: no upgrade: %.60s", host, head);
                ws_close(w);
                return -1;
            }
            size_t rest = hn - (size_t)(end + 4 - head);
            if (rest) {
                w->in = malloc(rest > 4096 ? rest : 4096);
                if (w->in) {
                    memcpy(w->in, end + 4, rest);
                    w->inn = rest;
                    w->incap = rest > 4096 ? rest : 4096;
                }
            }
            break;
        }
        if (hn >= sizeof head - 1) { ws_close(w); return -1; }
    }
    w->last_rx = w->last_ping = mono_ms();
    return 0;
}

/* Reads and handles frames until the socket closes, a handler asks to end (returns 1) or the module stops.
 * on_text returns 1 to close. */
static void ws_run(Ws *w, unsigned gen, int (*on_text)(Ws *w, const char *text))
{
    unsigned char buf[16384];
    while (alive(gen) && !user_update) {
        /* everything buffered first (TLS may hold decrypted bytes while the socket is quiet) */
        size_t k = 0;
        CURLcode rc = K.recv(w->c, buf, sizeof buf, &k);
        long long now = mono_ms();
        if (rc == CURLE_AGAIN) {
            if (now - w->last_rx > DEAD_MS) { LOGW("sevenws", "socket silent, reconnecting"); return; }
            if (now - w->last_ping > PING_MS) {
                w->last_ping = now;
                if (ws_send(w, 9, "", 0)) return;
            }
            wait_sock(w->fd, 0, 500);
            continue;
        }
        if (rc != CURLE_OK || k == 0) return;      /* closed */
        w->last_rx = now;
        if (w->inn + k > w->incap) {
            size_t cap = w->incap ? w->incap : 16384;
            while (w->inn + k > cap) cap *= 2;
            if (cap > MAX_MSG + 64) return;
            unsigned char *p = realloc(w->in, cap);
            if (!p) return;
            w->in = p;
            w->incap = cap;
        }
        memcpy(w->in + w->inn, buf, k);
        w->inn += k;
        for (;;) {
            int fin, op;
            const unsigned char *pl;
            size_t len;
            long used = sw_ws_parse(w->in, w->inn, &fin, &op, &pl, &len);
            if (used < 0) return;
            if (used == 0) break;
            int end = 0;
            if (op == 9) {
                end = ws_send(w, 10, (const char *)pl, len) != 0;     /* ping -> pong */
            } else if (op == 8) {
                end = 1;
            } else if (op == 1 || op == 2 || op == 0) {
                if (op) { w->msg.n = 0; w->msg_op = op; }
                str_add(&w->msg, (const char *)pl, len);
                if (w->msg.n > MAX_MSG) end = 1;   /* NOLINT(clang-analyzer-unix.Malloc) w->in keeps it, ws_close frees it */
                else if (fin && w->msg_op == 1 && w->msg.p) {
                    end = on_text(w, w->msg.p);
                    w->msg.n = 0;
                    if (w->msg.p) w->msg.p[0] = 0;
                }
            }
            memmove(w->in, w->in + used, w->inn - (size_t)used);
            w->inn -= (size_t)used;
            if (end) return;
        }
    }
}

/* ---- socket threads ------------------------------------------------------------------------------------------ */

static void set_connected(int which, int on)
{
    pthread_mutex_lock(&S_lock);
    if (which) S.st.connected_bttv = on;
    else S.st.connected_7tv = on;
    pthread_mutex_unlock(&S_lock);
}

static int seven_text(Ws *w, const char *text)
{
    int op = sw_7tv_message(text);
    if (op == 1) {
        char subs[8][256];
        int n = sw_7tv_subscriptions(subs, 8);
        for (int i = 0; i < n; i++)
            if (ws_send(w, 1, subs[i], strlen(subs[i]))) return 1;
        set_connected(0, 1);
        return -2;          /* tells the thread: hello seen */
    }
    return op == 4;         /* reconnect */
}

static volatile int seven_hello;

static int seven_text_cb(Ws *w, const char *text)
{
    int r = seven_text(w, text);
    if (r == -2) { seven_hello = 1; return 0; }
    return r;
}

/* the channel's 7TV ids from the emote loader (up to IDS_WAIT_MS after a start or a user.update) */
static void take_ids(unsigned gen)
{
    long long until = mono_ms() + IDS_WAIT_MS;
    for (;;) {
        char set[32] = "", user[32] = "";
        emotes_7tv_ids(set, user);
        if (set[0] || mono_ms() >= until || !alive(gen)) {
            pthread_mutex_lock(&S_lock);
            if (S.gen == gen) {
                snprintf(S.set_id, sizeof S.set_id, "%s", set);
                snprintf(S.user7, sizeof S.user7, "%s", user);
            }
            pthread_mutex_unlock(&S_lock);
            return;
        }
        if (!nap(gen, 250)) return;
    }
}

static void *seven_thread(void *arg)
{
    unsigned gen = (unsigned)(size_t)arg;
    int attempt = 0;
    take_ids(gen);
    while (alive(gen)) {
        pthread_mutex_lock(&S_lock);
        int go = S.set_id[0] || cosmetics();
        pthread_mutex_unlock(&S_lock);
        if (!go) {
            LOGI("sevenws", "7TV: no emote set for the channel");
            break;
        }
        Ws w;
        if (ws_connect(&w, SEVEN_HOST, SEVEN_PATH, gen) == 0) {
            seven_hello = 0;
            ws_run(&w, gen, seven_text_cb);
            if (seven_hello) attempt = 0;
            ws_close(&w);
            set_connected(0, 0);
        }
        if (user_update) {
            user_update = 0;
            if (!nap(gen, 1500)) break;     /* the reload of the 7TV list is under way */
            take_ids(gen);
            continue;
        }
        unsigned ng = netstat_gen();
        if (!nap(gen, sw_backoff_s(attempt++) * 1000)) break;
        if (netstat_gen() != ng) attempt = 0;     /* the network is back: the backoff starts over */
    }
    return NULL;
}

static int bttv_text_cb(Ws *w, const char *text)
{
    (void)w;
    sw_bttv_message(text);
    return 0;
}

static void *bttv_thread(void *arg)
{
    unsigned gen = (unsigned)(size_t)arg;
    int attempt = 0;
    while (alive(gen)) {
        Ws w;
        if (ws_connect(&w, BTTV_HOST, BTTV_PATH, gen) == 0) {
            char join[120];
            pthread_mutex_lock(&S_lock);
            int n = snprintf(join, sizeof join, "{\"name\":\"join_channel\",\"data\":{\"name\":\"twitch:%s\"}}",
                             S.channel);
            pthread_mutex_unlock(&S_lock);
            if (ws_send(&w, 1, join, (size_t)n) == 0) {
                attempt = 0;
                set_connected(1, 1);
                ws_run(&w, gen, bttv_text_cb);
            }
            ws_close(&w);
            set_connected(1, 0);
        }
        unsigned ng = netstat_gen();
        if (!nap(gen, sw_backoff_s(attempt++) * 1000)) break;
        if (netstat_gen() != ng) attempt = 0;
    }
    return NULL;
}

/* ---- personal set loader ------------------------------------------------------------------------------------- */

typedef struct { char id[48]; unsigned gen; } SwSetJob;

/* a set that did not load is forgotten: the chatter's next message tries again (Android logs and keeps no entry
 * either) */
static void set_failed(const char *set_id)
{
    pthread_mutex_lock(&S_lock);
    PSet *p = map_get(&S.sets, set_id);
    if (p && p->state == 1) map_del(&S.sets, set_id);
    pthread_mutex_unlock(&S_lock);
}

static void *set_thread(void *arg)
{
    SwSetJob *j = arg;
    char url[160];
    snprintf(url, sizeof url, "https://7tv.io/v3/emote-sets/%s", j->id);
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_BACKGROUND;
    o.timeout_ms = 10000;
    o.max_bytes = 4L << 20;
    Buf b;
    int ok = net_request_ex(url, &o, &b) == 0 && b.status == 200 && b.data;
    if (ok && alive(j->gen)) {
        sw_personal_loaded(j->id, b.data);
        LOGD("sevenws", "7TV personal set %s loaded", j->id);
    } else if (!ok) {
        set_failed(j->id);
    }
    buf_free(&b);
    free(j);
    return NULL;
}

static int spawn(void *(*fn)(void *), void *arg)
{
    pthread_t t;
    if (pthread_create(&t, NULL, fn, arg)) return -1;
    pthread_detach(t);
    return 0;
}

static void load_set_async(const char *set_id)
{
    SwSetJob *j = calloc(1, sizeof *j);
    if (!j) { set_failed(set_id); return; }
    snprintf(j->id, sizeof j->id, "%s", set_id);
    pthread_mutex_lock(&S_lock);
    j->gen = S.gen;
    int run = S.running;
    pthread_mutex_unlock(&S_lock);
    if (!run || spawn(set_thread, j)) { free(j); set_failed(set_id); }
}

/* ---- start / stop -------------------------------------------------------------------------------------------- */

static void ffz_tick(void *ud)
{
    (void)ud;
    emotes_reload(EMOTES_MASK(EMOTES_FFZ));
}

static void clear_maps(void)          /* lock held */
{
    map_clear(&S.paint, NULL);
    map_clear(&S.badge, NULL);
    map_clear(&S.u_paint, NULL);
    map_clear(&S.u_badge, NULL);
    map_clear(&S.u_set, NULL);
    map_clear(&S.sets, pset_free);
    S.set_id[0] = S.user7[0] = 0;
}

static void start_threads(void)
{
    pthread_mutex_lock(&S_lock);
    unsigned gen = S.gen;
    pthread_mutex_unlock(&S_lock);
    spawn(seven_thread, (void *)(size_t)gen);
    spawn(bttv_thread, (void *)(size_t)gen);
    S.ffz = app_every(FFZ_RELOAD_MS, ffz_tick, NULL);
}

void sw_start(const char *channel_id, int paints, int badges, int personal)
{
    if (!channel_id || !*channel_id) { sw_stop(); return; }
    pthread_mutex_lock(&S_lock);
    int same = S.running && !strcmp(S.channel, channel_id) && S.paints == paints && S.badges == badges &&
               S.personal == personal;
    pthread_mutex_unlock(&S_lock);
    if (same) return;
    sw_stop();
    if (net_replaying()) return;            /* PC test mode: no sockets */
    pthread_mutex_lock(&S_lock);
    S.gen++;
    S.running = 1;
    snprintf(S.channel, sizeof S.channel, "%s", channel_id);
    S.paints = paints != 0;
    S.badges = badges != 0;
    S.personal = personal != 0;
    clear_maps();
    memset(&S.st, 0, sizeof S.st);
    user_update = 0;
    pthread_mutex_unlock(&S_lock);
    start_threads();
    LOGI("sevenws", "live emote updates for channel %s (cosmetics %d%d%d)", channel_id, paints, badges, personal);
}

void sw_stop(void)
{
    pthread_mutex_lock(&S_lock);
    int was = S.running;
    S.running = 0;
    S.gen++;
    S.st.connected_7tv = S.st.connected_bttv = 0;
    pthread_cond_broadcast(&S_cond);
    pthread_mutex_unlock(&S_lock);
    if (S.ffz) app_timer_cancel(S.ffz);
    S.ffz = 0;
    (void)was;
}

void sw_restart(void)
{
    pthread_mutex_lock(&S_lock);
    int run = S.running;
    if (run) {
        S.gen++;                            /* the old sockets end; cosmetics already known stay */
        S.set_id[0] = S.user7[0] = 0;
        S.st.connected_7tv = S.st.connected_bttv = 0;
        user_update = 0;
        pthread_cond_broadcast(&S_cond);
    }
    pthread_mutex_unlock(&S_lock);
    if (!run) return;
    if (S.ffz) app_timer_cancel(S.ffz);
    S.ffz = 0;
    start_threads();
}

void sw_test_state(const char *channel_id, const char *set_id, const char *user7, int paints, int badges, int personal)
{
    pthread_mutex_lock(&S_lock);
    clear_maps();
    snprintf(S.channel, sizeof S.channel, "%s", channel_id ? channel_id : "");
    snprintf(S.set_id, sizeof S.set_id, "%s", set_id ? set_id : "");
    snprintf(S.user7, sizeof S.user7, "%s", user7 ? user7 : "");
    S.paints = paints;
    S.badges = badges;
    S.personal = personal;
    S.running = 1;
    memset(&S.st, 0, sizeof S.st);
    pthread_mutex_unlock(&S_lock);
}

/* ---- lookups ------------------------------------------------------------------------------------------------- */

int sw_paint(const char *uid, SwPaint *out)
{
    if (!uid || !*uid) return 0;
    pthread_mutex_lock(&S_lock);
    const char *pid = map_get(&S.u_paint, uid);
    const SwPaint *p = pid ? map_get(&S.paint, pid) : NULL;
    if (p) *out = *p;
    pthread_mutex_unlock(&S_lock);
    return p != NULL;
}

int sw_badge_url(const char *uid, char *out, size_t n)
{
    if (!uid || !*uid) return 0;
    pthread_mutex_lock(&S_lock);
    const char *bid = map_get(&S.u_badge, uid);
    const char *url = bid ? map_get(&S.badge, bid) : NULL;
    if (url) snprintf(out, n, "%s", url);
    pthread_mutex_unlock(&S_lock);
    return url != NULL;
}

void sw_stats(SwStats *out)
{
    pthread_mutex_lock(&S_lock);
    *out = S.st;
    out->sets_kept = S.sets.n;
    pthread_mutex_unlock(&S_lock);
}

REGISTER_QUIT(sw_quit, 150);
void sw_quit(void) { sw_stop(); }

/* ---- testdrive (PC) ------------------------------------------------------------------------------------------ */
#ifdef SHRUG_DESKTOP
#include "testdrive.h"

/* "sevenws report": metrics sw_7tv, sw_bttv (connected), sw_msgs_7tv, sw_msgs_bttv, sw_paints, sw_badges,
 * sw_users, sw_sets, sw_updates. "sevenws feed7 <json>" / "sevenws feedbttv <json>": a message as if the socket
 * sent it (needs a running live chat). */
REGISTER_TD("sevenws", td_sevenws);
int td_sevenws(const char *td_args_)
{
    char buf[4096], *argv[4];
    int n = td_args(td_args_, argv, 4, buf, sizeof buf);
    if (n < 1) return 1;
    if (!strcmp(argv[0], "report")) {
        SwStats s;
        sw_stats(&s);
        td_metric("sw_7tv", s.connected_7tv);
        td_metric("sw_bttv", s.connected_bttv);
        td_metric("sw_msgs_7tv", (double)s.msgs_7tv);
        td_metric("sw_msgs_bttv", (double)s.msgs_bttv);
        td_metric("sw_paints", s.paints);
        td_metric("sw_badges", s.badges);
        td_metric("sw_users", s.users);
        td_metric("sw_sets", s.sets_loaded);
        td_metric("sw_updates", (double)s.emote_updates);
        return 0;
    }
    if (!strcmp(argv[0], "state") && n > 1) {
        /* cosmetics without a socket (offline scripts): "sevenws state <channel id>" */
        sw_test_state(argv[1], "", "", 1, 1, 1);
        return 0;
    }
    if (!strcmp(argv[0], "feed7") && n > 1) return sw_7tv_message(argv[1]) < 0;
    if (!strcmp(argv[0], "feedbttv") && n > 1) return sw_bttv_message(argv[1]) < 0;
    return 1;
}
#endif

#endif
