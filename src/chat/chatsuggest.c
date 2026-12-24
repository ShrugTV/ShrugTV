/*
 * Suggestions while a chat message is written (chatsuggest.h).
 * The emotes come from the maps of emotes.c, so only what is loaded is offered; Twitch's own ones are known only from
 * the lines the user wrote (their "emotes" tag), as asking Twitch for them needs a scope the sign-in does not have.
 */
#include "chatsuggest.h"
#include "jw.h"
#include "sj.h"
#include "utf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int chatsug_token(const char *text, int cursor, int *start, char *q, size_t n, int *mode)
{
    int a = cursor, len = (int)strlen(text);
    if (cursor < 0 || cursor > len || !n) return 0;
    while (a > 0 && text[a - 1] != ' ') a--;
    const char *w = text + a;
    int m = w[0] == '@' && a < cursor ? CHATSUG_NAMES : w[0] == ':' && a < cursor ? CHATSUG_EMOTES : CHATSUG_BOTH;
    int skip = m != CHATSUG_BOTH, k = cursor - a - skip, cps = 0;
    if (k <= 0 || (size_t)k >= n) return 0;
    memcpy(q, w + skip, (size_t)k);
    q[k] = 0;
    for (const char *p = q; utf8_next(&p) >= 0;) cps++;
    *start = a;
    *mode = m;
    return cps >= (m == CHATSUG_NAMES ? 1 : 2);
}

int chatsug_rank(const char *word, const char *q)
{
    size_t k = strlen(q);
    if (!strncmp(word, q, k)) return 0;
    for (const char *w = word; *w; w++) {
        size_t i = 0;
        while (i < k && w[i] && low((unsigned char)w[i]) == low((unsigned char)q[i])) i++;
        if (i == k) return w == word ? 1 : 2;
    }
    return -1;
}

static int ascii(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s >= 0x80 || *s == ' ') return 0;
    return 1;
}

static int names(const ChatLines *l, const char *q, ChatSug *out, int n, int max)
{
    int from = n, low_ = l->n > CHATLINES_MAX ? l->n - CHATLINES_MAX : 0;
    for (int want = 0; want <= 1; want++)
        for (int i = l->n - 1; i >= low_ && n < max; i--) {
            const ChatMsg *m = &l->v[i].msg;
            if ((m->flags & CHAT_SYSTEM) || !m->user[0]) continue;
            /* a display name in another script cannot be typed; Twitch mentions the login then */
            const char *name = m->name[0] && ascii(m->name) ? m->name : m->user;
            int r = chatsug_rank(name, q), dup = 0;
            if (r < 0 || r > 1 || r != want) continue;
            char word[68];
            snprintf(word, sizeof word, "@%s", name);
            for (int k = from; k < n && !dup; k++) dup = !strcmp(out[k].word, word);
            if (dup) continue;
            memset(&out[n], 0, sizeof out[n]);
            out[n].name = 1;
            memcpy(out[n++].word, word, sizeof word);
        }
    return n;
}

static void from_emote(ChatSug *s, const Emote *e)
{
    memset(s, 0, sizeof *s);
    s->e = *e;
    snprintf(s->word, sizeof s->word, "%s", e->name);
}

int chatsug_find(const char *text, int cursor, const ChatLines *l, unsigned providers, ChatSug *out, int max)
{
    char q[64];
    int start, mode, n = 0;
    if (!chatsug_token(text, cursor, &start, q, sizeof q, &mode)) return 0;
    if (mode != CHATSUG_NAMES) {
        Emote found[CHATSUG_MAX];
        ChatSug mine[CHATSUG_RECENT];
        /* some room for the names when both are wanted */
        int most = mode == CHATSUG_BOTH && l ? max - 2 : max;
        if (most > CHATSUG_MAX) most = CHATSUG_MAX;
        /* what the user has written before comes first */
        int k = chatsug_recent(providers, mine, CHATSUG_RECENT);
        for (int i = 0; i < k && n < most; i++) {
            int r = chatsug_rank(mine[i].word, q);
            if (r == 0 || r == 1) out[n++] = mine[i];
        }
        k = emotes_suggest(q, chatsug_rank, mode == CHATSUG_EMOTES || strlen(q) >= 3 ? 2 : 1, providers, found, CHATSUG_MAX);
        for (int i = 0; i < k && n < most; i++) {
            int dup = 0;
            for (int j = 0; j < n && !dup; j++) dup = !strcmp(out[j].word, found[i].name);
            if (!dup) from_emote(&out[n++], &found[i]);
        }
    }
    if (mode != CHATSUG_EMOTES && l) n = names(l, q, out, n, max);
    /* the word stands there in full already */
    size_t k = (size_t)(cursor - start);
    return n == 1 && strlen(out[0].word) == k && !strncmp(out[0].word, text + start, k) ? 0 : n;
}

int chatsug_put(char *text, size_t cap, int *cursor, int start, const char *word, int max_u16)
{
    size_t len = strlen(text), w = strlen(word), end = (size_t)*cursor;
    if (start < 0 || (size_t)start > end || end > len) return 0;
    size_t space = text[end] != ' ', cut = end - (size_t)start;
    if (len - cut + w + space >= cap) return 0;
    if (max_u16 > 0 && utf16_len(text, -1) - utf16_len(text + start, (int)cut) + utf16_len(word, -1) + (int)space > max_u16)
        return 0;
    memmove(text + start + w + space, text + end, len - end + 1);
    memcpy(text + start, word, w);
    if (space) text[(size_t)start + w] = ' ';
    *cursor = start + (int)w + 1;               /* behind the space, the new one or the one that was there */
    return 1;
}

/* ---- the emotes written last ---- */

static Emote recent[CHATSUG_RECENT];
static int nrecent, changed;

void chatsug_used(const Emote *e)
{
    if (!e->name[0] || strchr(e->name, ' ')) return;
    int at = 0;
    while (at < nrecent && strcmp(recent[at].name, e->name)) at++;
    if (at == 0 && nrecent && !strcmp(recent[0].id, e->id)) return;
    Emote keep = *e;                            /* e may lie in the list */
    if (at == nrecent) {
        if (nrecent < CHATSUG_RECENT) nrecent++;
        else at--;
    }
    memmove(recent + 1, recent, (size_t)at * sizeof *recent);
    recent[0] = keep;
    changed = 1;
}

void chatsug_used_text(const char *text)
{
    char w[64];
    Emote e;
    while (*text) {
        size_t k = strcspn(text, " ");
        if (k && k < sizeof w) {
            memcpy(w, text, k);
            w[k] = 0;
            if (emote_find(w, &e)) chatsug_used(&e);
        }
        text += k;
        text += strspn(text, " ");
    }
}

void chatsug_used_line(const ChatMsg *m)
{
    for (int i = 0; i < m->nfrags; i++) {
        const ChatFrag *f = &m->frags[i];
        Emote e;
        if (!f->emote[0] || f->len <= 0 || f->len >= (int)sizeof e.name || strlen(f->emote) >= sizeof e.id) continue;
        memset(&e, 0, sizeof e);
        memcpy(e.name, m->text + f->start, (size_t)f->len);
        snprintf(e.id, sizeof e.id, "%.47s", f->emote);
        e.provider = EMOTES_TWITCH;
        chatsug_used(&e);
    }
}

int chatsug_recent(unsigned providers, ChatSug *out, int max)
{
    int n = 0;
    for (int i = 0; i < nrecent && n < max; i++) {
        Emote e = recent[i];
        if (e.provider != EMOTES_TWITCH && (!emote_find(e.name, &e) || !(providers & EMOTES_MASK(e.provider)))) continue;
        from_emote(&out[n++], &e);
    }
    return n;
}

int chatsug_recent_changed(void)
{
    int c = changed;
    changed = 0;
    return c;
}

char *chatsug_recent_json(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < nrecent; i++) {
        jw_obj(&w);
        jw_kstr(&w, "name", recent[i].name);
        jw_kint(&w, "from", recent[i].provider);
        jw_kstr(&w, "id", recent[i].id);
        jw_end(&w);
    }
    jw_end(&w);
    const char *s = w.oom ? NULL : jw_cstr(&w);
    char *out = s ? malloc(strlen(s) + 1) : NULL;
    if (out) strcpy(out, s);
    jw_free(&w);
    return out;
}

void chatsug_recent_read(const char *json)
{
    Sj *root = json ? sj_parse_n(json, strlen(json)) : NULL;
    nrecent = changed = 0;
    for (int i = 0; root && i < CHATSUG_RECENT; i++) {
        const Sj *o = sj_at(root, i);
        if (!o) break;
        Emote e;
        memset(&e, 0, sizeof e);
        snprintf(e.name, sizeof e.name, "%.47s", sj_str(o, "name"));
        snprintf(e.id, sizeof e.id, "%.47s", sj_str(o, "id"));
        e.provider = (unsigned char)sj_ll(o, "from", EMOTES_TWITCH);
        if (!e.name[0] || e.provider > EMOTES_TWITCH) continue;
        recent[nrecent++] = e;
    }
    sj_free(root);
}
