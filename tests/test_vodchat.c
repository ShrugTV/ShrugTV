/* LINK: chatdelay.c chatcolor.c utf.c unicode_tables.c */
/*
 * Unit test of src/chat/vodchat.c and src/chat/chatdelay.c (P28; chat-16, chat-19, chat-20, chat-v4, chat-v5):
 * VodChatPacerTest, ChatDelayTest and ClipSourceTest of the Android app ported 1:1 (a fake media clock: the position
 * and the wall clock are passed in), plus the comment page parser (VodChatClient: names, emotes, badges, notices).
 * The running part of vodchat.c (jobs, GQL) is linked too; its kernel calls are stubbed below and never reached.
 */
#define SDL_MAIN_HANDLED
#define VODCHAT_DECLS_ONLY
#include "vodchat.c"
#define CHATDELAY_DECLS_ONLY
#include "chatdelay.c"

#include "app.h"
#include "clock.h"
#include "jobs.h"
#include "log.h"
#include "tapi.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* kernel stubs for the running part (not called by these tests) */
void app_dirty(void) {}
Uint32 now_ms(void) { return 0; }
Job *jobs_submit(JobPrio p, unsigned group, const char *tag, JobRun run, JobDone done, void *ud)
{
    (void)p; (void)group; (void)tag; (void)run;
    done(ud, 1);
    return NULL;
}
void jobs_drop_group(unsigned group) { (void)group; }
int tapi_gql(const TapiOpts *o, const char *body, Sj **root) { (void)o; (void)body; *root = NULL; return 0; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static long long clock_ms;
static VodPacer P;
static VodMsg due[64];

static VodMsg msg(int offset, const char *id)
{
    VodMsg m;
    memset(&m, 0, sizeof m);
    char def[16];
    snprintf(def, sizeof def, "id%d", offset);
    snprintf(m.m.id, sizeof m.m.id, "%s", id ? id : def);
    snprintf(m.m.text, sizeof m.m.text, "m%d", offset);
    m.offset = offset;
    return m;
}

static void on(int offset, const char *id)
{
    VodMsg m = msg(offset, id);
    vp_on_message(&P, &m);
}

static VodStep tick(double pos) { return vp_tick(&P, pos, clock_ms, due, 64); }

static void fresh(void)
{
    vp_free(&P);
    vp_init(&P);
    clock_ms = 0;
}

/* the texts of the due messages joined by ',' */
static const char *texts(VodStep s)
{
    static char b[256];
    b[0] = 0;
    for (int i = 0; i < s.ndue; i++) {
        if (i) strcat(b, ",");
        strcat(b, due[i].m.text);
    }
    return b;
}

static void pacer_tests(void)
{
    /* first tick asks for the page at the position */
    fresh();
    VodStep s = tick(100);
    CHECK(s.reset && s.fetch == 100 && s.ndue == 0);

    /* messages come out when the position passes their offset, in order */
    fresh();
    tick(100);
    on(104, NULL); on(102, NULL); on(110, NULL);
    CHECK(!strcmp(texts(tick(101)), ""));
    CHECK(!strcmp(texts(tick(102)), "m102"));
    CHECK(!strcmp(texts(tick(105)), "m104"));

    /* repeated ids from overlapping pages are ignored */
    fresh();
    tick(100);
    on(101, "a"); on(101, "a");
    CHECK(tick(102).ndue == 1);

    /* stale messages are skipped instead of shown in a burst */
    fresh();
    tick(100);
    on(80, NULL); on(95, NULL); on(99, NULL);
    CHECK(!strcmp(texts(tick(101)), "m95,m99"));

    /* next page behind the last offset, at most every 3 s */
    fresh();
    CHECK(tick(100).fetch == 100);
    on(104, NULL); on(112, NULL);
    clock_ms += 1000;
    CHECK(tick(101).fetch == -1);
    clock_ms += 3000;
    CHECK(tick(102).fetch == 113);

    /* nothing is requested while enough is waiting */
    fresh();
    tick(100);
    on(140, NULL);
    clock_ms += 4000;
    CHECK(tick(101).fetch == -1);

    /* a page that arrives after a jump does not move the fetch point */
    fresh();
    tick(15);
    tick(1820);
    on(40, NULL); on(60, NULL);
    clock_ms += 3000;
    CHECK(tick(1821).fetch == 1821);

    /* a jump starts over; the old ids may come again */
    fresh();
    tick(100);
    on(150, NULL);
    clock_ms += 4000;
    s = tick(600);
    CHECK(s.reset && s.fetch == 600);
    on(601, "id150");
    CHECK(tick(602).ndue == 1);

    /* playback speed up to two times is not a jump; a step back of 2 s neither, 3 s is */
    fresh();
    tick(100);
    CHECK(!tick(102).reset);
    CHECK(!tick(104).reset);
    CHECK(!tick(102).reset);
    CHECK(tick(99).reset);

    /* more due than max: the newest max are handed out */
    fresh();
    tick(100);
    for (int i = 0; i < 10; i++) {
        char id[8];
        snprintf(id, sizeof id, "x%d", i);
        VodMsg m = msg(101, id);
        vp_on_message(&P, &m);
    }
    s = vp_tick(&P, 102, clock_ms, due, 4);
    CHECK(s.ndue == 4 && P.n == 0);

    /* many messages: the seen set grows */
    fresh();
    tick(0);
    for (int i = 0; i < 3000; i++) {
        char id[16];
        snprintf(id, sizeof id, "n%d", i);
        VodMsg m = msg(1, id);
        vp_on_message(&P, &m);
    }
    on(1, "n2999");
    CHECK(P.n == 3000);
    vp_free(&P);
}

static void delay_tests(void)
{
    ChatDelay d;
    /* automatic delay follows the live offset minus the viewer lead */
    chatdelay_init(&d, 1, 0);
    CHECK(chatdelay_due(&d, 1000, 7500) - 1000 == 5500);
    /* fixed is used as it is, zero switches it off */
    chatdelay_init(&d, 0, 3000);
    CHECK(chatdelay_due(&d, 0, 9000) == 3000);
    chatdelay_init(&d, 0, 0);
    CHECK(chatdelay_due(&d, 0, 9000) == 0);
    /* without a usable offset the last value stays, at first no delay */
    chatdelay_init(&d, 1, 0);
    CHECK(chatdelay_due(&d, 0, -1) == 0);
    CHECK(chatdelay_due(&d, 10000, 6000) - 10000 == 4000);
    CHECK(chatdelay_due(&d, 20000, -1) - 20000 == 4000);
    CHECK(chatdelay_current_ms(&d) == 4000);
    /* smoothing (3 s + m) / 4 */
    CHECK(chatdelay_due(&d, 30000, 10000) - 30000 == (6000 * 3 + 10000) / 4 - 2000);
    /* a shrinking latency never reorders messages */
    chatdelay_init(&d, 1, 0);
    long long first = chatdelay_due(&d, 0, 10000);
    long long second = chatdelay_due(&d, 10, 2000);
    CHECK(second >= first);
    /* implausible offsets are ignored */
    chatdelay_init(&d, 1, 0);
    chatdelay_due(&d, 0, 120000);
    CHECK(chatdelay_current_ms(&d) == 0);
    chatdelay_due(&d, 0, 7000);
    CHECK(chatdelay_current_ms(&d) == 5000);
}

static void clip_tests(void)
{
    long long vid = 0;
    double off = 0;
    CHECK(vodchat_parse_clip("{\"data\":{\"clip\":{\"videoOffsetSeconds\":1820,\"video\":{\"id\":\"2924941995\"},"
                             "\"broadcaster\":{\"id\":\"22484632\",\"login\":\"forsen\",\"displayName\":\"forsen\"}}}}",
                             &vid, &off) == 1);
    CHECK(vid == 2924941995LL && off == 1820);
    CHECK(vodchat_parse_clip("{\"data\":{\"clip\":{\"videoOffsetSeconds\":null,\"video\":null,\"broadcaster\":"
                             "{\"id\":\"1\",\"login\":\"x\",\"displayName\":\"X\"}}}}", &vid, &off) != 1);
    CHECK(vodchat_parse_clip("{\"data\":{\"clip\":{\"videoOffsetSeconds\":12,\"video\":{\"id\":\"0\"}}}}", &vid, &off) != 1);
    CHECK(vodchat_parse_clip("{\"data\":{\"clip\":null}}", &vid, &off) != 1);
    CHECK(vodchat_parse_clip("{\"errors\":[{\"message\":\"failed integrity check\"}]}", &vid, &off) != 1);
    CHECK(vodchat_parse_clip("not json", &vid, &off) == -1);
    CHECK(vodchat_parse_clip("{\"data\":{\"clip\":{\"video\":{\"id\":\"5\"}}}}", &vid, &off) != 1);
}

static void page_tests(void)
{
    const char *page =
        "{\"data\":{\"video\":{\"comments\":{\"edges\":["
        "{\"node\":{\"id\":\"c1\",\"contentOffsetSeconds\":12,\"commenter\":{\"displayName\":\"Alice\"},"
        "\"message\":{\"fragments\":[{\"text\":\"hi \",\"emote\":null},{\"text\":\"Kappa\",\"emote\":{\"id\":\"25;3;7\"}}],"
        "\"userBadges\":[{\"setID\":\"subscriber\",\"version\":\"12\"},{\"setID\":\"moderator\",\"version\":\"1\"}],"
        "\"userColor\":\"#FF0000\"}}},"
        "{\"node\":{\"id\":\"c2\",\"contentOffsetSeconds\":13,\"commenter\":null,\"message\":{\"fragments\":[]}}},"
        "{\"node\":{\"id\":\"c3\",\"contentOffsetSeconds\":14,\"commenter\":{\"displayName\":null},"
        "\"message\":{\"fragments\":[{\"text\":\"Bob subscribed at Tier 1. They've subscribed for 3 months!\"}],"
        "\"userBadges\":[],\"userColor\":null}}},"
        "{\"node\":{\"id\":\"c4\",\"contentOffsetSeconds\":15,\"commenter\":{\"displayName\":\"Carl\"},"
        "\"message\":{\"fragments\":[{\"text\":\"Carl gifted a Tier 1 sub to Dana!\"}],\"userBadges\":[{\"setID\":\"vip\"}]}}}"
        "]}}}}";
    VodMsg *v = NULL;
    int n = vodchat_parse_page(page, &v);
    CHECK(n == 3);
    if (n == 3) {
        CHECK(!strcmp(v[0].m.id, "c1") && v[0].offset == 12 && v[0].m.sent_ms == 12000);
        CHECK(!strcmp(v[0].m.name, "Alice") && !strcmp(v[0].m.text, "hi Kappa"));
        CHECK(v[0].m.nfrags == 1 && v[0].m.frags[0].start == 3 && v[0].m.frags[0].len == 5 &&
              !strcmp(v[0].m.frags[0].emote, "25"));
        CHECK((v[0].m.flags & CHAT_SUBSCRIBER) && (v[0].m.flags & CHAT_MOD) && !(v[0].m.flags & CHAT_VIP));
        CHECK(v[0].m.nbadges == 1 && !strcmp(v[0].m.badges[0].version, "12"));
        CHECK((v[0].m.color & 0xFFFFFFu) == 0xFF0000u);
        /* null display name: "Error"; not a notice because the name does not match the text */
        CHECK(!strcmp(v[1].m.name, "Error") && !(v[1].m.flags & CHAT_NOTICE));
        /* gift comment: a notice with the comment as its text, offset kept */
        CHECK((v[2].m.flags & CHAT_NOTICE) && v[2].m.notice_type == CHAT_SUB_GIFT && v[2].m.text[0] == 0 &&
              strstr(v[2].m.system, "gifted a Tier 1") && v[2].m.sent_ms == 15000);
    }
    free(v);
    /* a sub comment of the named user is a notice */
    const char *sub = "{\"data\":{\"video\":{\"comments\":{\"edges\":[{\"node\":{\"id\":\"s\",\"contentOffsetSeconds\":5,"
                      "\"commenter\":{\"displayName\":\"Bob\"},\"message\":{\"fragments\":[{\"text\":"
                      "\"Bob subscribed with Prime. They've subscribed for 2 months!\"}]}}}]}}}}";
    n = vodchat_parse_page(sub, &v);
    CHECK(n == 1 && (v[0].m.flags & CHAT_NOTICE) && v[0].m.notice_type == CHAT_SUB_NORMAL);
    free(v);
    CHECK(vodchat_parse_page("{\"data\":{\"video\":null}}", &v) == 0 && v == NULL);
    CHECK(vodchat_parse_page("{", &v) == -1);
    char body[512];
    vodchat_page_body(2924941995LL, 1820, body, sizeof body);
    CHECK(strstr(body, "\"videoID\":\"2924941995\"") && strstr(body, "\"contentOffsetSeconds\":1820"));
}

int main(void)
{
    vp_init(&P);
    pacer_tests();
    delay_tests();
    clip_tests();
    page_tests();
    printf("test_vodchat: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
