/* LINK: jw.c utf.c unicode_tables.c */
/* Tests for src/companion/chatmirror.c (P30, companion-11, chat-28): the phone's chat tab as ChatMirror.kt and
 * PhoneSocket.pushChat feed it. The line JSON (member order, UTF-16 emote ranges with inclusive end, notice text,
 * reply, https badges), the process-wide ids, the backlog on (re)subscribe and the deletion records.
 * The chat ring, emotes, the timer and the sockets are fakes.
 * python tools/build.py test --pkg P30 --only test_chatmirror */
#define SDL_MAIN_HANDLED
#include "app.h"
#include "chat.h"
#include "emotes.h"
#include "httpd.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "utf.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*BadgeUrlFn)(const char *set, const char *version, char *out, size_t n);
void cm_text(const ChatMsg *m, char *out, size_t n, int *shift);
void cm_line_json(JsonW *w, long long id, const ChatMsg *m, const EmotePlace *pl, int npl, BadgeUrlFn badge);
void chatmirror__sub(unsigned ws, int on);
void chatmirror__tick(void);
int chatmirror__subs(void);
void chatmirror_quit(void);

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- fakes ---- */
static ChatMsg chat[8];
static int n_chat;
static unsigned changes = 1;
static char sent[4][8192];
static int n_sent[4];
static int closed_ws;
static int timers;

int SDL_strcasecmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}
unsigned chat_readable(unsigned rgb) { return rgb == 0x000000u ? 0x808080u : rgb; }
unsigned chat_changes(void) { return changes; }
void chat_channel(char *out) { strcpy(out, n_chat ? "somechannel" : ""); }
int chat_snapshot(ChatMsg *out, int max, unsigned *version)
{
    int n = n_chat < max ? n_chat : max;
    memcpy(out, chat, (size_t)n * sizeof *out);
    if (version) *version = changes;
    return n;
}
int emotes_place(const ChatMsg *m, unsigned providers, int zero_width, EmotePlace *out, int max)
{
    (void)providers; (void)zero_width;
    int n = 0;
    for (int i = 0; i < m->nfrags && n < max; i++) {
        if (!m->frags[i].emote[0]) continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].start = m->frags[i].start;
        out[n].len = m->frags[i].len;
        out[n].base = -1;
        out[n].e.provider = EMOTES_TWITCH;
        snprintf(out[n].e.id, sizeof out[n].e.id, "%s", m->frags[i].emote);
        n++;
    }
    return n;
}
char *emote_twitch_url(const char *id, int animated, char *out, size_t n)
{
    (void)animated;
    snprintf(out, n, "https://e/%s", id);
    return out;
}
int emotes_badge_url(const char *set, const char *version, char *out, size_t n)
{
    if (!strcmp(set, "unknown")) return 0;
    if (!strcmp(set, "plain")) { snprintf(out, n, "http://b/%s/%s", set, version); return 1; }
    snprintf(out, n, "https://b/%s/%s", set, version);
    return 1;
}
int pref_bool(PrefId id) { (void)id; return 1; }
AppTimer app_every(Uint32 period_ms, void (*fn)(void *ud), void *ud) { (void)period_ms; (void)fn; (void)ud; timers++; return 7; }
void app_timer_cancel(AppTimer t) { (void)t; timers--; }
void app_post(void (*fn)(void *ud), void *ud) { fn(ud); }
unsigned ws_id(const WsConn *c) { (void)c; return 1; }
int ws_send_to(unsigned id, const char *type, const char *json)
{
    if (id == (unsigned)closed_ws) return -1;
    if (id < 4 && !strcmp(type, "chat")) {
        snprintf(sent[id], sizeof sent[id], "%s", json);
        n_sent[id]++;
    }
    return 0;
}

static ChatMsg *msg(const char *id, const char *user, const char *text)
{
    ChatMsg *m = &chat[n_chat++];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "%s", id);
    snprintf(m->user, sizeof m->user, "%s", user);
    snprintf(m->name, sizeof m->name, "%s", user);
    snprintf(m->text, sizeof m->text, "%s", text);
    m->color = 0x1E90FFu;
    return m;
}

static const char *line(const ChatMsg *m, long long id, const EmotePlace *pl, int npl)
{
    static char b[4096];
    JsonW w;
    jw_init(&w, 0);
    cm_line_json(&w, id, m, pl, npl, emotes_badge_url);
    snprintf(b, sizeof b, "%s", jw_cstr(&w));
    jw_free(&w);
    return b;
}

/* ---- the line ---- */

static void lines(void)
{
    n_chat = 0;
    ChatMsg *m = msg("a", "viewer", "hi Kappa");
    CHECK(!strcmp(line(m, 3, NULL, 0),
        "{\"id\":3,\"n\":\"viewer\",\"c\":\"#1E90FF\",\"x\":\"hi Kappa\",\"d\":false,\"no\":false,\"hl\":false,\"e\":[],\"l\":\"viewer\"}"));

    /* UTF-16 ranges, end inclusive: the emoji before the emote counts two units (ChatMirror.line) */
    snprintf(m->text, sizeof m->text, "\xF0\x9F\x98\x80 Kappa \xC3\xA4");
    EmotePlace pl[2];
    memset(pl, 0, sizeof pl);
    pl[0].start = 5; pl[0].len = 5; snprintf(pl[0].e.url, sizeof pl[0].e.url, "https://e/25");
    pl[1].start = 0; pl[1].len = 4;                                  /* no picture: left out */
    const char *s = line(m, 4, pl, 2);
    CHECK(strstr(s, "\"e\":[[3,7,\"https://e/25\"]]") != NULL);

    /* colour: chat_readable, upper-case hex; flags; badges only https and at most 6; reply cut at 60 units */
    m->color = 0;
    m->flags = CHAT_DELETED | CHAT_HIGHLIGHTED;
    m->nbadges = 8;
    for (int i = 0; i < 8; i++) {
        snprintf(m->badges[i].set, sizeof m->badges[i].set, "%s", i == 0 ? "unknown" : i == 1 ? "plain" : "sub");
        snprintf(m->badges[i].version, sizeof m->badges[i].version, "%d", i);
    }
    snprintf(m->reply_id, sizeof m->reply_id, "p1");
    snprintf(m->reply_login, sizeof m->reply_login, "other");
    memset(m->reply_body, 'z', 80);
    m->reply_body[80] = 0;
    s = line(m, 5, NULL, 0);
    CHECK(strstr(s, "\"c\":\"#808080\"") != NULL);
    CHECK(strstr(s, "\"d\":true,\"no\":false,\"hl\":true,\"r\":\"@other: ") != NULL);
    {
        const char *r = strstr(s, "\"r\":\"@other: ");
        const char *z = r ? r + 13 : NULL;
        int k = 0;
        while (z && z[k] == 'z') k++;
        CHECK(k == 60);
    }
    CHECK(strstr(s, "\"b\":[\"https://b/sub/2\",\"https://b/sub/3\",\"https://b/sub/4\",\"https://b/sub/5\"]") != NULL);
    CHECK(strstr(s, "unknown") == NULL && strstr(s, "http://b") == NULL);
    const char *e = strstr(s, "\"e\":"), *b = strstr(s, "\"b\":"), *l = strstr(s, "\"l\":");
    CHECK(e && b && l && e < b && b < l);

    /* notice: system message, a space, the user's text; emotes move by the system text */
    ChatMsg n;
    memset(&n, 0, sizeof n);
    n.flags = CHAT_NOTICE;
    snprintf(n.system, sizeof n.system, "X subscribed!");
    snprintf(n.text, sizeof n.text, "Kappa");
    snprintf(n.name, sizeof n.name, "X");
    char t[300];
    int shift = 0;
    cm_text(&n, t, sizeof t, &shift);
    CHECK(!strcmp(t, "X subscribed! Kappa") && shift == 14);
    memset(pl, 0, sizeof pl);
    pl[0].start = 0; pl[0].len = 5; snprintf(pl[0].e.url, sizeof pl[0].e.url, "https://e/25");
    s = line(&n, 6, pl, 1);
    CHECK(strstr(s, "\"no\":true") && strstr(s, "\"e\":[[14,18,\"https://e/25\"]]"));
    CHECK(strstr(s, "\"l\":") == NULL);                  /* no login: no "l" */
    snprintf(n.text, sizeof n.text, "  ");
    cm_text(&n, t, sizeof t, &shift);
    CHECK(!strcmp(t, "X subscribed!") && shift == -1);
    s = line(&n, 7, pl, 1);
    CHECK(strstr(s, "\"e\":[]") != NULL);
    /* an announcement tells the page to name its author, a "/me" that it is one */
    memset(&n, 0, sizeof n);
    n.flags = CHAT_NOTICE;
    n.announcement = CHAT_ANN_BLUE;
    snprintf(n.name, sizeof n.name, "Mod");
    snprintf(n.user, sizeof n.user, "mod");
    snprintf(n.text, sizeof n.text, "hear ye");
    s = line(&n, 8, NULL, 0);
    CHECK(strstr(s, "\"n\":\"Mod\"") && strstr(s, "\"no\":true") && strstr(s, "\"l\":\"mod\",\"an\":true}"));
    n.flags = CHAT_ACTION;
    n.announcement = 0;
    s = line(&n, 9, NULL, 0);
    CHECK(strstr(s, "\"l\":\"mod\",\"me\":true}") != NULL);
    /* a plain message keeps its text as is */
    memset(&n, 0, sizeof n);
    snprintf(n.text, sizeof n.text, "plain");
    cm_text(&n, t, sizeof t, &shift);
    CHECK(!strcmp(t, "plain") && shift == 0);
}

/* ---- the subscription ---- */

static int count(const char *s, const char *p)
{
    int k = 0;
    for (const char *q = s; (q = strstr(q, p)); q += strlen(p)) k++;
    return k;
}

static void mirror(void)
{
    n_chat = 0;
    memset(n_sent, 0, sizeof n_sent);
    ChatMsg *a = msg("m1", "anna", "first Kappa");
    a->nfrags = 2;
    a->frags[0].start = 0; a->frags[0].len = 6;
    a->frags[1].start = 6; a->frags[1].len = 5; snprintf(a->frags[1].emote, sizeof a->frags[1].emote, "25");
    msg("m2", "bert", "second");

    chatmirror__tick();                       /* nobody subscribed: nothing */
    CHECK(n_sent[1] == 0 && timers == 0);
    chatmirror__sub(1, 1);
    CHECK(chatmirror__subs() == 1 && timers == 1);
    chatmirror__tick();
    CHECK(n_sent[1] == 1);
    CHECK(count(sent[1], "\"id\":") == 2 && strstr(sent[1], "{\"lines\":[{\"id\":0,\"n\":\"anna\""));
    CHECK(strstr(sent[1], "\"e\":[[6,10,\"https://e/25\"]]") != NULL);
    chatmirror__tick();                       /* nothing changed: no message */
    CHECK(n_sent[1] == 1);

    /* a new line: only that one; the ids stay with their messages */
    changes++;
    msg("m3", "carl", "third");
    chatmirror__tick();
    CHECK(n_sent[1] == 2 && count(sent[1], "\"id\":") == 1 && strstr(sent[1], "{\"id\":2,\"n\":\"carl\""));

    /* deleted after being sent: one record {"id":n,"d":true,"upd":true}, once */
    changes++;
    chat[0].flags |= CHAT_DELETED;
    chatmirror__tick();
    CHECK(n_sent[1] == 3 && !strcmp(sent[1], "{\"lines\":[{\"id\":0,\"d\":true,\"upd\":true}]}"));
    changes++;
    chatmirror__tick();
    CHECK(n_sent[1] == 3);

    /* a second phone gets the whole backlog; the first nothing new */
    chatmirror__sub(2, 1);
    CHECK(chatmirror__subs() == 2 && timers == 1);
    chatmirror__tick();
    CHECK(n_sent[2] == 1 && count(sent[2], "\"n\":") == 3 && n_sent[1] == 3);
    CHECK(strstr(sent[2], "{\"id\":0,\"n\":\"anna\"") && strstr(sent[2], "\"d\":true"));

    /* subscribing again sends everything anew (lastSentLine = -1) */
    chatmirror__sub(1, 1);
    chatmirror__tick();
    CHECK(n_sent[1] == 4 && count(sent[1], "\"n\":") == 3);

    /* the ring moves on (old line gone, new one): ids keep counting, never restart */
    changes++;
    memmove(&chat[0], &chat[1], 2 * sizeof chat[0]);
    n_chat = 2;
    msg("m4", "dora", "fourth");
    chatmirror__tick();
    CHECK(strstr(sent[1], "{\"id\":3,\"n\":\"dora\"") && count(sent[1], "\"n\":") == 1);

    /* another channel: new messages get new, higher ids (the page dedups by id) */
    changes++;
    n_chat = 0;
    msg("x1", "eve", "other channel");
    chatmirror__tick();
    CHECK(strstr(sent[1], "{\"id\":4,\"n\":\"eve\"") != NULL);

    /* a closed socket is dropped on send; off and close remove; the timer goes with the last one */
    changes++;
    msg("x2", "fred", "x");
    closed_ws = 2;
    chatmirror__tick();
    CHECK(chatmirror__subs() == 1);
    closed_ws = 0;
    chatmirror__sub(1, 0);
    CHECK(chatmirror__subs() == 0 && timers == 0);
    chatmirror__sub(3, 1);
    chatmirror__sub(3, -1);
    CHECK(chatmirror__subs() == 0 && timers == 0);
}

int main(void)
{
    lines();
    mirror();
    chatmirror_quit();
    printf("test_chatmirror: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
