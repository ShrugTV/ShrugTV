/*
 * The pure parts of the clips feed (P24; Android clips/ClipsFeed.kt startedAt, channels, merge, relativeScores,
 * categories, grow; ui/tv/clips/ClipsFormat.kt duration), the per-channel lists and the pool's disk form. No I/O, no
 * globals: unit-tested by tests/test_clipsmerge.c.
 */
#include "clips_int.h"
#include "clock.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const CLIPS_LAYOUT_KEYS[CL__N] = { "fine", "stage", "charts", "tv" };
const char *const CLIPS_PERIOD_KEYS[CP__N] = { "day", "week", "month", "year", "all" };
const char *const CLIPS_SOURCE_KEYS[CSRC__N] = { "followed", "favorites" };
const char *const CLIPS_SORT_KEYS[CO__N] = { "views", "relative", "newest", "shortest" };
const int CLIPS_PERIOD_DAYS[CP__N] = { 1, 7, 30, 365, 0 };

int clips_key_index(const char *const *keys, int n, const char *v, int fallback)
{
    for (int i = 0; v && i < n; i++)
        if (!strcmp(keys[i], v)) return i;
    return fallback;
}

void clips_started_at(int period, int64_t now_ms, char out[32])
{
    int days = period >= 0 && period < CP__N ? CLIPS_PERIOD_DAYS[period] : 7;
    if (days <= 0) { out[0] = 0; return; }
    int64_t t = now_ms - (int64_t)days * 86400000LL;
    t -= ((t % 1000) + 1000) % 1000;                 /* truncatedTo(SECONDS) */
    fmt_rfc3339_ms(t, 0, out);
}

void clips_pick_channels(const ItemList *followed, int source, ItemList *out)
{
    for (int pass = 1; pass >= 0; pass--) {
        for (int i = 0; i < followed->n && out->n < CLIPS_MAX_CHANNELS; i++) {
            const Item *c = &followed->v[i];
            if (atoll(c->user_id) <= 0) continue;                    /* userId > 0 */
            if (source == CSRC_FAVORITES && !c->favorite) continue;
            if ((int)c->favorite != pass) continue;
            Item *o = items_add(out);
            if (!o) return;
            *o = *c;
        }
    }
}

double clips_usual_views(const ItemList *l)
{
    if (!l || l->n <= 0) return 1.0;
    double *v = malloc(sizeof *v * (size_t)l->n);
    if (!v) return 1.0;
    for (int i = 0; i < l->n; i++) v[i] = (double)l->v[i].views;
    for (int i = 1; i < l->n; i++) {                                 /* insertion sort: lists are short */
        double x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
        v[j + 1] = x;
    }
    double usual;
    if (l->n >= 5) usual = v[(l->n - 1) / 2];
    else {
        double s = 0;
        for (int i = 0; i < l->n; i++) s += v[i];
        usual = s / l->n;
    }
    free(v);
    return usual > 1.0 ? usual : 1.0;
}

/* ---- a small string set (slugs) ---- */
typedef struct { const char **k; int cap; } SlugSet;

static unsigned slug_hash(const char *s)
{
    unsigned h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static int set_init(SlugSet *s, int n)
{
    s->cap = 16;
    while (s->cap < n * 2 + 1) s->cap *= 2;
    s->k = calloc((size_t)s->cap, sizeof *s->k);
    return s->k ? 0 : -1;
}

static int set_add(SlugSet *s, const char *slug)   /* 1 = added, 0 = present */
{
    unsigned i = slug_hash(slug) & (unsigned)(s->cap - 1);
    while (s->k[i]) {
        if (!strcmp(s->k[i], slug)) return 0;
        i = (i + 1) & (unsigned)(s->cap - 1);
    }
    s->k[i] = slug;
    return 1;
}

typedef struct { const Item *it; double score; int order; } Cand;

static int sort_mode;
static int cand_cmp(const void *a, const void *b)
{
    const Cand *x = a, *y = b;
    switch (sort_mode) {
    case CO_VIEWS:
        if (x->it->views != y->it->views) return x->it->views > y->it->views ? -1 : 1;
        break;
    case CO_RELATIVE:
        if (x->score != y->score) return x->score > y->score ? -1 : 1;
        break;
    case CO_NEWEST:
        if (x->it->published_ms != y->it->published_ms) return x->it->published_ms > y->it->published_ms ? -1 : 1;
        break;
    case CO_SHORTEST: {
        long long dx = x->it->duration_s > 0 ? x->it->duration_s : 0x7fffffff;
        long long dy = y->it->duration_s > 0 ? y->it->duration_s : 0x7fffffff;
        if (dx != dy) return dx < dy ? -1 : 1;
        break;
    }
    }
    return x->order - y->order;                                       /* Kotlin's sorts are stable */
}

static int lang_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

void clips_merge(const ItemList *lists, int n_lists, int sort, int limit, int hide_seen, const char *lang, ItemList *out)
{
    int total = 0;
    for (int i = 0; i < n_lists; i++) total += lists[i].n;
    if (total <= 0 || limit <= 0) return;
    Cand *c = malloc(sizeof *c * (size_t)total);
    SlugSet set;
    if (!c || set_init(&set, total) != 0) { free(c); return; }
    int n = 0;
    for (int li = 0; li < n_lists; li++) {
        double usual = sort == CO_RELATIVE ? clips_usual_views(&lists[li]) : 1.0;
        for (int i = 0; i < lists[li].n; i++) {
            const Item *it = &lists[li].v[i];
            if (!set_add(&set, it->id)) continue;                     /* distinctBy slug: the first one stays */
            if (hide_seen && it->seen) continue;
            if (lang && lang[0] && !lang_eq(it->language, lang)) continue;
            c[n].it = it;
            c[n].score = (double)it->views / usual;                   /* putIfAbsent: the first list of the slug */
            c[n].order = n;
            n++;
        }
    }
    sort_mode = sort;
    qsort(c, (size_t)n, sizeof *c, cand_cmp);
    if (n > limit) n = limit;
    for (int i = 0; i < n; i++) {
        Item *o = items_add(out);
        if (!o) break;
        *o = *c[i].it;
    }
    free(set.k);
    free(c);
}

int clips_categories(const ItemList *pool, ClipsCat *out, int max)
{
    int n = 0;
    for (int i = 0; i < pool->n; i++) {
        const Item *it = &pool->v[i];
        if (atoll(it->game_id) <= 0 || !it->game[0]) continue;
        int k = 0;
        while (k < n && strcmp(out[k].id, it->game_id)) k++;
        if (k == n) {
            if (n == max) continue;
            snprintf(out[n].id, sizeof out[n].id, "%s", it->game_id);
            snprintf(out[n].name, sizeof out[n].name, "%s", it->game);   /* value.first().gameName */
            out[n].n = 0;
            n++;
        }
        out[k].n++;
    }
    for (int i = 1; i < n; i++) {                                     /* stable: sortedByDescending by size */
        ClipsCat x = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].n < x.n) { out[j + 1] = out[j]; j--; }
        out[j + 1] = x;
    }
    return n;
}

int clips_grow(int shown, int step, int total)
{
    int v = shown + (step < 1 ? 1 : step);
    return v < total ? v : total;
}

void clips_duration(int seconds, char *out, size_t n)
{
    int s = seconds < 0 ? 0 : seconds;
    int h = s / 3600, m = s % 3600 / 60, sec = s % 60;
    if (h > 0) snprintf(out, n, "%d:%02d:%02d", h, m, sec);
    else snprintf(out, n, "%d:%02d", m, sec);
}

void clips_fit_widths(float *w, int n, float room)
{
    float left = room;
    int open = n, fits[8] = { 0 };
    for (int again = 1; again && open > 0;) {      /* the ones under an equal share keep their width, their rest is shared */
        again = 0;
        for (int i = 0; i < n && i < 8; i++) {
            if (fits[i] || w[i] * open > left) continue;
            fits[i] = again = 1;
            left -= w[i];
            open--;
        }
    }
    for (int i = 0; i < n && i < 8; i++)
        if (!fits[i]) w[i] = left > 0 ? left / open : 0;
}

void clips_join(char *out, size_t n, const char *a, const char *b, const char *c)
{
    const char *p[3] = { a, b, c };
    size_t k = 0;
    out[0] = 0;
    for (int i = 0; i < 3; i++) {
        if (!p[i] || !p[i][0]) continue;
        int w = snprintf(out + k, n - k, "%s%s", k ? "  \xC2\xB7  " : "", p[i]);
        if (w < 0 || (size_t)w >= n - k) break;
        k += (size_t)w;
    }
}

/* ---- per-channel clip lists ---- */

ClipsChan *clips_chan_find(ClipsChans *c, const char *id, int period)
{
    for (int i = 0; i < c->n; i++)
        if (c->v[i].period == period && !strcmp(c->v[i].id, id)) return &c->v[i];
    return NULL;
}

ClipsChan *clips_chan_put(ClipsChans *c, const char *id, int period)
{
    ClipsChan *e = clips_chan_find(c, id, period);
    if (e) return e;
    if (c->n == c->cap) {
        int cap = c->cap ? c->cap * 2 : 64;
        ClipsChan *v = realloc(c->v, (size_t)cap * sizeof *v);
        if (!v) return NULL;
        c->v = v;
        c->cap = cap;
    }
    e = &c->v[c->n++];
    memset(e, 0, sizeof *e);
    snprintf(e->id, sizeof e->id, "%s", id);
    e->period = period;
    return e;
}

int clips_chan_serves(const ClipsChan *e, uint32_t now, int need)
{
    return e && (uint32_t)(now - e->at) < CLIPS_CACHE_MS && (e->clips.n >= need || !e->cursor[0]);
}

void clips_chan_slice(const ClipsChan *e, int have, ItemList *out)
{
    items_free(out);
    for (int i = 0; e && i < e->clips.n && i < have; i++) {
        Item *it = items_add(out);
        if (!it) return;
        *it = e->clips.v[i];
    }
}

static void chan_drop(ClipsChans *c, int i)
{
    items_free(&c->v[i].clips);
    c->v[i] = c->v[--c->n];
}

void clips_chans_prune(ClipsChans *c, uint32_t now)
{
    for (int i = c->n - 1; i >= 0; i--)
        if (!c->v[i].keep && (uint32_t)(now - c->v[i].at) >= CLIPS_CACHE_MS) chan_drop(c, i);
    while (c->n > CLIPS_CHAN_MAX) {
        int old = -1;
        for (int i = 0; i < c->n; i++)
            if (!c->v[i].keep && (old < 0 || (int32_t)(c->v[i].at - c->v[old].at) < 0)) old = i;
        if (old < 0) break;
        chan_drop(c, old);
    }
}

void clips_chans_free(ClipsChans *c)
{
    for (int i = 0; i < c->n; i++) items_free(&c->v[i].clips);
    free(c->v);
    memset(c, 0, sizeof *c);
}

/* ---- a pool on disk ----
 * "SCP1", the key (u16 length + bytes), the clip count (u32), then per clip its numbers (kind, row, vod type, flags,
 * the counts and times; int64 each, this machine's byte order - the file is never moved to another one) and its
 * texts NUL-terminated. Texts are cut to their field on the way back; a file that ends early or has another key is
 * refused. 306 bytes per clip in tests/test_clipsmerge.c instead of the 2176 of an Item. */
#define PACK_MAGIC "SCP1"
enum { PACK_NUMS = 17 };

static void pack_nums(const Item *it, int64_t v[PACK_NUMS])
{
    v[0] = it->kind; v[1] = it->row; v[2] = it->vod_type;
    v[3] = it->live | it->favorite << 1 | it->seen << 2 | it->restricted << 3 | it->followed << 4 | it->dimmed << 5;
    v[4] = it->viewers; v[5] = it->views; v[6] = it->followers; v[7] = it->duration_s; v[8] = it->offset_s;
    v[9] = it->progress_pct; v[10] = it->rank; v[11] = it->started_ms; v[12] = it->published_ms; v[13] = it->vod_id;
    v[14] = v[15] = v[16] = 0;    /* room for later fields without a new magic */
}

static void unpack_nums(Item *it, const int64_t v[PACK_NUMS])
{
    it->kind = (ItemKind)v[0]; it->row = (RowType)v[1]; it->vod_type = (VodType)v[2];
    it->live = v[3] & 1; it->favorite = v[3] >> 1 & 1; it->seen = v[3] >> 2 & 1; it->restricted = v[3] >> 3 & 1;
    it->followed = v[3] >> 4 & 1; it->dimmed = v[3] >> 5 & 1;
    it->viewers = v[4]; it->views = v[5]; it->followers = v[6]; it->duration_s = (int)v[7]; it->offset_s = (int)v[8];
    it->progress_pct = (int)v[9]; it->rank = (int)v[10]; it->started_ms = v[11]; it->published_ms = v[12];
    it->vod_id = v[13];
}

#define PACK_TEXTS(it, X) X(it->id) X(it->user_id) X(it->login) X(it->name) X(it->title) X(it->game_id) X(it->game) \
    X(it->language) X(it->type) X(it->thumb) X(it->avatar) X(it->box_art) X(it->creator)

int clips_pool_pack(const char *key, const ItemList *pool, char **out, size_t *n)
{
    *out = NULL;
    *n = 0;
    size_t klen = strlen(key), cap = 4 + 2 + klen + 4;
    if (klen > 0xFFFF) return -1;
    for (int i = 0; i < pool->n; i++) {
        const Item *it = &pool->v[i];
        cap += sizeof(int64_t) * PACK_NUMS;
#define LEN(f) cap += strlen(f) + 1;
        PACK_TEXTS(it, LEN)
#undef LEN
    }
    char *b = malloc(cap), *p = b;
    if (!b) return -1;
    memcpy(p, PACK_MAGIC, 4); p += 4;
    uint16_t kl = (uint16_t)klen;
    memcpy(p, &kl, 2); p += 2;
    memcpy(p, key, klen); p += klen;
    uint32_t cnt = (uint32_t)pool->n;
    memcpy(p, &cnt, 4); p += 4;
    for (int i = 0; i < pool->n; i++) {
        const Item *it = &pool->v[i];
        int64_t v[PACK_NUMS];
        pack_nums(it, v);
        memcpy(p, v, sizeof v); p += sizeof v;
#define PUT(f) { size_t l = strlen(f) + 1; memcpy(p, f, l); p += l; }
        PACK_TEXTS(it, PUT)
#undef PUT
    }
    *out = b;
    *n = (size_t)(p - b);
    return 0;
}

int clips_pool_unpack(const char *data, size_t n, const char *key, ItemList *out)
{
    const char *p = data, *end = data + n;
    size_t klen = strlen(key);
    uint16_t kl;
    uint32_t cnt;
    if (!data || n < 10 || memcmp(p, PACK_MAGIC, 4)) return -1;
    p += 4;
    memcpy(&kl, p, 2); p += 2;
    if (kl != klen || (size_t)(end - p) < (size_t)kl + 4 || memcmp(p, key, klen)) return -1;
    p += kl;
    memcpy(&cnt, p, 4); p += 4;
    if (cnt > CLIPS_HARD_LIMIT) return -1;
    ItemList got = { 0 };
    for (uint32_t i = 0; i < cnt; i++) {
        int64_t v[PACK_NUMS];
        if ((size_t)(end - p) < sizeof v) { items_free(&got); return -1; }
        memcpy(v, p, sizeof v); p += sizeof v;
        Item *it = items_add(&got);
        if (!it) { items_free(&got); return -1; }
        unpack_nums(it, v);
        int bad = 0;
#define GET(f) if (!bad) { const char *z = memchr(p, 0, (size_t)(end - p)); \
            if (!z) bad = 1; else { snprintf(f, sizeof f, "%s", p); p = z + 1; } }
        PACK_TEXTS(it, GET)
#undef GET
        if (bad) { items_free(&got); return -1; }
    }
    items_free(out);
    *out = got;
    return 0;
}
