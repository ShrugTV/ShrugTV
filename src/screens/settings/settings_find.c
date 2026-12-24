/*
 * The search of the settings, the part without a screen: which rows answer a query.
 *
 * sf_build makes one entry per row the settings can show, "advanced" ones too: title, search words
 * (webos_set_search_words, "key|words" per item; outside English also the English title, because the remote's
 * keyboard has Latin letters only), the path "Page > Heading" and the description. Everything is folded once: lower
 * case, accents off, punctuation to spaces. sf_find then only looks for substrings: every word of the query has to be
 * somewhere, a word at the start of a title counts most, one inside a description least. "oe" also finds "ö".
 * A group of the "Rows" page is one entry under its own name (its switch); a further row of it has its own title,
 * "Move up" none.
 * Cost (PC, 224 entries, test_settings_find): sf_build 0.7 ms, sf_find 0.005 ms; nothing is kept while the search is
 * closed.
 */
#include "settings_int.h"

#include "prefs.h"
#include "prefs_ids.h"
#include "settings_model.h"
#include "settings_tree_gen.h"
#include "strings_ids.h"
#include "tr.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int sm_vis_compute(int advanced, int developer, unsigned char *vis);
int sm_row_switch(int i);

enum { F_TITLE, F_WORDS, F_PATH, F_DESC, F__N };
typedef struct { short node; char adv; char *s[F__N]; } Entry;       /* adv: only "Show advanced settings" shows it */

static Entry *ent;
static int n_ent;

static int put_cp(uint32_t c, char *o)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63));
    o[3] = (char)(0x80 | (c & 63));
    return 4;
}

/* lower case without accents, everything but letters and digits a single space; " a b" (a space in front, so a word
 * start is always " x") */
char *sf_fold(const char *in)
{
    static const char L1[] = "aaaaaaaceeeeiiiidnooooo ouuuuyty";                         /* U+00E0..00FF */
    static const char LA[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllll"
                             "  llnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";   /* U+0100..017F */
    size_t n = in ? strlen(in) : 0, o = 1;
    char *out = malloc(n * 3 + 8);
    if (!out) abort();
    out[0] = ' ';
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p;) {
        uint32_t c = *p;
        int l = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (l == 2) c = (c & 0x1F) << 6 | (p[1] & 0x3F);
        else if (l == 3) c = (c & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F);
        else if (l == 4) c = (c & 0x07) << 18 | (uint32_t)(p[1] & 0x3F) << 12 | (uint32_t)(p[2] & 0x3F) << 6 | (p[3] & 0x3F);
        for (int k = 0; k < l && *p; k++) p++;
        c = uni_casefold(c);
        if (c == 0xDF) { out[o++] = 's'; c = 's'; }
        else if (c >= 0xE0 && c <= 0xFF) c = (unsigned char)L1[c - 0xE0];
        else if (c >= 0x100 && c <= 0x17F) c = (unsigned char)LA[c - 0x100];
        if (!uni_is_alnum(c) && c != 0x30FC) {                                         /* the kana long vowel mark stays */
            if (out[o - 1] != ' ') out[o++] = ' ';
        } else o += (size_t)put_cp(c, out + o);
    }
    if (o > 1 && out[o - 1] == ' ') o--;
    out[o] = 0;
    return out;
}

/* ---------------------------------------------------------------- the entries */

/* a row to find: anything the user can open or change; not the guides, previews and plain texts */
static int is_target(int i)
{
    const SetNode *n = sm_node(i);
    if (n->kind == SN_CATEGORY || n->kind == SN_INFO) return 0;
    if (n->kind == SN_ACTION) return gen_set_x[i].selectable && n->key[0] && strncmp(n->key, "pref_row_move_", 14);
    return 1;
}

/* the group of the "Rows" page a switch belongs to, -1 none: its title says "Show on the home screen" */
static int row_group(int i)
{
    int p = sm_node(i)->parent;
    return p >= 0 && sm_row_switch(p) == i ? p : -1;
}

const char *sf_title(int node)
{
    const SetNode *n = sm_node(node);
    int g = n ? row_group(node) : -1;
    if (g >= 0) n = sm_node(g);
    return n && n->title >= 0 ? tr(n->title) : "";
}

void sf_path(int node, char *out, size_t n)
{
    int chain[8], c = 0, g = row_group(node);
    for (int p = sm_node(g >= 0 ? g : node)->parent; p > 0 && c < 8; p = sm_node(p)->parent)
        if (sm_node(p)->title >= 0) chain[c++] = p;
    size_t o = 0;
    out[0] = 0;
    while (c-- > 0 && o + 1 < n) {
        const char *t = tr(sm_node(chain[c])->title);
        if (c == 0 && chain[0] && sm_node(chain[0])->kind == SN_CATEGORY && !strcmp(t, sf_title(node))) break;
        o += (size_t)snprintf(out + o, n - o, "%s%s", o ? " \xE2\x80\xBA " : "", t);
    }
}

static const char *words_of(const char *key)
{
    size_t kl = strlen(key);
    for (int i = 0, n = tr_arr_len(A_webos_set_search_words); kl && i < n; i++) {
        const char *w = tr_arr(A_webos_set_search_words, i);
        if (!strncmp(w, key, kl) && w[kl] == '|') return w + kl + 1;
    }
    return "";
}

void sf_free(void)
{
    for (int i = 0; i < n_ent; i++) for (int k = 0; k < F__N; k++) free(ent[i].s[k]);
    free(ent);
    ent = NULL;
    n_ent = 0;
}

int sf_advanced(int node)
{
    for (int i = 0; i < n_ent; i++) if (ent[i].node == node) return ent[i].adv;
    return 0;
}

int sf_build(void)
{
    sf_free();
    int n = sm_count(), dev = pref_bool(PREF_pref_developer_mode);
    unsigned char *vis = malloc((size_t)n + 1), *now = malloc((size_t)n + 1);
    ent = calloc((size_t)n + 1, sizeof *ent);
    if (!vis || !now || !ent) abort();
    sm_vis_compute(1, dev, vis);
    sm_vis_compute(pref_bool(PREF_pref_show_advanced), dev, now);
    for (int i = 1; i < n; i++) {
        if (!vis[i] || !is_target(i)) continue;
        static char desc[2400];
        char words[600], path[400];
        const SetNode *s = sm_node(i);
        int g = row_group(i), t = g >= 0 ? sm_node(g)->title : s->title;
        snprintf(words, sizeof words, "%s %s", words_of(s->key), tr_lang() != LANG_EN && t >= 0 ? tr_in(LANG_EN, t) : "");
        sf_path(i, path, sizeof path);
        sm_summary(i, desc, sizeof desc);
        Entry *e = &ent[n_ent++];
        e->node = (short)i;
        e->adv = !now[i];
        e->s[F_TITLE] = sf_fold(sf_title(i));
        e->s[F_WORDS] = sf_fold(words);
        e->s[F_PATH] = sf_fold(path);
        e->s[F_DESC] = sf_fold(desc);
    }
    free(vis);
    free(now);
    return n_ent;
}

/* ---------------------------------------------------------------- the search */

/* what one word is worth in one field: at a word's start, inside one; 0 = not there */
static int worth(const char *field, const char *w, int start, int inside)
{
    int best = 0;
    size_t wl = strlen(w);
    for (const char *p = field; (p = strstr(p, w)) != NULL; p++) {
        if (p[-1] != ' ') { if (best < inside) best = inside; continue; }              /* field[0] is a space, w is not */
        best = start + (p == field + 1 ? start / 4 : 0) + (p[wl] == 0 || p[wl] == ' ' ? start / 4 : 0);
        break;
    }
    return best;
}

static int word_score(const Entry *e, const char *w)
{
    int s = worth(e->s[F_TITLE], w, 100, 60), v = worth(e->s[F_WORDS], w, 70, 35);
    if (v > s) s = v;
    if ((v = worth(e->s[F_DESC], w, 20, 10)) > s) s = v;
    if ((v = worth(e->s[F_PATH], w, 16, 8)) > s) s = v;
    return s;
}

/* "ae", "oe", "ue" typed for an umlaut the remote's keyboard does not have */
static int plain_umlauts(const char *w, char *out)
{
    int n = 0, o = 0;
    for (; *w; w++) {
        out[o++] = *w;
        if ((*w == 'a' || *w == 'o' || *w == 'u') && w[1] == 'e') { w++; n++; }
    }
    out[o] = 0;
    return n;
}

int sf_find(const char *query, short *out, int max)
{
    char *q = sf_fold(query), *w[8], alt[8][64];
    int nw = 0, n = 0, *score = calloc((size_t)n_ent + 1, sizeof *score);
    if (!score) abort();
    char *rest = NULL;
    for (char *p = strtok_r(q, " ", &rest); p && nw < 8; p = strtok_r(NULL, " ", &rest)) {
        w[nw] = p;
        if (strlen(p) >= sizeof alt[0] || !plain_umlauts(p, alt[nw])) alt[nw][0] = 0;
        nw++;
    }
    for (int i = 0; nw && i < n_ent; i++) {
        int sum = 0;
        for (int k = 0; k < nw; k++) {
            int s = word_score(&ent[i], w[k]), a = alt[k][0] ? word_score(&ent[i], alt[k]) : 0;
            if (a > s) s = a;
            if (!s) { sum = 0; break; }
            sum += s;
        }
        if (!sum) continue;
        if (sm_node(ent[i].node)->kind == SN_SCREEN) sum += 5;                          /* a page before its rows */
        if (ent[i].adv) sum -= 3;                                                       /* an advanced row after its like */
        int at = n < max ? n : max;
        while (at > 0 && score[at - 1] < sum) at--;                                     /* the tree's order between equals */
        if (at >= max) continue;
        int last = n < max ? n++ : max - 1;
        memmove(out + at + 1, out + at, sizeof *out * (size_t)(last - at));
        memmove(score + at + 1, score + at, sizeof *score * (size_t)(last - at));
        out[at] = ent[i].node;
        score[at] = sum;
    }
    free(score);
    free(q);
    return n;
}
