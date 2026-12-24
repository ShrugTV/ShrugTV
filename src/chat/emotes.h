/* CONTRACT v1 - owner: P17, implemented by P17. Destination: src/chat/emotes.h.
 * Frozen 2026-12-01 as the first commit of P17 (ARCHITECTURE.md 8.4); read by P28, P30, P36.
 * Append-only from here; requests go to docs/arch/archive/cr_P17.md.
 *
 * Third-party chat emotes (7TV, BTTV, FFZ), global and per channel, the Twitch badge sets (Helix global + channel)
 * and the chat history of the channel (recent-messages.robotty.de), loaded on a background thread when the player
 * enters a channel (EmoteManager.kt, chat.md 4.3). No SDL; the chat view asks emotes_place() per message.
 *
 * Precedence 1:1 with EmoteManager.kt (chat-7): the global map takes BTTV, then FFZ and 7TV only for names not yet
 * present (BTTV > FFZ > 7TV); the channel map the same order, and a name that exists globally is dropped from it, so
 * a global emote beats a channel emote of the same name. Per message: personal 7TV emotes of the chatter, then
 * channel, then global (both skip codes taken by a personal one), then Twitch's own emotes by position. Codes match
 * like the Kotlin pattern \b(code|...)\b with ICU's Unicode \b (chat-v6); codes containing ':' match without
 * boundaries. Providers switched off are skipped at match time. */
#ifndef SHRUG_EMOTES_H
#define SHRUG_EMOTES_H

#include <stddef.h>

#include "chat.h"

/* One emote: the word that stands for it and a static picture (PNG, or a GIF whose first frame is drawn: the TV's
 * SDL_image has no WebP). w/h: the picture's size when the provider names it, 0 when not (BTTV). */
typedef struct {
    char name[48];
    char url[100];
    short w, h;
    /* v1 */
    unsigned char provider;     /* EMOTES_7TV, EMOTES_BTTV, EMOTES_FFZ, EMOTES_TWITCH */
    unsigned char zero_width;   /* drawn over the emote before it (7TV flag 1 / data flag 256, BTTV's list) */
    unsigned char animated;     /* the provider says animated (7TV data.animated, BTTV imageType gif) */
    char id[48];                /* provider id (BTTV/7TV id, "FFZ" + id, Twitch emote id) */
} Emote;

typedef struct {
    Emote *v;
    int n, cap;
} EmoteList;

/* Providers; EMOTES_PROVIDERS counts the third-party ones (array sizes). */
enum { EMOTES_7TV, EMOTES_BTTV, EMOTES_FFZ, EMOTES_PROVIDERS, EMOTES_TWITCH = EMOTES_PROVIDERS };
/* Masks for emotes_place/emotes_match (pref_chat_emotes_7tv/_bttv/_ffz; Twitch's own are always on) */
#define EMOTES_MASK(p) (1u << (p))
#define EMOTES_ALL (EMOTES_MASK(EMOTES_7TV) | EMOTES_MASK(EMOTES_BTTV) | EMOTES_MASK(EMOTES_FFZ))

/* Enters a channel (UI thread): user_id loads that channel's emotes and badges, the global ones are loaded once and
 * kept; history != 0 also puts the channel's last 50 messages into the chat (chat_add_history, login). The same user
 * id again: the lists stay, only the history is loaded. NULL or "": forget the channel's emotes (the global ones stay).
 * Never blocks.
 * Uses the settings of emotes_configure (default: emote 32 px, badge 32 px, static, all providers). */
void emotes_enter(const char *user_id, const char *login, int history);

/* Thread-safe and fast (hash): 1 and the emote when word is a global or channel emote of an enabled provider
 * (global first, see above). */
int emote_find(const char *word, Emote *out);
/* The same, only the URL; NULL when word is no emote. The string lives in a per-thread buffer until the next call. */
const char *emote_url(const char *word);

/* How many emotes are known: counts[channel][provider], channel 0 = global, 1 = the current channel (after the
 * precedence: a name counts for the provider that won it). */
void emotes_counts(int counts[2][EMOTES_PROVIDERS]);

/* Parsers of the providers' answers (no network); each appends to out and returns how many it added, -1 when the
 * answer is no JSON. Each takes the global and the channel form of its provider. The picture follows the size of
 * emotes_configure (7TV: the smallest scale at least that high, else the largest, as PNG; BTTV 2x; FFZ "2","4","1"
 * up to 64 px, else "4","2","1"). */
int emotes_parse_7tv(const char *json, EmoteList *out);
int emotes_parse_bttv(const char *json, EmoteList *out);
int emotes_parse_ffz(const char *json, EmoteList *out);
/* Hands the IRC lines of a recent-messages answer to chat_add_history(login, ...); returns how many. */
int emotes_parse_history(const char *json, const char *login);
void emote_list_free(EmoteList *l);

/* Makes lists[0..EMOTES_PROVIDERS-1] the global (channel 0) or channel (1) emotes, as the loader does after every
 * answer; for the tests. The lists are copied; the channel map drops names that are global. */
void emotes_use(int channel, const EmoteList *lists);

/* ---- v1 ---------------------------------------------------------------------------------------------------- */

/* The chat's sizes and switches (ChatPrefs; chatcfg.h fills them). Applies from the next emotes_enter; a different
 * value means another channel cache entry (EmoteManager.cacheKey). */
typedef struct {
    int emote_px;       /* emote height (chatcfg emote_px); picks the 7TV/FFZ file */
    int badge_px;       /* badge height */
    int animated;       /* pref_chat_usegifs: Twitch "default" format for emotesv2_ ids */
    unsigned providers; /* EMOTES_MASK bits that load */
    int cosmetics;      /* 7TV paints/badges/personal: the 7TV channel answer loads even with 7TV emotes off */
} EmotesConfig;
void emotes_configure(const EmotesConfig *c);

/* One placed emote of a message. start/len: bytes of ChatMsg.text (or of the text given to emotes_match).
 * base >= 0: a zero-width emote drawn over out[base] (its code and the whitespace before it take no width,
 * StackedDrawable); -1 = a normal emote. For provider EMOTES_TWITCH, e.id is the Twitch emote id and e.url is "". */
typedef struct {
    int start, len;
    int base;
    Emote e;
} EmotePlace;

/* All emotes of one message, sorted by start, overlaps dropped (the earlier source wins): personal (user_id given,
 * not for history lines), channel, global, then the Twitch fragments of m. providers: EMOTES_MASK bits that count.
 * zero_width: pref_chat_zero_width (off: every emote is a normal one). Returns how many (at most max). */
int emotes_place(const ChatMsg *m, unsigned providers, int zero_width, EmotePlace *out, int max);
/* The third-party part alone on any text (VOD comments, tests); user_id NULL = no personal emotes. */
int emotes_match(const char *text, const char *user_id, unsigned providers, EmotePlace *out, int max);

/* Picture of a Twitch emote: static-cdn.jtvnw.net/emoticons/v2/<id>/<default|static>/dark/3.0 ("default" when
 * animated and the id starts with "emotesv2_", EmoteManager.kt:670-715). Returns out. */
char *emote_twitch_url(const char *id, int animated, char *out, size_t n);

/* Badge picture of set/version (Helix image_url_2x, else _1x; the channel set overrides the global one); 1 = known. */
int emotes_badge_url(const char *set, const char *version, char *out, size_t n);
/* Helix chat/badges answer -> the global (channel 0) or channel (1) badge map; returns how many versions. */
int emotes_parse_badges(const char *json, int channel);

/* v1 append: the global and channel emotes whose name fits the word q, best first (rank(name, q):
 * 0 is best, above worst or below 0 = no; the same rank: the shorter name, then the alphabet). Returns how many. */
int emotes_suggest(const char *q, int (*rank)(const char *name, const char *q), int worst, unsigned providers,
                   Emote *out, int max);

/* Changes of the emote and badge maps (loads, live updates): the view re-lays its rows when it moved. */
unsigned emotes_changes(void);

/* For P36 (live updates, personal sets, reload; chat-22..24): */
/* A provider's channel list as loaded (copy; caller frees with emote_list_free); returns its count. */
int  emotes_channel_get(int provider, EmoteList *out);
/* Replaces a provider's channel list of the current channel (7TV/BTTV socket updates, FFZ every 5 min) and rebuilds
 * the channel map (mergeChannelEmotes); the cache entry follows. */
void emotes_channel_set(int provider, const EmoteList *l);
/* The 7TV emote set id and 7TV user id of the current channel from its answer ("" when none); 32 bytes each. */
void emotes_7tv_ids(char *set_id, char *user_id);
/* A personal 7TV emote set of a chatter (Twitch user id); NULL or empty list removes it. At most 1024 chatters are
 * kept, the one whose emotes were looked up least recently goes first. */
void emotes_personal_set(const char *twitch_user_id, const EmoteList *l);
/* 1 = the chatter has a personal table now (sevenws.c applies a loaded set again after it was dropped). */
int  emotes_personal_known(const char *twitch_user_id);
/* Memory of the emote maps for the TV's diag line: bytes of the lists, tables and badges held
 * (current, global, cache), the personal tables kept and the cached channels. */
typedef struct { size_t bytes; int personal, cached; } EmotesMem;
void emotes_mem(EmotesMem *out);
/* Drops the cache entry of the current channel and loads the providers in mask again ("Reload emotes"). */
void emotes_reload(unsigned providers);

/* Package event (events.h EV_PKG): sent from the loader thread whenever an emote or badge map changed (a = the enter
 * generation), so the view can lay its rows out again instead of polling emotes_changes. v1 append 2026-12-01. */
#define EV_EMOTES (1000 + 100 * 17 + 0)     /* = EV_PKG(17, 0) */

#endif
