/* Suggestions while a chat message is written: the word at the caret, what fits it, and the
 * emotes the user wrote last. The pill of the TV and the Windows app's field (chatsend.c) draw them. Main thread; no
 * drawing, no network. Tested by tests/test_chatsuggest.c. */
#ifndef SHRUG_CHATSUGGEST_H
#define SHRUG_CHATSUGGEST_H

#include <stddef.h>

#include "chatlines.h"
#include "emotes.h"

#define CHATSUG_MAX 8
#define CHATSUG_RECENT 24

typedef struct {
    int name;           /* 1 = a chatter ("@Alice"), 0 = an emote */
    char word[68];      /* what goes into the text */
    Emote e;
} ChatSug;

enum { CHATSUG_BOTH, CHATSUG_NAMES /* "@..." */, CHATSUG_EMOTES /* ":..." */ };

/* The word that ends at the caret: 1 when it is long enough to suggest something (two characters; after "@" one).
 * start = its first byte (the "@" or ":" included), q = the word without that sign. */
int  chatsug_token(const char *text, int cursor, int *start, char *q, size_t n, int *mode);

/* How well word fits q: 0 begins with it as written, 1 begins with it, 2 contains it, -1 no (ASCII case folding) */
int  chatsug_rank(const char *word, const char *q);

/* The suggestions for the word at the caret: emotes that begin with it (also those that contain it, from three
 * characters or after ":"), then the chatters of the last 200 lines, newest first. l may be NULL. Returns how many. */
int  chatsug_find(const char *text, int cursor, const ChatLines *l, unsigned providers, ChatSug *out, int max);

/* Puts word and a space in place of [start, *cursor); 0 = it does not fit (cap bytes, max_u16 UTF-16 units) */
int  chatsug_put(char *text, size_t cap, int *cursor, int start, const char *word, int max_u16);

/* The emotes written last, newest first; those of another channel are left out. */
int  chatsug_recent(unsigned providers, ChatSug *out, int max);
void chatsug_used(const Emote *e);
void chatsug_used_text(const char *text);       /* every third-party emote in it */
void chatsug_used_line(const ChatMsg *m);       /* the user's own line: its Twitch emotes */
char *chatsug_recent_json(void);                /* malloc'd, NULL = no memory */
void chatsug_recent_read(const char *json);     /* replaces the list */
int  chatsug_recent_changed(void);              /* 1 once after a change: store it */

#endif
