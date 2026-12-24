/*
 * Chat mirror for the phone's chat tab (P30; companion.md 5.1 "chat", companion-11, chat-28; Android
 * companion/ChatMirror.kt and CompanionServer.PhoneSocket chatSubscribed/pushChat).
 *
 * WS {"t":"chat","on":true|false} (Gson asBoolean of a primitive; another type is ignored like Android's caught
 * exception) subscribes a socket; subscribing again sends the whole backlog anew (lastSentLine = -1). Every 500 ms
 * each subscribed socket gets {"t":"chat","d":{"lines":[...]}} with the lines it has not seen, and
 * {"id":n,"d":true,"upd":true} for an already sent line that was deleted since.
 *
 * Line (ChatMirror.line): id, n, c, x, d, no, hl, r?, e, b?, l?, an?, me? in that order; e always present.
 *  - id: a number per message, counting up for the whole process (Android counts per player from 0; the page
 *    dedups by id, so restarting at 0 on the next channel would hide its first lines).
 *  - c: chat_readable of the message colour (the tag, else ChatColors.fallback of the name), "#RRGGBB" upper case.
 *  - x: the text; for a notice the system message and the user's text joined as on the TV (chatlines.c).
 *  - e: [start, end, url] with UTF-16 indices into x, end inclusive: every emote emotes_place finds (personal,
 *    channel and global 7TV/BTTV/FFZ of the switched-on providers, then Twitch's own), emotes without a picture
 *    skipped.
 *  - b: at most the first 6 badges whose picture is known and https; l: the chatter's login.
 *  - an: an announcement, a notice shown with its author; me: a "/me".
 * Source: the chat ring of chat.h (what the TV's chat shows, deletions applied, at most 200 lines). Android mirrors
 * the chat view's list, which also drops filtered lines and waits for the chat delay; until the chat panel (P28)
 * offers its list, the mirror shows the unfiltered ring (P30.md).
 * Everything runs on the main thread: the WS handlers post to it; one app_every(500) timer exists only while a phone
 * is subscribed, and a tick without a chat change and without a new subscriber costs a counter compare.
 */
#include "app.h"
#include "chat.h"
#include "chatcolor.h"
#include "emotes.h"
#include "httpd.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SUBS 16
#define MAX_PLACES 64

/* ---- the line (pure, test_chatmirror) ---- */

typedef int (*BadgeUrlFn)(const char *set, const char *version, char *out, size_t n);

/* ChatMsg text as the chat shows it; *shift = bytes in front of m->text (emote offsets move by it) */
void cm_text(const ChatMsg *m, char *out, size_t n, int *shift)
{
    *shift = 0;
    int has_text = 0;
    for (const char *p = m->text; *p; p++)
        if ((unsigned char)*p > ' ') { has_text = 1; break; }
    if ((m->flags & CHAT_NOTICE) && m->system[0]) {
        if (has_text) {
            int k = snprintf(out, n, "%s ", m->system);
            if (k < 0 || (size_t)k >= n) { snprintf(out, n, "%s", m->system); return; }
            *shift = k;
            snprintf(out + k, n - (size_t)k, "%s", m->text);
        } else {
            snprintf(out, n, "%s", m->system);
            *shift = -1;          /* the user's text is not shown: no emotes */
        }
        return;
    }
    snprintf(out, n, "%s", m->text);
}

void cm_line_json(JsonW *w, long long id, const ChatMsg *m, const EmotePlace *pl, int npl, BadgeUrlFn badge)
{
    char x[1400], hex[8];
    int shift = 0;
    cm_text(m, x, sizeof x, &shift);
    snprintf(hex, sizeof hex, "#%06X", chat_readable(m->color) & 0xFFFFFFu);
    jw_obj(w);
    jw_kint(w, "id", id);
    jw_kstr(w, "n", m->name);
    jw_kstr(w, "c", hex);
    jw_kstr(w, "x", x);
    jw_kbool(w, "d", (m->flags & CHAT_DELETED) != 0);
    jw_kbool(w, "no", (m->flags & CHAT_NOTICE) != 0);
    jw_kbool(w, "hl", (m->flags & CHAT_HIGHLIGHTED) != 0);
    if (m->reply_id[0] || m->reply_name[0]) {
        char body[256], r[400];
        snprintf(body, sizeof body, "%s", m->reply_body);
        utf8_truncate_u16(body, 60);
        snprintf(r, sizeof r, "@%s: %s", m->reply_name[0] ? m->reply_name : m->reply_login, body);
        jw_kstr(w, "r", r);
    }
    jw_key(w, "e");
    jw_arr(w);
    if (shift >= 0) {
        for (int i = 0; i < npl; i++) {
            if (!pl[i].e.url[0] || pl[i].len <= 0) continue;
            int b0 = pl[i].start + shift, b1 = b0 + pl[i].len;
            if (b0 < 0 || (size_t)b1 > strlen(x)) continue;
            int s16 = utf16_index_of_utf8(x, b0), e16 = utf16_index_of_utf8(x, b1) - 1;
            jw_arr(w);
            jw_int(w, s16);
            jw_int(w, e16);
            jw_str(w, pl[i].e.url);
            jw_end(w);
        }
    }
    jw_end(w);
    int nb = 0;
    char urls[6][320];
    for (int i = 0; badge && i < m->nbadges && i < 6; i++) {
        if (!badge(m->badges[i].set, m->badges[i].version, urls[nb], sizeof urls[nb])) continue;
        if (strncmp(urls[nb], "https://", 8)) continue;
        nb++;
    }
    if (nb) {
        jw_key(w, "b");
        jw_arr(w);
        for (int i = 0; i < nb; i++) jw_str(w, urls[i]);
        jw_end(w);
    }
    if (m->user[0]) jw_kstr(w, "l", m->user);
    if (m->announcement) jw_kbool(w, "an", 1);
    if (m->flags & CHAT_ACTION) jw_kbool(w, "me", 1);
    jw_end(w);
}

/* ---- ids of the messages (main thread) ---- */

typedef struct { char key[64]; long long seq; } IdEnt;
static IdEnt *ids;
static int n_ids;
static long long next_seq;

static void key_of(const ChatMsg *m, char out[64])
{
    if (m->id[0]) { snprintf(out, 64, "%s", m->id); return; }
    /* a line without a message id (rare history lines): its time, user and text */
    snprintf(out, 64, "~%lld/%.24s/%08x", m->sent_ms, m->user, (unsigned)java_string_hash(m->text));
}

/* assigns every message of the ring its number; keeps only the keys still in the ring */
static void number(const ChatMsg *msgs, int n, long long *seq_out)
{
    IdEnt *nw = calloc((size_t)(n > 0 ? n : 1), sizeof *nw);
    if (!nw) { for (int i = 0; i < n; i++) seq_out[i] = next_seq++; return; }
    int start = 0;
    for (int i = 0; i < n; i++) {
        char k[64];
        key_of(&msgs[i], k);
        long long s = -1;
        /* the ring keeps its order: search from where the last hit was, then wrap */
        for (int c = 0; c < n_ids; c++) {
            int j = (start + c) % n_ids;
            if (!strcmp(ids[j].key, k)) { s = ids[j].seq; start = j + 1; break; }
        }
        if (s < 0) s = next_seq++;
        memcpy(nw[i].key, k, sizeof k);
        nw[i].seq = s;
        seq_out[i] = s;
    }
    free(ids);
    ids = nw;
    n_ids = n;
}

/* ---- subscribers (main thread) ---- */

typedef struct {
    unsigned ws;
    long long last_sent;
    long long *deleted;           /* ids already sent as deleted */
    int n_deleted, cap_deleted;
    int fresh;                    /* subscribed since the last tick */
} Sub;

static Sub subs[MAX_SUBS];
static int n_subs;
static AppTimer timer;
static unsigned last_changes;
static ChatMsg *ring;
static long long *seqs;
static EmotePlace *places;

static int sub_find(unsigned ws)
{
    for (int i = 0; i < n_subs; i++)
        if (subs[i].ws == ws) return i;
    return -1;
}

static void sub_remove(int i)
{
    free(subs[i].deleted);
    subs[i] = subs[--n_subs];
    if (!n_subs && timer) { app_timer_cancel(timer); timer = 0; }
}

static int deleted_add(Sub *s, long long id)
{
    for (int i = 0; i < s->n_deleted; i++)
        if (s->deleted[i] == id) return 0;
    if (s->n_deleted == s->cap_deleted) {
        int cap = s->cap_deleted ? s->cap_deleted * 2 : 32;
        long long *v = realloc(s->deleted, (size_t)cap * sizeof *v);
        if (!v) return 1;
        s->deleted = v;
        s->cap_deleted = cap;
    }
    s->deleted[s->n_deleted++] = id;
    return 1;
}

static int unit_providers(void)
{
    unsigned p = 0;
    if (pref_bool(PREF_pref_chat_emotes_7tv)) p |= EMOTES_MASK(EMOTES_7TV);
    if (pref_bool(PREF_pref_chat_emotes_bttv)) p |= EMOTES_MASK(EMOTES_BTTV);
    if (pref_bool(PREF_pref_chat_emotes_ffz)) p |= EMOTES_MASK(EMOTES_FFZ);
    return (int)p;
}

static void line_for(JsonW *w, int i)
{
    const ChatMsg *m = &ring[i];
    int np = emotes_place(m, (unsigned)unit_providers(), 0, places, MAX_PLACES);
    for (int k = 0; k < np; k++)
        if (places[k].e.provider == EMOTES_TWITCH && places[k].e.id[0])
            emote_twitch_url(places[k].e.id, 0, places[k].e.url, sizeof places[k].e.url);
    cm_line_json(w, seqs[i], m, places, np, emotes_badge_url);
}

static void tick(void *ud)
{
    (void)ud;
    if (!n_subs) return;
    unsigned ver = chat_changes();
    int any_fresh = 0;
    for (int i = 0; i < n_subs; i++) any_fresh |= subs[i].fresh;
    if (ver == last_changes && !any_fresh) return;
    last_changes = ver;
    if (!ring) ring = malloc(CHAT_MAX_MSGS * sizeof *ring);
    if (!seqs) seqs = malloc(CHAT_MAX_MSGS * sizeof *seqs);
    if (!places) places = malloc(MAX_PLACES * sizeof *places);
    if (!ring || !seqs || !places) return;
    char ch[32];
    chat_channel(ch);
    int n = ch[0] ? chat_snapshot(ring, CHAT_MAX_MSGS, NULL) : 0;
    number(ring, n, seqs);
    for (int s = 0; s < n_subs; s++) {
        Sub *sb = &subs[s];
        sb->fresh = 0;
        JsonW w;
        jw_init(&w, 0);
        jw_obj(&w);
        jw_key(&w, "lines");
        jw_arr(&w);
        int out = 0;
        for (int i = 0; i < n; i++) {
            long long id = seqs[i];
            int del = (ring[i].flags & CHAT_DELETED) != 0;
            if (id > sb->last_sent) {
                line_for(&w, i);
                if (del) deleted_add(sb, id);
                out++;
            } else if (del && deleted_add(sb, id)) {
                jw_obj(&w);
                jw_kint(&w, "id", id);
                jw_kbool(&w, "d", 1);
                jw_kbool(&w, "upd", 1);
                jw_end(&w);
                out++;
            }
        }
        jw_end(&w);
        jw_end(&w);
        if (n && seqs[n - 1] > sb->last_sent) sb->last_sent = seqs[n - 1];
        if (out && ws_send_to(sb->ws, "chat", jw_cstr(&w)) < 0) {
            jw_free(&w);
            sub_remove(s--);
            continue;
        }
        jw_free(&w);
    }
}

typedef struct { unsigned ws; int on; } SubMsg;

static void sub_main(void *ud)
{
    SubMsg *m = ud;
    int i = sub_find(m->ws);
    if (m->on < 0) {                                   /* socket closed */
        if (i >= 0) sub_remove(i);
    } else if (!m->on) {
        if (i >= 0) sub_remove(i);
    } else {
        if (i < 0 && n_subs < MAX_SUBS) { i = n_subs++; memset(&subs[i], 0, sizeof subs[i]); subs[i].ws = m->ws; }
        if (i >= 0) {
            subs[i].last_sent = -1;
            subs[i].n_deleted = 0;
            subs[i].fresh = 1;
            if (!timer) timer = app_every(500, tick, NULL);
        }
    }
    free(m);
}

static void post_sub(unsigned ws, int on)
{
    SubMsg *m = malloc(sizeof *m);
    if (!m) return;
    m->ws = ws;
    m->on = on;
    app_post(sub_main, m);
}

/* Gson asBoolean: a bool, or Boolean.parseBoolean of another primitive's text; -1 = not a primitive */
static int gson_bool(const Sj *v)
{
    if (!v) return -2;                                 /* missing: `?: false` */
    if (v->type == SJ_BOOL) return v->num != 0;
    if (v->type == SJ_STR) return v->str && !SDL_strcasecmp(v->str, "true");
    if (v->type == SJ_NUM) return 0;
    if (v->type == SJ_ARR && v->child && !v->child->next) return gson_bool(v->child);
    return v->type == SJ_NULL ? -2 : -1;
}

REGISTER_WS("chat", chatmirror_ws_chat);
void chatmirror_ws_chat(struct WsConn *conn_, const struct Sj *msg_)
{
    int on = gson_bool(msg_ ? sj_get(msg_, "on") : NULL);
    if (on == -1) return;                              /* an object or array: the message is dropped */
    post_sub(ws_id(conn_), on == 1);
}

REGISTER_WS("_close", chatmirror_ws_close);
void chatmirror_ws_close(struct WsConn *conn_, const struct Sj *msg_)
{
    (void)msg_;
    post_sub(ws_id(conn_), -1);
}

REGISTER_QUIT(chatmirror_quit, 150);
void chatmirror_quit(void)
{
    while (n_subs) sub_remove(n_subs - 1);
    free(ring);
    free(seqs);
    free(places);
    free(ids);
    ring = NULL;
    seqs = NULL;
    places = NULL;
    ids = NULL;
    n_ids = 0;
}

#ifdef SHRUG_DESKTOP
/* test seam: subscribe/unsubscribe a socket id and run one tick at once */
void chatmirror__sub(unsigned ws, int on) { SubMsg *m = malloc(sizeof *m); if (m) { m->ws = ws; m->on = on; sub_main(m); } }
void chatmirror__tick(void) { tick(NULL); }
int chatmirror__subs(void) { return n_subs; }
#endif
