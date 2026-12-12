/*
 * Chat of recordings and clips (P28, chat-19, chat-20): VodChatClient.kt, VodChatPacer.kt, VodChatController.kt and
 * ClipSource.kt (chat.md 2.8, 2.10, 4.4).
 *
 *  - Pages of comments by offset: GQL VideoCommentsByOffsetOrCursor (persisted query, anonymous, 3 s), one request at a
 *    time; a page covers about 10 s before to 50 s after its offset (cursor paging needs an integrity token).
 *  - The pacer (pure, test_vodchat.c): reset on the first tick or a jump (back > 2 s, forward > 6 s) - pending, seen
 *    ids and the fetch mark go and the panel is cleared; drop pending older than position - 15 s; hand out what the
 *    position passed, in offset order; ask for the next page when less than 20 s lie ahead and the last request is
 *    3 s old. Late answers far behind the position are ignored; ids seen are ignored.
 *  - Once a second while the chat is shown (VodChatController.tick); hidden = no release, no fetch.
 *  - A clip: its recording from the item (vod_id, offset_s) or ClipSource (anonymous GQL clip(slug)); no recording =
 *    no chat, the panel goes away and the picture keeps the full width (chatpanel.c).
 *  - Comment -> ChatMsg: display name ("Error" for null), colour, badges as Android's booleans (drawn in its fixed
 *    fallback order by chatview.c), Twitch emotes from the fragments, the offset in sent_ms (s * 1000, -1000 = none).
 *    Sub and gift comments (by text, VodChatClient.isSubscriptionNotice) become notices.
 *    Deviation: Android gives such notices offset 0, so the pacer drops them as stale after the first 15 s of a
 *    recording (chat.md 2.8 calls it a quirk not to copy); here they keep their offset and show at their moment (and
 *    still fall under the "sub messages" / "gifted subs" filters).
 *
 * Interface below (see chatlayout.c's head for the DECLS scheme).
 */
#ifndef VODCHAT_DECLS
#define VODCHAT_DECLS

#include "chat.h"

#include <stddef.h>

#define VODCHAT_STALE_S 15
#define VODCHAT_LOOKAHEAD_S 20
#define VODCHAT_MIN_REQUEST_GAP_MS 3000

typedef struct {
    ChatMsg m;
    double offset;          /* contentOffsetSeconds, -1 when null */
} VodMsg;

typedef struct {
    VodMsg *v;              /* pending, sorted by offset */
    int n, cap;
    unsigned long long *seen;   /* hashes of the ids seen (open addressing, 0 = empty) */
    int seen_n, seen_cap;
    long long fetched_until;    /* -1 = nothing fetched */
    double last_pos;            /* -1 = no tick yet */
    long long last_req;         /* -1 = nothing requested yet */
} VodPacer;

typedef struct {
    int reset;              /* clear the panel first */
    int ndue;               /* messages written to due[] */
    long long fetch;        /* offset to request, -1 = none */
} VodStep;

void vp_init(VodPacer *p);
void vp_free(VodPacer *p);
void vp_clear(VodPacer *p);                                   /* VodChatPacer.clear */
void vp_on_message(VodPacer *p, const VodMsg *m);              /* onMessage */
/* tick(position): due messages go to due[0..max) in offset order (more than max: the oldest are dropped) */
VodStep vp_tick(VodPacer *p, double position, long long now_ms, VodMsg *due, int max);

/* A page of VideoCommentsByOffsetOrCursor -> messages (malloc'ed array, caller frees); returns the count, -1 when the
 * answer is no JSON. Pure. */
int vodchat_parse_page(const char *json, VodMsg **out);
/* ClipSource.parse: 1 and the recording id and offset when the clip has a recording, 0 when not, -1 bad answer */
int vodchat_parse_clip(const char *json, long long *video_id, double *offset_s);
/* The GQL body of a page request */
void vodchat_page_body(long long video_id, long long offset_s, char *out, size_t n);

/* ---- the running chat (main thread; chatpanel.c) ---- */
/* Starts the chat of a recording from base seconds (a clip's offset into it). A clip without a known recording is
 * looked up first; *state tells chatpanel.c when there is none. */
enum { VODCHAT_OFF, VODCHAT_RESOLVING, VODCHAT_RUNNING, VODCHAT_UNAVAILABLE };
void vodchat_start(long long video_id, double base, const char *clip_slug);
void vodchat_stop(void);
int  vodchat_state(void);
/* Once a second while shown: position ms of the player -> due messages; returns VodStep (reset/ndue) */
VodStep vodchat_tick(long position_ms, VodMsg *due, int max);
/* For VodChatController.runsFor: the same recording and zero point already running */
int  vodchat_runs_for(long long video_id, double base);
long long vodchat_video_id(void);

#endif

#ifndef VODCHAT_DECLS_ONLY

#include "chatcolor.h"
#include "sj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- pacer ---- */

void vp_init(VodPacer *p)
{
    memset(p, 0, sizeof *p);
    p->fetched_until = -1;
    p->last_pos = -1;
    p->last_req = -1;
}

void vp_free(VodPacer *p)
{
    free(p->v);
    free(p->seen);
    vp_init(p);
}

static void clear_state(VodPacer *p)
{
    p->n = 0;
    if (p->seen) memset(p->seen, 0, sizeof *p->seen * (size_t)p->seen_cap);
    p->seen_n = 0;
    p->fetched_until = -1;
}

void vp_clear(VodPacer *p)
{
    clear_state(p);
    p->last_pos = -1;
    p->last_req = -1;
}

static unsigned long long id_hash(const char *s)
{
    unsigned long long h = 1469598103934665603ULL;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return h ? h : 1;
}

/* HashSet.add: 1 when it was new */
static int seen_add(VodPacer *p, const char *id)
{
    if (p->seen_n * 2 >= p->seen_cap) {
        int cap = p->seen_cap ? p->seen_cap * 2 : 256;
        unsigned long long *t = calloc((size_t)cap, sizeof *t);
        if (!t) return 1;
        for (int i = 0; i < p->seen_cap; i++)
            if (p->seen[i]) {
                int j = (int)(p->seen[i] % (unsigned)cap);
                while (t[j]) j = (j + 1) % cap;
                t[j] = p->seen[i];
            }
        free(p->seen);
        p->seen = t;
        p->seen_cap = cap;
    }
    unsigned long long h = id_hash(id);
    int j = (int)(h % (unsigned)p->seen_cap);
    while (p->seen[j]) {
        if (p->seen[j] == h) return 0;
        j = (j + 1) % p->seen_cap;
    }
    p->seen[j] = h;
    p->seen_n++;
    return 1;
}

void vp_on_message(VodPacer *p, const VodMsg *m)
{
    if (p->last_pos >= 0 && m->offset < p->last_pos - VODCHAT_STALE_S) return;
    /* Kotlin: messageId != null && !seen.add(id); a null id became "" in the client, which is a real id here too */
    if (!seen_add(p, m->m.id)) return;
    long long off = (long long)m->offset;
    if (off > p->fetched_until) p->fetched_until = off;
    if (p->n == p->cap) {
        int cap = p->cap ? p->cap * 2 : 64;
        VodMsg *v = realloc(p->v, sizeof *v * (size_t)cap);
        if (!v) return;
        p->v = v;
        p->cap = cap;
    }
    int at = p->n;
    for (int i = 0; i < p->n; i++)
        if (p->v[i].offset > m->offset) { at = i; break; }
    memmove(&p->v[at + 1], &p->v[at], sizeof *p->v * (size_t)(p->n - at));
    p->v[at] = *m;
    p->n++;
}

VodStep vp_tick(VodPacer *p, double position, long long now_ms, VodMsg *due, int max)
{
    VodStep s;
    s.reset = p->last_pos < 0 || position < p->last_pos - 2 || position > p->last_pos + 6;
    s.ndue = 0;
    s.fetch = -1;
    if (s.reset) clear_state(p);
    p->last_pos = position;
    int drop = 0;
    while (drop < p->n && p->v[drop].offset < position - VODCHAT_STALE_S) drop++;
    int take = drop;
    while (take < p->n && p->v[take].offset <= position) take++;
    int first = take - max > drop ? take - max : drop;
    for (int i = first; i < take; i++) due[s.ndue++] = p->v[i];
    memmove(p->v, p->v + take, sizeof *p->v * (size_t)(p->n - take));
    p->n -= take;
    double ahead = p->n ? p->v[p->n - 1].offset : -1.0;
    if (ahead < position + VODCHAT_LOOKAHEAD_S &&
        (p->last_req < 0 || now_ms - p->last_req >= VODCHAT_MIN_REQUEST_GAP_MS)) {
        p->last_req = now_ms;
        s.fetch = p->fetched_until >= 0 ? p->fetched_until + 1 : (long long)position;
    }
    return s;
}

/* ---- parsing ---- */

void vodchat_page_body(long long video_id, long long offset_s, char *out, size_t n)
{
    snprintf(out, n,
             "{\"operationName\":\"VideoCommentsByOffsetOrCursor\",\"variables\":{\"videoID\":\"%lld\","
             "\"contentOffsetSeconds\":%lld},\"extensions\":{\"persistedQuery\":{\"version\":1,\"sha256Hash\":"
             "\"b70a3591ff0f4e0313d126c6a1502d79a1c02baebb288227c582044aa76adf6a\"}}}",
             video_id, offset_s);
}

static void copy_str(char *dst, size_t n, const char *s)
{
    if (!s) s = "";
    size_t k = strlen(s);
    if (k >= n) {
        k = n - 1;
        while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;   /* cut at a character boundary */
    }
    memcpy(dst, s, k);
    dst[k] = 0;
}

static int contains(const char *hay, const char *a, const char *b)
{
    char pat[160];
    snprintf(pat, sizeof pat, "%s%s", a, b);
    return strstr(hay, pat) != NULL;
}

static int parse_node(const Sj *node, VodMsg *out)
{
    const Sj *commenter = sj_get(node, "commenter");
    const Sj *message = sj_get(node, "message");
    if (!commenter || sj_is_null(node, "commenter") || !message || sj_is_null(node, "message")) return 0;
    memset(out, 0, sizeof *out);
    ChatMsg *m = &out->m;
    const char *id = sj_str_or_null(node, "id");
    copy_str(m->id, sizeof m->id, id ? id : "");
    out->offset = sj_is_null(node, "contentOffsetSeconds") || !sj_has(node, "contentOffsetSeconds")
                      ? -1.0 : (double)sj_ll(node, "contentOffsetSeconds", -1);
    const char *dn = sj_str_or_null(commenter, "displayName");
    copy_str(m->name, sizeof m->name, dn ? dn : "Error");
    /* text and Twitch emotes from the fragments */
    const Sj *frags = sj_get(message, "fragments");
    size_t len = 0;
    for (int i = 0; frags && i < sj_len(frags); i++) {
        const Sj *f = sj_at(frags, i);
        const char *t = sj_str(f, "text");
        size_t k = strlen(t);
        if (len + k >= sizeof m->text) break;
        memcpy(m->text + len, t, k);
        const Sj *e = sj_get(f, "emote");
        if (e && !sj_is_null(f, "emote") && m->nfrags < CHAT_MAX_FRAGS && k > 0) {
            const char *eid = sj_str(e, "id");
            /* "<emote id>;<from>;<to>" (EmoteManager.parseVodEmotes); a bare id is taken as it is */
            char idb[64];
            copy_str(idb, sizeof idb, eid);
            char *semi = strchr(idb, ';');
            if (semi) *semi = 0;
            if (idb[0]) {
                ChatFrag *cf = &m->frags[m->nfrags++];
                cf->start = (int)len;
                cf->len = (int)k;
                copy_str(cf->emote, sizeof cf->emote, idb);
            }
        }
        len += k;
    }
    m->text[len] = 0;
    /* badges as Android's booleans */
    const Sj *badges = sj_get(message, "userBadges");
    for (int i = 0; badges && i < sj_len(badges); i++) {
        const Sj *b = sj_at(badges, i);
        const char *set = sj_str_or_null(b, "setID");
        if (!set) continue;
        const char *ver = sj_str_or_null(b, "version");
        if (!strcmp(set, "subscriber")) {
            m->flags |= CHAT_SUBSCRIBER;
            if (m->nbadges < CHAT_MAX_BADGES) {
                ChatBadge *cb = &m->badges[m->nbadges++];
                copy_str(cb->set, sizeof cb->set, "subscriber");
                copy_str(cb->version, sizeof cb->version, ver ? ver : "");
            }
        } else if (!strcmp(set, "moderator")) m->flags |= CHAT_MOD;
        else if (!strcmp(set, "partner")) m->flags |= CHAT_PARTNER;
        else if (!strcmp(set, "vip")) m->flags |= CHAT_VIP;
        else if (!strcmp(set, "broadcaster")) m->flags |= CHAT_BROADCASTER;
        else if (!strcmp(set, "premium")) m->flags |= CHAT_PRIME;
    }
    const char *col = sj_str_or_null(message, "userColor");
    copy_str(m->color_tag, sizeof m->color_tag, col ? col : "");
    unsigned rgb;
    m->color = chat_parse_color(m->color_tag, &rgb) ? rgb : chat_fallback_color(m->name);
    m->sent_ms = (long long)(out->offset * 1000.0);
    /* sub and gift comments become notices (VodChatClient: gift test first) */
    int gift = strstr(m->text, " gifted a Tier ") && strstr(m->text, " sub to ");
    int sub = contains(m->text, m->name, " subscribed with Prime. They've subscribed for ") ||
              contains(m->text, m->name, " subscribed at Tier 1. They've subscribed for");
    if (gift || sub) {
        char name[64];
        copy_str(name, sizeof name, m->name);
        char text[1024];
        copy_str(text, sizeof text, m->text);
        long long sent = m->sent_ms;
        char idk[40];
        copy_str(idk, sizeof idk, m->id);
        memset(m, 0, sizeof *m);
        copy_str(m->id, sizeof m->id, idk);
        copy_str(m->name, sizeof m->name, name);
        copy_str(m->system, sizeof m->system, text);   /* the notice text is the comment (no user text) */
        m->flags = CHAT_NOTICE;
        m->notice_type = gift ? CHAT_SUB_GIFT : CHAT_SUB_NORMAL;
        m->sent_ms = sent;
    }
    return 1;
}

static int parse_page_root(const Sj *root, VodMsg **out)
{
    *out = NULL;
    const Sj *edges = sj_get(sj_get(sj_get(sj_get(root, "data"), "video"), "comments"), "edges");
    int n = edges ? sj_len(edges) : 0, k = 0;
    VodMsg *v = n ? calloc((size_t)n, sizeof *v) : NULL;
    for (int i = 0; v && i < n; i++) {
        const Sj *node = sj_get(sj_at(edges, i), "node");
        if (node && parse_node(node, &v[k])) k++;
    }
    if (!k) { free(v); v = NULL; }
    *out = v;
    return k;
}

int vodchat_parse_page(const char *json, VodMsg **out)
{
    *out = NULL;
    Sj *root = sj_parse(json);
    if (!root) return -1;
    int n = parse_page_root(root, out);
    sj_free(root);
    return n;
}

static int parse_clip_root(const Sj *root, long long *video_id, double *offset_s)
{
    const Sj *clip = sj_get(sj_get(root, "data"), "clip");
    int r = -1;
    if (clip && !sj_is_null(sj_get(root, "data"), "clip")) {
        const Sj *video = sj_get(clip, "video");
        long long id = video && !sj_is_null(clip, "video") ? sj_ll(video, "id", 0) : 0;
        int has_offset = sj_has(clip, "videoOffsetSeconds") && !sj_is_null(clip, "videoOffsetSeconds");
        *video_id = id;
        *offset_s = has_offset ? sj_dbl(clip, "videoOffsetSeconds", 0) : 0;
        r = id > 0 && has_offset ? 1 : 0;
    }
    return r;
}

int vodchat_parse_clip(const char *json, long long *video_id, double *offset_s)
{
    Sj *root = sj_parse(json);
    if (!root) return -1;
    int r = parse_clip_root(root, video_id, offset_s);
    sj_free(root);
    return r;
}

/* ---- the running chat ---- */

#ifndef VODCHAT_PURE
#include "app.h"
#include "clock.h"
#include "jobs.h"
#include "log.h"
#include "tapi.h"

#define VOD_GROUP_BASE 0xC2800000u

static struct {
    int state;
    long long video_id;
    double base;
    char slug[128];         /* a clip slug (ITEM_ID_MAX) */
    VodPacer pacer;
    unsigned gen;
    int fetching;
    unsigned group;
} V;

typedef struct {
    unsigned gen;
    long long video_id, offset;
    char slug[128];         /* a clip slug (ITEM_ID_MAX) */
    int kind;               /* 0 page, 1 clip lookup */
    VodMsg *msgs;
    int n;
    double clip_offset;
    int clip_result;
} VodJob;

static void job_run(void *ud)
{
    VodJob *j = ud;
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    o.timeout_ms = 3000;
    o.no_auth = 1;
    char body[512];
    if (j->kind == 0) {
        vodchat_page_body(j->video_id, j->offset, body, sizeof body);
    } else {
        char clean[64];
        int k = 0;
        for (const char *s = j->slug; *s && k < (int)sizeof clean - 1; s++)
            if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-' ||
                *s == '_')
                clean[k++] = *s;
        clean[k] = 0;
        snprintf(body, sizeof body,
                 "{\"query\":\"{ clip(slug: \\\"%s\\\") { title videoOffsetSeconds video { id } broadcaster { id "
                 "login displayName } } }\"}", clean);
    }
    Sj *root = NULL;
    int st = tapi_gql(&o, body, &root);
    if (st >= 200 && st < 300 && root) {
        if (j->kind == 0) j->n = parse_page_root(root, &j->msgs);
        else j->clip_result = parse_clip_root(root, &j->video_id, &j->clip_offset);
    } else if (j->kind == 1) {
        j->clip_result = -1;
    }
    sj_free(root);
}

static void job_done(void *ud, int dropped)
{
    VodJob *j = ud;
    if (!dropped && j->gen == V.gen) {
        if (j->kind == 0) {
            V.fetching = 0;
            for (int i = 0; i < j->n; i++) vp_on_message(&V.pacer, &j->msgs[i]);
        } else if (j->clip_result == 1) {
            V.video_id = j->video_id;
            V.base = j->clip_offset;
            V.state = VODCHAT_RUNNING;
            app_dirty();
        } else {
            LOGI("chat", "clip %s has no recording: no chat", j->slug);
            V.state = VODCHAT_UNAVAILABLE;
            app_dirty();
        }
    }
    free(j->msgs);
    free(j);
}

void vodchat_start(long long video_id, double base, const char *clip_slug)
{
    vodchat_stop();
    V.gen++;
    V.group = VOD_GROUP_BASE + (V.gen & 0xFFFF);
    vp_init(&V.pacer);
    V.video_id = video_id;
    V.base = base;
    snprintf(V.slug, sizeof V.slug, "%s", clip_slug ? clip_slug : "");
    if (video_id > 0) {
        V.state = VODCHAT_RUNNING;
    } else if (V.slug[0]) {
        V.state = VODCHAT_RESOLVING;
        VodJob *j = calloc(1, sizeof *j);
        if (!j) { V.state = VODCHAT_UNAVAILABLE; return; }
        j->gen = V.gen;
        j->kind = 1;
        snprintf(j->slug, sizeof j->slug, "%s", V.slug);
        jobs_submit(JP_BACKGROUND, V.group, NULL, job_run, job_done, j);
    } else {
        V.state = VODCHAT_UNAVAILABLE;
    }
}

void vodchat_stop(void)
{
    if (V.state != VODCHAT_OFF) jobs_drop_group(V.group);
    vp_free(&V.pacer);
    V.state = VODCHAT_OFF;
    V.video_id = 0;
    V.base = 0;
    V.fetching = 0;
    V.gen++;
}

int vodchat_state(void) { return V.state; }
long long vodchat_video_id(void) { return V.video_id; }

int vodchat_runs_for(long long video_id, double base)
{
    return V.state == VODCHAT_RUNNING && V.video_id == video_id && V.base == base;
}

VodStep vodchat_tick(long position_ms, VodMsg *due, int max)
{
    VodStep s = { 0, 0, -1 };
    if (V.state != VODCHAT_RUNNING || position_ms < 0) return s;
    s = vp_tick(&V.pacer, V.base + (double)position_ms / 1000.0, (long long)now_ms(), due, max);
    if (s.fetch >= 0 && !V.fetching) {
        VodJob *j = calloc(1, sizeof *j);
        if (j) {
            j->gen = V.gen;
            j->kind = 0;
            j->video_id = V.video_id;
            j->offset = s.fetch;
            V.fetching = 1;
            jobs_submit(JP_BACKGROUND, V.group, NULL, job_run, job_done, j);
        }
    }
    return s;
}
#endif /* VODCHAT_PURE */

#endif
