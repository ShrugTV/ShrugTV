/*
 * Suggestions of the search page (suggest.h).
 */
#include "suggest.h"

#include "utf.h"

#include <stdio.h>
#include <string.h>

/* line i of saved: its start and length, NULL behind the last one; empty lines do not count */
static const char *line(const char *saved, int i, size_t *len)
{
    for (const char *p = saved ? saved : ""; *p; ) {
        size_t n = strcspn(p, "\n");
        if (n && i-- == 0) { *len = n; return p; }
        p += n + (p[n] != 0);
    }
    return NULL;
}

int suggest_recent(const char *saved, int i, char *out, size_t n)
{
    size_t len;
    const char *p = line(saved, i, &len);
    if (!p || len >= n) return 0;
    memcpy(out, p, len);
    out[len] = 0;
    return 1;
}

static int same(const char *a, const char *b)
{
    char x[2 * SUGGEST_LEN], y[2 * SUGGEST_LEN];
    utf8_casefold(a, x, sizeof x);
    utf8_casefold(b, y, sizeof y);
    return !strcmp(x, y);
}

void suggest_remember(const char *saved, const char *text, char *out, size_t n)
{
    char one[SUGGEST_LEN];
    int kept = 0;
    size_t o = 0;
    out[0] = 0;
    if (text && *text && strlen(text) < SUGGEST_LEN && !strchr(text, '\n')) {
        o = (size_t)snprintf(out, n, "%s", text);
        kept = 1;
    }
    int added = kept;
    for (int i = 0; kept < SUGGEST_MAX && suggest_recent(saved, i, one, sizeof one); i++) {
        if (added && same(one, text)) continue;
        if (o + strlen(one) + 2 > n) break;
        o += (size_t)snprintf(out + o, n - o, "%s%s", o ? "\n" : "", one);
        kept++;
    }
}

/* folded, without spaces and underscores: "Hand of Bl" finds HandOfBlood, "held der" held_der_steine */
static void plain(const char *in, char *out, size_t n)
{
    size_t o = 0;
    utf8_casefold(in ? in : "", out, n);
    for (const char *p = out; *p; p++) if (*p != ' ' && *p != '_') out[o++] = *p;
    out[o] = 0;
}

int suggest_match(const char *text, const char *login, const char *name)
{
    char t[1100], l[200], m[300];
    if (!text || !*text) return 2;
    plain(text, t, sizeof t);
    if (!t[0]) return 0;
    plain(login, l, sizeof l);
    plain(name, m, sizeof m);
    size_t k = strlen(t);
    if (!strncmp(l, t, k) || !strncmp(m, t, k)) return 2;
    return utf16_len(t, -1) >= 2 && (strstr(l, t) || strstr(m, t));
}
