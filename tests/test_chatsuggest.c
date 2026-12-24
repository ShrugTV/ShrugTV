/* LINK: jw.c sj.c utf.c unicode_tables.c */
/*
 * Unit test of src/chat/chatsuggest.c: the word at the caret, what fits it, taking a suggestion,
 * the emotes written last. The emote maps are faked.
 */
#include "chatsuggest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const struct { const char *name; int provider; } KNOWN[] = {
    { "KEKW", EMOTES_BTTV }, { "KEKWait", EMOTES_7TV }, { "OMEGAKEK", EMOTES_FFZ }, { "kekeke", EMOTES_7TV },
};
#define N_KNOWN ((int)(sizeof KNOWN / sizeof KNOWN[0]))

static void fill(Emote *e, int i)
{
    memset(e, 0, sizeof *e);
    snprintf(e->name, sizeof e->name, "%s", KNOWN[i].name);
    snprintf(e->id, sizeof e->id, "id%d", i);
    e->provider = (unsigned char)KNOWN[i].provider;
}

int emote_find(const char *word, Emote *out)
{
    for (int i = 0; i < N_KNOWN; i++)
        if (!strcmp(KNOWN[i].name, word)) { fill(out, i); return 1; }
    return 0;
}

int emotes_suggest(const char *q, int (*rank)(const char *, const char *), int worst, unsigned providers, Emote *out, int max)
{
    int n = 0;
    for (int r = 0; r <= worst; r++)
        for (int i = 0; i < N_KNOWN && n < max; i++)
            if ((providers & EMOTES_MASK(KNOWN[i].provider)) && rank(KNOWN[i].name, q) == r) fill(&out[n++], i);
    return n;
}

static ChatLine lines[8];
static ChatLines L = { .v = lines };

static void say(const char *user, const char *name, unsigned flags)
{
    ChatMsg *m = &lines[L.n++].msg;
    snprintf(m->user, sizeof m->user, "%s", user);
    snprintf(m->name, sizeof m->name, "%s", name);
    m->flags = flags;
}

int main(void)
{
    char q[64], t[64];
    int start, mode, c;
    ChatSug s[CHATSUG_MAX];

    CHECK(chatsug_token("hi KE", 5, &start, q, sizeof q, &mode) && start == 3 && !strcmp(q, "KE") && mode == CHATSUG_BOTH);
    CHECK(!chatsug_token("hi K", 4, &start, q, sizeof q, &mode));                  /* one character */
    CHECK(!chatsug_token("hi \xc3\xa4", 5, &start, q, sizeof q, &mode));
    CHECK(!chatsug_token("hi ", 3, &start, q, sizeof q, &mode) && !chatsug_token("", 0, &start, q, sizeof q, &mode));
    CHECK(chatsug_token("@a", 2, &start, q, sizeof q, &mode) && !strcmp(q, "a") && mode == CHATSUG_NAMES);
    CHECK(!chatsug_token("@", 1, &start, q, sizeof q, &mode) && !chatsug_token(":k", 2, &start, q, sizeof q, &mode));
    CHECK(chatsug_token(":ke w", 3, &start, q, sizeof q, &mode) && !strcmp(q, "ke") && mode == CHATSUG_EMOTES);

    CHECK(chatsug_rank("KEKW", "KE") == 0 && chatsug_rank("KEKW", "ke") == 1 && chatsug_rank("OMEGAKEK", "kek") == 2);
    CHECK(chatsug_rank("KEKW", "kekwa") == -1 && chatsug_rank("Pog", "ke") == -1);

    say("alice", "Alice", 0);
    say("kekfan", "KekFan", 0);
    say("yuki", "\xe3\x82\x86\xe3\x81\x8d", 0);
    say("", "", CHAT_SYSTEM);
    say("alice", "Alice", 0);
    say("alan", "Alan", 0);

    /* as written, any case, and from three characters on those that contain it; the chatters come after */
    int n = chatsug_find("KEK", 3, &L, EMOTES_ALL, s, CHATSUG_MAX);
    CHECK(n == 5 && !strcmp(s[0].word, "KEKW") && !strcmp(s[1].word, "KEKWait") && !strcmp(s[2].word, "kekeke") &&
          !strcmp(s[3].word, "OMEGAKEK") && !strcmp(s[4].word, "@KekFan") && s[4].name && !s[0].name);
    CHECK(chatsug_find("KE", 2, NULL, EMOTES_ALL, s, CHATSUG_MAX) == 3);
    CHECK(chatsug_find("KE", 2, NULL, EMOTES_MASK(EMOTES_BTTV), s, CHATSUG_MAX) == 1);
    CHECK(chatsug_find(":ke", 3, &L, EMOTES_ALL, s, CHATSUG_MAX) == 4 && !s[3].name);
    /* newest first, each once, a name in another script by its login */
    n = chatsug_find("@al", 3, &L, EMOTES_ALL, s, CHATSUG_MAX);
    CHECK(n == 2 && !strcmp(s[0].word, "@Alan") && !strcmp(s[1].word, "@Alice"));
    CHECK(chatsug_find("@y", 2, &L, EMOTES_ALL, s, CHATSUG_MAX) == 1 && !strcmp(s[0].word, "@yuki"));
    /* nothing left to complete */
    CHECK(chatsug_find("@Alan", 5, &L, EMOTES_ALL, s, CHATSUG_MAX) == 0);

    snprintf(t, sizeof t, "hi KE you");
    c = 5;
    CHECK(chatsug_put(t, sizeof t, &c, 3, "KEKW", 500) && !strcmp(t, "hi KEKW you") && c == 8);
    snprintf(t, sizeof t, "al");
    c = 2;
    CHECK(chatsug_put(t, sizeof t, &c, 0, "@Alice", 500) && !strcmp(t, "@Alice ") && c == 7);
    snprintf(t, sizeof t, "al");
    c = 2;
    CHECK(!chatsug_put(t, sizeof t, &c, 0, "@Alice", 6) && !strcmp(t, "al") && c == 2);
    CHECK(!chatsug_put(t, 7, &c, 0, "@Alice", 500));

    /* the emotes written last */
    CHECK(chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX) == 0 && !chatsug_recent_changed());
    chatsug_used_text("hello KEKW and  OMEGAKEK");
    CHECK(chatsug_recent_changed() && !chatsug_recent_changed());
    n = chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX);
    CHECK(n == 2 && !strcmp(s[0].word, "OMEGAKEK") && !strcmp(s[1].word, "KEKW"));
    ChatMsg m;
    memset(&m, 0, sizeof m);
    snprintf(m.text, sizeof m.text, "Kappa");
    m.nfrags = 1;
    m.frags[0].len = 5;
    snprintf(m.frags[0].emote, sizeof m.frags[0].emote, "25");
    chatsug_used_line(&m);
    chatsug_used_text("KEKW");
    n = chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX);
    CHECK(n == 3 && !strcmp(s[0].word, "KEKW") && !strcmp(s[1].word, "Kappa") && s[1].e.provider == EMOTES_TWITCH);
    CHECK(chatsug_recent(0, s, CHATSUG_MAX) == 1);                         /* the services are switched off */
    /* they win over other fitting ones */
    n = chatsug_find("Ka", 2, NULL, EMOTES_ALL, s, CHATSUG_MAX);
    CHECK(n == 1 && !strcmp(s[0].word, "Kappa") && !strcmp(s[0].e.id, "25"));
    char *json = chatsug_recent_json();
    CHECK(json != NULL);
    chatsug_recent_read(NULL);
    CHECK(chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX) == 0);
    chatsug_recent_read("[1,{\"name\":\"\"},{}]");
    CHECK(chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX) == 0);
    chatsug_recent_read(json);
    n = chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX);
    CHECK(n == 3 && !strcmp(s[0].word, "KEKW") && !strcmp(s[1].e.id, "25") && !strcmp(s[2].word, "OMEGAKEK"));
    free(json);
    for (int i = 0; i < 60; i++) {
        Emote e;
        memset(&e, 0, sizeof e);
        snprintf(e.name, sizeof e.name, "T%d", i);
        snprintf(e.id, sizeof e.id, "%d", i);
        e.provider = EMOTES_TWITCH;
        chatsug_used(&e);
    }
    CHECK(chatsug_recent(EMOTES_ALL, s, CHATSUG_MAX) == CHATSUG_MAX && !strcmp(s[0].word, "T59"));

    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
