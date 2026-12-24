/*
 * Third-party chat emotes, Twitch badge sets and the chat history on entering a channel (emotes.h, P17;
 *). EmoteManager.kt and ChannelCache.kt transcribed:
 *
 *  - Maps: global = BTTV, then FFZ and 7TV for names not yet present; channel = BTTV, FFZ, 7TV, first wins, names that
 *    are global dropped (mergeChannelEmotes; rebuilt here also when a global list arrives later, so the result does
 *    not depend on which answer came first). Providers switched off still take their names in the global map (Android
 *    loads every global list) and are skipped at match time.
 *  - Matching: the Kotlin pattern \b(code|...)\b|codes-with-colon on ICU. A code made of word characters only can
 *    match only a whole run of word characters, so one hash lookup per run finds it; codes with other characters are
 *    tried at every boundary, codes with ':' at every position (they have no \b). Where two codes could match at the
 *    same place the regex takes the first alternative of a HashMap order; this file takes the longest [assumption,
 *    P17.md].
 *  - Pictures (the TV's SDL_image has no WebP): 7TV's CDN serves the same scales as PNG, "<n>x.png" for a still and
 *    "<n>x_static.png" (first frame) for an animated emote, the other name answers 404 (measured 2026-12-01 at 2x and
 *    4x); the scale is Android's pickSevenTvFile choice. BTTV ".../2x", FFZ "2","4","1" up to 64 px else "4","2","1",
 *    Twitch ".../3.0".
 *  - Cache (chat-25): 8 channels, least recently used first out, 10 minutes, keyed by channel and the emote settings;
 *    global badges 1 hour.
 *  - Requests: each provider loads on its own thread (channel list, then the global one), with a
 *    5 s timeout; a list that is already on screen from disk or the cache is refreshed at NETP_BACKGROUND, so it never
 *    takes the page's slot (FFZ held one for 15.2 s on the C3). A list without a copy asks at NETP_VISIBLE and, when
 *    no answer came at all, once more in the background with 10 s.
 *
 * Every map is a table of its own (open addressing over the names); the loader builds a new one outside the lock and
 * swaps it in, so a lookup holds the lock only for a few compares.
 */
#include "emotes.h"
#include "chat.h"
#include "account.h"
#include "app.h"
#include "clock.h"
#include "events.h"
#include "fsutil.h"
#include "net.h"
#include "sj.h"
#include "tapi.h"
#include "utf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef SHRUG_WINDOWS
#include "winapp.h"
#define CACHE_DIR winapp_cache_dir   /* %LOCALAPPDATA%, not the roaming data folder */
#else
#define CACHE_DIR app_data_dir
#endif

#ifdef _WIN32
#include <windows.h>
static SRWLOCK lock_ = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&lock_); }
static void unlock(void) { ReleaseSRWLockExclusive(&lock_); }
#else
#include <pthread.h>
static pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&lock_); }
static void unlock(void) { pthread_mutex_unlock(&lock_); }
#endif

static const char *const PROVIDER[EMOTES_PROVIDERS] = { "7TV", "BTTV", "FFZ" };
static const char *const GLOBAL_URL[EMOTES_PROVIDERS] = {
    "https://7tv.io/v3/emote-sets/global",
    "https://api.betterttv.net/3/cached/emotes/global",
    "https://api.frankerfacez.com/v1/room/__ffz_global",
};
static const char *const CHANNEL_URL[EMOTES_PROVIDERS] = {
    "https://7tv.io/v3/users/twitch/%s",
    "https://api.betterttv.net/3/cached/users/twitch/%s",
    "https://api.frankerfacez.com/v1/room/id/%s",
};
static int (*const PARSE[EMOTES_PROVIDERS])(const char *, EmoteList *) = {
    emotes_parse_7tv, emotes_parse_bttv, emotes_parse_ffz,
};
/* map order: BTTV > FFZ > 7TV */
static const int ORDER[EMOTES_PROVIDERS] = { EMOTES_BTTV, EMOTES_FFZ, EMOTES_7TV };

#define CACHE_ENTRIES 8
#define CACHE_TTL_MS (10 * 60000LL)
#define GLOBAL_BADGES_TTL_MS (60 * 60000LL)

static EmotesConfig cfg = { 32, 32, 0, EMOTES_ALL, 1 };    /* under the lock */
static unsigned changes;

/* ---- Lists and parsers --------------------------------------------------------------------------------------- */

static void add(EmoteList *l, const Emote *src)
{
    if (!src->name[0] || strchr(src->name, ' '))
        return;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        Emote *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v)
            return;
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = *src;
}

static int fill(Emote *e, int provider, const char *name, const char *id, const char *url, int w, int h)
{
    memset(e, 0, sizeof *e);
    if (strlen(name) >= sizeof e->name || strlen(url) >= sizeof e->url)
        return 0;
    snprintf(e->name, sizeof e->name, "%s", name);
    snprintf(e->id, sizeof e->id, "%s", id);
    snprintf(e->url, sizeof e->url, "%s", url);
    e->w = (short)(w > 0 && w < 2000 ? w : 0);
    e->h = (short)(h > 0 && h < 2000 ? h : 0);
    e->provider = (unsigned char)provider;
    return 1;
}

void emote_list_free(EmoteList *l)
{
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static Sj *array(Sj *v) { return v && v->type == SJ_ARR ? v : NULL; }

static int emote_px(void)
{
    lock();
    int px = cfg.emote_px;
    unlock();
    return px;
}

/* EmoteManager.pickSevenTvFile on the WEBP list: the smallest file at least min_h high, the largest when none is or
 * when a height is missing (then the last one). Returns the chosen file object. */
static Sj *pick_7tv(Sj *files, int min_h)
{
    Sj *webp[16];
    int n = 0;
    for (Sj *f = files ? files->child : NULL; f && n < 16; f = f->next)
        if (!strcmp(sj_str(f, "format"), "WEBP") && sj_get(f, "name"))
            webp[n++] = f;
    if (!n)
        return NULL;
    int zero = 0;
    for (int i = 0; i < n; i++)
        zero |= (int)sj_num(webp[i], "height") == 0;
    if (min_h <= 0 || zero)
        return webp[n - 1];
    Sj *best = NULL, *max = webp[0];
    for (int i = 0; i < n; i++) {
        int h = (int)sj_num(webp[i], "height");
        if (h >= min_h && (!best || h < (int)sj_num(best, "height")))
            best = webp[i];
        if (h > (int)sj_num(max, "height"))
            max = webp[i];
    }
    return best ? best : max;
}

/* 7TV: the global set has "emotes" at the top, a user "emote_set": {"emotes": [...]} (null when the user has none) */
int emotes_parse_7tv(const char *json, EmoteList *out)
{
    Sj *root = sj_parse(json);
    if (!root)
        return -1;
    int before = out->n, min_h = emote_px();
    Sj *arr = array(sj_get(root, "emotes"));
    if (!arr)
        arr = array(sj_get(sj_get(root, "emote_set"), "emotes"));
    for (Sj *e = arr ? arr->child : NULL; e; e = e->next) {
        Sj *data = sj_get(e, "data"), *host = sj_get(data, "host");
        const char *base = sj_str(host, "url");
        Sj *file = pick_7tv(array(sj_get(host, "files")), min_h);
        if (!*base || !file)
            continue;
        Sj *anim = sj_get(data, "animated");
        int animated = anim && anim->type == SJ_BOOL && anim->num;
        char scale[16], url[160];
        snprintf(scale, sizeof scale, "%s", sj_str(file, "name"));
        char *dot = strchr(scale, '.');
        if (dot)
            *dot = 0;
        snprintf(url, sizeof url, "%s%s/%s%s", strncmp(base, "//", 2) ? "" : "https:", base, scale,
                 animated ? "_static.png" : ".png");
        Emote em;
        /* the active name: a channel may have renamed the emote */
        if (!fill(&em, EMOTES_7TV, sj_str(e, "name"), sj_str(e, "id"), url, (int)sj_num(file, "width"),
                  (int)sj_num(file, "height")))
            continue;
        em.animated = (unsigned char)animated;
        em.zero_width = ((int)sj_num(e, "flags") & 1) || ((int)sj_num(data, "flags") & 256);
        add(out, &em);
    }
    sj_free(root);
    return out->n - before;
}

static int bttv_zero_width(const char *code)
{
    static const char *const zw[] = { "SoSnowy", "IceCold", "SantaHat", "TopHat", "ReinDeer", "CandyCane", "cvMask",
                                      "cvHazmat" };
    for (size_t i = 0; i < sizeof zw / sizeof zw[0]; i++)
        if (!strcmp(code, zw[i]))
            return 1;
    return 0;
}

static void bttv_array(Sj *arr, EmoteList *out)
{
    for (Sj *e = array(arr) ? arr->child : NULL; e; e = e->next) {
        const char *id = sj_str(e, "id"), *code = sj_str(e, "code");
        if (!*id)
            continue;
        char url[160];
        snprintf(url, sizeof url, "https://cdn.betterttv.net/emote/%s/2x", id);
        Emote em;
        if (!fill(&em, EMOTES_BTTV, code, id, url, (int)sj_num(e, "width"), (int)sj_num(e, "height")))
            continue;
        em.animated = !strcmp(sj_str(e, "imageType"), "gif");
        em.zero_width = (unsigned char)bttv_zero_width(code);
        add(out, &em);
    }
}

/* BTTV: global is an array, a user an object with "channelEmotes" and "sharedEmotes"; the channel's own win over the
 * shared ones (putAll order), so they come first in the list (first wins) */
int emotes_parse_bttv(const char *json, EmoteList *out)
{
    Sj *root = sj_parse(json);
    if (!root)
        return -1;
    int before = out->n;
    if (root->type == SJ_ARR) {
        bttv_array(root, out);
    } else {
        bttv_array(sj_get(root, "channelEmotes"), out);
        bttv_array(sj_get(root, "sharedEmotes"), out);
    }
    sj_free(root);
    return out->n - before;
}

/* FFZ: {"room": {"set": N}, "sets": {"N": {"emoticons": [{"id", "name", "width", "height", "urls": {...}}]}}}; only the
 * room's set counts (loadFfzEmotes), "status": 404 = no room */
int emotes_parse_ffz(const char *json, EmoteList *out)
{
    Sj *root = sj_parse(json);
    if (!root)
        return -1;
    int before = out->n, px = emote_px();
    Sj *status = sj_get(root, "status"), *set_v = sj_get(sj_get(root, "room"), "set");
    char set[32] = "";
    if (set_v && set_v->type == SJ_NUM)
        snprintf(set, sizeof set, "%.0f", set_v->num);
    else if (set_v && set_v->type == SJ_STR)
        snprintf(set, sizeof set, "%s", set_v->str);
    Sj *arr = set[0] ? array(sj_get(sj_get(sj_get(root, "sets"), set), "emoticons")) : NULL;
    if (status && (int)status->num == 404)
        arr = NULL;
    static const char *const small[] = { "2", "4", "1" }, *const big[] = { "4", "2", "1" };
    const char *const *order = px <= 64 ? small : big;
    for (Sj *e = arr ? arr->child : NULL; e; e = e->next) {
        Sj *urls = sj_get(e, "urls");
        const char *u = "";
        int scale = 0;
        for (int i = 0; i < 3 && !*u; i++)
            if (*(u = sj_str(urls, order[i])))
                scale = order[i][0] - '0';
        char url[160], id[48];
        snprintf(url, sizeof url, "%s%s", strncmp(u, "//", 2) ? "" : "https:", u);
        Sj *idv = sj_get(e, "id");
        snprintf(id, sizeof id, "FFZ%.0f", idv && idv->type == SJ_NUM ? idv->num : 0.0);
        Emote em;
        /* width/height of FFZ are the 1x size; the chosen file is scale times that */
        if (fill(&em, EMOTES_FFZ, sj_str(e, "name"), id, url, (int)sj_num(e, "width") * (scale ? scale : 1),
                 (int)sj_num(e, "height") * (scale ? scale : 1)))
            add(out, &em);
    }
    sj_free(root);
    return out->n - before;
}

/* recent-messages: {"messages": ["@tags :user!user@... PRIVMSG #chan :text", ...], "error": null} */
int emotes_parse_history(const char *json, const char *login)
{
    Sj *root = sj_parse(json);
    if (!root)
        return -1;
    Sj *arr = array(sj_get(root, "messages"));
    int n = arr ? sj_len(arr) : 0, k = 0;
    const char **lines = n ? malloc((size_t)n * sizeof *lines) : NULL;
    for (Sj *m = lines ? arr->child : NULL; m; m = m->next)
        if (m->type == SJ_STR)
            lines[k++] = m->str;
    if (k)
        chat_add_history(login, lines, k);
    free(lines);
    sj_free(root);
    return k;
}

char *emote_twitch_url(const char *id, int animated, char *out, size_t n)
{
    snprintf(out, n, "https://static-cdn.jtvnw.net/emoticons/v2/%s/%s/dark/3.0", id ? id : "",
             animated && id && !strncmp(id, "emotesv2_", 9) ? "default" : "static");
    return out;
}

/* ---- Tables --------------------------------------------------------------------------------------------------- */

typedef struct {
    Emote *e;
    int n;
    int *slot;          /* index into e, -1 = empty */
    unsigned mask;
    int counts[EMOTES_PROVIDERS];
    int *odd, nodd;     /* codes with characters outside \w and no ':' (need \b at both ends) */
    int *colon, ncolon; /* codes with ':' (no boundaries) */
} Table;

static unsigned hash_n(const char *s, size_t n)
{
    unsigned h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

static int find_n(const Table *t, const char *word, size_t n)
{
    if (!t || !t->n)
        return -1;
    for (unsigned i = hash_n(word, n) & t->mask;; i = (i + 1) & t->mask) {
        int k = t->slot[i];
        if (k < 0)
            return -1;
        if (strlen(t->e[k].name) == n && !memcmp(t->e[k].name, word, n))
            return k;
    }
}

static int find_in(const Table *t, const char *word) { return find_n(t, word, strlen(word)); }

static void table_free(Table *t)
{
    if (!t)
        return;
    free(t->e);
    free(t->slot);
    free(t->odd);
    free(t->colon);
    free(t);
}

/* 1 when every code point of s is a word character (\w) */
static int all_word(const char *s)
{
    for (const char *p = s;;) {
        int cp = utf8_next(&p);
        if (cp < 0)
            return 1;
        if (!uni_is_word((uint32_t)cp))
            return 0;
    }
}

/* One table from lists[provider] in ORDER; a name already taken keeps its first emote; names found in skip (the global
 * table, for the channel map) are left out */
static Table *build(const EmoteList *lists, const Table *skip)
{
    Table *t = calloc(1, sizeof *t);
    int total = 0;
    for (int p = 0; p < EMOTES_PROVIDERS; p++)
        total += lists[p].n;
    unsigned size = 16;
    while (size < (unsigned)total * 2)
        size *= 2;
    if (t) {
        t->e = malloc((size_t)(total ? total : 1) * sizeof *t->e);
        t->slot = malloc(size * sizeof *t->slot);
        t->odd = malloc((size_t)(total ? total : 1) * sizeof *t->odd);
        t->colon = malloc((size_t)(total ? total : 1) * sizeof *t->colon);
    }
    if (!t || !t->e || !t->slot || !t->odd || !t->colon) {
        table_free(t);
        return NULL;
    }
    t->mask = size - 1;
    memset(t->slot, 0xff, size * sizeof *t->slot);
    for (int o = 0; o < EMOTES_PROVIDERS; o++) {
        int p = ORDER[o];
        for (int i = 0; i < lists[p].n; i++) {
            const Emote *e = &lists[p].v[i];
            if (skip && find_in(skip, e->name) >= 0)
                continue;
            unsigned s = hash_n(e->name, strlen(e->name)) & t->mask;
            while (t->slot[s] >= 0 && strcmp(t->e[t->slot[s]].name, e->name))
                s = (s + 1) & t->mask;
            if (t->slot[s] >= 0)
                continue;
            t->e[t->n] = *e;
            if (strchr(e->name, ':'))
                t->colon[t->ncolon++] = t->n;
            else if (!all_word(e->name))
                t->odd[t->nodd++] = t->n;
            t->slot[s] = t->n++;
            t->counts[p]++;
        }
    }
    return t;
}

typedef struct {
    char user[24];
    Table *t;
    unsigned long long used;    /* personal_tick of the last message that looked it up (the least recent goes first) */
} Personal;

/* Personal sets kept: one table per chatter who wrote with a 7TV personal set; a big chat over an
 * evening meets thousands of them. Beyond this the least recently used chatter's table goes (sevenws.c applies it again
 * when the chatter writes once more). */
#define PERSONAL_MAX 1024
static unsigned long long personal_tick;

static Table *tables[2];        /* [0] global, [1] channel; under the lock */
static EmoteList global_lists[EMOTES_PROVIDERS], channel_lists[EMOTES_PROVIDERS];   /* as loaded; under the lock */
static Personal *personal;
static int npersonal;
static char seven_set[32], seven_user[32];

/* ---- Badges --------------------------------------------------------------------------------------------------- */

typedef struct {
    char key[64];       /* "set/version" */
    char url[160];
} Badge;

typedef struct {
    Badge *v;
    int n;
} BadgeMap;

static BadgeMap badges[2];      /* [0] global, [1] channel; under the lock */
static long long global_badges_at;

static void badge_map_free(BadgeMap *m)
{
    free(m->v);
    m->v = NULL;
    m->n = 0;
}

/* Helix chat/badges answer -> map (image_url_2x, else _1x) */
static int parse_badges_sj(const Sj *root, BadgeMap *out)
{
    int total = 0;
    Sj *data = array(sj_get(root, "data"));
    for (Sj *set = data ? data->child : NULL; set; set = set->next)
        total += sj_len(array(sj_get(set, "versions")));
    out->v = total ? calloc((size_t)total, sizeof *out->v) : NULL;
    out->n = 0;
    for (Sj *set = data && out->v ? data->child : NULL; set; set = set->next) {
        const char *sid = sj_str(set, "set_id");
        Sj *versions = array(sj_get(set, "versions"));
        for (Sj *v = sid[0] && versions ? versions->child : NULL; v; v = v->next) {
            const char *id = sj_str(v, "id"), *url = sj_str(v, "image_url_2x");
            if (!*url)
                url = sj_str(v, "image_url_1x");
            if (!*id || !*url)
                continue;
            Badge *b = &out->v[out->n++];
            snprintf(b->key, sizeof b->key, "%s/%s", sid, id);
            snprintf(b->url, sizeof b->url, "%s", url);
        }
    }
    return out->n;
}

static int parse_badges(const char *json, BadgeMap *out)
{
    Sj *root = sj_parse(json);
    if (!root)
        return -1;
    int n = parse_badges_sj(root, out);
    sj_free(root);
    return n;
}

int emotes_parse_badges(const char *json, int channel)
{
    BadgeMap m = { 0 }, old;
    int n = parse_badges(json, &m);
    if (n < 0)
        return -1;
    lock();
    old = badges[channel ? 1 : 0];
    badges[channel ? 1 : 0] = m;
    changes++;
    unlock();
    badge_map_free(&old);
    return n;
}

int emotes_badge_url(const char *set, const char *version, char *out, size_t n)
{
    char key[64];
    snprintf(key, sizeof key, "%s/%s", set ? set : "", version ? version : "");
    int found = 0;
    lock();
    for (int c = 1; c >= 0 && !found; c--)
        for (int i = 0; i < badges[c].n && !found; i++)
            if (!strcmp(badges[c].v[i].key, key)) {
                snprintf(out, n, "%s", badges[c].v[i].url);
                found = 1;
            }
    unlock();
    if (!found && n)
        out[0] = 0;
    return found;
}

/* ---- Cache of channels ---------------------------------------------------------------------------------------- */

typedef struct {
    char key[128];
    long long at;           /* 0 = free */
    long long used;         /* access order */
    int have[EMOTES_PROVIDERS];
    EmoteList lists[EMOTES_PROVIDERS];
    int have_badges;
    BadgeMap badges;
    char seven_set[32], seven_user[32];
} CacheEntry;

static CacheEntry cache[CACHE_ENTRIES];
static long long cache_clock;

static void entry_free(CacheEntry *c)
{
    for (int p = 0; p < EMOTES_PROVIDERS; p++)
        emote_list_free(&c->lists[p]);
    badge_map_free(&c->badges);
    memset(c, 0, sizeof *c);
}

static void cache_key(char *out, size_t n, const char *id, const EmotesConfig *c)
{
    snprintf(out, n, "%s|%d|%d|%d|%u|%d", id, c->emote_px, c->badge_px, c->animated, c->providers, c->cosmetics);
}

/* The fresh entry for key or NULL; using it renews its place (not its age). Caller holds the lock. */
static CacheEntry *cache_get(const char *key)
{
    long long now = wall_ms();
    for (int i = 0; i < CACHE_ENTRIES; i++) {
        CacheEntry *c = &cache[i];
        if (!c->at || strcmp(c->key, key))
            continue;
        if (now - c->at > CACHE_TTL_MS) {
            entry_free(c);
            return NULL;
        }
        c->used = ++cache_clock;
        return c;
    }
    return NULL;
}

/* The entry for key, made (evicting the least recently used) when missing or stale; its age renews. Caller holds the
 * lock. */
static CacheEntry *cache_update(const char *key)
{
    CacheEntry *c = cache_get(key);
    if (!c) {
        CacheEntry *victim = &cache[0];
        for (int i = 0; i < CACHE_ENTRIES; i++) {
            if (!cache[i].at) {
                victim = &cache[i];
                break;
            }
            if (cache[i].used < victim->used)
                victim = &cache[i];
        }
        entry_free(victim);
        c = victim;
        snprintf(c->key, sizeof c->key, "%s", key);
    }
    c->at = wall_ms();
    c->used = ++cache_clock;
    return c;
}

static void copy_list(EmoteList *dst, const EmoteList *src)
{
    emote_list_free(dst);
    if (src->n && (dst->v = malloc((size_t)src->n * sizeof *dst->v))) {
        memcpy(dst->v, src->v, (size_t)src->n * sizeof *dst->v);
        dst->n = dst->cap = src->n;
    }
}

static void copy_badges(BadgeMap *dst, const BadgeMap *src)
{
    badge_map_free(dst);
    if (src->n && (dst->v = malloc((size_t)src->n * sizeof *dst->v))) {
        memcpy(dst->v, src->v, (size_t)src->n * sizeof *dst->v);
        dst->n = src->n;
    }
}

/* ---- Publishing ------------------------------------------------------------------------------------------------ */

static unsigned gen;            /* counts emotes_enter: a loader whose number is old throws its answers away */
static char cur_id[48], cur_key[128];

static void notify(void) { app_emit(EV_EMOTES, (int)gen, NULL, NULL); }

/* Rebuilds both maps from the lists (global first: the channel map leaves out global names). Caller holds the lock;
 * the old tables come back in old[0..1] for freeing outside. */
static void rebuild(Table **old)
{
    Table *g = build(global_lists, NULL), *c = g ? build(channel_lists, g) : NULL;
    old[0] = tables[0];
    old[1] = tables[1];
    tables[0] = g;
    tables[1] = c;
    changes++;
}

void emotes_use(int channel, const EmoteList *lists)
{
    Table *old[2];
    lock();
    for (int p = 0; p < EMOTES_PROVIDERS; p++)
        copy_list(channel ? &channel_lists[p] : &global_lists[p], &lists[p]);
    rebuild(old);
    unlock();
    table_free(old[0]);
    table_free(old[1]);
}

void emotes_configure(const EmotesConfig *c)
{
    lock();
    cfg = *c;
    if (cfg.emote_px <= 0)
        cfg.emote_px = 32;
    if (cfg.badge_px <= 0)
        cfg.badge_px = 32;
    unlock();
}

int emote_find(const char *word, Emote *out)
{
    int found = 0;
    if (!word || !*word)
        return 0;
    lock();
    for (int c = 0; c < 2 && !found; c++) {
        int k = find_in(tables[c], word);
        if (k >= 0 && (cfg.providers & EMOTES_MASK(tables[c]->e[k].provider))) {
            *out = tables[c]->e[k];
            found = 1;
        }
    }
    unlock();
    return found;
}

const char *emote_url(const char *word)
{
    static _Thread_local Emote e;
    return emote_find(word, &e) ? e.url : NULL;
}

void emotes_counts(int counts[2][EMOTES_PROVIDERS])
{
    lock();
    for (int c = 0; c < 2; c++)
        for (int p = 0; p < EMOTES_PROVIDERS; p++)
            counts[c][p] = tables[c] ? tables[c]->counts[p] : 0;
    unlock();
}

unsigned emotes_changes(void)
{
    lock();
    unsigned v = changes;
    unlock();
    return v;
}

int emotes_channel_get(int provider, EmoteList *out)
{
    memset(out, 0, sizeof *out);
    if (provider < 0 || provider >= EMOTES_PROVIDERS)
        return 0;
    lock();
    copy_list(out, &channel_lists[provider]);
    unlock();
    return out->n;
}

void emotes_channel_set(int provider, const EmoteList *l)
{
    if (provider < 0 || provider >= EMOTES_PROVIDERS)
        return;
    Table *old[2];
    lock();
    copy_list(&channel_lists[provider], l);
    if (cur_key[0]) {
        CacheEntry *c = cache_update(cur_key);
        copy_list(&c->lists[provider], l);
        c->have[provider] = 1;
    }
    rebuild(old);
    unlock();
    table_free(old[0]);
    table_free(old[1]);
    notify();
}

void emotes_7tv_ids(char *set_id, char *user_id)
{
    lock();
    if (set_id)
        memcpy(set_id, seven_set, sizeof seven_set);
    if (user_id)
        memcpy(user_id, seven_user, sizeof seven_user);
    unlock();
}

void emotes_personal_set(const char *user, const EmoteList *l)
{
    if (!user || !*user)
        return;
    Table *t = NULL, *old = NULL;
    if (l && l->n) {
        EmoteList lists[EMOTES_PROVIDERS] = { { 0 } };
        lists[EMOTES_7TV] = *l;
        t = build(lists, NULL);
    }
    lock();
    int i = 0;
    while (i < npersonal && strcmp(personal[i].user, user))
        i++;
    if (i < npersonal) {
        old = personal[i].t;
        if (t) {
            personal[i].t = t;
            t = NULL;
        } else {
            personal[i] = personal[--npersonal];
        }
    } else if (t && npersonal >= PERSONAL_MAX) {
        int lru = 0;
        for (int k = 1; k < npersonal; k++)
            if (personal[k].used < personal[lru].used)
                lru = k;
        old = personal[lru].t;
        snprintf(personal[lru].user, sizeof personal[lru].user, "%s", user);
        personal[lru].t = t;
        personal[lru].used = ++personal_tick;
        t = NULL;
    } else if (t) {
        Personal *v = realloc(personal, (size_t)(npersonal + 1) * sizeof *v);
        if (v) {
            personal = v;
            snprintf(personal[npersonal].user, sizeof personal[npersonal].user, "%s", user);
            personal[npersonal].used = ++personal_tick;
            personal[npersonal++].t = t;
            t = NULL;
        }
    }
    changes++;
    unlock();
    table_free(old);
    table_free(t);
}

int emotes_personal_known(const char *user)
{
    int known = 0;
    lock();
    for (int i = 0; user && *user && i < npersonal && !known; i++)
        known = !strcmp(personal[i].user, user);
    unlock();
    return known;
}

static size_t table_bytes(const Table *t)
{
    if (!t)
        return 0;
    unsigned size = 16;
    while (size < (unsigned)t->n * 2)
        size *= 2;
    return sizeof *t + (size_t)t->n * (sizeof *t->e + 2 * sizeof(int)) + size * sizeof(int);
}

void emotes_mem(EmotesMem *out)
{
    memset(out, 0, sizeof *out);
    lock();
    out->personal = npersonal;
    for (int i = 0; i < npersonal; i++)
        out->bytes += table_bytes(personal[i].t);
    out->bytes += (size_t)npersonal * sizeof *personal;
    for (int i = 0; i < 2; i++)
        out->bytes += table_bytes(tables[i]) + (size_t)badges[i].n * sizeof(Badge);
    for (int p = 0; p < EMOTES_PROVIDERS; p++)
        out->bytes += (size_t)(global_lists[p].cap + channel_lists[p].cap) * sizeof(Emote);
    for (int c = 0; c < CACHE_ENTRIES; c++) {
        if (!cache[c].at)
            continue;
        out->cached++;
        for (int p = 0; p < EMOTES_PROVIDERS; p++)
            out->bytes += (size_t)cache[c].lists[p].cap * sizeof(Emote);
        out->bytes += (size_t)cache[c].badges.n * sizeof(Badge);
    }
    unlock();
}

/* ---- Matching ------------------------------------------------------------------------------------------------- */

static int is_word_at(const char *s, int pos)
{
    const char *p = s + pos;
    int cp = utf8_next(&p);
    return cp > 0 && uni_is_word((uint32_t)cp);
}

/* The longest code of t matching at pos (the pattern's word group, then its colon group); -1 or the entry index */
static int match_at(const Table *t, const char *s, int pos, int *len)
{
    int best = -1, best_len = 0;
    if (utf8_word_boundary(s, pos)) {
        if (is_word_at(s, pos)) {
            int end = pos + 1;
            while (s[end] && (((unsigned char)s[end] & 0xC0) == 0x80 || !utf8_word_boundary(s, end)))
                end++;
            int k = find_n(t, s + pos, (size_t)(end - pos));
            if (k >= 0) {
                best = k;
                best_len = end - pos;
            }
        }
        for (int i = 0; i < t->nodd; i++) {
            const char *code = t->e[t->odd[i]].name;
            int l = (int)strlen(code);
            if (l > best_len && !strncmp(s + pos, code, (size_t)l) && utf8_word_boundary(s, pos + l)) {
                best = t->odd[i];
                best_len = l;
            }
        }
    }
    if (best < 0)
        for (int i = 0; i < t->ncolon; i++) {
            const char *code = t->e[t->colon[i]].name;
            int l = (int)strlen(code);
            if (l > best_len && !strncmp(s + pos, code, (size_t)l)) {
                best = t->colon[i];
                best_len = l;
            }
        }
    *len = best_len;
    return best;
}

typedef struct {
    EmotePlace p;
    int rank;
} Cand;

/* findEmotes over one table: every match in order; enabled providers only, codes in taken skipped */
static int scan(const Table *t, const char *s, unsigned providers, int rank, char taken[][48], int ntaken,
                Cand *out, int n, int max)
{
    if (!t || !t->n)
        return n;
    for (int pos = 0; s[pos] && n < max;) {
        if (((unsigned char)s[pos] & 0xC0) == 0x80) {
            pos++;
            continue;
        }
        int len, k = match_at(t, s, pos, &len);
        if (k < 0) {
            pos++;
            continue;
        }
        const Emote *e = &t->e[k];
        int skip = !(providers & EMOTES_MASK(e->provider));
        for (int i = 0; i < ntaken && !skip; i++)
            skip = !strcmp(taken[i], e->name);
        if (!skip) {
            out[n].p.start = pos;
            out[n].p.len = len;
            out[n].p.base = -1;
            out[n].p.e = *e;
            out[n].rank = rank;
            n++;
        }
        pos += len;
    }
    return n;
}

static int by_start(const void *a, const void *b)
{
    const Cand *x = a, *y = b;
    return x->p.start != y->p.start ? x->p.start - y->p.start : x->rank - y->rank;
}

/* Personal, channel, global (and Twitch, done by the caller) into cand; returns the count */
static int collect(const char *text, const char *user_id, unsigned providers, Cand *cand, int max)
{
    int n = 0;
    char (*taken)[48] = NULL;
    int ntaken = 0;
    lock();
    const Table *pt = NULL;
    for (int i = 0; user_id && *user_id && i < npersonal; i++)
        if (!strcmp(personal[i].user, user_id)) {
            pt = personal[i].t;
            personal[i].used = ++personal_tick;
            break;
        }
    if (pt) {
        /* personal 7TV emotes count whatever the provider switches say (they come with the 7TV cosmetics) */
        n = scan(pt, text, EMOTES_ALL, 0, NULL, 0, cand, n, max);
        taken = n ? malloc((size_t)n * sizeof *taken) : NULL;
        for (int i = 0; taken && i < n; i++) {
            snprintf(taken[ntaken++], 48, "%s", cand[i].p.e.name);
        }
    }
    n = scan(tables[1], text, providers, 1, taken, ntaken, cand, n, max);
    n = scan(tables[0], text, providers, 2, taken, ntaken, cand, n, max);
    unlock();
    free(taken);
    return n;
}

int emotes_suggest(const char *q, int (*rank)(const char *, const char *), int worst, unsigned providers, Emote *out,
                   int max)
{
    struct { const Emote *e; int rank; size_t len; } best[16];
    int n = 0;
    if (max > 16)
        max = 16;
    if (max <= 0)
        return 0;
    lock();
    for (int t = 0; t < 2; t++)
        for (int i = 0; tables[t] && i < tables[t]->n; i++) {
            const Emote *e = &tables[t]->e[i];
            int r = providers & EMOTES_MASK(e->provider) ? rank(e->name, q) : -1;
            if (r < 0 || r > worst)
                continue;
            size_t len = strlen(e->name);
            int at = n;
            while (at > 0 && (r < best[at - 1].rank ||
                              (r == best[at - 1].rank && (len < best[at - 1].len ||
                               (len == best[at - 1].len && strcmp(e->name, best[at - 1].e->name) < 0)))))
                at--;
            if (at >= max)
                continue;
            if (n < max)
                n++;
            for (int k = n - 1; k > at; k--)
                best[k] = best[k - 1];
            best[at].e = e;
            best[at].rank = r;
            best[at].len = len;
        }
    for (int i = 0; i < n; i++)
        out[i] = *best[i].e;
    unlock();
    return n;
}

static int blank_range(const char *s, int a, int b)
{
    const char *p = s + a;
    while (p < s + b) {
        int cp = utf8_next(&p);
        /* Kotlin isBlank: Character.isWhitespace || isSpaceChar */
        if (!((cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x20) || cp == 0xA0 || cp == 0x1680 ||
              (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
              cp == 0x3000))
            return 0;
    }
    return 1;
}

/* Sorts, drops overlaps (the later source wins, as the span set last is the one drawn), groups zero-width emotes */
static int finish(const char *text, Cand *cand, int n, int zero_width, EmotePlace *out, int max)
{
    qsort(cand, (size_t)n, sizeof *cand, by_start);
    /* accepted ones are compacted to the front of cand, so each keeps its rank */
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k && cand[i].p.start < cand[k - 1].p.start + cand[k - 1].p.len) {
            if (cand[i].rank > cand[k - 1].rank)      /* overlap: the later source wins */
                cand[k - 1] = cand[i];
            continue;
        }
        cand[k++] = cand[i];
    }
    if (k > max)
        k = max;
    for (int i = 0; i < k; i++)
        out[i] = cand[i].p;
    /* ChatMessageRenderer.placeEmotes: a zero-width emote right after the previous group (only whitespace between)
     * joins that group and is drawn over its first emote */
    int group = -1;
    for (int i = 0; i < k; i++) {
        out[i].base = -1;
        int zw = out[i].e.zero_width && zero_width;
        if (zw && group >= 0 && out[i - 1].start + out[i - 1].len <= out[i].start &&
            blank_range(text, out[i - 1].start + out[i - 1].len, out[i].start))
            out[i].base = group;
        else
            group = i;
    }
    return k;
}

#define MAX_CANDS 256

int emotes_match(const char *text, const char *user_id, unsigned providers, EmotePlace *out, int max)
{
    if (!text || max <= 0)
        return 0;
    Cand *cand = malloc(MAX_CANDS * sizeof *cand);
    if (!cand)
        return 0;
    int n = collect(text, user_id, providers, cand, MAX_CANDS);
    n = finish(text, cand, n, 1, out, max);
    free(cand);
    return n;
}

int emotes_place(const ChatMsg *m, unsigned providers, int zero_width, EmotePlace *out, int max)
{
    if (!m || max <= 0)
        return 0;
    Cand *cand = malloc(MAX_CANDS * sizeof *cand);
    if (!cand)
        return 0;
    /* history lines have no personal emotes (historicalMessage) */
    int n = collect(m->text, m->flags & CHAT_HISTORY ? NULL : m->user_id, providers, cand, MAX_CANDS - CHAT_MAX_FRAGS);
    for (int i = 0; i < m->nfrags && n < MAX_CANDS; i++) {
        const ChatFrag *f = &m->frags[i];
        if (!f->emote[0])
            continue;
        Cand *c = &cand[n++];
        memset(c, 0, sizeof *c);
        c->p.start = f->start;
        c->p.len = f->len;
        c->p.base = -1;
        c->p.e.provider = EMOTES_TWITCH;
        snprintf(c->p.e.id, sizeof c->p.e.id, "%s", f->emote);
        int l = f->len < (int)sizeof c->p.e.name - 1 ? f->len : (int)sizeof c->p.e.name - 1;
        memcpy(c->p.e.name, m->text + f->start, (size_t)l);
        c->rank = 3;
    }
    n = finish(m->text, cand, n, zero_width, out, max);
    free(cand);
    return n;
}

/* ---- Loader --------------------------------------------------------------------------------------------------- */

typedef struct {
    unsigned gen;
    char id[48];
    char login[32];
    char key[128];
    int history;
    unsigned hist;      /* hist_gen of the enter */
    int again;          /* the channel that is entered already: only its history (and badges that are missing) */
    unsigned reload;    /* emotes_reload: providers to load again; 0 = a normal enter */
    EmotesConfig cfg;
    int part;           /* 0 = start (disk), 1 = the chat history, 2 = the badges, 3 = one provider (own threads) */
    int prov;           /* part 3: the provider */
    int copy;           /* part 3: the channel list is on screen already (disk), */
} Job;

static int current(const Job *j)
{
    lock();
    int c = j->gen == gen;
    unlock();
    return c;
}

static unsigned hist_gen;       /* counts emotes_enter, under the lock: only the last history asked for is handed on */

static int history_wanted(const Job *j)
{
    lock();
    int c = j->hist == hist_gen;
    unlock();
    return c;
}

enum { FETCH_TIMEOUT_MS = 5000, FETCH_RETRY_MS = 10000 };
/* The most a service may answer: 50 lines of history are 20-40 KB, and the largest list seen, a
 * full 7TV set of 1,000 emotes, was 2.4 MB. */
enum { HISTORY_MAX_BYTES = 1 << 20, LIST_MAX_BYTES = 8 << 20 };

/* GET url; 1 and the body when the answer is 200. copy = the list is on screen already (disk, cache): background
 * priority, no second try. Without a copy NETP_VISIBLE, and a request that got no answer at all (timeout, no
 * connection) goes once more in the background with more time. */
static int fetch(const char *url, int copy, long max_bytes, Buf *b)
{
    NetOpts o;
    memset(&o, 0, sizeof o);
    o.prio = copy ? NETP_BACKGROUND : NETP_VISIBLE;
    o.timeout_ms = FETCH_TIMEOUT_MS;
    o.max_bytes = max_bytes;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (net_request_ex(url, &o, b) == 0 && b->status == 200 && b->data)
            return 1;
        long st = b->status;
        buf_free(b);
        if (copy || st != 0 || attempt) {
            fprintf(stderr, "emotes: %s answered %ld\n", url, st);
            break;
        }
        o.prio = NETP_BACKGROUND;
        o.timeout_ms = FETCH_RETRY_MS;
    }
    return 0;
}

/* A channel list arrived (or came from the cache): into the maps while the job is current */
static void publish_channel(Job *j, int p, const EmoteList *l, int store)
{
    Table *old[2] = { NULL, NULL };
    lock();
    if (j->gen == gen) {
        copy_list(&channel_lists[p], l);
        if (store) {
            CacheEntry *c = cache_update(j->key);
            copy_list(&c->lists[p], l);
            c->have[p] = 1;
            if (p == EMOTES_7TV) {
                memcpy(c->seven_set, seven_set, sizeof seven_set);
                memcpy(c->seven_user, seven_user, sizeof seven_user);
            }
        }
        rebuild(old);
    }
    unlock();
    table_free(old[0]);
    table_free(old[1]);
    notify();
}

static void load_badges(Job *j)
{
    TapiOpts o = { NETP_BACKGROUND, 3000, 0 };
    Sj *root = NULL;
    char path[96];
    lock();
    if (j->again && badges[1].n) {      /* there already; missing when the first enter was signed out */
        unlock();
        return;
    }
    int fresh = badges[0].n && wall_ms() - global_badges_at <= GLOBAL_BADGES_TTL_MS;
    CacheEntry *c = cache_get(j->key);
    int cached = c && c->have_badges;
    if (cached)
        copy_badges(&badges[1], &c->badges);
    unlock();
    /* Helix's badge lists need the user token: signed out they are not asked (before, both
     * answered 401 at every stream); the chat then shows no badge pictures, as it did with the 401 */
    if (!acc_signed_in())
        return;
    if (!fresh && current(j) && tapi_helix(&o, "chat/badges/global", &root) == 200 && root) {
        BadgeMap m = { 0 }, old;
        if (parse_badges_sj(root, &m) > 0) {
            lock();
            old = badges[0];
            badges[0] = m;
            global_badges_at = wall_ms();
            changes++;
            unlock();
            badge_map_free(&old);
        } else {
            badge_map_free(&m);
        }
    }
    sj_free(root);
    root = NULL;
    snprintf(path, sizeof path, "chat/badges?broadcaster_id=%s", j->id);
    if (!cached && current(j) && tapi_helix(&o, path, &root) == 200 && root) {
        BadgeMap m = { 0 }, old = { 0 };
        if (parse_badges_sj(root, &m) >= 0) {
            lock();
            if (j->gen == gen) {
                old = badges[1];
                badges[1] = m;
                m.v = NULL;
                CacheEntry *e = cache_update(j->key);
                copy_badges(&e->badges, &badges[1]);
                e->have_badges = 1;
                changes++;
            }
            unlock();
        }
        badge_map_free(&m);
        badge_map_free(&old);
    }
    sj_free(root);
}

/* remembers emote_set.id and user.id of a 7TV channel answer */
static void seven_ids(const char *json)
{
    Sj *root = sj_parse(json);
    if (!root)
        return;
    lock();
    snprintf(seven_set, sizeof seven_set, "%s", sj_str(sj_get(root, "emote_set"), "id"));
    snprintf(seven_user, sizeof seven_user, "%s", sj_str(sj_get(root, "user"), "id"));
    unlock();
    sj_free(root);
}

/* ---- the lists on disk ----
 * Each list as the provider sent it, in HOME/emotes/: a chat shows the emotes from disk at once and the network answer
 * replaces them when it comes (a list is never older than the last time that channel was watched). */
static char *disk_path(char *out, size_t n, const char *provider, const char *id)
{
    char dir[512], name[96];
    fs_join(dir, sizeof dir, CACHE_DIR(), "emotes");
    static int made;
    if (!made) { fs_mkdirs(dir); made = 1; }
    snprintf(name, sizeof name, "%s_%s.json", provider, id[0] ? id : "global");
    return fs_join(out, n, dir, name);
}

static char *disk_read(const char *provider, const char *id)
{
    char path[640];
    return fs_read_all(disk_path(path, sizeof path, provider, id), NULL);
}

static void disk_write(const char *provider, const char *id, const Buf *b)
{
    char path[640];
    fs_write_cache(disk_path(path, sizeof path, provider, id), b->data, b->len);
}

static int start_thread(Job *j);
static void run(Job *j);

/* history, badges and each provider in their own threads: a slow third-party service no longer holds back the others */
static void spawn_part(const Job *j, int part, int prov, int copy)
{
    Job *k = malloc(sizeof *k);
    if (!k) return;
    *k = *j;
    k->part = part;
    k->prov = prov;
    k->copy = copy;
    if (start_thread(k)) run(k);   /* no thread: run it here */
}

static void publish_global(int p, const EmoteList *l)
{
    Table *old[2];
    lock();
    copy_list(&global_lists[p], l);
    rebuild(old);
    unlock();
    table_free(old[0]);
    table_free(old[1]);
    notify();
}

static int global_from_net[EMOTES_PROVIDERS];   /* the network answered once this run; under the lock */

/* One provider (part 3): the channel list, then the global one. The channel first: in a big channel most emotes in
 * the chat are its own. */
static void load_provider(Job *j)
{
    char url[200];
    Buf b;
    int p = j->prov;
    int wanted = (j->cfg.providers & EMOTES_MASK(p)) || (p == EMOTES_7TV && j->cfg.cosmetics);
    if (j->id[0] && wanted && (!j->reload || (j->reload & EMOTES_MASK(p))) && current(j)) {
        EmoteList l = { 0 };
        lock();
        CacheEntry *c = j->reload ? NULL : cache_get(j->key);
        int hit = c && c->have[p];
        if (hit) {
            copy_list(&l, &c->lists[p]);
            if (p == EMOTES_7TV) {
                memcpy(seven_set, c->seven_set, sizeof seven_set);
                memcpy(seven_user, c->seven_user, sizeof seven_user);
            }
        }
        unlock();
        if (hit) {
            publish_channel(j, p, &l, 0);
            emote_list_free(&l);
        } else {
            snprintf(url, sizeof url, CHANNEL_URL[p], j->id);
            if (fetch(url, j->copy, LIST_MAX_BYTES, &b)) {
                int n = PARSE[p](b.data, &l);
                if (p == EMOTES_7TV)
                    seven_ids(b.data);
                fprintf(stderr, "emotes: %s channel %s: %d (%zu bytes)\n", PROVIDER[p], j->id, n, b.len);
                if (n > 0)
                    disk_write(PROVIDER[p], j->id, &b);
                buf_free(&b);
                if (n > 0)
                    publish_channel(j, p, &l, 1);
                emote_list_free(&l);
            }
        }
    }
    /* the global set once from the network (the disk copy only bridges until then); one that failed is tried again
     * on the next channel */
    if (j->reload)
        return;
    lock();
    int have = global_from_net[p], shown = global_lists[p].n > 0;
    unlock();
    if (have || !fetch(GLOBAL_URL[p], shown, LIST_MAX_BYTES, &b))
        return;
    EmoteList l = { 0 };
    int n = PARSE[p](b.data, &l);
    fprintf(stderr, "emotes: %s global: %d (%zu bytes)\n", PROVIDER[p], n, b.len);
    if (n > 0) {
        disk_write(PROVIDER[p], "", &b);
        publish_global(p, &l);
        lock();
        global_from_net[p] = 1;
        unlock();
    }
    buf_free(&b);
    emote_list_free(&l);
}

static void run(Job *j)
{
    char url[200];
    Buf b;
    if (j->part == 1) {
        snprintf(url, sizeof url,
                 "https://recent-messages.robotty.de/api/v2/recent-messages/%s?limit=50&hide_moderation_messages=true",
                 j->login);
        if (history_wanted(j) && fetch(url, 0, HISTORY_MAX_BYTES, &b)) {
            if (history_wanted(j))
                fprintf(stderr, "emotes: history of %s: %d lines\n", j->login, emotes_parse_history(b.data, j->login));
            buf_free(&b);
        }
        free(j);
        return;
    }
    if (j->part == 2) {
        load_badges(j);
        free(j);
        return;
    }
    if (j->part == 3) {
        load_provider(j);
        free(j);
        return;
    }
    if (!j->reload) {
        if (j->history && j->login[0]) spawn_part(j, 1, 0, 0);
        spawn_part(j, 2, 0, 0);
    }
    if (j->again) {
        free(j);
        return;
    }
    /* from disk first, the channel's lists and the global ones the run has none of yet */
    int from_disk[EMOTES_PROVIDERS] = { 0 };
    for (int p = 0; j->id[0] && p < EMOTES_PROVIDERS && current(j); p++) {
        int wanted = (j->cfg.providers & EMOTES_MASK(p)) || (p == EMOTES_7TV && j->cfg.cosmetics);
        if (!wanted || j->reload)
            continue;
        lock();
        CacheEntry *c = cache_get(j->key);
        int from_ram = c && c->have[p];
        unlock();
        if (from_ram)
            continue;
        char *s = disk_read(PROVIDER[p], j->id);
        if (!s)
            continue;
        EmoteList l = { 0 };
        int n = PARSE[p](s, &l);
        if (p == EMOTES_7TV)
            seven_ids(s);
        if (n > 0) {
            fprintf(stderr, "emotes: %s channel %s: %d from disk\n", PROVIDER[p], j->id, n);
            publish_channel(j, p, &l, 0);
            from_disk[p] = 1;
        }
        emote_list_free(&l);
        free(s);
    }
    for (int p = 0; p < EMOTES_PROVIDERS && !j->reload; p++) {
        lock();
        int have = global_lists[p].n > 0;
        unlock();
        char *s = have ? NULL : disk_read(PROVIDER[p], "");
        if (!s)
            continue;
        EmoteList l = { 0 };
        if (PARSE[p](s, &l) > 0)
            publish_global(p, &l);
        emote_list_free(&l);
        free(s);
    }
    /* the providers side by side: one after another, a slow one (FFZ 15.2 s) held back the rest */
    for (int p = 0; p < EMOTES_PROVIDERS && current(j); p++)
        spawn_part(j, 3, p, from_disk[p]);
    free(j);
}

#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID arg) { run(arg); return 0; }
static int start_thread(Job *j)
{
    HANDLE h = CreateThread(NULL, 0, thread_main, j, 0, NULL);
    if (!h)
        return -1;
    CloseHandle(h);
    return 0;
}
#else
static void *thread_main(void *arg) { run(arg); return NULL; }
static int start_thread(Job *j)
{
    pthread_t t;
    if (pthread_create(&t, NULL, thread_main, j))
        return -1;
    pthread_detach(t);
    return 0;
}
#endif

/* The channel login for the history URL: lower case and [a-z0-9_]{1,25}, else none (loadRecentMessages) */
static void history_login(const char *login, char *out, size_t n)
{
    size_t k = 0;
    out[0] = 0;
    for (const char *q = login ? login : ""; *q; q++) {
        char ch = *q >= 'A' && *q <= 'Z' ? (char)(*q - 'A' + 'a') : *q;
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') || k >= 25 || k + 1 >= n) {
            out[0] = 0;
            return;
        }
        out[k++] = ch;
    }
    out[k] = 0;
}

void emotes_enter(const char *user_id, const char *login, int history)
{
    const char *id = user_id ? user_id : "";
    Table *old[2] = { NULL, NULL };
    BadgeMap old_badges = { 0 };
    Job *j = *id ? calloc(1, sizeof *j) : NULL;
    if (j) {
        snprintf(j->id, sizeof j->id, "%s", id);
        history_login(login, j->login, sizeof j->login);
        j->history = history;
    }
    lock();
    hist_gen++;
    if (*id && !strcmp(cur_id, id)) {
        /* The channel that ran last, opened again or restarted with another text size: its lists are there, but the chat
         * starts empty. Until 3.8.0 nothing happened here, and it stayed empty. */
        if (j) {
            j->again = 1;
            j->gen = gen;
            j->hist = hist_gen;
            snprintf(j->key, sizeof j->key, "%s", cur_key);
        }
        unlock();
        if (j && start_thread(j))
            free(j);
        return;
    }
    gen++;
    snprintf(cur_id, sizeof cur_id, "%s", id);
    for (int p = 0; p < EMOTES_PROVIDERS; p++)
        emote_list_free(&channel_lists[p]);
    old_badges = badges[1];
    memset(&badges[1], 0, sizeof badges[1]);
    seven_set[0] = seven_user[0] = 0;
    for (int i = 0; i < npersonal; i++)
        table_free(personal[i].t);
    npersonal = 0;
    if (*id)
        cache_key(cur_key, sizeof cur_key, id, &cfg);
    else
        cur_key[0] = 0;
    if (j) {
        j->gen = gen;
        j->hist = hist_gen;
        j->cfg = cfg;
        snprintf(j->key, sizeof j->key, "%s", cur_key);
    }
    rebuild(old);
    unlock();
    table_free(old[0]);
    table_free(old[1]);
    badge_map_free(&old_badges);
    if (j && start_thread(j))
        free(j);
}

void emotes_reload(unsigned providers)
{
    Job *j = calloc(1, sizeof *j);
    if (!j)
        return;
    lock();
    if (!cur_id[0]) {
        unlock();
        free(j);
        return;
    }
    CacheEntry *c = cache_get(cur_key);
    for (int p = 0; c && p < EMOTES_PROVIDERS; p++)
        if (providers & EMOTES_MASK(p)) {
            emote_list_free(&c->lists[p]);
            c->have[p] = 0;
        }
    j->gen = gen;
    j->cfg = cfg;
    j->reload = providers ? providers : EMOTES_ALL;
    snprintf(j->id, sizeof j->id, "%s", cur_id);
    snprintf(j->key, sizeof j->key, "%s", cur_key);
    unlock();
    if (start_thread(j))
        free(j);
}
