/* Chat line model (P17, chat-10, chat-13 merge, chat-15/v2 history): ChatViewModel.kt 1:1 (chat.md 2.4). The lines
 * the chat panel shows: at most 200, a message whose id was among the last 200 ids is ignored, "merge repeats" counts
 * a repeated text on an earlier line (x N), moderator actions mark lines deleted (clear-user and clear-all skip
 * notices), the room state. One instance per chat view; main thread; times are passed in (pure, tested). */
#ifndef SHRUG_CHATLINES_H
#define SHRUG_CHATLINES_H

#include <stddef.h>

#include "chat.h"
#include "chatfilter.h"

#define CHATLINES_MAX 200          /* ChatViewModel.MAX_MESSAGES */
#define CHATLINES_MERGE_LOOKBACK 30
#define CHATLINES_HELD 500         /* while the reader holds the chat */

typedef struct {
    long long id;          /* stable per line (list diff, row cache key) */
    ChatMsg msg;
    int deleted;
    long long added_ms;    /* monotonic clock when added (transparent layout: hide after 30 s) */
    long long wall_ms;     /* wall clock when it arrived (time stamp "HH:mm") */
    int repeat;            /* x N */
    long long last_ms;     /* monotonic clock of the last repetition */
} ChatLine;

typedef struct {
    ChatLine *v;           /* v[0] oldest; n <= max */
    int n;
    int max;               /* CHATLINES_MAX unless chatlines_set_max says otherwise */
    char seen[CHATLINES_MAX][40];   /* ring of the last ids */
    int nseen, seen_head;
    long long next_id;
    long long merge_window_ms;      /* 0 = off (ChatCfg.merge_window_ms) */
    ChatRoom room;
    unsigned version;               /* counts every change */
} ChatLines;

int  chatlines_init(ChatLines *l, long long merge_window_ms);   /* 0 ok, -1 out of memory */
void chatlines_free(ChatLines *l);
/* How many lines stay (CHATLINES_MAX, CHATLINES_HELD). Fewer than before drops the oldest. 0 ok, -1 out of memory (as
 * before then). Above CHATLINES_MAX a full list drops a tenth at once instead of moving every line for each new one. */
int  chatlines_set_max(ChatLines *l, int max);
void chatlines_clear(ChatLines *l);                             /* ChatViewModel.clear: lines, room, seen ids */

/* ChatViewModel.addMessage: 0 = ignored (duplicate id), 1 = new line, 2 = merged into an earlier line. A history
 * line (CHAT_HISTORY) that arrives after live lines goes in front of the first live line (the Android app loads the
 * history before it connects, so it always sits above the live lines). */
int  chatlines_add(ChatLines *l, const ChatMsg *m, long long now_ms, long long wall_ms);
int  chatlines_delete_id(ChatLines *l, const char *msg_id);      /* any line, notices too; returns lines marked */
int  chatlines_clear_user(ChatLines *l, const char *login);      /* non-notice lines of login (case ignored) */
int  chatlines_clear_all(ChatLines *l);                          /* every non-notice line */

/* One event of chat_events (after the chat delay): MSG through the filter (f NULL = none, CHAT_SYSTEM lines skip
 * it) then chatlines_add; CLEARMSG/CLEARCHAT mark; ROOMSTATE sets room. Returns 1 when the lines or room changed. */
int  chatlines_apply(ChatLines *l, const ChatEvent *e, const ChatFilter *f, long long now_ms);

/* ChatViewModel.mergeKey: drop Cf, Mn, Cn code points, trim, lower case, collapse \s+ to one space. 0 = no key
 * (empty), else 1 with the key in out. */
int  chat_merge_key(const char *text, char *out, size_t n);

/* The text of a notice as LiveChatClient.dispatchNotice builds it (the filter reads it): system + " " + user text when
 * both are there, else system, else the user text; 0 when both are empty (nothing is posted). */
int  chatline_notice_text(const ChatMsg *m, char *out, size_t n);

/* 1 = there is a user's message to show under a notice (not only spaces) */
int  chatline_has_text(const ChatMsg *m);

/* ChatMessageRenderer reply line body: "@name: body" with body cut to max(10, reply_chars - len(name)) code points,
 * longer -> take(room - 1).trimEnd() + U+2026. Writes the body part only; returns 1 when there is a reply. */
int  chatline_reply_body(const ChatMsg *m, int reply_chars, char *out, size_t n);

#endif
