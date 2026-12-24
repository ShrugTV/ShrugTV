/* LINK: chatlines.c prefs_schema_gen.c utf.c unicode_tables.c */
/* NEEDS-CONTRACT: prefs.h */
/*
 * Unit test of src/chat/chatfilter.c (P17, chat-8, chat-9, chat-v6): ChatMessageProcessor, ChatFilterSettings,
 * ChatHighlights, KnownBots and the row styles of ChatMessageRenderer. Expectations: the Android tests ChatPrefsTest,
 * ChatHighlightsTest and ChatMessageProcessorTest, and cases read off the Kotlin (chat.md 2.5, 2.6). Where the JVM unit
 * test and the device's ICU engine differ (full case folding), the device is the reference (P17.md).
 */
#include "chatfilter.h"
#include "chatlines.h"
#include "prefs.h"
#include "prefs_schema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* ---- fake prefs over the generated schema (chatfilter_load) ---- */
static const char *stored[PREF__N];
PrefId pref_id(const char *key)
{
    for (int i = 0; i < PREF__N; i++)
        if (!strcmp(gen_prefs[i].key, key)) return i;
    return PREF_NONE;
}
const char *pref_str(PrefId id) { return stored[id] ? stored[id] : gen_prefs[id].def; }
int pref_bool(PrefId id) { return !strcmp(pref_str(id), "true"); }
static void set(const char *key, const char *v) { stored[pref_id(key)] = v; }

static ChatMsg msg(const char *name, const char *text, unsigned flags)
{
    ChatMsg m;
    memset(&m, 0, sizeof m);
    snprintf(m.name, sizeof m.name, "%s", name);
    for (size_t i = 0; name[i] && i < sizeof m.user - 1; i++)
        m.user[i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
    snprintf(m.text, sizeof m.text, "%s", text);
    m.flags = flags;
    return m;
}

int main(void)
{
    /* ChatPrefs.splitList */
    char **l = NULL;
    int n = chat_split_list(" alice, ,Bob ,", &l);
    CHECK(n == 2 && !strcmp(l[0], "alice") && !strcmp(l[1], "Bob"));
    chat_list_free(l, n);
    CHECK(chat_split_list("", &l) == 0 && !l);
    CHECK(chat_split_list(NULL, &l) == 0);

    /* blocked words: whole words, ignoring case (ChatPrefsTest) */
    char *words[] = { "spoiler", "c++", ("gr\xc3\xb6\xc3\x9f" "e") };
    CHECK(chat_find_words("no SPOILER please", words, 3, 0, NULL) >= 0);
    CHECK(chat_find_words("I like c++ a lot", words, 3, 0, NULL) >= 0);
    CHECK(chat_find_words("Gr\xc3\xb6\xc3\x9f" "e z\xc3\xa4hlt", words, 3, 0, NULL) >= 0);
    CHECK(chat_find_words("spoilers are fine", words, 3, 0, NULL) < 0);
    CHECK(chat_find_words("nothing here", words, 3, 0, NULL) < 0);
    CHECK(chat_find_words("x_spoiler", words, 3, 0, NULL) < 0);           /* '_' counts as a word character */
    CHECK(chat_find_words("(spoiler)", words, 3, 0, NULL) == 1);
    CHECK(chat_find_words("\xc3\xa4spoiler", words, 3, 0, NULL) < 0);    /* a letter before it */
    CHECK(chat_find_words("1spoiler", words, 3, 0, NULL) < 0);           /* a digit before it */

    /* highlight words and users (ChatHighlightsTest) */
    ChatFilter f;
    memset(&f, 0, sizeof f);
    chatfilter_set_highlights(&f, "giveaway,Gr\xc3\xb6\xc3\x9f" "e", "@Friend, buddy", 0, 0, 0, 0x9F7AEA);
    int r[8][2];
    CHECK(chathl_word_ranges(&f, "big   GIVEAWAY now", r, 8) == 1 && r[0][0] == 6 && r[0][1] == 14);
    /* "GR\xc3\x96SSE gr\xc3\xb6\xc3\x9f" "e": the JVM test expects 1 range (simple folding); ICU on the device folds
     * fully (\xc3\x9f -> ss), so both words match there */
    CHECK(chathl_word_ranges(&f, "GR\xc3\x96SSE gr\xc3\xb6\xc3\x9f" "e", r, 8) == 2);
    CHECK(chathl_user(&f, "friend", NULL));
    CHECK(chathl_user(&f, NULL, "Buddy"));
    CHECK(!chathl_user(&f, "someone", "Someone"));
    ChatFilter none;
    memset(&none, 0, sizeof none);
    CHECK(!chathl_role(&none, 1, 1, 1));
    chatfilter_set_highlights(&f, "", "", 0, 1, 0, 0x3DDC84);
    CHECK(chathl_role(&f, 0, 1, 0));
    CHECK(!chathl_role(&f, 1, 0, 1));

    /* mentions */
    CHECK(chat_mentions("hi @gabriel!", "gabriel", "Gabriel"));
    CHECK(chat_mentions("GABRIEL look", "gabriel", "Gabriel"));
    CHECK(chat_mentions("@M\xc3\xaf" "chael", "x", "M\xc3\xaf" "chael"));
    CHECK(!chat_mentions("gabrielson is here", "gabriel", "Gabriel"));
    CHECK(!chat_mentions("anything", NULL, ""));
    CHECK(!chat_mentions("x@gabriel", "gabrielx", NULL));
    CHECK(chat_mentions("x@gabriel", "gabriel", NULL));     /* '@' is no letter: the bare name after it matches */

    /* spam glyphs (ChatMessageProcessorTest) */
    CHECK(!chat_has_spam_glyph(NULL) && !chat_has_spam_glyph("") && !chat_has_spam_glyph("Hello world!"));
    CHECK(!chat_has_spam_glyph("Kappa PogChamp :)"));
    CHECK(chat_has_spam_glyph("\xe2\x96\x91\xe2\x96\x91") && chat_has_spam_glyph("\xe2\xa3\xbf"));
    CHECK(chat_has_spam_glyph("Hello \xe2\x96\x91 World"));
    CHECK(chat_has_spam_glyph("\xe2\xa0\x84\xe2\xa0\x88\xe2\xa0\xa0\xe2\xa1\x80\xe2\xa2\x80"));
    const char *glyphs[] = { "\xe2\x96\x91", "\xe2\xa3\xbf", "\xe2\x96\xa4", "\xe2\x96\x8a", "\xe2\xa0\x84",
                             "\xe2\xa0\x88", "\xe2\x96\xa7", "\xe2\xa2\xbb", "\xe2\xa2\xbf", "\xe2\xa3\xa0",
                             "\xe2\xa3\xb4", "\xe2\xa3\xb6", "\xe2\xa3\x80", "\xe2\x98\x92", "\xe2\x8c\xa7",
                             "\xe2\x96\x8e", "\xe2\x96\x82", "\xe2\x96\x94" };
    int all = 1;
    for (int i = 0; i < 18; i++) all &= chat_has_spam_glyph(glyphs[i]);
    CHECK(all);

    /* commands, bots */
    CHECK(chat_is_command("!uptime") && chat_is_command("   !so x") && chat_is_command("\xe3\x80\x80!x"));
    CHECK(!chat_is_command("hi !x") && !chat_is_command("") && !chat_is_command(NULL));
    CHECK(chat_is_known_bot("Nightbot") && chat_is_known_bot("StreamElements") && !chat_is_known_bot("nightbot"));
    CHECK(chat_is_bot_name("SomeBot") && chat_is_bot_name("Botanica") && chat_is_bot_name("xyzB0T"));
    CHECK(!chat_is_bot_name("b0tx") && !chat_is_bot_name("Robert"));
    CHECK(chat_is_bot_name("ROBOTER"));

    /* the processor in order */
    ChatFilter pf;
    memset(&pf, 0, sizeof pf);
    chatfilter_set(&pf, "BadUser, spammer", "spoiler", 0, 1, 0, 0);
    ChatMsg m = msg("baduser", "hello", 0);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_USER);
    m = msg("Other", "a SPOILER here", 0);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_WORD);
    m = msg("Other", "\xe2\x96\x91 spam", CHAT_NOTICE);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_SPAM);          /* spam also for notices */
    m = msg("BadUser", "spoiler", CHAT_NOTICE);
    m.notice_type = CHAT_SUB_NONE;
    CHECK(chatfilter_drops(&pf, &m) == CHAT_KEEP);               /* notices are exempt from users and words */
    m.notice_type = CHAT_SUB_NORMAL;
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_SUB);           /* sub notices hidden by default */
    m.notice_type = CHAT_SUB_GIFT;
    CHECK(chatfilter_drops(&pf, &m) == CHAT_KEEP);               /* gifts shown by default */
    chatfilter_set(&pf, "", "", 1, 0, 0, 0);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_GIFT);
    /* the spam check sees the composed notice text */
    m = msg("x", "", CHAT_NOTICE);
    snprintf(m.system, sizeof m.system, "%s", "X subscribed \xe2\x96\x91");
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_SPAM);
    /* bots: commands and known names, no notice exemption */
    chatfilter_set(&pf, "", "", 1, 1, 1, 0);
    m = msg("Viewer", "!uptime", 0);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_BOT);
    m = msg("Nightbot", "Follow us", CHAT_NOTICE);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_BOT);
    m = msg("ChannelBot", "hello", CHAT_MOD);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_MOD_BOT);
    m = msg("ChannelBot", "hello", 0);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_KEEP);               /* not a moderator */
    m = msg("ChannelBot", "hello", CHAT_MOD | CHAT_NOTICE);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_KEEP);
    /* commands alone */
    chatfilter_set(&pf, "", "", 1, 1, 0, 1);
    m = msg("Viewer", " !so", 0);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_DROP_COMMAND);
    m = msg("Viewer", "!so", CHAT_NOTICE);
    CHECK(chatfilter_drops(&pf, &m) == CHAT_KEEP);
    /* client lines never */
    m = msg("", "", CHAT_SYSTEM);
    m.sys = CHAT_SYS_CONNECTED;
    CHECK(chatfilter_drops(&pf, &m) == CHAT_KEEP);
    CHECK(chatfilter_drops(NULL, &m) == CHAT_KEEP);
    m = msg("x", "\xe2\x96\x91", 0);
    CHECK(chatfilter_drops(NULL, &m) == CHAT_DROP_SPAM);         /* the glyphs need no settings */
    chatfilter_free(&pf);

    /* row styles: notice > (mention > channel points > user/role) */
    ChatFilter hf;
    memset(&hf, 0, sizeof hf);
    chatfilter_set_highlights(&hf, "", "buddy", 0, 1, 0, 0x3DDC84);
    m = msg("x", "hi", CHAT_NOTICE);
    ChatRowStyle rs = chat_row_style(&hf, &m, "me", "Me", 1);
    CHECK(rs.bar == 0xFF9F7AEA && rs.fill == 0x269F7AEA);
    m = msg("Buddy", "hello @me", CHAT_MOD | CHAT_HIGHLIGHTED);
    rs = chat_row_style(&hf, &m, "me", "Me", 1);
    CHECK(rs.bar == 0xFFF0526C && rs.fill == 0x33F0526C);
    rs = chat_row_style(&hf, &m, "me", "Me", 0);                 /* profile not loaded: no mention */
    CHECK(rs.bar == 0xFF9147FF && rs.fill == 0x339147FF);
    m.flags = CHAT_MOD;
    rs = chat_row_style(&hf, &m, "me", "Me", 0);
    CHECK(rs.bar == 0xFF3DDC84 && rs.fill == 0x263DDC84);
    m = msg("Stranger", "plain", 0);
    rs = chat_row_style(&hf, &m, "me", "Me", 1);
    CHECK(rs.bar == 0 && rs.fill == 0);
    m = msg("", "", CHAT_SYSTEM);
    m.sys = CHAT_SYS_RECONNECTING;
    rs = chat_row_style(&hf, &m, "me", "Me", 1);
    CHECK(rs.bar == 0);
    m.sys = CHAT_SYS_HISTORY_END;
    m.flags |= CHAT_NOTICE | CHAT_HISTORY;
    rs = chat_row_style(&hf, &m, "me", "Me", 1);
    CHECK(rs.bar == 0xFF9F7AEA);
    chatfilter_free(&hf);

    /* from the prefs: defaults (sub notices hidden, gifts shown, bots/commands off) and set values */
    ChatFilter lf;
    memset(&lf, 0, sizeof lf);
    chatfilter_load(&lf);
    CHECK(!lf.show_subs && !lf.show_gifts && !lf.bots && !lf.mod_bots && !lf.commands && !lf.nusers && !lf.nwords);
    CHECK(lf.hl_color == 0x9F7AEA && !lf.hl_broadcaster);
    set("pref_filter_users", "a,b");
    set("pref_filter_words", "w");
    set("pref_filter_bots", "true");
    set("pref_chat_highlight_color", "red");
    set("pref_chat_highlight_users", "@Z");
    set("pref_chat_highlight_vips", "true");
    chatfilter_load(&lf);
    CHECK(lf.nusers == 2 && lf.nwords == 1 && lf.bots && lf.mod_bots && lf.hl_color == 0xF0526C);
    CHECK(lf.nhl_users == 1 && !strcmp(lf.hl_users[0], "z") && lf.hl_vips);
    chatfilter_free(&lf);

    printf("test_chatfilter: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
