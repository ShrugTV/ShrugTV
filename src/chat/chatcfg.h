/* Chat settings (P17, chat-3): ChatPrefs.kt, ChatAppearance.kt and the chat enums 1:1 (chat.md 3.1, 2.3). Read once
 * per player start on the main thread (chatcfg_load), like ChatPrefs.from; the parsers are pure and tested.
 * Sizes are px at the app's density 2 (1 sp = 1 dp = 2 px, chat.md 0). */
#ifndef SHRUG_CHATCFG_H
#define SHRUG_CHATCFG_H

#include "emotes.h"

#define CHAT_DENSITY 2.0f

enum { CHAT_LAYOUT_SIDE_BY_SIDE, CHAT_LAYOUT_OVERLAY, CHAT_LAYOUT_TRANSPARENT };   /* = ChatLayout of chatpanel.h */
enum { CHAT_VERTICAL_TOP, CHAT_VERTICAL_MIDDLE, CHAT_VERTICAL_BOTTOM };
enum { CHAT_DELETED_STRIKE, CHAT_DELETED_GREY, CHAT_DELETED_HIDE, CHAT_DELETED_NORMAL };
enum { CHAT_ANIM_OFF, CHAT_ANIM_FADE, CHAT_ANIM_SLIDE, CHAT_ANIM_SLOW };
enum { CHAT_SHADOW_AUTO, CHAT_SHADOW_ON, CHAT_SHADOW_OFF };

#define CHAT_REPLY_CHARS_DEFAULT 78
#define CHAT_REPLY_CHARS_MIN 20
#define CHAT_REPLY_CHARS_MAX 300

/* The look "Adjust chat" changes live (ChatAppearance): the stored entry values */
typedef struct {
    int layout;             /* CHAT_LAYOUT_* */
    int width_value;        /* value_chat_width: 0 = scales with the font, else dp */
    int opacity_index;      /* 0..9 = 0..90 % */
    int on_left;
    int font_value;         /* value_chat_font_size: one of 6,5,4,3,2,1,0,7..12 */
    char emote_value[16];   /* value_emote_size as stored text: "0", "1" or a fixed px height */
    int height_percent;     /* 33, 50, 66, 75, 100 */
    int vertical;           /* CHAT_VERTICAL_* */
} ChatAppearance;

typedef struct {
    /* ChatPrefs */
    int join_chat, show_chat, vod_chat;
    float text_sp;          /* 10..22 */
    float text_px;          /* text_sp * 2 */
    int emote_px;           /* chat_emote_px */
    int badge_px;           /* (int)(text_px * 1.15), >= 1 */
    int animated;           /* pref_chat_usegifs */
    int still;              /* anim_still() when loaded: animated and animation are off then */
    int delay_ms;           /* prefs_chat_delay as a number >= 0, 0 for "auto" or garbage */
    int delay_auto;         /* prefs_chat_delay == "auto" */
    int show_prime;
    float width_dp;         /* chat_width_dp of width_value */
    float bg_alpha;         /* opacity 0..0.9 */
    ChatAppearance look;
    /* ChatExtras */
    unsigned providers;     /* EMOTES_MASK bits of the enabled third-party providers */
    int zero_width, show_badges, paints_7tv, badges_7tv, personal_7tv, recent_messages;
    int reply_chars;
    /* ChatLook */
    int alternate, separators, compact, timestamps, deleted_style, animation, text_shadow;
    int first_message;      /* pref_chat_first_message: the head line over a chatter's first message */
    int gifs;               /* pref_chat_gifs: GIFs from Giphy, else their text */
    int name_colors;        /* CHAT_NAMES_* (chatcolor.h); read by the renderer once per chat */
    long long merge_window_ms;   /* pref_chat_merge_repeats s, clamped 0..60, * 1000 */
    /* filters and highlights: the switches (the lists: chatfilter.h chatfilter_load) */
    int show_subs, show_gifts, filter_bots, filter_commands;
    int hl_broadcaster, hl_mods, hl_vips;
    unsigned hl_color;      /* 0xRRGGBB of pref_chat_highlight_color */
} ChatCfg;

/* Reads every chat key (main thread); runs ChatPrefs.migrateDelay once (prefs_chat_delay_auto_migrated). */
void chatcfg_load(ChatCfg *c);
/* The emote loader's part of c (emotes_configure input). */
void chatcfg_emotes(const ChatCfg *c, EmotesConfig *out);

/* Pure parsers, NULL = unset (each falls back like the Kotlin) */
float chat_text_sp(const char *font_value);                     /* "2" = 14 sp; 0..6 -> 16-v, 7..12 -> 10+v */
int   chat_emote_px(const char *emote_value, float text_px, float density);   /* "1" 1.8x, "0" 1.4x, else v*d/2; >= 8 */
float chat_width_dp(const char *width_value, float text_sp);    /* <= 0 -> 16 x sp, else 100..600 */
int   chat_reply_chars(const char *value);                      /* trimmed number, 20..300, else 78 */
int   chat_layout_of(const char *v);                            /* unknown -> side_by_side */
int   chat_vertical_of(const char *v);                          /* unknown -> bottom */
int   chat_deleted_style_of(const char *v);                     /* unknown -> strike */
int   chat_animation_of(const char *v);                         /* unknown -> slide */
int   chat_shadow_of(const char *v);                            /* "on"/"off", else auto */
int   chat_animation_ms(int animation, int *move_ms);           /* add ms (0/220/180/320); move 0/0/180/320 */
unsigned chat_highlight_color(const char *v);                   /* purple, red, orange, yellow, green, blue */
/* Kotlin String.toIntOrNull(): optional sign and digits only, in int range. 1 = *out set. */
int   chat_toint(const char *s, int *out);

/* ChatAppearance steps (Adjust chat); delta -1 = left, +1 = right */
void chat_appearance_load(ChatAppearance *a);                   /* ChatAppearance.from */
void chat_appearance_save(const ChatAppearance *a);             /* ChatAppearance.save (main thread) */
float chat_appearance_text_sp(const ChatAppearance *a);
float chat_appearance_width_dp(const ChatAppearance *a);
void chat_step_layout(ChatAppearance *a, int delta);
void chat_step_width(ChatAppearance *a, int delta);
void chat_step_opacity(ChatAppearance *a, int delta);
void chat_toggle_position(ChatAppearance *a);
void chat_step_font(ChatAppearance *a, int delta);
void chat_step_emote(ChatAppearance *a, int delta);
void chat_step_height(ChatAppearance *a, int delta);
void chat_step_vertical(ChatAppearance *a, int delta);
int  chat_appearance_sizes_differ(const ChatAppearance *a, const ChatAppearance *b);

#endif
