/*
 * Chat filters, highlights and mentions (chatfilter.h, P17).
 *
 * The Android patterns run on ICU (java.util.regex on Android is ICU-backed, chat.md 0), so:
 *  - blocked words and highlight words: (?<![\p{L}\p{N}_])(?:quoted words)(?![\p{L}\p{N}_]) with CASE_INSENSITIVE, which
 *    on ICU folds full Unicode case ("STRASSE" finds "Straße"); utf8_literal_fold of P06 does the literal step;
 *  - commands ^(\s+)?! with ICU's \s = White_Space;
 *  - mod bots (?i)bot|b0t$: "bot" anywhere or "b0t" at the end, ignoring case.
 * The JVM unit tests of the Android repo run the JDK engine instead (simple folding, ASCII \s); where the two differ
 * this file follows the device (P17.md).
 */
#include "chatfilter.h"
#include "chatlines.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "utf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- lists ---------------------------------------------------------------------------------------------------- */

static char *dup_range(const char *s, size_t n)
{
    char *o = malloc(n + 1);
    if (!o) return NULL;
    memcpy(o, s, n);
    o[n] = 0;
    return o;
}

int chat_split_list(const char *csv, char ***out)
{
    *out = NULL;
    if (!csv || !*csv) return 0;
    int cap = 1;
    for (const char *p = csv; *p; p++) cap += *p == ',';
    char **v = calloc((size_t)cap, sizeof *v);
    if (!v) return 0;
    int n = 0;
    for (const char *p = csv;;) {
        const char *e = strchr(p, ',');
        if (!e) e = p + strlen(p);
        const char *a = p, *b = e;
        while (a < b && (unsigned char)*a <= ' ') a++;
        while (b > a && (unsigned char)b[-1] <= ' ') b--;
        if (b > a && (v[n] = dup_range(a, (size_t)(b - a)))) n++;
        if (!*e) break;
        p = e + 1;
    }
    if (!n) { free(v); v = NULL; }
    *out = v;
    return n;
}

void chat_list_free(char **list, int n)
{
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

void chatfilter_free(ChatFilter *f)
{
    chat_list_free(f->users, f->nusers);
    chat_list_free(f->words, f->nwords);
    chat_list_free(f->hl_words, f->nhl_words);
    chat_list_free(f->hl_users, f->nhl_users);
    memset(f, 0, sizeof *f);
}

void chatfilter_set(ChatFilter *f, const char *users, const char *words, int show_subs, int show_gifts, int bots,
                    int commands)
{
    chat_list_free(f->users, f->nusers);
    chat_list_free(f->words, f->nwords);
    f->nusers = chat_split_list(users, &f->users);
    f->nwords = chat_split_list(words, &f->words);
    f->show_subs = show_subs;
    f->show_gifts = show_gifts;
    f->bots = bots;
    f->mod_bots = bots;         /* one switch for both bot filters since */
    f->commands = commands;
}

/* lowercase(Locale.ROOT) as simple Unicode folding (as filter.c, P09; P17.md lists the few letters that differ) */
static char *lower_dup(const char *s)
{
    size_t cap = strlen(s) * 3 + 4;
    char *o = malloc(cap);
    if (o) utf8_casefold(s, o, cap);
    return o;
}

void chatfilter_set_highlights(ChatFilter *f, const char *words, const char *users, int broadcaster, int mods,
                               int vips, unsigned color)
{
    chat_list_free(f->hl_words, f->nhl_words);
    chat_list_free(f->hl_users, f->nhl_users);
    f->nhl_words = chat_split_list(words, &f->hl_words);
    char **u = NULL;
    int n = chat_split_list(users, &u);
    f->hl_users = n ? calloc((size_t)n, sizeof *f->hl_users) : NULL;
    f->nhl_users = 0;
    for (int i = 0; i < n && f->hl_users; i++) {
        char *low = lower_dup(u[i][0] == '@' ? u[i] + 1 : u[i]);   /* removePrefix("@").lowercase() */
        if (low) f->hl_users[f->nhl_users++] = low;
    }
    chat_list_free(u, n);
    f->hl_broadcaster = broadcaster;
    f->hl_mods = mods;
    f->hl_vips = vips;
    f->hl_color = color & 0xFFFFFF;
}

void chatfilter_load(ChatFilter *f)
{
    static const char *const names[] = { "purple", "red", "orange", "yellow", "green", "blue" };
    static const unsigned colors[] = { 0x9F7AEA, 0xF0526C, 0xFF9F43, 0xF5D547, 0x3DDC84, 0x4FA3FF };
    const char *hc = pref_str(PREF_pref_chat_highlight_color);
    unsigned color = colors[0];
    for (int i = 0; i < 6; i++)
        if (!strcmp(hc, names[i])) color = colors[i];
    chatfilter_set(f, pref_str(PREF_pref_filter_users), pref_str(PREF_pref_filter_words),
                   pref_bool(PREF_pref_show_sub_messages), pref_bool(PREF_pref_show_giftedsubs),
                   pref_bool(PREF_pref_filter_bots), pref_bool(PREF_pref_filter_commands));
    chatfilter_set_highlights(f, pref_str(PREF_pref_chat_highlight_words), pref_str(PREF_pref_chat_highlight_users),
                              pref_bool(PREF_pref_chat_highlight_broadcaster), pref_bool(PREF_pref_chat_highlight_mods),
                              pref_bool(PREF_pref_chat_highlight_vips), color);
}

/* ---- pieces --------------------------------------------------------------------------------------------------- */

int chat_has_spam_glyph(const char *text)
{
    static const char *const glyphs[] = { "░", "⣿", "▤", "▊", "⠄", "⠈", "▧",
                                          "⢻", "⢿", "⣠", "⣴", "⣶", "⣀", "☒",
                                          "⌧", "▎", "▂", "▔" };
    if (!text) return 0;
    for (size_t i = 0; i < sizeof glyphs / sizeof glyphs[0]; i++)
        if (strstr(text, glyphs[i])) return 1;
    return 0;
}

/* ICU \s: the White_Space property */
static int is_white(int cp)
{
    return (cp >= 0x09 && cp <= 0x0D) || cp == 0x20 || cp == 0x85 || cp == 0xA0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
           cp == 0x3000;
}

int chat_is_command(const char *text)
{
    if (!text) return 0;
    const char *p = text;
    for (;;) {
        const char *q = p;
        int cp = utf8_next(&q);
        if (cp == '!') return 1;
        if (cp < 0 || !is_white(cp)) return 0;
        p = q;
    }
}

int chat_is_known_bot(const char *name)
{
    static const char *const bots[] = { "Nightbot", "Moobot", "StreamElements", "CalvinDotEXE", "Streamlabs" };
    for (size_t i = 0; name && i < sizeof bots / sizeof bots[0]; i++)
        if (!strcmp(name, bots[i])) return 1;
    return 0;
}

int chat_is_bot_name(const char *name)
{
    if (!name) return 0;
    size_t len = strlen(name);
    for (size_t pos = 0; pos < len; pos++) {
        if (((unsigned char)name[pos] & 0xC0) == 0x80) continue;
        if (utf8_literal_fold(name, (int)pos, "bot") >= 0) return 1;
        if (utf8_literal_fold(name, (int)pos, "b0t") == (int)len) return 1;   /* $: at the very end */
    }
    return 0;
}

static int alnum_or_us(const char *s, int pos)
{
    const char *p = s + pos;
    int cp = utf8_next(&p);
    return cp == '_' || (cp > 0 && uni_is_alnum((uint32_t)cp));
}

static int prev_alnum_or_us(const char *s, int pos)
{
    if (pos <= 0) return 0;
    int k = pos - 1;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
    return alnum_or_us(s, k);
}

int chat_find_words(const char *text, char *const *words, int n, int from, int *end)
{
    if (!text || n <= 0) return -1;
    for (int pos = from; text[pos]; pos++) {
        if (((unsigned char)text[pos] & 0xC0) == 0x80) continue;
        if (prev_alnum_or_us(text, pos)) continue;          /* (?<![\p{L}\p{N}_]) */
        for (int i = 0; i < n; i++) {
            int e = utf8_literal_fold(text, pos, words[i]);
            if (e >= 0 && !alnum_or_us(text, e)) {          /* (?![\p{L}\p{N}_]) */
                if (end) *end = e;
                return pos;
            }
        }
    }
    return -1;
}

int chatfilter_drops(const ChatFilter *f, const ChatMsg *m)
{
    if (m->flags & CHAT_SYSTEM) return CHAT_KEEP;
    int notice = (m->flags & CHAT_NOTICE) != 0;
    char composed[1400];
    const char *text = m->text;
    if (notice && chatline_notice_text(m, composed, sizeof composed)) text = composed;
    const char *name = m->name;
    if (chat_has_spam_glyph(text)) return CHAT_DROP_SPAM;
    if (!f) return CHAT_KEEP;
    if (!notice && f->nusers) {
        /* String.equals(ignoreCase = true): per character, simple case mapping - simple folding here */
        char *low = lower_dup(name);
        int hit = 0;
        for (int i = 0; low && i < f->nusers && !hit; i++) {
            char *u = lower_dup(f->users[i]);
            hit = u && !strcmp(low, u);
            free(u);
        }
        free(low);
        if (hit) return CHAT_DROP_USER;
    }
    if (!notice && chat_find_words(text, f->words, f->nwords, 0, NULL) >= 0) return CHAT_DROP_WORD;
    if (!f->show_subs && m->notice_type == CHAT_SUB_NORMAL) return CHAT_DROP_SUB;
    if (!f->show_gifts && m->notice_type == CHAT_SUB_GIFT) return CHAT_DROP_GIFT;
    if (f->bots && (chat_is_command(text) || chat_is_known_bot(name))) return CHAT_DROP_BOT;
    if (f->commands && !notice && chat_is_command(text)) return CHAT_DROP_COMMAND;
    if (f->mod_bots && !notice && (m->flags & CHAT_MOD) && chat_is_bot_name(name)) return CHAT_DROP_MOD_BOT;
    return CHAT_KEEP;
}

/* ---- highlights ----------------------------------------------------------------------------------------------- */

int chathl_word_ranges(const ChatFilter *f, const char *text, int (*ranges)[2], int max)
{
    int n = 0, from = 0, end = 0;
    if (!f || !text) return 0;
    while (n < max) {
        int s = chat_find_words(text, f->hl_words, f->nhl_words, from, &end);
        if (s < 0) break;
        ranges[n][0] = s;
        ranges[n][1] = end;
        n++;
        from = end > s ? end : s + 1;
    }
    return n;
}

int chathl_user(const ChatFilter *f, const char *login, const char *display_name)
{
    if (!f || !f->nhl_users) return 0;
    const char *names[2] = { login, display_name };
    for (int k = 0; k < 2; k++) {
        if (!names[k]) continue;
        char *low = lower_dup(names[k]);
        if (!low) continue;
        int hit = 0;
        for (int i = 0; i < f->nhl_users && !hit; i++) hit = !strcmp(low, f->hl_users[i]);
        free(low);
        if (hit) return 1;
    }
    return 0;
}

int chathl_role(const ChatFilter *f, int broadcaster, int mod, int vip)
{
    return f && ((broadcaster && f->hl_broadcaster) || (mod && f->hl_mods) || (vip && f->hl_vips));
}

static int blank(const char *s)
{
    if (!s) return 1;
    for (const char *p = s;;) {
        int cp = utf8_next(&p);
        if (cp < 0) return 1;
        if (!is_white(cp)) return 0;     /* isNotBlank: Character.isWhitespace [assumed equal to White_Space here] */
    }
}

int chat_mentions(const char *text, const char *login, const char *display_name)
{
    /* the optional '@' before the name is not a letter, digit or '_', so the whole-word match of the bare name finds
     * the same places */
    if (!text) return 0;
    if (!blank(login) && utf8_find_whole(text, login, 1) >= 0) return 1;
    if (!blank(display_name) && utf8_find_whole(text, display_name, 1) >= 0) return 1;
    return 0;
}

#define ACCENT 0xFF9F7AEAu
#define MENTION 0xFFF0526Cu
#define CHANNEL_POINTS 0xFF9147FFu

ChatRowStyle chat_row_style(const ChatFilter *f, const ChatMsg *m, const char *my_login, const char *my_display,
                            int profile_loaded)
{
    ChatRowStyle r = { 0, 0 };
    if (m->flags & CHAT_SYSTEM && m->sys != CHAT_SYS_HISTORY_END) return r;   /* client lines: no row style */
    if (m->flags & CHAT_NOTICE) {
        r.bar = ACCENT;
        r.fill = 0x269F7AEAu;
        return r;
    }
    if (profile_loaded && chat_mentions(m->text, my_login, my_display)) {
        r.bar = MENTION;
        r.fill = (MENTION & 0xFFFFFF) | 0x33000000u;
    } else if (m->flags & CHAT_HIGHLIGHTED) {
        r.bar = CHANNEL_POINTS;
        r.fill = (CHANNEL_POINTS & 0xFFFFFF) | 0x33000000u;
    } else if (f && (chathl_user(f, m->user, m->name) ||
                     chathl_role(f, (m->flags & CHAT_BROADCASTER) != 0, (m->flags & CHAT_MOD) != 0,
                                 (m->flags & CHAT_VIP) != 0))) {
        r.bar = 0xFF000000u | f->hl_color;
        r.fill = (f->hl_color & 0xFFFFFF) | 0x26000000u;
    }
    return r;
}
