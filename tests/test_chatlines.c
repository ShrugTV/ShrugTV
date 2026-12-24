/* LINK: chatfilter.c utf.c unicode_tables.c */
/* NEEDS-CONTRACT: prefs.h */
/*
 * Unit test of src/chat/chatlines.c (P17, chat-10, chat-13, chat-15, chat-v2): the Android test ChatViewModelTest
 * ported case by case, ReplyPreviewTest's numbers, mergeKey against values computed from the Kotlin (transcribed to
 * Java, JBR 25, 2026-12-01: Character.getType, Kotlin trim, \s+ with Unicode classes as ICU has them), the notice text
 * of LiveChatClient.dispatchNotice and the history placement.
 */
#include "chatlines.h"
#include "prefs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* chatfilter.c's prefs reader is not used here */
const char *pref_str(PrefId id) { (void)id; return ""; }
int pref_bool(PrefId id) { (void)id; return 0; }

static const struct { const char *text, *key; } KEYS[] = {
    { "  Hello   World  ", "hello world" },
    { "!stuhl\xf3" "\xa0" "\x80" "\x80", "!stuhl" },
    { "!STUHL", "!stuhl" },
    { "a\xcd" "\x8f" "b", "ab" },
    { "e\xcc" "\x81", "e" },
    { "\xe2" "\x80" "\x8b" "zero\xe2" "\x80" "\x8b" "width\xe2" "\x80" "\x8b", "zerowidth" },
    { "\xc2" "\xa0" "nbsp\xc2" "\xa0", "nbsp" },
    { "x\xe3" "\x80" "\x80" "y", "x y" },
    { "", NULL },
    { "   ", NULL },
    { "\xcd" "\xb8" "unassigned", "unassigned" },
    { "MiXeD\x09" "Tab\x0a" "Line", "mixed tab line" },
    { "STRASSE stra\xc3" "\x9f" "e", "strasse stra\xc3" "\x9f" "e" },
};

static ChatMsg mk(const char *id, const char *login, const char *text, unsigned flags)
{
    ChatMsg m;
    memset(&m, 0, sizeof m);
    snprintf(m.id, sizeof m.id, "%s", id);
    snprintf(m.user, sizeof m.user, "%s", login);
    snprintf(m.name, sizeof m.name, "%s", login);
    snprintf(m.text, sizeof m.text, "%s", text);
    m.flags = flags;
    return m;
}

static ChatMsg num(int i, const char *login, int notice)
{
    char id[16], text[16], who[16];
    snprintf(id, sizeof id, "id%d", i);
    snprintf(text, sizeof text, "m%d", i);
    snprintf(who, sizeof who, "u%d", i);
    return mk(id, login ? login : who, text, notice ? CHAT_NOTICE : 0);
}

int main(void)
{
    static ChatLines vm;
    char key[256];

    /* mergeKey */
    int differ = 0;
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
        int ok = chat_merge_key(KEYS[i].text, key, sizeof key);
        if (KEYS[i].key ? !ok || strcmp(key, KEYS[i].key) : ok) {
            printf("mergeKey case %d: '%s'\n", (int)i, ok ? key : "(none)");
            differ++;
        }
    }
    CHECK(differ == 0);
    CHECK(!chat_merge_key("   ", key, sizeof key));
    CHECK(chat_merge_key(" A   b ", key, sizeof key) && !strcmp(key, "a b"));
    CHECK(chat_merge_key("!stuhl \xf3\xa0\x80\x80", key, sizeof key) && !strcmp(key, "!stuhl"));
    CHECK(chat_merge_key("!stuhl\xcd\x8f", key, sizeof key) && !strcmp(key, "!stuhl"));
    CHECK(chat_merge_key("!st\xe2\x80\x8buhl", key, sizeof key) && !strcmp(key, "!stuhl"));

    /* list is capped and ids keep growing */
    CHECK(chatlines_init(&vm, 0) == 0);
    for (int i = 0; i < 250; i++) {
        ChatMsg m = num(i, NULL, 0);
        chatlines_add(&vm, &m, 0, 0);
    }
    CHECK(vm.n == CHATLINES_MAX && !strcmp(vm.v[vm.n - 1].msg.text, "m249"));
    int growing = 1;
    for (int i = 1; i < vm.n; i++) growing &= vm.v[i].id > vm.v[i - 1].id;
    CHECK(growing);
    /* the remembered ids are the last 200: id49 is forgotten, id50 still known */
    ChatMsg again = num(50, NULL, 0);
    CHECK(chatlines_add(&vm, &again, 0, 0) == 0);
    again = num(49, NULL, 0);
    CHECK(chatlines_add(&vm, &again, 0, 0) == 1);

    /* duplicate ids are dropped; messages without an id never */
    chatlines_clear(&vm);
    ChatMsg a = num(1, NULL, 0);
    CHECK(chatlines_add(&vm, &a, 0, 0) == 1 && chatlines_add(&vm, &a, 0, 0) == 0 && vm.n == 1);
    ChatMsg noid = mk("", "x", "same", 0);
    CHECK(chatlines_add(&vm, &noid, 0, 0) == 1 && chatlines_add(&vm, &noid, 0, 0) == 1 && vm.n == 3);

    /* delete marks one message (notices too) */
    chatlines_clear(&vm);
    ChatMsg m1 = num(1, NULL, 0), m2 = num(2, NULL, 1);
    chatlines_add(&vm, &m1, 0, 0);
    chatlines_add(&vm, &m2, 0, 0);
    CHECK(chatlines_delete_id(&vm, "id2") == 1 && !vm.v[0].deleted && vm.v[1].deleted);

    /* timeout marks every message of the user, case-insensitive, not notices */
    chatlines_clear(&vm);
    ChatMsg t1 = num(1, "troll", 0), t2 = num(2, "nice", 0), t3 = num(3, "troll", 0), t4 = num(4, "troll", 1);
    chatlines_add(&vm, &t1, 0, 0);
    chatlines_add(&vm, &t2, 0, 0);
    chatlines_add(&vm, &t3, 0, 0);
    chatlines_add(&vm, &t4, 0, 0);
    chatlines_clear_user(&vm, "Troll");
    CHECK(vm.v[0].deleted && !vm.v[1].deleted && vm.v[2].deleted && !vm.v[3].deleted);

    /* clear keeps notices */
    chatlines_clear(&vm);
    m2 = num(2, NULL, 1);
    chatlines_add(&vm, &m1, 0, 0);
    chatlines_add(&vm, &m2, 0, 0);
    chatlines_clear_all(&vm);
    CHECK(vm.v[0].deleted && !vm.v[1].deleted);

    /* room settings are kept until clear */
    ChatEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = CHAT_LINE_ROOMSTATE;
    ev.room.known = 1;
    ev.room.slow_s = 30;
    ev.room.followers_min = -1;
    CHECK(chatlines_apply(&vm, &ev, NULL, 0) == 1 && vm.room.slow_s == 30);
    chatlines_clear(&vm);
    CHECK(!vm.room.known);
    chatlines_free(&vm);

    /* identical texts merge into one line with a counter while the window runs */
    chatlines_init(&vm, 10000);
    ChatMsg s1 = mk("s1", "u1", "!100", 0), s2 = mk("s2", "u2", "!100 ", 0), s3 = mk("s3", "u3", "hallo", 0),
            s4 = mk("s4", "u4", "!100", 0), s5 = mk("s5", "u5", "!100", 0), s6 = mk("s6", "u6", "!100", 0);
    chatlines_add(&vm, &s1, 0, 0);
    CHECK(chatlines_add(&vm, &s2, 2000, 0) == 2);
    chatlines_add(&vm, &s3, 3000, 0);
    chatlines_add(&vm, &s4, 9000, 0);
    CHECK(vm.n == 2 && vm.v[0].repeat == 3 && !strcmp(vm.v[1].msg.text, "hallo"));
    chatlines_add(&vm, &s5, 18500, 0);           /* the window counts from the last repetition: 9 s + 10 s */
    CHECK(vm.n == 2 && vm.v[0].repeat == 4 && vm.v[0].last_ms == 18500);
    chatlines_add(&vm, &s6, 40000, 0);
    CHECK(vm.n == 3);
    /* a merged repeat still enters its id */
    CHECK(chatlines_add(&vm, &s2, 41000, 0) == 0);
    chatlines_free(&vm);

    /* merging is off by default and ignores deleted lines and notices */
    chatlines_init(&vm, 0);
    s1 = mk("a1", "u1", "!100", 0);
    s2 = mk("a2", "u2", "!100", 0);
    chatlines_add(&vm, &s1, 0, 0);
    chatlines_add(&vm, &s2, 0, 0);
    CHECK(vm.n == 2);
    chatlines_free(&vm);
    chatlines_init(&vm, 10000);
    s3 = mk("b3", "u3", "spam", 0);
    s4 = mk("b4", "u4", "spam", 0);
    chatlines_add(&vm, &s3, 0, 0);
    chatlines_delete_id(&vm, "b3");
    chatlines_add(&vm, &s4, 0, 0);
    CHECK(vm.n == 2);
    ChatMsg n1 = mk("n1", "u", "hype", CHAT_NOTICE), n2 = mk("n2", "u", "hype", 0), n3 = mk("n3", "u", "hype", CHAT_NOTICE);
    chatlines_add(&vm, &n1, 0, 0);
    chatlines_add(&vm, &n2, 0, 0);
    chatlines_add(&vm, &n3, 0, 0);
    CHECK(vm.n == 5);                             /* a notice neither merges nor is merged into */
    /* only the last 30 lines are searched */
    chatlines_clear(&vm);
    ChatMsg first = mk("f", "u", "old", 0);
    chatlines_add(&vm, &first, 0, 0);
    for (int i = 0; i < 30; i++) {
        ChatMsg x = num(100 + i, NULL, 0);
        chatlines_add(&vm, &x, 0, 0);
    }
    ChatMsg late = mk("late", "u", "OLD", 0);
    CHECK(chatlines_add(&vm, &late, 0, 0) == 1);
    ChatMsg later = mk("later", "u", "old", 0);
    CHECK(chatlines_add(&vm, &later, 0, 0) == 2 && vm.v[vm.n - 1].repeat == 2);   /* the newest match wins */
    chatlines_free(&vm);

    /* history lines go in front of live lines that came first; the marker after them */
    chatlines_init(&vm, 0);
    ChatMsg live1 = mk("L1", "a", "live one", 0), h1 = mk("H1", "b", "old one", CHAT_HISTORY),
            h2 = mk("H2", "c", "old two", CHAT_HISTORY), mark = mk("", "", "", CHAT_SYSTEM | CHAT_NOTICE | CHAT_HISTORY);
    mark.sys = CHAT_SYS_HISTORY_END;
    chatlines_add(&vm, &live1, 0, 0);
    chatlines_add(&vm, &h1, 0, 0);
    chatlines_add(&vm, &h2, 0, 0);
    chatlines_add(&vm, &mark, 0, 0);
    CHECK(vm.n == 4 && !strcmp(vm.v[0].msg.id, "H1") && !strcmp(vm.v[1].msg.id, "H2") &&
          vm.v[2].msg.sys == CHAT_SYS_HISTORY_END && !strcmp(vm.v[3].msg.id, "L1"));
    /* a history copy of a live message is dropped (the id is known) */
    ChatMsg hl = mk("L1", "a", "live one", CHAT_HISTORY);
    CHECK(chatlines_add(&vm, &hl, 0, 0) == 0);
    chatlines_free(&vm);
    /* a history line removed before is a deleted one from the start and never counts as a repetition */
    chatlines_init(&vm, 10000);
    ChatMsg gone = mk("G1", "a", "spam", CHAT_HISTORY), gone2 = mk("G2", "b", "spam", CHAT_HISTORY | CHAT_DELETED);
    chatlines_add(&vm, &gone, 0, 0);
    CHECK(chatlines_add(&vm, &gone2, 0, 0) == 1 && vm.n == 2 && !vm.v[0].deleted && vm.v[1].deleted);
    chatlines_free(&vm);

    /* apply: the filter runs on messages, not on client lines */
    chatlines_init(&vm, 0);
    ChatFilter f;
    memset(&f, 0, sizeof f);
    chatfilter_set(&f, "blocked", "", 0, 1, 0, 0);
    memset(&ev, 0, sizeof ev);
    ev.kind = CHAT_LINE_MSG;
    ev.wall_ms = 1700000000000LL;
    ev.msg = mk("x1", "blocked", "hi", 0);
    CHECK(chatlines_apply(&vm, &ev, &f, 5) == 0 && vm.n == 0);
    ev.msg = mk("x2", "fine", "hi", 0);
    CHECK(chatlines_apply(&vm, &ev, &f, 5) == 1 && vm.n == 1 && vm.v[0].wall_ms == 1700000000000LL && vm.v[0].added_ms == 5);
    ev.msg = mk("", "", "", CHAT_SYSTEM);
    ev.msg.sys = CHAT_SYS_CONNECTED;
    CHECK(chatlines_apply(&vm, &ev, &f, 6) == 1 && vm.n == 2);
    ev.msg = mk("s", "x", "", CHAT_NOTICE);
    ev.msg.notice_type = CHAT_SUB_NORMAL;
    CHECK(chatlines_apply(&vm, &ev, &f, 7) == 0);          /* sub notices hidden by default */
    /* a dropped message does not enter the remembered ids (the processor runs first) */
    ev.msg = mk("x1", "other", "hi", 0);
    CHECK(chatlines_apply(&vm, &ev, &f, 8) == 1);
    memset(&ev, 0, sizeof ev);
    ev.kind = CHAT_LINE_CLEARMSG;
    snprintf(ev.msg.id, sizeof ev.msg.id, "x2");
    CHECK(chatlines_apply(&vm, &ev, &f, 9) == 1 && vm.v[0].deleted);
    ev.kind = CHAT_LINE_CLEARCHAT;
    ev.msg.id[0] = 0;
    CHECK(chatlines_apply(&vm, &ev, &f, 9) == 1);
    chatfilter_free(&f);
    chatlines_free(&vm);

    /* held: up to 500 lines stay, then a tenth goes at once; back at 200 the newest are left */
    CHECK(chatlines_init(&vm, 0) == 0 && vm.max == CHATLINES_MAX);
    CHECK(chatlines_set_max(&vm, CHATLINES_HELD) == 0);
    for (int i = 0; i < CHATLINES_HELD; i++) {
        char id[16];
        snprintf(id, sizeof id, "h%d", i);
        ChatMsg hm = mk(id, "u", "line", 0);
        chatlines_add(&vm, &hm, i, i);
    }
    CHECK(vm.n == CHATLINES_HELD && vm.v[0].id == 0);
    ChatMsg one = mk("h-more", "u", "line", 0);
    CHECK(chatlines_add(&vm, &one, 1, 1) == 1);
    CHECK(vm.n == CHATLINES_HELD - CHATLINES_HELD / 10 + 1 && vm.v[0].id == CHATLINES_HELD / 10);
    CHECK(vm.v[vm.n - 1].id == CHATLINES_HELD);
    CHECK(chatlines_set_max(&vm, CHATLINES_MAX) == 0 && vm.n == CHATLINES_MAX && vm.v[vm.n - 1].id == CHATLINES_HELD);
    one = mk("h-last", "u", "line", 0);
    CHECK(chatlines_add(&vm, &one, 1, 1) == 1 && vm.n == CHATLINES_MAX && vm.v[vm.n - 1].id == CHATLINES_HELD + 1);
    chatlines_free(&vm);

    /* notice text (dispatchNotice) */
    char out[512];
    ChatMsg nt = mk("", "x", "Great stream!", CHAT_NOTICE), sp = mk("", "x", " \xC2\xA0 ", CHAT_NOTICE);
    CHECK(chatline_has_text(&nt) && !chatline_has_text(&sp));
    snprintf(nt.system, sizeof nt.system, "X subscribed for 3 months!");
    CHECK(chatline_notice_text(&nt, out, sizeof out) && !strcmp(out, "X subscribed for 3 months! Great stream!"));
    nt.text[0] = 0;
    CHECK(chatline_notice_text(&nt, out, sizeof out) && !strcmp(out, "X subscribed for 3 months!"));
    snprintf(nt.text, sizeof nt.text, "   ");
    CHECK(chatline_notice_text(&nt, out, sizeof out) && !strcmp(out, "X subscribed for 3 months!"));
    nt.system[0] = 0;
    snprintf(nt.text, sizeof nt.text, "only text");
    CHECK(chatline_notice_text(&nt, out, sizeof out) && !strcmp(out, "only text"));
    nt.text[0] = 0;
    CHECK(!chatline_notice_text(&nt, out, sizeof out));

    /* reply preview (ReplyPreviewTest): room = max(10, chars - len(name)) UTF-16 units, else cut + ellipsis */
    ChatMsg rp = mk("r", "bob", "yes", 0);
    snprintf(rp.reply_id, sizeof rp.reply_id, "p1");
    snprintf(rp.reply_name, sizeof rp.reply_name, "Alice");
    snprintf(rp.reply_body, sizeof rp.reply_body, "I think the boss needs a different strategy on the third phase");
    CHECK(chatline_reply_body(&rp, 78, out, sizeof out) && !strcmp(out, rp.reply_body));
    memset(rp.reply_body, 'y', 200);
    rp.reply_body[200] = 0;
    CHECK(chatline_reply_body(&rp, 40, out, sizeof out) && strlen(out) == 34 + 3 && !strcmp(out + 34, "\xe2\x80\xa6"));
    rp.reply_body[255] = 0;
    memset(rp.reply_body, 'y', 200);
    CHECK(chatline_reply_body(&rp, 200, out, sizeof out) && strlen(out) == 194 + 3);
    memset(rp.reply_name, 'N', 60);
    rp.reply_name[60] = 0;
    CHECK(chatline_reply_body(&rp, 40, out, sizeof out) && strlen(out) == 9 + 3);      /* at least 10 */
    snprintf(rp.reply_name, sizeof rp.reply_name, "Alice");
    snprintf(rp.reply_body, sizeof rp.reply_body, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa    bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    CHECK(chatline_reply_body(&rp, 40, out, sizeof out) && !strcmp(out, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\xe2\x80\xa6"));   /* trimEnd */
    rp.reply_id[0] = 0;
    CHECK(!chatline_reply_body(&rp, 78, out, sizeof out));

    printf("test_chatlines: %d checks, %d failed (%d mergeKey cases from the Kotlin)\n", checks, failures,
           (int)(sizeof KEYS / sizeof KEYS[0]));
    return failures != 0;
}
