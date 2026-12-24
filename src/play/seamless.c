/*
 * Seamless live playback (P32; player_live.md 17 and 5.4, gaps player_live-26 and -27).
 *
 * Where it runs: the TV's own player fetches playlists itself, so this module sits in the bridge (hlsbridge.c):
 * bridge_resolve registers the master and the variant a slot follows (bridge_set_master_hook), and the bridge's
 * producer hands every media playlist to sl_playlist_hook after the unmute and before the prefetch conversion. With the
 * hook set every live stream goes through the bridge (also an unprepared fMP4 one). Fetching an alternate source blocks
 * only that slot's producer: the fragments already sent keep playing.
 *
 * Algorithm: a media playlist with "stitched" in it opens a stitched section for its URL. An alternate access token is
 * asked for (the preferred player type first, then embed, popout, autoplay, two attempts each); the matching variant's
 * media playlist is taken when it has no "stitched", else only the live segments are kept ("picture waits": the bridge
 * has nothing new to send). Every playlist of a registered URL is renumbered by EXT-X-PROGRAM-DATE-TIME, so the
 * bridge's producer sees continuous sequence numbers when the source changes between the two token sessions. A URL
 * that was not loaded for 20 s leaves its section. Bounded LRU maps (sizes in 17.1), one mutex, never held during a
 * request.
 *
 * The player side (main thread, a PlayerExt): the state counts only the sections of the bridge slot that plays (the
 * other slot prepares a neighbour); the slot is re-checked every loop pass, so a hand over picks up a section the
 * prepared slot already had. While a section is open the stall watch does not count (ps_set_hold): the picture waits
 * on purpose. A new player, closing it and another channel end every section at once.
 */
#include "seamless.h"

#include "app.h"
#include "clock.h"
#include "events.h"
#include "gfx.h"
#include "hlsbridge.h"
#include "hub.h"
#include "log.h"
#include "net.h"
#include "player.h"
#include "playstart.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "twitch.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "Seamless"
#define STITCHED "stitched"
#define MASTER_TTL_MS (5u * 60u * 1000u)
#define STALE_MS 20000u
#define HTTP_TIMEOUT_MS 7000         /* connect 3 s + read 4 s */

static const char *const ALT_TYPES[] = { "embed", "popout", "autoplay" };

/* ---- small text helpers -------------------------------------------------------------------------------------- */

typedef struct { char *p; size_t len, cap; } Sb;

static void sb_add(Sb *b, const char *s, size_t n)
{
    if (!b->p || b->len + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 1024;
        while (b->len + n + 1 > c) c *= 2;
        char *q = realloc(b->p, c);
        if (!q) return;
        b->p = q;
        b->cap = c;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static char *sb_done(Sb *b)
{
    if (!b->p) {
        b->p = malloc(1);
        if (b->p) b->p[0] = 0;
    }
    return b->p;
}

static char *dupn(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static char *dup(const char *s) { return s ? dupn(s, strlen(s)) : NULL; }

/* Java's String.split("\n") + trim(): the next line of *p, trimmed (chars <= ' '); 0 at the end */
static int next_line(const char **p, const char **s, size_t *n)
{
    const char *a = *p;
    if (!a || !*a) return 0;
    const char *e = strchr(a, '\n');
    const char *end = e ? e : a + strlen(a);
    *p = e ? e + 1 : end;
    while (a < end && (unsigned char)*a <= ' ') a++;
    while (end > a && (unsigned char)end[-1] <= ' ') end--;
    *s = a;
    *n = (size_t)(end - a);
    return 1;
}

static int starts(const char *s, size_t n, const char *prefix)
{
    size_t k = strlen(prefix);
    return n >= k && !memcmp(s, prefix, k);
}

static int contains(const char *s, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; i++)
        if (!memcmp(s + i, needle, k)) return 1;
    return 0;
}

/* The first "#EXT-X-MEDIA-SEQUENCE:<digits>" (the regex of MEDIA_SEQUENCE): its start, length and value */
static const char *find_seq(const char *text, size_t *mlen, long long *val)
{
    static const char tag[] = "#EXT-X-MEDIA-SEQUENCE:";
    for (const char *p = text; (p = strstr(p, tag)) != NULL; p++) {
        const char *d = p + sizeof tag - 1;
        if (!isdigit((unsigned char)*d)) continue;
        long long v = 0;
        const char *q = d;
        while (isdigit((unsigned char)*q)) v = v * 10 + (*q++ - '0');
        *mlen = (size_t)(q - p);
        *val = v;
        return p;
    }
    return NULL;
}

/* replaceFirst of the MEDIA-SEQUENCE match with a new number; a copy of text when there is none */
static char *replace_seq(const char *text, long long seq)
{
    size_t mlen;
    long long old;
    const char *m = find_seq(text, &mlen, &old);
    if (!m) return dup(text);
    char num[48];
    int k = snprintf(num, sizeof num, "#EXT-X-MEDIA-SEQUENCE:%lld", seq);
    Sb b = { 0 };
    sb_add(&b, text, (size_t)(m - text));
    sb_add(&b, num, (size_t)k);
    sb_add(&b, m + mlen, strlen(m + mlen));
    return sb_done(&b);
}

static long long sequence_of(const char *text)
{
    size_t mlen;
    long long v;
    return find_seq(text, &mlen, &v) ? v : 0;
}

/* ---- pure helpers ---------------------------------------------------------------------------------------------- */

/* The first match of `name="value"` (value non-empty) in s[0..n) */
static int attr_quoted(const char *s, size_t n, const char *name, char *out, size_t on)
{
    size_t k = strlen(name);
    for (size_t i = 0; i + k < n; i++) {
        if (memcmp(s + i, name, k)) continue;
        const char *v = s + i + k, *e = v;
        while (e < s + n && *e != '"') e++;
        if (e == v || e >= s + n) continue;
        snprintf(out, on, "%.*s", (int)(e - v), v);
        return 1;
    }
    return 0;
}

/* RESOLUTION=\d+x(\d+) */
static int attr_height(const char *s, size_t n)
{
    static const char tag[] = "RESOLUTION=";
    size_t k = sizeof tag - 1;
    for (size_t i = 0; i + k < n; i++) {
        if (memcmp(s + i, tag, k)) continue;
        size_t j = i + k;
        if (j >= n || !isdigit((unsigned char)s[j])) continue;
        while (j < n && isdigit((unsigned char)s[j])) j++;
        if (j + 1 >= n || s[j] != 'x' || !isdigit((unsigned char)s[j + 1])) continue;
        int h = 0;
        for (j++; j < n && isdigit((unsigned char)s[j]); j++) h = h * 10 + (s[j] - '0');
        return h;
    }
    return 0;
}

void sl_free_variants(SlVariant *v, int n)
{
    if (!v) return;
    for (int i = 0; i < n; i++) free(v[i].url);
    free(v);
}

int sl_parse_master(const char *channel, const char *text, SlVariant **out)
{
    *out = NULL;
    if (!text) return 0;
    int n = 0, cap = 0;
    SlVariant *v = NULL;
    const char *p = text, *s, *prev = NULL;
    size_t sn, prevn = 0;
    while (next_line(&p, &s, &sn)) {
        if (prev && starts(prev, prevn, "#EXT-X-STREAM-INF") && starts(s, sn, "http")) {
            if (n == cap) {
                cap = cap ? cap * 2 : 8;
                SlVariant *q = realloc(v, (size_t)cap * sizeof *v);
                if (!q) break;
                v = q;
            }
            SlVariant *a = &v[n];
            memset(a, 0, sizeof *a);
            snprintf(a->channel, sizeof a->channel, "%s", channel ? channel : "");
            attr_quoted(prev, prevn, "VIDEO=\"", a->video, sizeof a->video);
            a->height = attr_height(prev, prevn);
            a->url = dupn(s, sn);
            if (a->url) n++;
        }
        prev = s;
        prevn = sn;
    }
    *out = v;
    return n;
}

const SlVariant *sl_pick_variant(const SlVariant *v, int n, const SlVariant *wanted)
{
    if (wanted->video[0])
        for (int i = 0; i < n; i++)
            if (!strcmp(v[i].video, wanted->video)) return &v[i];
    const SlVariant *best = NULL;
    for (int i = 0; i < n; i++)
        if (v[i].height > 0 && (wanted->height == 0 || v[i].height <= wanted->height) &&
            (!best || v[i].height > best->height))
            best = &v[i];
    if (!best)
        for (int i = 0; i < n; i++)
            if (v[i].height > 0 && (!best || v[i].height < best->height)) best = &v[i];
    return best;
}

char *sl_strip(const char *text)
{
    Sb out = { 0 };
    struct { const char *s; size_t n; } pending[64];
    int np = 0, pending_skip = 0, kept_any = 0;
    long long leading = 0;
    const char *p = text, *s;
    size_t n;
    while (next_line(&p, &s, &n)) {
        if (!n) continue;
        /* the stitched section's own DATERANGEs: its range and its quartile marks */
        if (starts(s, n, "#EXT-X-TWITCH-PREFETCH") ||
            (starts(s, n, "#EXT-X-DATERANGE") && (contains(s, n, STITCHED) || contains(s, n, "quartile"))))
            continue;
        if (starts(s, n, "#EXTINF")) {
            pending_skip = !contains(s, n, ",live");
            if (np < 64) { pending[np].s = s; pending[np].n = n; np++; }
        } else if (starts(s, n, "#EXT-X-PROGRAM-DATE-TIME") || (n == 20 && starts(s, n, "#EXT-X-DISCONTINUITY"))) {
            if (np < 64) { pending[np].s = s; pending[np].n = n; np++; }
        } else if (s[0] != '#') {
            if (pending_skip) {
                if (!kept_any) leading++;
            } else {
                for (int i = 0; i < np; i++) {
                    sb_add(&out, pending[i].s, pending[i].n);
                    sb_add(&out, "\n", 1);
                }
                sb_add(&out, s, n);
                sb_add(&out, "\n", 1);
                kept_any = 1;
            }
            np = 0;
            pending_skip = 0;
        } else {
            sb_add(&out, s, n);
            sb_add(&out, "\n", 1);
        }
    }
    char *r = sb_done(&out);
    if (r && leading > 0) {
        size_t mlen;
        long long seq;
        if (find_seq(r, &mlen, &seq)) {
            char *q = replace_seq(r, seq + leading);
            free(r);
            r = q;
        }
    }
    return r;
}

/* segmentTimes: the PROGRAM-DATE-TIME of every segment in order (NULL when a segment has none); malloc'd strings */
static char **segment_times(const char *text, int *count)
{
    char **t = NULL;
    int n = 0, cap = 0;
    const char *p = text, *s, *pend = NULL;
    size_t sn, pendn = 0;
    static const char tag[] = "#EXT-X-PROGRAM-DATE-TIME:";
    while (next_line(&p, &s, &sn)) {
        if (starts(s, sn, tag)) {
            pend = s + sizeof tag - 1;
            pendn = sn - (sizeof tag - 1);
        } else if (sn && s[0] != '#') {
            if (n == cap) {
                cap = cap ? cap * 2 : 32;
                char **q = realloc(t, (size_t)cap * sizeof *t);
                if (!q) break;
                t = q;
            }
            t[n++] = pend ? dupn(pend, pendn) : NULL;
            pend = NULL;
        }
    }
    *count = n;
    return t;
}

static void free_times(char **t, int n)
{
    for (int i = 0; i < n; i++) free(t[i]);
    free(t);
}

/* ---- bounded LRU maps (LinkedHashMap in access order with removeEldestEntry) ----------------------------------- */

typedef struct { char *key; void *val; unsigned long stamp; } Ent;
typedef struct { Ent *e; int n, max; void (*free_val)(void *); } Lru;

static unsigned long lru_clock;

static Ent *lru_get(Lru *m, const char *key)
{
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->e[i].key, key)) {
            m->e[i].stamp = ++lru_clock;
            return &m->e[i];
        }
    return NULL;
}

/* Like lru_get, but leaves the access order alone (for read-only lookups) */
static Ent *lru_find(const Lru *m, const char *key)
{
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->e[i].key, key)) return &m->e[i];
    return NULL;
}

static void lru_drop_at(Lru *m, int i)
{
    free(m->e[i].key);
    if (m->free_val) m->free_val(m->e[i].val);
    m->e[i] = m->e[--m->n];
}

/* Takes val (freed on failure); replaces the value of an existing key */
static void lru_put(Lru *m, const char *key, void *val)
{
    Ent *e = lru_get(m, key);
    if (e) {
        if (m->free_val) m->free_val(e->val);
        e->val = val;
        return;
    }
    if (!m->e) {
        m->e = calloc((size_t)m->max, sizeof *m->e);
        if (!m->e) { if (m->free_val) m->free_val(val); return; }
    }
    if (m->n == m->max) {
        int old = 0;
        for (int i = 1; i < m->n; i++) if (m->e[i].stamp < m->e[old].stamp) old = i;
        lru_drop_at(m, old);
    }
    char *k = dup(key);
    if (!k) { if (m->free_val) m->free_val(val); return; }
    m->e[m->n].key = k;
    m->e[m->n].val = val;
    m->e[m->n].stamp = ++lru_clock;
    m->n++;
}

static int lru_remove(Lru *m, const char *key)
{
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->e[i].key, key)) {
            lru_drop_at(m, i);
            return 1;
        }
    return 0;
}

static void lru_clear(Lru *m)
{
    while (m->n) lru_drop_at(m, m->n - 1);
}

typedef struct { SlVariant *v; int n; Uint32 at; } Alt;
typedef struct { char **times; long long *seqs; int n; long long first, last; char *text; } Served;
typedef struct { char label[64]; int slot; } Section;

static void free_variant(void *p) { SlVariant *v = p; if (v) free(v->url); free(v); }
static void free_alt(void *p) { Alt *b = p; if (b) sl_free_variants(b->v, b->n); free(b); }
static void free_served(void *p)
{
    Served *s = p;
    if (!s) return;
    free_times(s->times, s->n);
    free(s->seqs);
    free(s->text);
    free(s);
}

static Lru variants = { NULL, 0, 128, free_variant };   /* variantByMediaUrl */
static Lru alts = { NULL, 0, 32, free_alt };           /* alternate masters "<channel>|<type>" */
static Lru preferred = { NULL, 0, 64, free };           /* preferredPlayerType */
static Lru served = { NULL, 0, 32, free_served };       /* what the bridge got last per media URL */
static Lru sections = { NULL, 0, 64, free };            /* media URL -> Section */
static Lru loaded = { NULL, 0, 64, free };              /* lastLoadedAt */
static char *slot_url[2];                               /* the media URL each bridge slot follows */

static SDL_mutex *mx;
static SDL_SpinLock mx_once;

static void lock(void)
{
    if (!mx) {
        SDL_AtomicLock(&mx_once);
        if (!mx) mx = SDL_CreateMutex();
        SDL_AtomicUnlock(&mx_once);
    }
    SDL_LockMutex(mx);
}

static void unlock(void) { SDL_UnlockMutex(mx); }

static SlHttp http_fn;
static void (*on_change)(void);

void sl__set_http(SlHttp fn) { http_fn = fn; }
void sl__set_on_change(void (*fn)(void)) { on_change = fn; }

static void changed(void)
{
    void (*fn)(void) = on_change;
    if (fn) fn();
}

/* ---- renumber -------------------------------------------------------------------------------------------------- */

static char *renumber_locked(const char *url, const char *text)
{
    int n = 0;
    char **times = segment_times(text, &n);
    Ent *pe = lru_get(&served, url);
    Served *prev = pe ? pe->val : NULL;
    long long first;
    if (!prev) {
        first = sequence_of(text);
    } else {
        first = -1;
        int found = 0;
        for (int i = 0; i < n && !found; i++) {
            if (!times[i]) continue;
            /* the map keeps the last number put for a timestamp */
            for (int j = prev->n - 1; j >= 0; j--)
                if (prev->times[j] && !strcmp(prev->times[j], times[i])) {
                    first = prev->seqs[j] - i;
                    found = 1;
                    break;
                }
        }
        if (first < 0) first = prev->last + 1;   /* nothing in common: right after the last number served */
        if (first < prev->first) {                /* older than what was served: never jump back */
            free_times(times, n);
            return dup(prev->text);
        }
    }
    char *out = replace_seq(text, first);
    Served *s = calloc(1, sizeof *s);
    if (out && s) {
        s->times = times;
        s->n = n;
        s->seqs = calloc((size_t)(n ? n : 1), sizeof *s->seqs);
        for (int i = 0; i < n && s->seqs; i++) s->seqs[i] = first + i;
        s->first = first;
        s->last = n == 0 ? (prev ? prev->last : first - 1) : first + n - 1;
        s->text = dup(out);
        lru_put(&served, url, s);
    } else {
        free_times(times, n);
        free(s);
    }
    return out;   /* NOLINT(clang-analyzer-unix.Malloc) the list has it */
}

char *sl_renumber(const char *url, const char *text)
{
    lock();
    char *r = renumber_locked(url, text);
    unlock();
    return r;
}

/* ---- channel of a master URL ----------------------------------------------------------------------------------- */

static int read_login(const char *p, char *out, size_t n)
{
    size_t k = 0;
    while ((isalnum((unsigned char)p[k]) || p[k] == '_') && k + 1 < n) {
        out[k] = (char)tolower((unsigned char)p[k]);
        k++;
    }
    out[k] = 0;
    return (int)k;
}

int sl_channel_from_url(const char *url, char *out, size_t n)
{
    if (!url || !n) return 0;
    out[0] = 0;
    for (const char *p = url; (p = strstr(p, "/hls")) != NULL; p++) {
        const char *q = p + 4;
        if (!strncmp(q, "-raw", 4)) q += 4;
        if (*q != '/') continue;
        int k = read_login(q + 1, out, n);
        if (k > 0 && !strncmp(q + 1 + k, ".m3u8", 5)) return 1;
    }
    /* The access token in the query: {"channel":"<login>",...}, percent-encoded or not */
    static const char *const keys[] = { "%22channel%22%3A%22", "%22channel%22%3a%22", "\"channel\":\"" };
    for (int i = 0; i < 3; i++) {
        const char *p = strstr(url, keys[i]);
        if (p && read_login(p + strlen(keys[i]), out, n) > 0) return 1;
    }
    out[0] = 0;
    return 0;
}

/* ---- registration ---------------------------------------------------------------------------------------------- */

void sl_register_master(int slot, const char *master_url, const char *master, const char *variant_url)
{
    char ch[64];
    if (!sl_channel_from_url(master_url, ch, sizeof ch)) {
        LOGW(TAG, "no channel in the master URL: slot %d plays its playlists as they are", slot);
        ch[0] = 0;
    }
    SlVariant *v = NULL;
    int n = ch[0] ? sl_parse_master(ch, master, &v) : 0;
    lock();
    for (int i = 0; i < n; i++) {
        SlVariant *c = malloc(sizeof *c);
        if (!c) break;
        *c = v[i];
        v[i].url = NULL;
        lru_put(&variants, c->url, c);
    }
    if (slot >= 0 && slot < 2) {
        free(slot_url[slot]);
        slot_url[slot] = ch[0] && variant_url ? dup(variant_url) : NULL;
    }
    unlock();
    sl_free_variants(v, n);
}

/* ---- alternate tokens ------------------------------------------------------------------------------------------ */

/* The requests of an alternate search end at once when the bridge slot it runs for is asked to end
 * (bridge_cancel_flag): bridge_stop waits for that producer thread, and up to 3 player types x
 * 2 tries x (token + master + media playlist) at 7 s each held a channel change for up to a minute on a hanging net. */
static int aborted(const volatile int *cancel) { return cancel && *cancel; }

static int http_net(const char *url, const char *body, int prio, const volatile int *cancel, char **out)
{
    static const char *const get_h[] = { "User-Agent: ShrugTV", NULL };
    static const char *const post_h[] = { "User-Agent: ShrugTV", "Client-ID: " TW_GQL_CLIENT_ID,
                                          "Content-Type: application/json; charset=utf-8", NULL };
    NetOpts o = { (NetPrio)prio, HTTP_TIMEOUT_MS, body ? post_h : get_h, body, NULL, 0 };
    Buf b;
    memset(&b, 0, sizeof b);
    net_request_cancel(url, &o, cancel, &b);
    int ok = b.status == 200;
    if (ok) *out = dup(b.data ? b.data : "");
    else LOGW(TAG, "HTTP %ld", b.status);
    buf_free(&b);
    return ok && *out;
}

static int http(const char *url, const char *body, int prio, const volatile int *cancel, char **out)
{
    SlHttp fn = http_fn;
    *out = NULL;
    if (aborted(cancel)) return 0;
    int ok = fn ? fn(url, body, prio, out) : http_net(url, body, prio, cancel, out);
    if (ok && aborted(cancel)) {        /* answered, but nobody waits for it any more */
        free(*out);
        *out = NULL;
        return 0;
    }
    return ok;
}

/* URLEncoder.encode: letters, digits and ".-*_" stay, space -> '+', every other byte %XX */
static void url_encode(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '.' || c == '-' || c == '*' || c == '_') out[k++] = (char)c;
        else if (c == ' ') out[k++] = '+';
        else { out[k++] = '%'; out[k++] = hex[c >> 4]; out[k++] = hex[c & 15]; }
    }
    out[k] = 0;
}

static unsigned rnd_state;

static unsigned rnd(void)
{
    if (!rnd_state) rnd_state = (unsigned)now_ms() * 2654435761u + 1u;
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 17;
    rnd_state ^= rnd_state << 5;
    return rnd_state;
}

/* The variants of a fresh master for that player type, cached 5 min; -1 = token or usher failed.
 * *out is malloc'd. */
static int alt_master(const char *ch, const char *type, int refresh, int prio, const volatile int *cancel,
                      SlVariant **out)
{
    char key[96];
    snprintf(key, sizeof key, "%s|%s", ch, type);
    *out = NULL;
    lock();
    Ent *e = lru_get(&alts, key);
    if (!refresh && e && now_ms() - ((Alt *)e->val)->at < MASTER_TTL_MS) {
        Alt *b = e->val;
        SlVariant *v = b->n ? calloc((size_t)b->n, sizeof *v) : NULL;
        int n = 0;
        for (int i = 0; v && i < b->n; i++) {
            v[i] = b->v[i];
            v[i].url = dup(b->v[i].url);
            n++;
        }
        unlock();
        *out = v;
        return n;
    }
    unlock();
    const char *platform = !strcmp(type, "autoplay") ? "android" : "web";
    char body[512];
    snprintf(body, sizeof body,
             "{\"query\":\"query { streamPlaybackAccessToken(channelName: \\\"%s\\\", params: {platform: \\\"%s\\\", "
             "playerBackend: \\\"mediaplayer\\\", playerType: \\\"%s\\\"}) { value signature } }\"}",
             ch, platform, type);
    char *resp = NULL;
    if (!http("https://gql.twitch.tv/gql", body, prio, cancel, &resp)) return -1;
    Sj *root = sj_parse(resp);
    free(resp);
    const Sj *tok = root ? sj_get(sj_get(root, "data"), "streamPlaybackAccessToken") : NULL;
    const char *value = tok ? sj_str_or_null(tok, "value") : NULL;
    const char *sig = tok ? sj_str_or_null(tok, "signature") : NULL;
    if (!value || !sig) {
        LOGW(TAG, "no alternate token %s for %s", type, ch);
        sj_free(root);
        return -1;
    }
    size_t en = strlen(value) * 3 + 1;
    char *enc = malloc(en);
    size_t un = en + strlen(sig) * 3 + 400;
    char *usher = malloc(un);
    if (!enc || !usher) {
        free(enc);
        free(usher);
        sj_free(root);
        return -1;
    }
    url_encode(value, enc, en);
    snprintf(usher, un,
             "https://usher.ttvnw.net/api/channel/hls/%s.m3u8?player=twitchweb&token=%s&sig=%s&allow_source=true"
             "&allow_audio_only=true&playlist_include_framerate=true&type=any&p=%u",
             ch, enc, sig, rnd() % 1000000u);
    sj_free(root);
    free(enc);
    char *mtext = NULL;
    int ok = http(usher, NULL, prio, cancel, &mtext);
    free(usher);
    if (!ok) return -1;
    SlVariant *v = NULL;
    int n = sl_parse_master(ch, mtext, &v);
    free(mtext);
    Alt *b = calloc(1, sizeof *b);
    if (b) {
        b->v = n ? calloc((size_t)n, sizeof *b->v) : NULL;
        for (int i = 0; b->v && i < n; i++) {
            b->v[i] = v[i];
            b->v[i].url = dup(v[i].url);
            b->n++;
        }
        b->at = now_ms();
        lock();
        lru_put(&alts, key, b);
        unlock();
    }
    *out = v;
    return n;
}

/* A media playlist without "stitched" from another player type, or NULL; type = the one that gave it */
static char *find_clean_alt(const SlVariant *wanted, int prio, const volatile int *cancel, char *type_out, size_t tn)
{
    const char *order[4];
    int no = 0;
    char pref[16] = "";
    lock();
    Ent *e = lru_get(&preferred, wanted->channel);
    if (e) snprintf(pref, sizeof pref, "%s", (const char *)e->val);
    unlock();
    if (pref[0]) order[no++] = pref;
    for (int i = 0; i < 3; i++)
        if (strcmp(ALT_TYPES[i], pref)) order[no++] = ALT_TYPES[i];
    for (int t = 0; t < no && !aborted(cancel); t++) {
        for (int attempt = 0; attempt < 2 && !aborted(cancel); attempt++) {
            SlVariant *v = NULL;
            int n = alt_master(wanted->channel, order[t], attempt > 0, prio, cancel, &v);
            if (n < 0) break;
            const SlVariant *match = sl_pick_variant(v, n, wanted);
            if (!match) {
                sl_free_variants(v, n);
                break;
            }
            char *media = NULL;
            int ok = http(match->url, NULL, prio, cancel, &media);
            char video[64];
            snprintf(video, sizeof video, "%s", match->video);
            sl_free_variants(v, n);
            if (!ok) continue;   /* token expired? once more with a fresh master */
            if (!strstr(media, STITCHED)) {
                char *ty = dup(order[t]);
                lock();
                if (ty) lru_put(&preferred, wanted->channel, ty);
                unlock();
                LOGI(TAG, "replacement playlist %s %s for %s", order[t], video, wanted->channel);
                snprintf(type_out, tn, "%s", order[t]);
                return media;
            }
            free(media);
            break;
        }
    }
    return NULL;
}

/* ---- process --------------------------------------------------------------------------------------------------- */

/* Alternate searches running per slot (find_clean_alt, outside the lock); guarded by the lock. While one runs, the
 * slot's playlist is busy, not stale: sl_state_for keeps its breaks however long the search takes. */
static int searching[2];

/* url was loaded now; caller holds the lock */
static void stamp_loaded_locked(const char *url, Uint32 now)
{
    Uint32 *t = malloc(sizeof *t);
    if (t) {
        *t = now;
        lru_put(&loaded, url, t);
    }
}   /* NOLINT(clang-analyzer-unix.Malloc) the list has it */

/* Sections of URLs not loaded for STALE_MS end; caller holds the lock. 1 = a section ended */
static int drop_stale_locked(const char *url)
{
    Uint32 now = now_ms();
    stamp_loaded_locked(url, now);
    int any = 0;
    for (int i = 0; i < sections.n;) {
        const Section *b = sections.e[i].val;
        if (b->slot >= 0 && b->slot < 2 && searching[b->slot]) {   /* the other slot is still searching: not stale */
            i++;
            continue;
        }
        Ent *seen = lru_get(&loaded, sections.e[i].key);
        if (!seen || now - *(Uint32 *)seen->val > STALE_MS) {
            lru_drop_at(&sections, i);
            any = 1;
        } else {
            i++;
        }
    }
    return any;
}

static int prio_of(int slot)
{
    return slot == ps_current_slot() ? NETP_PLAY : NETP_PREFETCH;
}

char *sl_process(int slot, const char *url, const char *text)
{
    if (!url || !text) return NULL;
    if (strstr(text, "#EXT-X-STREAM-INF")) return NULL;   /* a master: the bridge registers it (sl_register_master) */
    lock();
    Ent *ve = lru_get(&variants, url);
    if (!ve) {
        unlock();
        return NULL;                                     /* a recording or another source */
    }
    SlVariant want = *(SlVariant *)ve->val;
    want.url = NULL;
    int chg = drop_stale_locked(url);
    if (!strstr(text, STITCHED)) {
        if (lru_remove(&sections, url)) {
            LOGI(TAG, "stitched section over: %s", want.channel);
            chg = 1;
        }
        char *out = renumber_locked(url, text);
        unlock();
        if (chg) changed();
        return out;
    }
    int counted = slot >= 0 && slot < 2;
    if (counted) searching[slot]++;
    unlock();
    char type[16] = "";
    const volatile int *cancel = bridge_cancel_flag();
    Uint32 t0 = now_ms();
    char *alt = find_clean_alt(&want, prio_of(slot), cancel, type, sizeof type);
    if (aborted(cancel)) {
        /* the slot ends (a channel change, Back): nobody plays this playlist; the section is not changed */
        free(alt);
        lock();
        if (counted) searching[slot]--;
        unlock();
        LOGAI(LA_NET, "alternate search for %s in slot %d stopped after %u ms: the slot ends", want.channel, slot,
              (unsigned)(now_ms() - t0));
        return NULL;
    }
    char label[64];
    if (alt) snprintf(label, sizeof label, "%s (%s)", SL_LABEL_ALT, type);
    else snprintf(label, sizeof label, "%s", SL_LABEL_TRIM);
    char *body = alt ? alt : sl_strip(text);
    lock();
    if (counted) searching[slot]--;
    stamp_loaded_locked(url, now_ms());     /* the 20 s count from the end of the search, not its start */
    Ent *be = lru_get(&sections, url);
    if (!be || strcmp(((Section *)be->val)->label, label)) {
        LOGI(TAG, "%s: %s", label, want.channel);
        chg = 1;
    }
    Section *b = malloc(sizeof *b);
    if (b) {
        snprintf(b->label, sizeof b->label, "%s", label);
        b->slot = slot;
        lru_put(&sections, url, b);
    }
    char *out = body ? renumber_locked(url, body) : NULL;
    unlock();
    free(body);
    if (chg) changed();
    return out;
}

size_t sl_fit(char *text, size_t cap)
{
    if (!cap) return 0;
    size_t len = strlen(text);
    while (len >= cap) {
        /* the first segment: from its first PROGRAM-DATE-TIME / DISCONTINUITY / EXTINF line to the end of its URI */
        char *p = text, *seg = NULL, *end = NULL;
        while (*p) {
            char *e = strchr(p, '\n');
            char *next = e ? e + 1 : p + strlen(p);
            if (!seg && (!strncmp(p, "#EXT-X-PROGRAM-DATE-TIME", 24) || !strncmp(p, "#EXT-X-DISCONTINUITY", 20) ||
                         !strncmp(p, "#EXTINF", 7)))
                seg = p;
            if (*p && *p != '#' && *p != '\n' && *p != '\r') {
                if (!seg) seg = p;
                end = next;
                break;
            }
            p = next;
        }
        if (!seg || !end) return 0;
        memmove(seg, end, strlen(end) + 1);
        size_t mlen;
        long long seq;
        char *m = (char *)find_seq(text, &mlen, &seq);
        if (m) {
            char *r = replace_seq(text, seq + 1);
            if (!r) return 0;
            size_t rn = strlen(r);
            if (rn < len) memcpy(text, r, rn + 1);
            else { free(r); return 0; }
            free(r);
        }
        len = strlen(text);
    }
    return len;
}

size_t sl_playlist_hook(int slot, char *text, size_t len, size_t cap)
{
    char *url = NULL;
    lock();
    if (slot >= 0 && slot < 2 && slot_url[slot]) url = dup(slot_url[slot]);
    unlock();
    if (!url) return len;
    char *out = sl_process(slot, url, text);
    free(url);
    if (!out) return len;
    size_t n = strlen(out);
    if (n >= cap) {
        n = sl_fit(out, cap);
        if (!n) {
            LOGW(TAG, "playlist of %zu bytes does not fit %zu, left as it was", strlen(out), cap);
            free(out);
            return len;
        }
    }
    memcpy(text, out, n + 1);
    free(out);
    return n;
}

int sl_state_for(int slot)
{
    int st = SL_STATE_NONE;
    lock();
    Uint32 now = now_ms();                  /* inside the lock: a stamp of the bridge is never newer than now */
    int busy = slot >= 0 && slot < 2 && searching[slot] > 0;
    for (int i = 0; i < sections.n; i++) {
        const Section *b = sections.e[i].val;
        if (b->slot != slot) continue;
        /* Not loaded for STALE_MS: the section no longer counts, even before the next playlist drops it. Otherwise a
         * slot whose playlists stop answering would hold the stall watch for good (it only drops in sl_process). A
         * search for an alternate source in progress counts as loading (it may take longer than STALE_MS). */
        const Ent *seen = lru_find(&loaded, sections.e[i].key);
        if (!busy && (!seen || now - *(const Uint32 *)seen->val > STALE_MS)) continue;
        if (!strncmp(b->label, SL_LABEL_ALT, strlen(SL_LABEL_ALT))) {
            st = SL_STATE_ALT;
            break;
        }
        st = SL_STATE_TRIM;
    }
    unlock();
    return st;
}

void sl_clear_sections(void)
{
    lock();
    lru_clear(&sections);
    unlock();
}

int sl_sections(void)
{
    lock();
    int n = sections.n;
    unlock();
    return n;
}

void sl__reset(void)
{
    lock();
    lru_clear(&variants);
    lru_clear(&alts);
    lru_clear(&preferred);
    lru_clear(&served);
    lru_clear(&sections);
    lru_clear(&loaded);
    for (int i = 0; i < 2; i++) {
        free(slot_url[i]);
        slot_url[i] = NULL;
    }
    unlock();
}

/* ---- the player: state and stall watch (main thread) ----------------------------------------------------------- */

static struct {
    int listening;            /* a player is open */
    int state;                /* SL_STATE_* of the slot that plays */
    char login[64];           /* the channel of the item that plays */
} ui;

static SDL_atomic_t posted;

static void set_state(int s)
{
    if (s == ui.state) return;
    ui.state = s;
}

static int update_state(void)
{
    if (!ui.listening) return 0;
    int s = sl_state_for(ps_current_slot());
    if (s == ui.state) return 0;
    set_state(s);
    return 1;
}

static void reeval(void *ud)
{
    (void)ud;
    SDL_AtomicSet(&posted, 0);
    update_state();
}

/* any thread (bridge): the main thread looks again */
static void post_change(void)
{
    if (SDL_AtomicCAS(&posted, 0, 1)) app_post(reeval, NULL);
}

/* The state goes without a hub event (the player closes or starts anew) */
static void drop_state_silently(void)
{
    if (!ui.state) return;
    ui.state = SL_STATE_NONE;
}

static int sl_holds(void) { return ui.state != SL_STATE_NONE; }

static int ext_tick(Uint32 now)
{
    (void)now;
    return update_state();
}

static void ext_event(int pev, const Item *it)
{
    if (pev == PEV_OPENED) {
        sl_clear_sections();                     /* a new player starts without a section */
        drop_state_silently();
        ui.listening = 1;
        snprintf(ui.login, sizeof ui.login, "%s", it ? it->login : "");
    } else if (pev == PEV_ITEM_CHANGED) {
        /* another channel ends the old one's section at once, a reload of the same channel keeps it */
        const char *login = it ? it->login : "";
        if (strcmp(ui.login, login)) {
            sl_clear_sections();
            set_state(SL_STATE_NONE);            /* while ui.login still names the old channel */
        }
        snprintf(ui.login, sizeof ui.login, "%s", login);
    } else if (pev == PEV_CLOSED) {
        sl_clear_sections();
        ui.listening = 0;
        drop_state_silently();
        ui.login[0] = 0;
    }
}

static const PlayerExt seamless_ext = {
    .name = "seamless",
    .order = 60,                                 /* after the live card (50) */
    .tick = ext_tick,
    .event = ext_event,
};

REGISTER_INIT(seamless_init, INIT_SERVICES + 62);
int seamless_init(void)
{
    sl__set_on_change(post_change);
    bridge_set_master_hook(sl_register_master);
    bridge_set_playlist_hook(sl_playlist_hook);
    ps_set_hold(sl_holds);
    player_register_ext(&seamless_ext);
    return 0;
}
