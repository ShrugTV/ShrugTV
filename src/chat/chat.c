/*
 * Live chat over anonymous IRC (chat.h, P17); the encrypted line to the server is chatnet.c
 *. The parser covers the IRC tags of chat.md 4.2 (chat-12); the ring keeps the last 200 messages for the 0.6.x view, the queue hands every event with its arrival
 * time to the chat view (chat delay, chatlines.h). Android rules applied here:
 *  - duplicate message ids among the last 200 are ignored (ChatViewModel.seenIds), ring and queue alike;
 *  - CLEARCHAT never marks notices, CLEARMSG may (chat-10);
 *  - the chatter who is the channel is the broadcaster (LiveChatClient.kt:513);
 *  - history lines (chat_add_history) get CHAT_HISTORY and are followed by the end marker (chat-15). Unlike Android
 *    (chat-v2) they keep reply, bits and highlight, and the ones a moderator removed say so;
 *  - "Connected to the chat" once per chat, "reconnecting" on the first attempt of an outage, backoff 1..16 s then
 *    30 s (LiveChatClient.kt:54-56, 297-305).
 * Name colours: the "color" tag when it is #RRGGBB and neither black nor white, else ChatColors.fallback of the display
 * name (chatcolor.c), no longer Twitch's palette.
 */
#include "chat.h"
#include "chatcolor.h"
#include "clock.h"
#include "app.h"
#include "chatnet.h"
#include "events.h"
#include "log.h"
#include "netstat.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A lock and a thread on both systems; no SDL, so the unit test links without it. */
#ifdef _WIN32
#include <windows.h>
static SRWLOCK lock_ = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&lock_); }
static void unlock(void) { ReleaseSRWLockExclusive(&lock_); }
static void sleep_ms(int ms) { Sleep(ms); }
#else
#include <pthread.h>
static pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&lock_); }
static void unlock(void) { pthread_mutex_unlock(&lock_); }
static void sleep_ms(int ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&t, NULL); }
#endif

int net_replaying(void);    /* net.h: the PC's test mode without a network */

#define IDLE_SECONDS 400    /* Twitch pings about every 5 minutes; silence longer than this means a dead line */
/* Our own PING: after PING_AFTER s without a byte the client asks, and a line that stays silent
 * PONG_WAIT s more is dead (a router restart or the nightly reconnect drop a line without a RST, and recv only times
 * out). Found after 45-55 s instead of up to IDLE_SECONDS; a quiet chat costs one PING a minute. */
#define PING_AFTER 45
#define PONG_WAIT 10
#define MAX_BACKOFF 30

/* One connection; owned by its thread, which frees it once stop is set (seen within a second). Under the lock. */
typedef struct {
    char login[32];
    int stop;
    int plain_told;         /* its thread: the line "not encrypted" is out */
} Conn;

static Conn *cur;           /* the channel the UI follows, NULL = none */
static char cur_login[32];  /* its login, kept for chat_channel and the broadcaster rule */
static int state;
static unsigned version, gen;
static ChatMsg ring[CHAT_MAX_MSGS];
static int head, count;     /* ring[head] is the next slot to write */
static char seen[CHAT_MAX_MSGS][40];    /* ids of the last messages (ChatViewModel.seenIds), ring */
static int nseen, seen_head;
static ChatRoom room;
static int announced;       /* "Connected to the chat" posted for this channel */
static int history_in;      /* the history of this channel is in: a second answer would add its end marker again */

#define QUEUE_MAX 256
static ChatEvent *queue;    /* allocated by the first chat_events call: only a consumer needs it */
static int q_head, q_count, q_signalled;

/* ---- Parser --------------------------------------------------------------------------------------------------- */

/* Drops an incomplete UTF-8 character at the end of s[0..len) after a cut; terminates s, returns the new length. */
static size_t trim_partial(char *s, size_t len)
{
    size_t i = len;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80)
        i--;
    if (i > 0) {
        unsigned char lead = (unsigned char)s[i - 1];
        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (len - (i - 1) < need)
            len = i - 1;
    }
    s[len] = 0;
    return len;
}

/* Value of an IRCv3 tag, escapes resolved like IrcMessage.unescape (\s space, \: semicolon, \\ backslash, \r, \n, any
 * other escaped character as itself, a lone backslash at the end kept); cut to n - 1 bytes at a character boundary.
 * 1 = present. */
static int tag(const char *tags, const char *key, char *out, size_t n)
{
    out[0] = 0;
    if (!tags)
        return 0;
    size_t kl = strlen(key);
    for (const char *p = tags; *p;) {
        const char *end = strchr(p, ';');
        if (!end)
            end = p + strlen(p);
        if ((size_t)(end - p) >= kl && !strncmp(p, key, kl) && (p[kl] == '=' || p + kl == end)) {
            size_t o = 0;
            int cut = 0;
            for (const char *v = p[kl] == '=' ? p + kl + 1 : end; v < end; v++) {
                char c = *v;
                if (c == '\\' && v + 1 < end) {
                    v++;
                    c = *v == 's' ? ' ' : *v == ':' ? ';' : *v == 'r' ? '\r' : *v == 'n' ? '\n' : *v;
                }
                if (o + 1 >= n) {
                    cut = 1;
                    break;
                }
                out[o++] = c;
            }
            out[o] = 0;
            if (cut)
                trim_partial(out, o);
            return 1;
        }
        p = *end ? end + 1 : end;
    }
    return 0;
}

static void copy(char *dst, size_t n, const char *src)
{
    size_t len = strlen(src);
    if (len < n) {
        memcpy(dst, src, len + 1);
        return;
    }
    memcpy(dst, src, n - 1);
    trim_partial(dst, n - 1);
}

static void lower_ascii(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s - 'A' + 'a');
}

/* Byte offset of the cp-th code point of text (len bytes); -1 when the text is shorter. cp == number of code
 * points gives len. Twitch's emote positions count code points. */
static int byte_of(const char *text, int len, int cp)
{
    int n = 0;
    for (int i = 0; i < len; i++) {
        if (((unsigned char)text[i] & 0xC0) != 0x80) {
            if (n == cp)
                return i;
            n++;
        }
    }
    return n == cp ? len : -1;
}

typedef struct {
    char id[64];
    int from, to;   /* code points, inclusive */
} EmoteSpot;

static int by_from(const void *a, const void *b)
{
    return ((const EmoteSpot *)a)->from - ((const EmoteSpot *)b)->from;
}

static void add_frag(ChatMsg *m, int start, int len, const char *emote)
{
    if (len <= 0 || m->nfrags >= CHAT_MAX_FRAGS)
        return;
    ChatFrag *f = &m->frags[m->nfrags++];
    f->start = start;
    f->len = len;
    copy(f->emote, sizeof f->emote, emote);
}

/* Splits m->text into text and emote fragments from the "emotes" tag ("25:0-4,12-16/1902:6-10"); ranges outside the
 * text are skipped (placeEmotes). */
static void split_emotes(ChatMsg *m, const char *emotes)
{
    EmoteSpot spots[64];
    int nspots = 0;
    for (const char *p = emotes; *p && nspots < 64;) {
        const char *colon = strchr(p, ':');
        if (!colon)
            break;
        char id[64];
        size_t il = (size_t)(colon - p) < sizeof id - 1 ? (size_t)(colon - p) : sizeof id - 1;
        memcpy(id, p, il);
        id[il] = 0;
        p = colon + 1;
        while (*p && *p != '/' && nspots < 64) {
            char *e;
            long from = strtol(p, &e, 10);
            if (*e != '-')
                break;
            long to = strtol(e + 1, &e, 10);
            if (from >= 0 && to >= from) {
                memcpy(spots[nspots].id, id, sizeof id);
                spots[nspots].from = (int)from;
                spots[nspots].to = (int)to;
                nspots++;
            }
            p = e;
            if (*p == ',')
                p++;
            else
                break;
        }
        while (*p && *p != '/')
            p++;
        if (*p == '/')
            p++;
    }
    qsort(spots, nspots, sizeof spots[0], by_from);

    int len = (int)strlen(m->text), pos = 0;
    for (int i = 0; i < nspots; i++) {
        int a = byte_of(m->text, len, spots[i].from), b = byte_of(m->text, len, spots[i].to + 1);
        if (a < pos || b < 0 || b <= a)
            continue;   /* overlapping, or behind the cut of a long text */
        if (m->nfrags + 3 > CHAT_MAX_FRAGS)
            break;      /* keep one slot for the rest as plain text */
        add_frag(m, pos, a - pos, "");
        add_frag(m, a, b - a, spots[i].id);
        pos = b;
    }
    add_frag(m, pos, len - pos, "");
}

/* The first GIF of the "gifs" tag ("0-33|<id>|https://media4.giphy.com/...", more behind a comma; code points). Only
 * from Giphy over https: the tag says so, and no other server learns that this chat is read. */
static void find_gif(ChatMsg *m, const char *v)
{
    char *e;
    long from = strtol(v, &e, 10);
    if (e == v || *e != '-')
        return;
    long to = strtol(e + 1, &e, 10);
    const char *url = *e == '|' ? strchr(e + 1, '|') : NULL;
    if (from < 0 || to < from || !url)
        return;
    size_t k = strlen(++url);
    for (const char *c = url; (c = strchr(c, ',')) != NULL; c++) {     /* the next one: ",<from>-" */
        size_t d = strspn(c + 1, "0123456789");
        if (d && c[1 + d] == '-') {
            k = (size_t)(c - url);
            break;
        }
    }
    if (k >= sizeof m->gif_url || strncmp(url, "https://", 8))
        return;
    size_t host = strcspn(url + 8, "/?#");
    const char *end = url + 8 + host;
    if (host + 8 > k || host < 9 || strncmp(end - 9, "giphy.com", 9) || (end[-10] != '.' && end[-10] != '/') ||
        memchr(url + 8, '@', host))
        return;
    int len = (int)strlen(m->text), a = byte_of(m->text, len, (int)from), b = byte_of(m->text, len, (int)to + 1);
    if (a < 0 || b <= a)
        return;
    memcpy(m->gif_url, url, k);
    m->gif_url[k] = 0;
    m->gif_start = a;
    m->gif_len = b - a;
}

/* Splits an IRC line in place: tags, prefix, command, middle params, trailing. */
typedef struct {
    char *tags, *prefix, *cmd, *trailing, *mid[4];
    int nmid;
} IrcLine;

static void split_line(char *p, IrcLine *l)
{
    memset(l, 0, sizeof *l);
    l->cmd = (char *)"";
    if (*p == '@') {
        l->tags = p + 1;
        if (!(p = strchr(p, ' ')))
            return;
        *p++ = 0;
    }
    while (*p == ' ')
        p++;
    if (*p == ':') {
        l->prefix = p + 1;
        if (!(p = strchr(p, ' ')))
            return;
        *p++ = 0;
    }
    while (*p == ' ')
        p++;
    l->cmd = p;
    while (*p && *p != ' ')
        p++;
    if (*p)
        *p++ = 0;
    while (*p) {
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        if (*p == ':') {
            l->trailing = p + 1;
            break;
        }
        char *e = strchr(p, ' ');
        if (l->nmid < 4)
            l->mid[l->nmid++] = p;
        if (!e)
            break;
        *e = 0;
        p = e + 1;
    }
    /* A last parameter without a space may come without the colon: Twitch always sends it, the service with the
     * messages from before the start leaves it out, and every one-word message was an empty line. */
    if (!l->trailing && l->nmid >= 2 && (!strcmp(l->cmd, "PRIVMSG") || !strcmp(l->cmd, "USERNOTICE") ||
                                         !strcmp(l->cmd, "NOTICE") || !strcmp(l->cmd, "CLEARCHAT")))
        l->trailing = l->mid[--l->nmid];
}

static int one_of(const char *s, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(s, *list))
            return 1;
    return 0;
}

/* The type of a USERNOTICE: which filter it belongs to, and an announcement's colour */
static void notice_kind(ChatMsg *out, const char *tags)
{
    static const char *const SUBS[] = { "sub", "resub", "giftpaidupgrade", "anongiftpaidupgrade", "primepaidupgrade", 0 };
    static const char *const GIFTS[] = { "subgift", "submysterygift", "anonsubgift", "anonsubmysterygift",
                                         "standardpayforward", "communitypayforward", 0 };
    static const char *const COLORS[] = { "PRIMARY", "BLUE", "GREEN", "ORANGE", "PURPLE" };     /* CHAT_ANN_* - 1 */
    /* a notice of a shared chat's other channel names its type apart; the filter let every sub of there through */
    if (!strcmp(out->msg_id, "sharedchatnotice"))
        tag(tags, "source-msg-id", out->msg_id, sizeof out->msg_id);
    if (one_of(out->msg_id, SUBS)) out->notice_type = CHAT_SUB_NORMAL;
    else if (one_of(out->msg_id, GIFTS)) out->notice_type = CHAT_SUB_GIFT;
    if (strcmp(out->msg_id, "announcement")) return;
    char v[16];
    tag(tags, "msg-param-color", v, sizeof v);
    out->announcement = CHAT_ANN_PRIMARY;
    for (int i = 0; i < (int)(sizeof COLORS / sizeof COLORS[0]); i++)
        if (!strcmp(v, COLORS[i])) out->announcement = CHAT_ANN_PRIMARY + i;
}

static void parse_badges(ChatMsg *out, char *v, int foreign)
{
    for (char *b = v; *b && out->nbadges < CHAT_MAX_BADGES;) {
        char *comma = strchr(b, ',');
        if (comma)
            *comma = 0;
        char *slash = strchr(b, '/');
        if (slash && slash > b) {       /* IrcMessage.badges: i <= 0 -> skipped */
            *slash = 0;
            if (foreign && (!strcmp(b, "subscriber") || !strcmp(b, "bits")))
                goto next;              /* its picture is that channel's own, not known here */
            ChatBadge *bd = &out->badges[out->nbadges++];
            copy(bd->set, sizeof bd->set, b);
            copy(bd->version, sizeof bd->version, slash + 1);
            if (foreign) goto next;
            if (!strcmp(b, "broadcaster")) out->flags |= CHAT_BROADCASTER;
            else if (!strcmp(b, "moderator")) out->flags |= CHAT_MOD;
            else if (!strcmp(b, "vip")) out->flags |= CHAT_VIP;
            else if (!strcmp(b, "subscriber") || !strcmp(b, "founder")) out->flags |= CHAT_SUBSCRIBER;
            else if (!strcmp(b, "partner")) out->flags |= CHAT_PARTNER;
            else if (!strcmp(b, "premium")) out->flags |= CHAT_PRIME;
        }
    next:
        if (!comma)
            break;
        b = comma + 1;
    }
}

int chat_parse_line(const char *line, ChatMsg *out)
{
    memset(out, 0, sizeof *out);
    if (!line)
        return CHAT_LINE_OTHER;
    size_t n = strlen(line);
    char *buf = malloc(n + 1);
    if (!buf)
        return CHAT_LINE_OTHER;
    memcpy(buf, line, n + 1);

    int kind = CHAT_LINE_OTHER;
    IrcLine l;
    split_line(buf, &l);
    const char *cmd = l.cmd;

    if (!strcmp(cmd, "PING")) {
        copy(out->text, sizeof out->text, l.trailing ? l.trailing : l.nmid ? l.mid[0] : "");
        kind = CHAT_LINE_PING;
    } else if (!strcmp(cmd, "RECONNECT")) {
        kind = CHAT_LINE_RECONNECT;
    } else if (!strcmp(cmd, "ROOMSTATE")) {
        kind = CHAT_LINE_ROOMSTATE;
    } else if (!strcmp(cmd, "CLEARMSG")) {
        tag(l.tags, "target-msg-id", out->id, sizeof out->id);
        tag(l.tags, "login", out->user, sizeof out->user);
        copy(out->text, sizeof out->text, l.trailing ? l.trailing : "");
        kind = CHAT_LINE_CLEARMSG;
    } else if (!strcmp(cmd, "CLEARCHAT")) {
        copy(out->user, sizeof out->user, l.trailing ? l.trailing : "");
        lower_ascii(out->user);
        kind = CHAT_LINE_CLEARCHAT;
    } else if (!strcmp(cmd, "PRIVMSG") || !strcmp(cmd, "USERNOTICE")) {
        int notice = cmd[0] == 'U';
        kind = CHAT_LINE_MSG;
        char v[4096];   /* the emotes tag of a 500-character message full of emotes is long */
        if (notice) {
            out->flags |= CHAT_NOTICE;
            tag(l.tags, "login", out->user, sizeof out->user);
            tag(l.tags, "system-msg", out->system, sizeof out->system);
        }
        tag(l.tags, "msg-id", out->msg_id, sizeof out->msg_id);
        if (notice) {
            notice_kind(out, l.tags);
        } else if (!strcmp(out->msg_id, "highlighted-message") || !strcmp(out->msg_id, "user-intro")) {
            out->flags |= CHAT_HIGHLIGHTED;
        }
        if (!out->user[0] && l.prefix) {
            char *bang = strchr(l.prefix, '!');
            if (bang)
                *bang = 0;
            copy(out->user, sizeof out->user, l.prefix);
        }
        lower_ascii(out->user);
        if (!tag(l.tags, "display-name", out->name, sizeof out->name) || !out->name[0])
            copy(out->name, sizeof out->name, out->user);
        tag(l.tags, "id", out->id, sizeof out->id);
        tag(l.tags, "user-id", out->user_id, sizeof out->user_id);
        if (tag(l.tags, "rm-deleted", v, sizeof v) && v[0] == '1')
            out->flags |= CHAT_DELETED;     /* the history service's mark for what a moderator removed since */

        unsigned c;
        if (tag(l.tags, "color", v, sizeof v))
            copy(out->color_tag, sizeof out->color_tag, v);
        out->color = chat_parse_color(v, &c) ? c : chat_fallback_color(out->name);
        if (tag(l.tags, "tmi-sent-ts", v, sizeof v))
            out->sent_ms = strtoll(v, NULL, 10);
        if (tag(l.tags, "bits", v, sizeof v))
            out->bits = atoi(v);
        if (tag(l.tags, "reply-parent-msg-id", out->reply_id, sizeof out->reply_id) && out->reply_id[0]) {
            tag(l.tags, "reply-parent-user-login", out->reply_login, sizeof out->reply_login);
            if (!tag(l.tags, "reply-parent-display-name", out->reply_name, sizeof out->reply_name) ||
                !out->reply_name[0])
                copy(out->reply_name, sizeof out->reply_name, out->reply_login);
            tag(l.tags, "reply-parent-msg-body", out->reply_body, sizeof out->reply_body);
        }
        if (tag(l.tags, "badges", v, sizeof v))
            parse_badges(out, v, 0);
        char here[24];
        if (tag(l.tags, "source-room-id", out->source_room, sizeof out->source_room) && out->source_room[0] &&
            tag(l.tags, "room-id", here, sizeof here) && strcmp(here, out->source_room)) {
            out->flags |= CHAT_FOREIGN;
            out->nbadges = 0;
            if (tag(l.tags, "source-badges", v, sizeof v))
                parse_badges(out, v, 1);
        } else {
            out->source_room[0] = 0;
        }
        if (!notice && tag(l.tags, "first-msg", v, sizeof v) && v[0] == '1')
            out->flags |= CHAT_FIRST;

        const char *text = l.trailing ? l.trailing : "";
        size_t tl = strlen(text);
        if (tl >= 8 && !strncmp(text, "\001ACTION ", 8)) {
            out->flags |= CHAT_ACTION;
            text += 8;
            tl -= 8;
            if (tl && text[tl - 1] == '\001')
                tl--;
        }
        memcpy(out->text, text, tl < sizeof out->text ? tl : sizeof out->text - 1);
        if (tl < sizeof out->text)
            out->text[tl] = 0;
        else
            trim_partial(out->text, sizeof out->text - 1);
        tag(l.tags, "emotes", v, sizeof v);
        split_emotes(out, v);
        if (tag(l.tags, "gifs", v, sizeof v))
            find_gif(out, v);
    }
    free(buf);
    return kind;
}

int chat_parse_room(const char *line, ChatRoom *r)
{
    if (!line)
        return 0;
    size_t n = strlen(line);
    char *buf = malloc(n + 1);
    if (!buf)
        return 0;
    memcpy(buf, line, n + 1);
    IrcLine l;
    split_line(buf, &l);
    int ok = !strcmp(l.cmd, "ROOMSTATE");
    if (ok) {
        char v[32];
        r->known = 1;
        if (tag(l.tags, "emote-only", v, sizeof v)) r->emote_only = atoi(v) != 0;
        if (tag(l.tags, "followers-only", v, sizeof v)) r->followers_min = atoi(v) < 0 ? -1 : atoi(v);
        if (tag(l.tags, "r9k", v, sizeof v)) r->unique = atoi(v) != 0;
        if (tag(l.tags, "slow", v, sizeof v)) r->slow_s = atoi(v) > 0 ? atoi(v) : -1;
        if (tag(l.tags, "subs-only", v, sizeof v)) r->subs_only = atoi(v) != 0;
    }
    free(buf);
    return ok;
}

static void room_reset(ChatRoom *r)
{
    memset(r, 0, sizeof *r);
    r->followers_min = -1;
    r->slow_s = -1;
}

/* ASCII case-insensitive compare (logins); strcasecmp is not everywhere */
static int strcasecmp_ascii(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = *a >= 'A' && *a <= 'Z' ? *a - 'A' + 'a' : *a, y = *b >= 'A' && *b <= 'Z' ? *b - 'A' + 'a' : *b;
        if (x != y || !x)
            return x - y;
    }
}

/* ---- Queue and ring (caller holds the lock) ------------------------------------------------------------------- */

static void notify(unsigned g)
{
    app_emit(EV_CHAT, (int)g, NULL, NULL);
}

/* Appends an event; returns 1 when the consumer should be woken (the queue was empty and nobody was told yet). */
static int push(int kind, const ChatMsg *m, long long wall)
{
    if (!queue)
        return 0;
    if (q_count == QUEUE_MAX) {         /* nobody drains: the oldest goes */
        q_head = (q_head + 1) % QUEUE_MAX;
        q_count--;
    }
    ChatEvent *e = &queue[(q_head + q_count) % QUEUE_MAX];
    e->kind = kind;
    e->gen = gen;
    e->wall_ms = wall;
    e->room = room;
    if (m)
        e->msg = *m;
    else
        memset(&e->msg, 0, sizeof e->msg);
    q_count++;
    if (q_signalled)
        return 0;
    q_signalled = 1;
    return 1;
}

static int seen_id(const char *id)
{
    for (int i = 0; i < nseen; i++)
        if (!strcmp(seen[i], id))
            return 1;
    return 0;
}

static void remember_id(const char *id)
{
    char *slot = seen[nseen < CHAT_MAX_MSGS ? nseen : seen_head];
    copy(slot, sizeof seen[0], id);
    if (nseen < CHAT_MAX_MSGS)
        nseen++;
    else
        seen_head = (seen_head + 1) % CHAT_MAX_MSGS;
}

static void ring_put(const ChatMsg *m)
{
    ring[head] = *m;
    head = (head + 1) % CHAT_MAX_MSGS;
    if (count < CHAT_MAX_MSGS)
        count++;
}

/* A live message as the Android app builds it from EventSub (dispatchChatMessage) */
static void live_rules(ChatMsg *m)
{
    if (!(m->flags & CHAT_NOTICE) && cur_login[0] && !strcasecmp_ascii(m->user, cur_login))
        m->flags |= CHAT_BROADCASTER;             /* LiveChatClient.kt:513 */
}

/* Applies a parsed line to the ring and the queue; returns 1 when the consumer should be woken. */
static int apply(int kind, ChatMsg *m, long long wall)
{
    int wake = 0;
    if (kind == CHAT_LINE_MSG) {
        if (m->id[0] && !(m->flags & CHAT_SYSTEM)) {
            if (seen_id(m->id))
                return 0;
            remember_id(m->id);
        }
        if (!(m->flags & CHAT_SYSTEM))
            ring_put(m);
        wake = push(kind, m, wall);
        version++;
    } else if (kind == CHAT_LINE_CLEARMSG || kind == CHAT_LINE_CLEARCHAT) {
        for (int i = 0; i < count; i++) {
            ChatMsg *r = &ring[(head - 1 - i + CHAT_MAX_MSGS) % CHAT_MAX_MSGS];
            int hit = kind == CHAT_LINE_CLEARMSG ? m->id[0] && !strcmp(r->id, m->id)
                                                 : !(r->flags & CHAT_NOTICE) && (!m->user[0] || !strcmp(r->user, m->user));
            if (hit)
                r->flags |= CHAT_DELETED;
        }
        wake = push(kind, m, wall);
        version++;
    } else if (kind == CHAT_LINE_ROOMSTATE) {
        wake = push(kind, NULL, wall);
        version++;
    }
    return wake;
}

/* A client line (CHAT_SYSTEM) into the queue; caller holds the lock */
static int system_line(int sys, long long wall)
{
    ChatMsg *m = calloc(1, sizeof *m);
    if (!m)
        return 0;
    m->flags = CHAT_SYSTEM | (sys == CHAT_SYS_HISTORY_END ? CHAT_NOTICE | CHAT_HISTORY : 0);
    m->sys = sys;
    int wake = apply(CHAT_LINE_MSG, m, wall);
    free(m);
    return wake;
}

/* One parsed line from the server for the connection c (or the tests: c NULL) */
static void handle_parsed(Conn *c, const char *line, ChatMsg *m, int kind)
{
    if (kind == CHAT_LINE_OTHER || kind == CHAT_LINE_PING || kind == CHAT_LINE_RECONNECT)
        return;
    long long wall = wall_ms();
    lock();
    int wake = 0;
    unsigned g = gen;
    if (!c || c == cur) {
        if (kind == CHAT_LINE_ROOMSTATE)
            chat_parse_room(line, &room);
        if (kind == CHAT_LINE_MSG)
            live_rules(m);
        wake = apply(kind, m, wall);
    }
    unlock();
    if (wake)
        notify(g);
}

void chat_feed_line(const char *line)
{
    ChatMsg *m = malloc(sizeof *m);
    if (!m)
        return;
    handle_parsed(NULL, line, m, chat_parse_line(line, m));
    free(m);
}

void chat_add_history(const char *login, const char *const *lines, int n)
{
    if (n <= 0)
        return;
    /* Only the newest lines the ring can hold. The count is the history service's: on the 32-bit builds (LG, Android)
     * a million empty lines made n * sizeof *parsed wrap around to 816 bytes, and the parser wrote past them
     *. */
    if (n > CHAT_MAX_MSGS) {
        lines += n - CHAT_MAX_MSGS;
        n = CHAT_MAX_MSGS;
    }
    ChatMsg *parsed = calloc((size_t)n, sizeof *parsed), *kept = malloc(sizeof ring);
    int *kinds = calloc((size_t)n, sizeof *kinds);
    if (!parsed || !kept || !kinds) {
        free(parsed);
        free(kept);
        free(kinds);
        return;
    }
    for (int i = 0; i < n; i++) {
        /* only PRIVMSG lines (LiveChatClient.loadRecentMessages) */
        kinds[i] = chat_parse_line(lines[i], &parsed[i]);
        if (kinds[i] != CHAT_LINE_MSG || (parsed[i].flags & CHAT_NOTICE))
            kinds[i] = CHAT_LINE_OTHER;
        else
            parsed[i].flags |= CHAT_HISTORY;
    }
    long long wall = wall_ms();
    int wake = 0;
    unsigned g;
    lock();
    g = gen;
    if (!login || (cur && !strcasecmp_ascii(cur->login, login) && !history_in)) {
        history_in = 1;
        /* the ring: history first, then what came live so far (a live copy of a history message is the same message
         * and kept once) */
        int nk = count, used = 0;
        for (int i = 0; i < nk; i++)
            kept[i] = ring[(head - nk + i + CHAT_MAX_MSGS) % CHAT_MAX_MSGS];
        head = count = 0;
        for (int i = 0; i < n; i++) {
            if (kinds[i] != CHAT_LINE_MSG)
                continue;
            used++;
            if (parsed[i].id[0] && seen_id(parsed[i].id))
                continue;
            if (parsed[i].id[0])
                remember_id(parsed[i].id);
            ring_put(&parsed[i]);
            wake |= push(CHAT_LINE_MSG, &parsed[i], parsed[i].sent_ms > 0 ? parsed[i].sent_ms : wall);
        }
        for (int i = 0; i < nk; i++) {
            int dup = 0;
            for (int k = 0; k < count && kept[i].id[0] && !dup; k++)
                dup = (ring[(head - count + k + CHAT_MAX_MSGS) % CHAT_MAX_MSGS].flags & CHAT_HISTORY) &&
                      !strcmp(ring[(head - count + k + CHAT_MAX_MSGS) % CHAT_MAX_MSGS].id, kept[i].id);
            if (!dup)
                ring_put(&kept[i]);
        }
        /* the end marker when at least one history message was handed on (filtered ones count too) */
        if (used)
            wake |= system_line(CHAT_SYS_HISTORY_END, wall);
        version++;
    }
    unlock();
    if (wake)
        notify(g);
    free(parsed);
    free(kept);
    free(kinds);
}

int chat_state(void)
{
    lock();
    int s = state;
    unlock();
    return s;
}

unsigned chat_changes(void)
{
    lock();
    unsigned v = version;
    unlock();
    return v;
}

unsigned chat_gen(void)
{
    lock();
    unsigned g = gen;
    unlock();
    return g;
}

int chat_room(ChatRoom *out)
{
    lock();
    *out = room;
    unlock();
    return out->known;
}

void chat_channel(char *out)
{
    lock();
    memcpy(out, cur_login, sizeof cur_login);
    unlock();
}

int chat_snapshot(ChatMsg *out, int max, unsigned *ver)
{
    lock();
    int n = count < max ? count : max;
    for (int i = 0; i < n; i++)
        out[i] = ring[(head - n + i + CHAT_MAX_MSGS) % CHAT_MAX_MSGS];
    if (ver)
        *ver = version;
    unlock();
    return n < 0 ? 0 : n;
}

int chat_events(ChatEvent *out, int max)
{
    lock();
    if (!queue) {
        queue = calloc(QUEUE_MAX, sizeof *queue);
        q_head = q_count = 0;
    }
    int n = q_count < max ? q_count : max;
    for (int i = 0; i < n; i++)
        out[i] = queue[(q_head + i) % QUEUE_MAX];
    q_head = (q_head + n) % QUEUE_MAX;
    q_count -= n;
    if (!q_count)
        q_signalled = 0;
    unlock();
    return n;
}

/* Resets everything that belongs to one channel; caller holds the lock */
static void reset_channel(void)
{
    head = count = 0;
    nseen = seen_head = 0;
    q_head = q_count = 0;
    q_signalled = 0;
    room_reset(&room);
    announced = history_in = 0;
    gen++;
    version++;
}

/* ---- Connection ----------------------------------------------------------------------------------------------- */

static int stopped(void *conn)
{
    lock();
    int s = ((Conn *)conn)->stop;
    unlock();
    return s;
}

static void set_state(Conn *c, int s)
{
    lock();
    if (c == cur) {
        state = s;
        version++;
    }
    unlock();
}

/* A client line for the connection c, while it is the current one */
static void post_system(Conn *c, int sys)
{
    long long wall = wall_ms();
    int wake = 0;
    unsigned g = 0;
    lock();
    if (c == cur) {
        if (sys != CHAT_SYS_CONNECTED || !announced) {
            announced |= sys == CHAT_SYS_CONNECTED;
            wake = system_line(sys, wall);
            g = gen;
        }
    }
    unlock();
    if (wake)
        notify(g);
}

/* Reads lines until the line drops, the server asks to reconnect or the channel is left. 1 = the join worked. t0: when
 * the connection was started. */
static int session(Conn *c, ChatNet *net, long long t0)
{
    char nick[32], hello[160];
    snprintf(nick, sizeof nick, "justinfan%d", 10000 + rand() % 89999);
    snprintf(hello, sizeof hello, "CAP REQ :twitch.tv/tags twitch.tv/commands\r\nNICK %s\r\nJOIN #%s\r\n", nick,
             c->login);
    if (chatnet_send(net, hello))
        return 0;
    long long t_up = wall_ms();
    LOGAD(LA_CHAT, "joining #%s", c->login);   /* never a message's text */

    enum { BUF = 16384 };
    char *buf = malloc(BUF);
    ChatMsg *m = malloc(sizeof *m);
    if (!buf || !m) {
        free(buf);
        free(m);
        return 0;
    }
    int len = 0, joined = 0;
    time_t last = time(NULL), pinged = 0;
    while (!stopped(c)) {
        int k = chatnet_recv(net, buf + len, BUF - 1 - len, 1000);     /* so a stop is seen on a quiet channel too */
        if (!k) {
            time_t now = time(NULL);
            if (now - last > IDLE_SECONDS)
                break;
            if (pinged && now - pinged >= PONG_WAIT) {
                fprintf(stderr, "chat: %s silent %ld s after our PING, reconnecting\n", c->login, (long)(now - last));
                break;
            }
            if (!pinged && now - last >= PING_AFTER) {
                if (chatnet_send(net, "PING :shrugtv\r\n"))
                    break;
                pinged = now;
            }
            continue;
        }
        if (k < 0)
            break;
        last = time(NULL);
        pinged = 0;
        len += k;
        buf[len] = 0;
        char *line = buf, *nl;
        int quit = 0;
        while ((nl = strstr(line, "\r\n"))) {
            *nl = 0;
            if (!joined && strstr(line, " 366 ")) {     /* end of the names list: the JOIN went through */
                joined = 1;
                LOGAI(LA_CHAT, "chat: joined #%s after %lld ms (%s, port %d, connected after %lld ms)", c->login,
                      wall_ms() - t0, chatnet_secure(net) ? "TLS" : "UNENCRYPTED", chatnet_port(net), t_up - t0);
                set_state(c, CHAT_JOINED);
                post_system(c, CHAT_SYS_CONNECTED);    /* once per chat (announcedConnected) */
                if (!chatnet_secure(net) && !c->plain_told) {
                    c->plain_told = 1;
                    post_system(c, CHAT_SYS_UNENCRYPTED);
                }
            }
            int kind = chat_parse_line(line, m);
            if (kind == CHAT_LINE_PING) {
                char pong[600];
                snprintf(pong, sizeof pong, "PONG :%.500s\r\n", m->text);
                chatnet_send(net, pong);
            } else if (kind == CHAT_LINE_RECONNECT) {
                quit = 1;
            } else {
                handle_parsed(c, line, m, kind);
            }
            line = nl + 2;
        }
        len -= (int)(line - buf);
        memmove(buf, line, (size_t)len);
        if (len >= BUF - 1)
            len = 0;    /* a line longer than the buffer: drop it */
        if (quit)
            break;
    }
    free(buf);
    free(m);
    LOGAD(LA_CHAT, "left #%s (%s)", c->login, stopped(c) ? "stopped" : joined ? "line dropped or reconnect" : "join failed");
    return joined;
}

static void run(Conn *c)
{
    srand((unsigned)time(NULL) ^ (unsigned)(uintptr_t)c);
    int backoff = 1, attempt = 0;
    while (net_replaying() && !stopped(c))
        sleep_ms(100);      /* a drive script without a network feeds the chat itself (chat_line) */
    while (!stopped(c)) {
        set_state(c, CHAT_CONNECTING);
        long long t0 = wall_ms();
        ChatNet *net = chatnet_open(stopped, c);
        if (net) {
            if (session(c, net, t0)) {
                backoff = 1;
                attempt = 0;
            } else if (!stopped(c)) {
                chatnet_wrong_port(net);
            }
            chatnet_close(net);
        }
        if (stopped(c))
            break;
        set_state(c, CHAT_CONNECTING);
        /* "Chat connection lost, reconnecting..." on the first attempt of an outage (scheduleReconnect) */
        if (attempt++ == 0)
            post_system(c, CHAT_SYS_RECONNECTING);
        /* the network came back (netstat.h): reconnect at once, the backoff starts over */
        unsigned ng = netstat_gen();
        for (int i = 0; i < backoff * 10 && !stopped(c) && netstat_gen() == ng; i++)
            sleep_ms(100);
        if (netstat_gen() != ng) {
            LOGAI(LA_CHAT, "chat: network back, reconnecting now");
            backoff = 1;
        } else {
            backoff = backoff * 2 > MAX_BACKOFF ? MAX_BACKOFF : backoff * 2;
        }
    }
    free(c);
}

#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID arg) { run(arg); return 0; }
static int start_thread(Conn *c)
{
    HANDLE h = CreateThread(NULL, 0, thread_main, c, 0, NULL);
    if (!h)
        return -1;
    CloseHandle(h);
    return 0;
}
#else
static void *thread_main(void *arg) { run(arg); return NULL; }
static int start_thread(Conn *c)
{
    pthread_t t;
    if (pthread_create(&t, NULL, thread_main, c))
        return -1;
    pthread_detach(t);
    return 0;
}
#endif

/* Stops the current connection; caller holds the lock. The thread frees its Conn itself. */
static void drop_current(void)
{
    if (!cur)
        return;
    cur->stop = 1;
    cur = NULL;
}

void chat_join(const char *login)
{
    char name[32];
    size_t n = 0;
    for (const char *p = login ? login : ""; *p && n < sizeof name - 1; p++) {
        char ch = *p >= 'A' && *p <= 'Z' ? (char)(*p - 'A' + 'a') : *p;
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')
            name[n++] = ch;     /* a login has nothing else; keeps the JOIN line clean */
    }
    name[n] = 0;

    lock();
    if (cur && !strcmp(cur->login, name)) {
        unlock();
        return;
    }
    drop_current();
    reset_channel();
    memcpy(cur_login, name, n + 1);
    state = CHAT_IDLE;
    Conn *c = n ? calloc(1, sizeof *c) : NULL;
    if (c) {
        memcpy(c->login, name, n + 1);
        cur = c;
        state = CHAT_CONNECTING;
    }
    unlock();
    if (c && start_thread(c)) {
        lock();
        if (cur == c) {
            cur = NULL;
            state = CHAT_IDLE;
        }
        unlock();
        free(c);
    }
}

void chat_leave(void)
{
    lock();
    drop_current();
    reset_channel();
    cur_login[0] = 0;
    state = CHAT_IDLE;
    unlock();
}

#ifdef SHRUG_DESKTOP
#include "reg.h"

/* testdrive "chat_line <IRC line>": the line as if the server had sent it (ring and queue), for the drive scripts of
 * P17 and the chat view (tests/drive/P17/player_chat.td). A quoted line takes the escapes of testdrive's words (a
 * backslash before a character keeps the character, so "\\s" gives the IRC tag escape "\s"), plus "\a" for the CTCP
 * byte 0x01 of "/me". A script line ends at ';', so the tags are separated by '|' there; it becomes ';' (and "\p" the
 * '|' of the tag "gifs"). */
REGISTER_TD("chat_line", td_chat_line);
int td_chat_line(const char *td_args_)
{
    const char *p = td_args_ ? td_args_ : "";
    while (*p == ' ')
        p++;
    size_t n = strlen(p), o = 0;
    char *line = malloc(n + 1);
    if (!line || !n) {
        free(line);
        return 1;
    }
    if (*p == '"') {
        for (p++; *p && *p != '"'; p++) {
            if (*p == '\\' && p[1]) {
                p++;
                line[o++] = *p == 'a' ? (char)1 : *p == 'p' ? (char)2 : *p;
            } else {
                line[o++] = *p;
            }
        }
    } else {
        memcpy(line, p, n);
        o = n;
    }
    line[o] = 0;
    for (char *q = line; *q; q++)
        if (*q == '|')
            *q = ';';
        else if (*q == 2)
            *q = '|';
    chat_feed_line(line);
    free(line);
    return 0;
}
#endif
