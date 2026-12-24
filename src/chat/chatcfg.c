/*
 * Chat settings (chatcfg.h, P17): ChatPrefs.from, ChatAppearance and the chat enums transcribed. Every key and default
 * comes from the generated prefs schema (Prefs.kt); the reading rules for odd stored values are the Kotlin ones:
 * IntListPref.get = String.toIntOrNull() else the default, .text = the stored text else the default as text.
 */
#include "chatcfg.h"
#include "anim.h"
#include "chatcolor.h"
#include "prefs.h"
#include "prefs_ids.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int chat_toint(const char *s, int *out)
{
    if (!s || !*s) return 0;
    const char *p = s;
    int neg = 0;
    if (*p == '-' || *p == '+') { neg = *p == '-'; p++; }
    if (!*p) return 0;
    long long v = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + (*p - '0');
        if (v > (long long)INT_MAX + 1) return 0;
    }
    if (neg) v = -v;
    if (v > INT_MAX || v < INT_MIN) return 0;
    *out = (int)v;
    return 1;
}

/* IntListPref.get */
static int int_list(PrefId id, int def)
{
    int v;
    return chat_toint(pref_str(id), &v) ? v : def;
}

float chat_text_sp(const char *value)
{
    int v;
    if (!chat_toint(value, &v)) return 14.0f;
    if (v >= 7 && v <= 12) return 10.0f + (float)v;
    if (v >= 0 && v <= 6) return 16.0f - (float)v;
    return 14.0f;
}

int chat_emote_px(const char *value, float text_px, float density)
{
    int v;
    if (!chat_toint(value, &v)) v = 1;
    float px = v == 1 ? text_px * 1.8f : v == 0 ? text_px * 1.4f : (float)v * density / 2.0f;
    int i = (int)px;
    return i < 8 ? 8 : i;
}

float chat_width_dp(const char *value, float text_sp)
{
    int v;
    if (!chat_toint(value, &v)) v = 0;
    if (v <= 0) return text_sp * 16.0f;
    float f = (float)v;
    return f < 100.0f ? 100.0f : f > 600.0f ? 600.0f : f;
}

int chat_reply_chars(const char *value)
{
    char buf[32];
    int v = CHAT_REPLY_CHARS_DEFAULT;
    if (value) {
        while (*value && (unsigned char)*value <= ' ') value++;
        size_t n = strlen(value);
        while (n && (unsigned char)value[n - 1] <= ' ') n--;
        if (n < sizeof buf) {
            memcpy(buf, value, n);
            buf[n] = 0;
            if (!chat_toint(buf, &v)) v = CHAT_REPLY_CHARS_DEFAULT;
        }
    }
    return v < CHAT_REPLY_CHARS_MIN ? CHAT_REPLY_CHARS_MIN : v > CHAT_REPLY_CHARS_MAX ? CHAT_REPLY_CHARS_MAX : v;
}

static int index_of(const char *v, const char *const *names, int n, int def)
{
    for (int i = 0; v && i < n; i++)
        if (!strcmp(v, names[i])) return i;
    return def;
}

int chat_layout_of(const char *v)
{
    static const char *const n[] = { "side_by_side", "overlay", "transparent" };
    return index_of(v, n, 3, CHAT_LAYOUT_SIDE_BY_SIDE);
}

int chat_vertical_of(const char *v)
{
    static const char *const n[] = { "top", "middle", "bottom" };
    return index_of(v, n, 3, CHAT_VERTICAL_BOTTOM);
}

int chat_deleted_style_of(const char *v)
{
    static const char *const n[] = { "strike", "grey", "hide", "normal" };
    return index_of(v, n, 4, CHAT_DELETED_STRIKE);
}

int chat_animation_of(const char *v)
{
    static const char *const n[] = { "off", "fade", "slide", "slow" };
    return index_of(v, n, 4, CHAT_ANIM_SLIDE);
}

int chat_shadow_of(const char *v)
{
    /* PlayerScreen.kt:463 compares with "on" and "off"; anything else behaves as auto */
    static const char *const n[] = { "auto", "on", "off" };
    return index_of(v, n, 3, CHAT_SHADOW_AUTO);
}

int chat_animation_ms(int a, int *move_ms)
{
    static const int add[] = { 0, 220, 180, 320 }, move[] = { 0, 0, 180, 320 };
    if (a < 0 || a > 3) a = CHAT_ANIM_SLIDE;
    if (move_ms) *move_ms = move[a];
    return add[a];
}

unsigned chat_highlight_color(const char *v)
{
    static const char *const n[] = { "purple", "red", "orange", "yellow", "green", "blue" };
    static const unsigned c[] = { 0x9F7AEA, 0xF0526C, 0xFF9F43, 0xF5D547, 0x3DDC84, 0x4FA3FF };
    return c[index_of(v, n, 6, 0)];
}

/* ---- ChatAppearance -------------------------------------------------------------------------------------------- */

static const int WIDTHS[] = { 0, 100, 150, 175, 200, 225, 250, 275, 300 };
static const int FONT_VALUES[] = { 6, 5, 4, 3, 2, 1, 0, 7, 8, 9, 10, 11, 12 };
static const int HEIGHTS[] = { 33, 50, 66, 75, 100 };
#define COUNT(a) ((int)(sizeof a / sizeof a[0]))

static int font_index(int v)
{
    for (int i = 0; i < COUNT(FONT_VALUES); i++)
        if (FONT_VALUES[i] == v) return i;
    return -1;
}

void chat_appearance_load(ChatAppearance *a)
{
    memset(a, 0, sizeof *a);
    a->layout = chat_layout_of(pref_str(PREF_pref_chat_layout));
    a->width_value = int_list(PREF_pref_chat_width, 0);
    int o = int_list(PREF_pref_chat_background_opacity, 6);
    a->opacity_index = o < 0 ? 0 : o > 9 ? 9 : o;
    int pos = int_list(PREF_pref_chat_position, 2);
    a->on_left = pos >= 4 && pos <= 6;
    int f = int_list(PREF_prefs_chat_font_size, 2);
    a->font_value = font_index(f) >= 0 ? f : 2;
    snprintf(a->emote_value, sizeof a->emote_value, "%s", pref_str(PREF_pref_chat_emote_size));
    int h = int_list(PREF_pref_chat_height, 100), ok = 0;
    for (int i = 0; i < COUNT(HEIGHTS); i++) ok |= HEIGHTS[i] == h;
    a->height_percent = ok ? h : 100;
    a->vertical = chat_vertical_of(pref_str(PREF_pref_chat_vertical));
}

void chat_appearance_save(const ChatAppearance *a)
{
    static const char *const layouts[] = { "side_by_side", "overlay", "transparent" };
    static const char *const verticals[] = { "top", "middle", "bottom" };
    prefs_batch_begin();
    pref_set_str(PREF_pref_chat_layout, layouts[a->layout >= 0 && a->layout < 3 ? a->layout : 0]);
    pref_set_int(PREF_pref_chat_width, a->width_value);
    pref_set_int(PREF_pref_chat_background_opacity, a->opacity_index);
    pref_set_int(PREF_pref_chat_position, a->on_left ? 5 : 2);    /* value_chat_position: 2 right bottom, 5 left middle */
    pref_set_int(PREF_prefs_chat_font_size, a->font_value);
    pref_set_str(PREF_pref_chat_emote_size, a->emote_value);       /* the stored text itself, unchanged */
    pref_set_int(PREF_pref_chat_height, a->height_percent);
    pref_set_str(PREF_pref_chat_vertical, verticals[a->vertical >= 0 && a->vertical < 3 ? a->vertical : 2]);
    prefs_batch_end();
}

float chat_appearance_text_sp(const ChatAppearance *a)
{
    char v[16];
    snprintf(v, sizeof v, "%d", a->font_value);
    return chat_text_sp(v);
}

float chat_appearance_width_dp(const ChatAppearance *a)
{
    char v[16];
    snprintf(v, sizeof v, "%d", a->width_value);
    return chat_width_dp(v, chat_appearance_text_sp(a));
}

void chat_step_layout(ChatAppearance *a, int delta)
{
    int m = (a->layout + delta) % 3;
    a->layout = m < 0 ? m + 3 : m;
}

/* Right = wider, left = narrower; "Auto" sits at its real width between the fixed ones, left of 100 dp is Auto */
void chat_step_width(ChatAppearance *a, int delta)
{
    float cur = chat_appearance_width_dp(a);
    if (delta > 0) {
        int next = WIDTHS[COUNT(WIDTHS) - 1];
        for (int i = 1; i < COUNT(WIDTHS); i++)
            if ((float)WIDTHS[i] > cur) { next = WIDTHS[i]; break; }
        a->width_value = next;
    } else {
        if (a->width_value == 0) return;
        int next = 0;
        for (int i = COUNT(WIDTHS) - 1; i >= 1; i--)
            if ((float)WIDTHS[i] < cur) { next = WIDTHS[i]; break; }
        a->width_value = next;
    }
}

void chat_step_opacity(ChatAppearance *a, int delta)
{
    int v = a->opacity_index + delta;
    a->opacity_index = v < 0 ? 0 : v > 9 ? 9 : v;
}

void chat_toggle_position(ChatAppearance *a) { a->on_left = !a->on_left; }

void chat_step_font(ChatAppearance *a, int delta)
{
    int i = font_index(a->font_value);
    if (i < 0) i = font_index(2);
    i += delta;
    i = i < 0 ? 0 : i > COUNT(FONT_VALUES) - 1 ? COUNT(FONT_VALUES) - 1 : i;
    a->font_value = FONT_VALUES[i];
}

void chat_step_emote(ChatAppearance *a, int delta)
{
    snprintf(a->emote_value, sizeof a->emote_value, "%s", delta > 0 ? "1" : "0");
}

void chat_step_height(ChatAppearance *a, int delta)
{
    int i = COUNT(HEIGHTS) - 1;
    for (int k = 0; k < COUNT(HEIGHTS); k++)
        if (HEIGHTS[k] >= a->height_percent) { i = k; break; }
    i += delta;
    i = i < 0 ? 0 : i > COUNT(HEIGHTS) - 1 ? COUNT(HEIGHTS) - 1 : i;
    a->height_percent = HEIGHTS[i];
}

void chat_step_vertical(ChatAppearance *a, int delta)
{
    int v = a->vertical + delta;
    a->vertical = v < 0 ? 0 : v > 2 ? 2 : v;
}

int chat_appearance_sizes_differ(const ChatAppearance *a, const ChatAppearance *b)
{
    return a->font_value != b->font_value || strcmp(a->emote_value, b->emote_value) != 0;
}

/* ---- ChatPrefs.from ------------------------------------------------------------------------------------------- */

/* ChatPrefs.migrateDelay: once, the old default "no delay" (unset counts as "0") becomes "auto" */
static void migrate_delay(void)
{
    if (pref_bool(PREF_prefs_chat_delay_auto_migrated)) return;
    int is_bool = 0, b = 0;
    const char *s = NULL;
    int stored = prefs_raw_get("prefs_chat_delay", &is_bool, &b, &s);
    if (!stored || (!is_bool && s && !strcmp(s, "0")))
        pref_set_str(PREF_prefs_chat_delay, "auto");
    pref_set_bool(PREF_prefs_chat_delay_auto_migrated, 1);
}

void chatcfg_load(ChatCfg *c)
{
    migrate_delay();
    memset(c, 0, sizeof *c);
    c->join_chat = pref_bool(PREF_pref_join_chat);
    c->show_chat = pref_bool(PREF_pref_show_chat);
    c->vod_chat = pref_bool(PREF_pref_chat_vod);
    c->text_sp = chat_text_sp(pref_str(PREF_prefs_chat_font_size));
    c->text_px = c->text_sp * CHAT_DENSITY;
    c->emote_px = chat_emote_px(pref_str(PREF_pref_chat_emote_size), c->text_px, CHAT_DENSITY);
    int badge = (int)(c->text_px * 1.15f);
    c->badge_px = badge < 1 ? 1 : badge;
    c->still = anim_still();                                /* "Animations: Off" */
    c->animated = pref_bool(PREF_pref_chat_usegifs) && !c->still;
    const char *delay = pref_str(PREF_prefs_chat_delay);
    int d;
    c->delay_ms = chat_toint(delay, &d) ? (d < 0 ? 0 : d) : 0;
    c->delay_auto = !strcmp(delay, "auto");
    c->show_prime = pref_bool(PREF_pref_show_prime);
    chat_appearance_load(&c->look);
    c->width_dp = chat_width_dp(pref_str(PREF_pref_chat_width), c->text_sp);
    c->bg_alpha = (float)c->look.opacity_index / 10.0f;
    c->providers = (pref_bool(PREF_pref_chat_emotes_7tv) ? EMOTES_MASK(EMOTES_7TV) : 0) |
                   (pref_bool(PREF_pref_chat_emotes_bttv) ? EMOTES_MASK(EMOTES_BTTV) : 0) |
                   (pref_bool(PREF_pref_chat_emotes_ffz) ? EMOTES_MASK(EMOTES_FFZ) : 0);
    c->zero_width = pref_bool(PREF_pref_chat_zero_width);
    c->show_badges = pref_bool(PREF_pref_chat_show_badges);
    c->first_message = pref_bool(PREF_pref_chat_first_message);
    c->gifs = pref_bool(PREF_pref_chat_gifs);
    c->paints_7tv = pref_bool(PREF_pref_chat_7tv_paints);
    c->badges_7tv = pref_bool(PREF_pref_chat_7tv_badges);
    c->personal_7tv = pref_bool(PREF_pref_chat_7tv_personal);
    c->recent_messages = pref_bool(PREF_pref_chat_recent_messages);
    c->reply_chars = chat_reply_chars(pref_str(PREF_pref_chat_reply_chars));
    c->alternate = pref_bool(PREF_pref_chat_alternate);
    c->separators = pref_bool(PREF_pref_chat_separators);
    c->compact = pref_bool(PREF_pref_chat_compact);
    c->timestamps = pref_bool(PREF_pref_show_timestamp);
    c->deleted_style = chat_deleted_style_of(pref_str(PREF_pref_chat_deleted_style));
    c->animation = c->still ? CHAT_ANIM_OFF : chat_animation_of(pref_str(PREF_pref_chat_animation));
    c->text_shadow = chat_shadow_of(pref_str(PREF_pref_chat_text_shadow));
    c->name_colors = chat_name_mode(pref_str(PREF_pref_chat_name_colors));
    long long m = int_list(PREF_pref_chat_merge_repeats, 0);
    c->merge_window_ms = (m < 0 ? 0 : m > 60 ? 60 : m) * 1000;
    c->show_subs = pref_bool(PREF_pref_show_sub_messages);
    c->show_gifts = pref_bool(PREF_pref_show_giftedsubs);
    c->filter_bots = pref_bool(PREF_pref_filter_bots);
    c->filter_commands = pref_bool(PREF_pref_filter_commands);
    c->hl_broadcaster = pref_bool(PREF_pref_chat_highlight_broadcaster);
    c->hl_mods = pref_bool(PREF_pref_chat_highlight_mods);
    c->hl_vips = pref_bool(PREF_pref_chat_highlight_vips);
    c->hl_color = chat_highlight_color(pref_str(PREF_pref_chat_highlight_color));
}

void chatcfg_emotes(const ChatCfg *c, EmotesConfig *out)
{
    memset(out, 0, sizeof *out);
    out->emote_px = c->emote_px;
    out->badge_px = c->badge_px;
    out->animated = c->animated;
    out->providers = c->providers;
    out->cosmetics = c->paints_7tv || c->badges_7tv || c->personal_7tv;
}
