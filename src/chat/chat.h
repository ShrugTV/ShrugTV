/* CONTRACT v1 - owner: P17, implemented by P17. Destination: src/chat/chat.h.
 * Frozen 2026-12-01 as the first commit of P17 (ARCHITECTURE.md 8.4); read by P28 (chat view),
 * P30 (companion chat mirror), P36 (emote extras). Append-only from here; requests go to docs/arch/archive/cr_P17.md.
 *
 * Read-only live chat: an anonymous connection to Twitch's IRC (irc.chat.twitch.tv, TLS; chatnet.h) on a background
 * thread. What the Android app gets over EventSub (chat.md 4.1) comes here as IRC tags (chat.md 4.2). Two outputs:
 *  - the ring of the last CHAT_MAX_MSGS messages with deletions applied at once (chat_snapshot; the 0.6.x view);
 *  - the event queue (chat_events): every message, deletion, clear and room state change in arrival order with its
 *    wall clock, so the chat view can delay them towards the picture (ChatDelay, P28) and feed chatlines.h.
 * No drawing here. The ChatMsg fields follow ChatMessage.kt. */
#ifndef SHRUG_CHAT_H
#define SHRUG_CHAT_H

#define CHAT_MAX_MSGS 200       /* ChatViewModel.MAX_MESSAGES: lines kept and message ids remembered for the dedupe */
#define CHAT_MAX_BADGES 8
#define CHAT_MAX_FRAGS 24

/* ChatMsg.flags */
enum {
    CHAT_ACTION = 1,     /* "/me" (CTCP ACTION): shown in the name's colour (Android only did that in the history) */
    CHAT_NOTICE = 2,     /* USERNOTICE (sub, gift, raid, announcement ...) or the history end marker */
    CHAT_DELETED = 4,    /* removed by a moderator (CLEARMSG) or cleared (CLEARCHAT; never set on notices there); set by
                            the parser on a history line that was removed before (tag "rm-deleted") */
    /* v1 */
    CHAT_HISTORY = 8,    /* from the chat history (recent-messages): dimmed 0.7, never delayed, filtered as usual */
    CHAT_HIGHLIGHTED = 16, /* msg-id highlighted-message (channel points) or user-intro: the channel points row */
    CHAT_SYSTEM = 32,    /* a line of the client itself (ChatMsg.sys), no user: never filtered, never deduplicated */
    CHAT_BROADCASTER = 64, /* badge "broadcaster"; live also when the chatter is the channel (LiveChatClient.kt:513) */
    CHAT_MOD = 128,      /* badge "moderator" */
    CHAT_VIP = 256,      /* badge "vip" */
    CHAT_SUBSCRIBER = 512, /* badge "subscriber" or "founder" */
    CHAT_PARTNER = 1024, /* badge "partner" */
    CHAT_PRIME = 2048,   /* badge "premium" */
    CHAT_FIRST = 4096,   /* tag "first-msg": the chatter's first message in this channel */
    CHAT_FOREIGN = 8192, /* written in another channel of a shared chat (source_room) */
};

/* ChatMsg.notice_type (Enums.SubType): which notice filter applies (chat.md 2.5 steps 4 and 5) */
enum { CHAT_SUB_NONE, CHAT_SUB_NORMAL, CHAT_SUB_GIFT };

/* ChatMsg.announcement: the colour the author picked (tag "msg-param-color"); PRIMARY is the channel's own */
enum { CHAT_ANN_NONE, CHAT_ANN_PRIMARY, CHAT_ANN_BLUE, CHAT_ANN_GREEN, CHAT_ANN_ORANGE, CHAT_ANN_PURPLE };

/* ChatMsg.sys: client lines (LiveChatClient.postNotice and the history end marker). The text is the view's
 * (S_player_chat_connected ...); ChatMsg.text stays empty. */
enum {
    CHAT_SYS_NONE,
    CHAT_SYS_CONNECTED,      /* "Connected to the chat": once per chat, when the JOIN went through */
    CHAT_SYS_RECONNECTING,   /* "Chat connection lost, reconnecting...": on the first reconnect only */
    CHAT_SYS_HISTORY_END,    /* "Earlier messages above - live from here": a notice (CHAT_NOTICE | CHAT_HISTORY) */
    CHAT_SYS_UNENCRYPTED,    /* TLS does not work here, the chat is read in plain text (chatnet.h): once per chat_join */
};

/* What chat_parse_line found */
enum {
    CHAT_LINE_OTHER = 0,     /* nothing for the ring (numerics, JOIN ...) */
    CHAT_LINE_MSG,           /* PRIVMSG or USERNOTICE: out is a whole message */
    CHAT_LINE_CLEARMSG,      /* out->id is the message to remove */
    CHAT_LINE_CLEARCHAT,     /* out->user is the user whose messages go; "" = the whole chat */
    CHAT_LINE_PING,          /* answer with "PONG :" + out->text */
    CHAT_LINE_RECONNECT,     /* the server asks to reconnect */
    /* v1 */
    CHAT_LINE_ROOMSTATE,     /* ROOMSTATE: chat_parse_room reads it; out stays empty */
};

/* A piece of the text: plain text or one Twitch emote (from the "emotes" tag). start/len are byte offsets into
 * ChatMsg.text (UTF-8); the fragments cover the text in order without gaps. Pictures: emotes.h emote_twitch_url. */
typedef struct {
    int start, len;
    char emote[64];     /* "" = plain text; ids like "emotesv2_" + 32 hex digits are 41 bytes */
} ChatFrag;

typedef struct {
    char set[32];       /* "subscriber", "moderator", "broadcaster" ... */
    char version[16];   /* "12", "1" ... */
} ChatBadge;

typedef struct {
    char id[40];        /* the message's id (tag "id"), target of CLEARMSG and key of the dedupe */
    char user[32];      /* login (lower case) */
    char name[64];      /* display name, the login when the tag is empty */
    unsigned color;     /* 0xRRGGBB of the tag; when the user picked none (or not #RRGGBB): chatcolor.h
                           chat_fallback_color(name) (ChatColors.fallback). The view applies pref_chat_name_colors
                           to color_tag, not to this (chatcolor.h chat_name_color) */
    int nbadges;
    ChatBadge badges[CHAT_MAX_BADGES];   /* in Twitch's order */
    char text[1024];    /* UTF-8, without the /me wrapper; cut at a character boundary. For a notice: the user's
                           message (may be empty); chatlines.h chatline_notice_text joins it with system */
    int nfrags;
    ChatFrag frags[CHAT_MAX_FRAGS];
    char system[256];   /* USERNOTICE: tag "system-msg" ("X subscribed for 12 months!") */
    unsigned flags;     /* CHAT_* */
    long long sent_ms;  /* tag "tmi-sent-ts", 0 when missing */
    /* v1 */
    char color_tag[8];  /* the "color" tag as sent ("#1E90FF", "" when none): ChatColors.parse input */
    char user_id[24];   /* tag "user-id" (7TV personal emotes and paints are keyed by it) */
    char msg_id[32];    /* tag "msg-id": USERNOTICE type ("sub", "resub", "subgift", "raid", "announcement" ...; of a
                           notice from a shared chat's other channel the type it has there), or "highlighted-message" /
                           "user-intro" on a PRIVMSG */
    int notice_type;    /* CHAT_SUB_*: sub|resub and the upgrades of a gifted or Prime sub to a paid one -> NORMAL, gifts
                           and gifts passed on -> GIFT */
    int bits;           /* tag "bits" (cheer), 0 = none */
    char reply_id[40];  /* tag "reply-parent-msg-id"; "" = no reply */
    char reply_login[32];   /* "reply-parent-user-login" */
    char reply_name[64];    /* "reply-parent-display-name", else the login */
    char reply_body[256];   /* "reply-parent-msg-body" (escapes resolved), cut at a character boundary */
    int sys;            /* CHAT_SYS_* when CHAT_SYSTEM is set */
    int announcement;   /* CHAT_ANN_*, 0 = none */
    char source_room[24];   /* CHAT_FOREIGN: the channel id it was written in (tag "source-room-id"); badges are then the
                               ones of there ("source-badges") without those whose picture each channel makes itself,
                               the flags still say what the chatter is here */
    char gif_url[360];      /* tag "gifs": the GIF at Giphy that stands for the bytes gif_start.. of
                               text, "" = none; unchanged, as Twitch asks for. Only the first one of a message */
    int gif_start, gif_len;
} ChatMsg;

/* Room state (ROOMSTATE; ChatEvent.RoomSettings): after JOIN all tags come, later only the changed one - merged. */
typedef struct {
    int known;          /* 0 until the first ROOMSTATE of this channel */
    int emote_only;
    int followers_min;  /* -1 = off, else minutes (0 = any follower) */
    int unique;         /* r9k */
    int slow_s;         /* -1 = off, else seconds */
    int subs_only;
} ChatRoom;

/* Connection state for the player's hint line */
enum { CHAT_IDLE, CHAT_CONNECTING, CHAT_JOINED };

/* chat_join, chat_leave and chat_events belong to one thread (the UI); the snapshot calls may come from any thread. */

/* Follows the chat of a channel (login, case does not matter): clears the ring and the queue and connects in the
 * background, reconnecting after 1, 2, 4, 8, 16 s, then every 30 s (LiveChatClient.kt:54-56) when the line drops.
 * Same channel again: nothing happens. Never blocks; the old connection winds down on its own thread. */
void chat_join(const char *login);
void chat_leave(void);

int chat_state(void);

/* Counts every change of the ring and of the state (new message, deletion, join); cheap, to skip a snapshot when
 * nothing changed. The chat view's chat_version() (app.h) can pass it on. */
unsigned chat_changes(void);

/* Copies the newest messages, oldest first, up to max into out; returns how many. version (may be NULL) gets the
 * matching chat_changes(). System lines (CHAT_SYSTEM) are not in the ring (the 0.6.x view has no text for them). */
int chat_snapshot(ChatMsg *out, int max, unsigned *version);

/* Parses one IRC line (without CR LF) into out; returns a CHAT_LINE_ value. No network, no state. */
int chat_parse_line(const char *line, ChatMsg *out);

/* Handles one line as if it came from the server (ring, queue, deletions, dedupe), for the tests. */
void chat_feed_line(const char *line);

/* Puts older messages (IRC lines, oldest first; the chat history on entering a channel) in front of what the ring
 * holds; a live message that is also in the history (same id) is kept once. Only PRIVMSG lines are used; they get
 * CHAT_HISTORY. When at least one was used, the end marker (CHAT_SYS_HISTORY_END) follows them. Only while login is
 * the joined channel (NULL: always, for the tests), and once per chat_join. The queue gets the same messages and the marker as events, the
 * messages with the time they were sent as wall_ms. Of more than CHAT_MAX_MSGS lines only the newest are read. */
void chat_add_history(const char *login, const char *const *lines, int n);

/* ---- v1 ---------------------------------------------------------------------------------------------------- */

/* One entry of the event queue. kind: CHAT_LINE_MSG (msg is a message, a notice or a system line),
 * CHAT_LINE_CLEARMSG (msg.id), CHAT_LINE_CLEARCHAT (msg.user, "" = all), CHAT_LINE_ROOMSTATE (room). */
typedef struct {
    int kind;
    unsigned gen;       /* chat_gen() of the channel it belongs to: events of a left channel are dropped */
    long long wall_ms;  /* wall clock (clock.h wall_ms) when it arrived: the line's time stamp and the delay base */
    ChatRoom room;      /* CHAT_LINE_ROOMSTATE: the merged state after this line */
    ChatMsg msg;
} ChatEvent;

/* Pops up to max queued events, oldest first (UI thread). The queue exists from the first call on (a consumer is
 * present) and holds at most 512 events; when it overflows the oldest go. app_emit(EV_CHAT, gen) is sent when the
 * queue turns non-empty, so the view need not poll. */
int chat_events(ChatEvent *out, int max);

/* Generation of the current channel: counts chat_join/chat_leave. */
unsigned chat_gen(void);

/* The merged room state of the current channel; returns out->known. */
int chat_room(ChatRoom *out);

/* Parses a ROOMSTATE line onto *r (only the tags present change: emote-only, followers-only, r9k, slow, subs-only);
 * returns 1 when the line was a ROOMSTATE. Pure. */
int chat_parse_room(const char *line, ChatRoom *r);

/* The login of the joined channel ("" = none); out holds 32 bytes. Any thread. */
void chat_channel(char *out);

#endif
