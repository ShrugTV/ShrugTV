/* LINK: chatcolor.c chatnet.c utf.c unicode_tables.c */
/*
 * Unit test of the chat parser, ring and event queue (src/chat/chat.c, P17; chat-10, chat-12, chat-15, chat-v1, chat-v2),
 * no network: the IRC tags of chat.md 4.2, the Android rules for deletions, duplicate ids, live "/me", history lines
 * and the end marker, ROOMSTATE merging. The kernel (app_emit, wall clock) is faked here.
 */
#include "chat.h"
#include "chatcolor.h"
#include "events.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log_stub.h"   /* the area log as no-ops */
unsigned netstat_gen(void);
unsigned netstat_gen(void) { return 0; }   /* the network status service (netstat.c): never back */
/* no libcurl and no network for chatnet.c; no case here joins a channel */
void *net_curl_fn(const char *name);
void *net_curl_fn(const char *name) { (void)name; return NULL; }
const char *net_ca_path(void);
const char *net_ca_path(void) { return ""; }
int net_replaying(void);
int net_replaying(void) { return 1; }

static int checks, failures;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- kernel fakes ---- */
static int emits, last_gen;
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    if (ev == EV_CHAT) { emits++; last_gen = a; }
    if (free_fn) free_fn(data);
}
static long long now = 1700000000000LL;
long long wall_ms(void) { return now; }

/* The bytes of fragment i */
static int frag_is(const ChatMsg *m, int i, const char *text, const char *emote)
{
    const ChatFrag *f = &m->frags[i];
    return i < m->nfrags && f->len == (int)strlen(text) && !memcmp(m->text + f->start, text, f->len) &&
           !strcmp(f->emote, emote);
}

int main(void)
{
    static ChatMsg m, snap[CHAT_MAX_MSGS];
    static ChatEvent ev[600];

    /* PRIVMSG: emotes out of order in the tag, a two-byte and a four-byte character before them (positions are code
     * points, not bytes), five badges (all kept, CHAT_MAX_BADGES is 8), a colour, user id, bits, a reply */
    CHECK(chat_parse_line("@badge-info=subscriber/14;badges=broadcaster/1,subscriber/3012,premium/1,glhf-pledge/1,"
                          "extra/1;bits=100;color=#1E90FF;display-name=Some_One;emotes=25:13-17/1902:2-6;id=abc-1;"
                          "reply-parent-display-name=Ann;reply-parent-msg-body=hey\\sthere;reply-parent-msg-id=p-9;"
                          "reply-parent-user-login=ann;tmi-sent-ts=1700000000123;user-id=42 "
                          ":some_one!some_one@some_one.tmi.twitch.tv PRIVMSG #chan :\xc3\xa4 Keepo hi \xf0\x9f\x98\x80 Kappa",
                          &m) == CHAT_LINE_MSG);
    CHECK(!strcmp(m.user, "some_one"));
    CHECK(!strcmp(m.name, "Some_One"));
    CHECK(!strcmp(m.id, "abc-1"));
    CHECK(m.color == 0x1E90FF && !strcmp(m.color_tag, "#1E90FF"));
    CHECK(m.sent_ms == 1700000000123LL);
    CHECK(m.flags == (CHAT_BROADCASTER | CHAT_SUBSCRIBER | CHAT_PRIME));
    CHECK(m.nbadges == 5);
    CHECK(!strcmp(m.badges[0].set, "broadcaster") && !strcmp(m.badges[0].version, "1"));
    CHECK(!strcmp(m.badges[1].set, "subscriber") && !strcmp(m.badges[1].version, "3012"));
    CHECK(!strcmp(m.badges[4].set, "extra"));
    CHECK(!strcmp(m.user_id, "42") && m.bits == 100);
    CHECK(!strcmp(m.reply_id, "p-9") && !strcmp(m.reply_login, "ann") && !strcmp(m.reply_name, "Ann") &&
          !strcmp(m.reply_body, "hey there"));
    CHECK(!strcmp(m.text, "\xc3\xa4 Keepo hi \xf0\x9f\x98\x80 Kappa"));
    CHECK(m.nfrags == 4);
    CHECK(frag_is(&m, 0, "\xc3\xa4 ", ""));
    CHECK(frag_is(&m, 1, "Keepo", "1902"));
    CHECK(frag_is(&m, 2, " hi \xf0\x9f\x98\x80 ", ""));
    CHECK(frag_is(&m, 3, "Kappa", "25"));

    /* /me: the ACTION wrapper goes, emote positions count from the inner text, a long emotesv2 id stays whole; no
     * colour: ChatColors.fallback of the display name (here the login), the same every time */
    CHECK(chat_parse_line("@color=;display-name=;emotes=emotesv2_0123456789abcdef0123456789abcdef:6-10;id=x "
                          ":lurker!lurker@lurker.tmi.twitch.tv PRIVMSG #chan :\001ACTION waves Kappa\001",
                          &m) == CHAT_LINE_MSG);
    CHECK(m.flags == CHAT_ACTION);
    CHECK(!strcmp(m.text, "waves Kappa"));
    CHECK(!strcmp(m.name, "lurker"));
    CHECK(m.nfrags == 2 && frag_is(&m, 0, "waves ", ""));
    CHECK(frag_is(&m, 1, "Kappa", "emotesv2_0123456789abcdef0123456789abcdef"));
    CHECK(m.color == chat_fallback_color("lurker") && m.color_tag[0] == 0);
    /* black and white are no colours (ChatColors.parse), the fallback goes by the display name */
    chat_parse_line("@color=#000000;display-name=Alice :alice!alice@x PRIVMSG #chan :again", &m);
    CHECK(m.color == 0xFF7F50);             /* Kotlin: fallback("Alice") */
    chat_parse_line("@color=#ffffff;display-name=xQc :xqc!xqc@x PRIVMSG #chan :again", &m);
    CHECK(m.color == 0xFF6347);             /* Kotlin: fallback("xQc") */

    /* channel points and user intro */
    chat_parse_line("@msg-id=highlighted-message;id=h :a!a@x PRIVMSG #chan :look", &m);
    CHECK(m.flags & CHAT_HIGHLIGHTED);
    chat_parse_line("@msg-id=user-intro;first-msg=1;badges=moderator/1,vip/1,partner/1;id=h2 :a!a@x PRIVMSG #chan :hi", &m);
    CHECK((m.flags & CHAT_HIGHLIGHTED) && (m.flags & CHAT_MOD) && (m.flags & CHAT_VIP) && (m.flags & CHAT_PARTNER));
    chat_parse_line("@badges=founder/0;id=h3 :a!a@x PRIVMSG #chan :hi", &m);
    CHECK(m.flags == CHAT_SUBSCRIBER);

    /* A message without tags (no CAP) still parses; no emotes: one text fragment */
    /* one word without the colon, as the service with the earlier messages writes it */
    CHECK(chat_parse_line("@emotes;historical=1;id=w :a!a@x PRIVMSG #chan huh", &m) == CHAT_LINE_MSG);
    CHECK(!strcmp(m.text, "huh") && m.nfrags == 1);
    CHECK(chat_parse_line(":Bob!bob@bob.tmi.twitch.tv PRIVMSG #chan :hello world", &m) == CHAT_LINE_MSG);
    CHECK(!strcmp(m.user, "bob") && !strcmp(m.name, "bob") && m.nbadges == 0);
    CHECK(m.nfrags == 1 && frag_is(&m, 0, "hello world", ""));

    /* USERNOTICE with the escapes of tag values (\s \: \\ \r \n, others as themselves, a lone one at the end kept),
     * the user's own text and the notice type */
    CHECK(chat_parse_line("@badges=;color=#FF0000;display-name=Fan;login=fan;msg-id=resub;id=n1;"
                          "system-msg=Fan\\ssubscribed\\:\\sTier\\s1\\\\x\\r\\n\\q\\ :tmi.twitch.tv USERNOTICE #chan "
                          ":nice stream", &m) == CHAT_LINE_MSG);
    CHECK(m.flags == CHAT_NOTICE);
    CHECK(!strcmp(m.user, "fan") && !strcmp(m.msg_id, "resub") && m.notice_type == CHAT_SUB_NORMAL);
    CHECK(!strcmp(m.system, "Fan subscribed; Tier 1\\x\r\nq\\"));
    CHECK(!strcmp(m.text, "nice stream"));
    chat_parse_line("@login=g;msg-id=submysterygift;id=n3 :tmi.twitch.tv USERNOTICE #chan", &m);
    CHECK(m.notice_type == CHAT_SUB_GIFT);
    chat_parse_line("@login=g;msg-id=subgift;id=n4 :tmi.twitch.tv USERNOTICE #chan", &m);
    CHECK(m.notice_type == CHAT_SUB_GIFT);
    chat_parse_line("@login=g;msg-id=announcement;id=n5 :tmi.twitch.tv USERNOTICE #chan :hear ye", &m);
    CHECK(m.notice_type == CHAT_SUB_NONE && (m.flags & CHAT_NOTICE) && m.announcement == CHAT_ANN_PRIMARY);
    chat_parse_line("@login=g;msg-id=announcement;msg-param-color=ORANGE;id=n6 :tmi.twitch.tv USERNOTICE #chan :hear ye", &m);
    CHECK(m.announcement == CHAT_ANN_ORANGE);
    /* the upgrades to a paid sub count as subs, a gift passed on as a gift; a notice of a shared chat's other channel
     * has its type in source-msg-id */
    static const struct { const char *tags; int type, ann; } KINDS[] = {
        { "msg-id=giftpaidupgrade", CHAT_SUB_NORMAL, 0 }, { "msg-id=anongiftpaidupgrade", CHAT_SUB_NORMAL, 0 },
        { "msg-id=primepaidupgrade", CHAT_SUB_NORMAL, 0 }, { "msg-id=communitypayforward", CHAT_SUB_GIFT, 0 },
        { "msg-id=sharedchatnotice;source-msg-id=resub", CHAT_SUB_NORMAL, 0 },
        { "source-msg-id=subgift;msg-id=sharedchatnotice", CHAT_SUB_GIFT, 0 },
        { "msg-id=sharedchatnotice;source-msg-id=announcement;msg-param-color=GREEN", 0, CHAT_ANN_GREEN },
        { "msg-id=sharedchatnotice;source-msg-id=raid", 0, 0 }, { "msg-id=sharedchatnotice", 0, 0 },
        { "msg-id=viewermilestone", 0, 0 },
    };
    for (size_t i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        char l[200];
        snprintf(l, sizeof l, "@login=g;%s;id=k%d :tmi.twitch.tv USERNOTICE #chan :x", KINDS[i].tags, (int)i);
        chat_parse_line(l, &m);
        CHECK(m.notice_type == KINDS[i].type && m.announcement == KINDS[i].ann);
    }

    /* A raid: no text of the user's own, so no fragments */
    CHECK(chat_parse_line("@display-name=Raider;login=raider;msg-id=raid;system-msg=5\\sraiders\\sfrom\\sRaider"
                          "\\shave\\sjoined!;id=n2 :tmi.twitch.tv USERNOTICE #chan", &m) == CHAT_LINE_MSG);
    CHECK(m.flags == CHAT_NOTICE && m.text[0] == 0 && m.nfrags == 0);
    CHECK(!strcmp(m.system, "5 raiders from Raider have joined!"));
    CHECK(!strcmp(m.name, "Raider"));

    /* A text longer than the buffer is cut at a character boundary; an emote behind the cut is left out */
    char *line = malloc(4096);
    int n = sprintf(line, "@emotes=25:0-4,700-704 :x!x@x PRIVMSG #chan :Kappa ");
    for (int i = 0; i < 700; i++)
        n += sprintf(line + n, "\xc3\xa4");
    chat_parse_line(line, &m);
    CHECK(strlen(m.text) == sizeof m.text - 2);    /* 1022: "Kappa " is six bytes, so 1023 would split a character */
    CHECK(((unsigned char)m.text[strlen(m.text) - 1] & 0xC0) == 0x80);
    CHECK(m.nfrags == 2 && frag_is(&m, 0, "Kappa", "25") && m.frags[1].start + m.frags[1].len == (int)strlen(m.text));
    free(line);

    /* Control lines */
    CHECK(chat_parse_line("PING :tmi.twitch.tv", &m) == CHAT_LINE_PING && !strcmp(m.text, "tmi.twitch.tv"));
    CHECK(chat_parse_line(":tmi.twitch.tv RECONNECT", &m) == CHAT_LINE_RECONNECT);
    CHECK(chat_parse_line(":tmi.twitch.tv 366 justinfan1 #chan :End of /NAMES list", &m) == CHAT_LINE_OTHER);
    CHECK(chat_parse_line("@emote-only=0 :tmi.twitch.tv ROOMSTATE #chan", &m) == CHAT_LINE_ROOMSTATE);
    CHECK(chat_parse_line(":a!a@x PRIVMSG #c :text with PING and RECONNECT", &m) == CHAT_LINE_MSG);
    CHECK(chat_parse_line("", &m) == CHAT_LINE_OTHER);
    CHECK(chat_parse_line(NULL, &m) == CHAT_LINE_OTHER);
    CHECK(chat_parse_line("@login=u2;target-msg-id=b :tmi.twitch.tv CLEARMSG #chan :oops", &m) == CHAT_LINE_CLEARMSG);
    CHECK(!strcmp(m.id, "b"));
    CHECK(chat_parse_line("@ban-duration=600 :tmi.twitch.tv CLEARCHAT #chan :U1", &m) == CHAT_LINE_CLEARCHAT);
    CHECK(!strcmp(m.user, "u1"));

    /* ROOMSTATE: all tags after JOIN, later single ones merged */
    ChatRoom r;
    memset(&r, 0, sizeof r);
    r.followers_min = r.slow_s = -1;
    CHECK(chat_parse_room("@emote-only=0;followers-only=-1;r9k=0;room-id=1;slow=0;subs-only=0 :tmi.twitch.tv ROOMSTATE #c", &r));
    CHECK(r.known && !r.emote_only && r.followers_min == -1 && !r.unique && r.slow_s == -1 && !r.subs_only);
    chat_parse_room("@slow=30 :tmi.twitch.tv ROOMSTATE #c", &r);
    chat_parse_room("@followers-only=10;subs-only=1 :tmi.twitch.tv ROOMSTATE #c", &r);
    CHECK(r.slow_s == 30 && r.followers_min == 10 && r.subs_only && !r.emote_only);
    chat_parse_room("@followers-only=0 :tmi.twitch.tv ROOMSTATE #c", &r);
    CHECK(r.followers_min == 0);
    CHECK(!chat_parse_room(":a!a@x PRIVMSG #c :x", &r));

    /* The ring: CLEARMSG removes one message (a notice too), CLEARCHAT a user's or all, never notices */
    chat_leave();
    unsigned v0 = chat_changes();
    chat_feed_line("@id=a :u1!u1@x PRIVMSG #chan :one");
    chat_feed_line("@id=b :u2!u2@x PRIVMSG #chan :two");
    chat_feed_line("@id=c :u1!u1@x PRIVMSG #chan :three");
    chat_feed_line("@id=nn;login=u1;msg-id=sub :tmi.twitch.tv USERNOTICE #chan");
    unsigned v;
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, &v) == 4);
    CHECK(v != v0 && v == chat_changes());
    CHECK(!strcmp(snap[0].text, "one") && !strcmp(snap[2].text, "three"));
    chat_feed_line("@login=u2;target-msg-id=b :tmi.twitch.tv CLEARMSG #chan :two");
    chat_snapshot(snap, CHAT_MAX_MSGS, NULL);
    CHECK(!(snap[0].flags & CHAT_DELETED) && (snap[1].flags & CHAT_DELETED) && !(snap[2].flags & CHAT_DELETED));
    chat_feed_line(":tmi.twitch.tv CLEARCHAT #chan :u1");
    chat_snapshot(snap, CHAT_MAX_MSGS, NULL);
    CHECK((snap[0].flags & CHAT_DELETED) && (snap[2].flags & CHAT_DELETED) && !(snap[3].flags & CHAT_DELETED));
    chat_feed_line("@id=d :u3!u3@x PRIVMSG #chan :four");
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, NULL) == 5 && !(snap[4].flags & CHAT_DELETED));
    chat_feed_line(":tmi.twitch.tv CLEARCHAT #chan");
    chat_snapshot(snap, CHAT_MAX_MSGS, NULL);
    CHECK((snap[4].flags & CHAT_DELETED) && !(snap[3].flags & CHAT_DELETED));
    chat_feed_line("@target-msg-id=nn :tmi.twitch.tv CLEARMSG #chan :");
    chat_snapshot(snap, CHAT_MAX_MSGS, NULL);
    CHECK(snap[3].flags & CHAT_DELETED);
    v = chat_changes();
    chat_feed_line(":tmi.twitch.tv 366 justinfan1 #chan :End of /NAMES list");
    CHECK(chat_changes() == v);     /* lines for nobody leave the ring as it was */
    /* the same id again is ignored */
    chat_feed_line("@id=d :u3!u3@x PRIVMSG #chan :four again");
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, NULL) == 5);
    /* a live /me stays one (Android lost it: EventSub never sets it) */
    chat_feed_line("@id=me :u4!u4@x PRIVMSG #chan :\001ACTION dances\001");
    chat_snapshot(snap, CHAT_MAX_MSGS, NULL);
    CHECK(!strcmp(snap[5].text, "dances") && (snap[5].flags & CHAT_ACTION));

    /* The ring keeps the newest CHAT_MAX_MSGS, oldest first; a smaller snapshot gets the newest */
    chat_leave();
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, NULL) == 0);
    CHECK(chat_state() == CHAT_IDLE);
    char buf[96];
    for (int i = 0; i < CHAT_MAX_MSGS + 50; i++) {
        snprintf(buf, sizeof buf, ":u!u@x PRIVMSG #chan :m%d", i);
        chat_feed_line(buf);
    }
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, NULL) == CHAT_MAX_MSGS);
    CHECK(!strcmp(snap[0].text, "m50") && !strcmp(snap[CHAT_MAX_MSGS - 1].text, "m249"));
    CHECK(chat_snapshot(snap, 5, NULL) == 5 && !strcmp(snap[0].text, "m245") && !strcmp(snap[4].text, "m249"));

    /* The event queue: exists from the first chat_events call, keeps everything in order with its time, wakes once */
    chat_leave();
    unsigned g = chat_gen();
    CHECK(chat_events(ev, 600) == 0);
    emits = 0;
    now = 1700000001000LL;
    chat_feed_line("@id=e1 :u1!u1@x PRIVMSG #chan :hello");
    now = 1700000002000LL;
    chat_feed_line("@slow=10 :tmi.twitch.tv ROOMSTATE #chan");
    chat_feed_line("@target-msg-id=e1 :tmi.twitch.tv CLEARMSG #chan :");
    chat_feed_line(":tmi.twitch.tv CLEARCHAT #chan :u1");
    chat_feed_line("@id=e1 :u1!u1@x PRIVMSG #chan :hello");          /* duplicate: no event */
    chat_feed_line(":tmi.twitch.tv 366 justinfan1 #chan :End");     /* nothing for the queue */
    CHECK(emits == 1 && last_gen == (int)g);
    n = chat_events(ev, 600);
    CHECK(n == 4);
    CHECK(ev[0].kind == CHAT_LINE_MSG && !strcmp(ev[0].msg.text, "hello") && ev[0].wall_ms == 1700000001000LL &&
          ev[0].gen == g);
    CHECK(ev[1].kind == CHAT_LINE_ROOMSTATE && ev[1].room.known && ev[1].room.slow_s == 10 &&
          ev[1].wall_ms == 1700000002000LL);
    CHECK(ev[2].kind == CHAT_LINE_CLEARMSG && !strcmp(ev[2].msg.id, "e1"));
    CHECK(ev[3].kind == CHAT_LINE_CLEARCHAT && !strcmp(ev[3].msg.user, "u1"));
    ChatRoom room;
    CHECK(chat_room(&room) && room.slow_s == 10 && room.followers_min == -1);
    chat_feed_line("@id=e2 :u1!u1@x PRIVMSG #chan :again");
    CHECK(emits == 2);                                              /* drained, so the next one wakes again */
    /* overflow drops the oldest */
    for (int i = 0; i < 300; i++) {
        snprintf(buf, sizeof buf, "@id=o%d :u!u@x PRIVMSG #chan :o%d", i, i);
        chat_feed_line(buf);
    }
    n = chat_events(ev, 600);
    CHECK(n == 256 && !strcmp(ev[255].msg.text, "o299") && !strcmp(ev[0].msg.text, "o44"));
    /* leaving clears ring, queue, room, ids and counts the generation */
    chat_leave();
    CHECK(chat_gen() == g + 1 && !chat_room(&room) && chat_events(ev, 600) == 0);
    chat_feed_line("@id=e1 :u1!u1@x PRIVMSG #chan :hello");          /* ids are per channel */
    CHECK(chat_events(ev, 600) == 1 && ev[0].gen == g + 1);

    /* History: only PRIVMSG, CHAT_HISTORY, in front of the live lines, end marker; reply, bits, highlight and the time
     * it was sent stay, a line removed since is marked */
    chat_leave();
    chat_events(ev, 600);
    chat_feed_line("@id=live1 :viewer!viewer@x PRIVMSG #chan :live first");
    chat_feed_line("@id=h2 :b!b@x PRIVMSG #chan :live copy of a history line");
    const char *hist[] = {
        ("@id=h1;bits=50;reply-parent-msg-id=x;reply-parent-user-login=y;msg-id=highlighted-message;"
         "tmi-sent-ts=1700000000500;badges=partner/1,moderator/1 :a!a@x PRIVMSG #chan :\001ACTION old one\001"),
        "@historical=1;id=h3;rm-deleted=1;rm-received-ts=1700000000700 :c!c@x PRIVMSG #chan :removed since",
        "@login=a;msg-id=sub;id=hn :tmi.twitch.tv USERNOTICE #chan :not used",
        "@target-msg-id=h1 :tmi.twitch.tv CLEARMSG #chan :",
        "@id=h2 :b!b@x PRIVMSG #chan :live copy of a history line",
    };
    now = 1700000005000LL;
    chat_add_history(NULL, hist, 5);
    n = chat_snapshot(snap, CHAT_MAX_MSGS, NULL);
    CHECK(n == 4);
    CHECK(!strcmp(snap[0].id, "h1") &&
          snap[0].flags == (CHAT_HISTORY | CHAT_ACTION | CHAT_HIGHLIGHTED | CHAT_PARTNER | CHAT_MOD));
    CHECK(snap[0].bits == 50 && !strcmp(snap[0].reply_id, "x") && !strcmp(snap[0].reply_name, "y"));
    CHECK(!strcmp(snap[1].id, "h3") && snap[1].flags == (CHAT_HISTORY | CHAT_DELETED));
    CHECK(!strcmp(snap[2].id, "live1") && !strcmp(snap[3].id, "h2") && !(snap[3].flags & CHAT_HISTORY));
    n = chat_events(ev, 600);
    CHECK(n == 5);       /* the two live lines, the two new history lines, the marker */
    CHECK(!strcmp(ev[2].msg.id, "h1") && (ev[2].msg.flags & CHAT_HISTORY) && ev[2].wall_ms == 1700000000500LL);
    CHECK(!strcmp(ev[3].msg.id, "h3") && (ev[3].msg.flags & CHAT_DELETED) && ev[3].wall_ms == now);
    CHECK(ev[4].kind == CHAT_LINE_MSG && ev[4].msg.sys == CHAT_SYS_HISTORY_END &&
          ev[4].msg.flags == (CHAT_SYSTEM | CHAT_NOTICE | CHAT_HISTORY) && ev[4].msg.text[0] == 0);
    /* no PRIVMSG in the history: no marker */
    const char *none[] = { "@login=a;msg-id=sub;id=x9 :tmi.twitch.tv USERNOTICE #chan" };
    chat_add_history(NULL, none, 1);
    CHECK(chat_events(ev, 600) == 0);
    /* another channel's history is ignored */
    chat_add_history("someoneelse", hist, 1);
    CHECK(chat_events(ev, 600) == 0);

    /* An answer with far too many lines: only the newest CHAT_MAX_MSGS are read (n * sizeof
     * ChatMsg wrapped around on the 32-bit builds) */
    enum { MANY = 5000, EMPTY = 1100000 };
    static char many[MANY][72];
    const char **lines = malloc(EMPTY * sizeof *lines);
    CHECK(lines != NULL);
    for (int i = 0; i < MANY; i++) {
        snprintf(many[i], sizeof many[i], "@id=m%d :u!u@x PRIVMSG #chan :old %d", i, i);
        lines[i] = many[i];
    }
    chat_leave();
    chat_add_history(NULL, lines, MANY);
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, NULL) == CHAT_MAX_MSGS);
    CHECK(!strcmp(snap[0].text, "old 4800") && !strcmp(snap[CHAT_MAX_MSGS - 1].text, "old 4999"));
    n = chat_events(ev, 600);
    CHECK(n == CHAT_MAX_MSGS + 1 && !strcmp(ev[0].msg.id, "m4800") &&
          ev[CHAT_MAX_MSGS].msg.sys == CHAT_SYS_HISTORY_END);
    for (int i = 0; i < EMPTY; i++)
        lines[i] = "";
    chat_leave();
    chat_add_history(NULL, lines, EMPTY);
    CHECK(chat_snapshot(snap, CHAT_MAX_MSGS, NULL) == 0 && chat_events(ev, 600) == 0);
    free(lines);
    chat_leave();

    /* the first message in a channel */
    chat_parse_line("@first-msg=1;id=f1 :a!a@x PRIVMSG #chan :hi", &m);
    CHECK(m.flags & CHAT_FIRST);
    chat_parse_line("@first-msg=0;id=f2 :a!a@x PRIVMSG #chan :hi", &m);
    CHECK(!(m.flags & CHAT_FIRST));
    /* a shared chat: the badges of the channel it was written in, but not the ones that channel draws itself; what the
     * chatter is here stays */
    chat_parse_line("@badges=vip/1;room-id=11;source-room-id=22;source-badges=moderator/1,subscriber/12,partner/1;id=s1 "
                    ":a!a@x PRIVMSG #chan :hi", &m);
    CHECK((m.flags & CHAT_FOREIGN) && !strcmp(m.source_room, "22"));
    CHECK(m.nbadges == 2 && !strcmp(m.badges[0].set, "moderator") && !strcmp(m.badges[1].set, "partner"));
    CHECK((m.flags & CHAT_VIP) && !(m.flags & CHAT_MOD));
    chat_parse_line("@badges=vip/1;room-id=11;source-room-id=11;source-badges=vip/1;id=s2 :a!a@x PRIVMSG #chan :hi", &m);
    CHECK(!(m.flags & CHAT_FOREIGN) && !m.source_room[0] && m.nbadges == 1);
    /* GIFs: "start-end|id|url" in code points, the URL unchanged, only the first one, only Giphy */
#define GIF "https://media4.giphy.com/media/joS/giphy.gif?cid=a,b&ep=v1"
    chat_parse_line("@gifs=2-6|joS|" GIF ",8-9|x|https://media.giphy.com/2.gif;id=g1 :a!a@x PRIVMSG #chan :\xc3\xa4 [gif] zz", &m);
    CHECK(!strcmp(m.gif_url, GIF) && m.gif_start == 3 && m.gif_len == 5 && !strcmp(m.text, "\xc3\xa4 [gif] zz"));
    static const char *const NOT[] = { "0-4|x|http://media.giphy.com/1.gif", "0-4|x|https://giphy.com.evil.com/1.gif",
        "0-4|x|https://evilgiphy.com/1.gif", "0-4|x|https://a@evil.com/.giphy.com", "0-4|x|https://media.giphy.com@evil.com/1.gif",
        "9-20|x|https://media.giphy.com/1.gif", "4-0|x|https://media.giphy.com/1.gif", "0-4|x", "" };
    for (int i = 0; i < (int)(sizeof NOT / sizeof NOT[0]); i++) {
        char line[300];
        snprintf(line, sizeof line, "@gifs=%s;id=n%d :a!a@x PRIVMSG #chan :[gif]", NOT[i], i);
        chat_parse_line(line, &m);
        CHECK(!m.gif_url[0]);
    }

    printf("test_chat: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
