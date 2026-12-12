/* Chat filters, highlights and mentions (P17, chat-8, chat-9, chat-v6): ChatMessageProcessor.kt, ChatFilterSettings.kt,
 * ChatHighlights.kt, KnownBots.kt and the row styles of ChatMessageRenderer.kt 1:1 (chat.md 2.5, 2.6). The regex parts
 * follow Android's ICU engine: \s = Unicode White_Space, \p{L}/\p{N}, CASE_INSENSITIVE with full case folding.
 * Pure after chatfilter_load (main thread); the check functions may run on any thread. */
#ifndef SHRUG_CHATFILTER_H
#define SHRUG_CHATFILTER_H

#include "chat.h"

/* Why chatfilter_drops dropped a message (0 = keep), in the processor's order */
enum {
    CHAT_KEEP = 0,
    CHAT_DROP_SPAM,          /* spam glyph, always on, notices too */
    CHAT_DROP_USER,          /* pref_filter_users: display name, ignoring case; not notices */
    CHAT_DROP_WORD,          /* pref_filter_words: whole words; not notices */
    CHAT_DROP_SUB,           /* pref_show_sub_messages off: sub/resub notices */
    CHAT_DROP_GIFT,          /* pref_show_giftedsubs off: gift notices */
    CHAT_DROP_BOT,           /* pref_filter_bots: commands and known bots (no notice exemption) */
    CHAT_DROP_COMMAND,       /* pref_filter_commands: "^\s*!" on non-notices */
    CHAT_DROP_MOD_BOT,       /* pref_filter_bots: moderators named "(?i)bot|b0t$"; not notices */
};

typedef struct {
    char **users; int nusers;       /* blocked display names, trimmed */
    char **words; int nwords;       /* blocked words, trimmed */
    int show_subs, show_gifts, bots, mod_bots, commands;
    /* ChatHighlights */
    char **hl_words; int nhl_words;
    char **hl_users; int nhl_users; /* lower case, leading '@' removed */
    int hl_broadcaster, hl_mods, hl_vips;
    unsigned hl_color;              /* 0xRRGGBB */
} ChatFilter;

/* From the prefs (pref_filter_*, pref_show_sub_messages, pref_show_giftedsubs, pref_chat_highlight_*); main thread. */
void chatfilter_load(ChatFilter *f);
/* From given values (tests, VOD chat with the same settings). Lists are comma lists as stored. */
void chatfilter_set(ChatFilter *f, const char *users, const char *words, int show_subs, int show_gifts, int bots,
                    int commands);
void chatfilter_set_highlights(ChatFilter *f, const char *words, const char *users, int broadcaster, int mods,
                               int vips, unsigned color);
void chatfilter_free(ChatFilter *f);

/* ChatPrefs.splitList: split at ',', trimmed (code units <= ' '), empty entries dropped. *out: malloc'ed array of
 * malloc'ed strings (chat_list_free). Returns the count. */
int  chat_split_list(const char *csv, char ***out);
void chat_list_free(char **list, int n);

/* CHAT_KEEP or the CHAT_DROP_ reason. System lines (CHAT_SYSTEM) are never filtered. A notice is checked on its
 * composed text (chatlines.h chatline_notice_text), as the Android processor sees it. */
int chatfilter_drops(const ChatFilter *f, const ChatMsg *m);

/* Pieces, as the Kotlin names them */
int chat_has_spam_glyph(const char *text);
int chat_is_command(const char *text);                   /* ^(\s+)?! */
int chat_is_known_bot(const char *display_name);         /* Nightbot, Moobot, StreamElements, CalvinDotEXE, Streamlabs */
int chat_is_bot_name(const char *display_name);          /* (?i)bot|b0t$ */
/* First whole-word match of any of words in text: (?<![\p{L}\p{N}_])(?:w1|w2..)(?![\p{L}\p{N}_]), case-insensitive;
 * returns the byte start (or -1), *end the byte end. Alternatives in list order, like the regex. */
int chat_find_words(const char *text, char *const *words, int n, int from, int *end);

/* Highlight word ranges (byte start inclusive, end exclusive), non-overlapping, left to right; returns the count. */
int chathl_word_ranges(const ChatFilter *f, const char *text, int (*ranges)[2], int max);
int chathl_user(const ChatFilter *f, const char *login, const char *display_name);
int chathl_role(const ChatFilter *f, int broadcaster, int mod, int vip);
/* ChatHighlights.mentions: "@login", "@DisplayName" or the bare name as a whole word, ignoring case */
int chat_mentions(const char *text, const char *login, const char *display_name);

/* Whole-row look (ChatMessage.RowStyle): bar and fill as 0xAARRGGBB, 0 = no row style */
typedef struct { unsigned bar, fill; } ChatRowStyle;
/* Notice: purple bar + fill. Else mention (only when profile_loaded) > channel points/user intro > highlighted user or
 * role. my_login/my_display: the signed-in user. */
ChatRowStyle chat_row_style(const ChatFilter *f, const ChatMsg *m, const char *my_login, const char *my_display,
                            int profile_loaded);

#endif
