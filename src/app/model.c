/* The shared item model (model.h): growable item lists and Twitch picture templates. Pure, any thread. */
#include "model.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Item *items_add(ItemList *l)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        Item *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }
    Item *it = &l->v[l->n++];
    memset(it, 0, sizeof *it);
    it->offset_s = -1;
    it->progress_pct = -1;
    return it;
}

void items_free(ItemList *l)
{
    free(l->v);
    memset(l, 0, sizeof *l);
}

void items_copy(ItemList *dst, const ItemList *src)
{
    if (dst == src) return;
    items_free(dst);
    if (!src) return;
    memcpy(dst->cursor, src->cursor, sizeof dst->cursor);
    dst->failed = src->failed;
    if (!src->n) return;
    dst->v = malloc((size_t)src->n * sizeof *dst->v);
    if (!dst->v) return;
    memcpy(dst->v, src->v, (size_t)src->n * sizeof *dst->v);
    dst->n = dst->cap = src->n;
}

int items_find(const ItemList *l, const char *id)
{
    for (int i = 0; l && id && i < l->n; i++)
        if (!strcmp(l->v[i].id, id)) return i;
    return -1;
}

int items_dedupe(ItemList *l)
{
    int out = 0, removed = 0;
    for (int i = 0; i < l->n; i++) {
        int dup = 0;
        for (int j = 0; j < out && !dup; j++)
            dup = l->v[j].kind == l->v[i].kind && !strcmp(l->v[j].id, l->v[i].id);
        if (dup) { removed++; continue; }
        if (out != i) l->v[out] = l->v[i];
        out++;
    }
    l->n = out;
    return removed;
}

/* Appends src[0..len) to out at *o, bounded */
static void put(char *out, size_t n, size_t *o, const char *src, size_t len)
{
    for (size_t i = 0; i < len && *o + 1 < n; i++) out[(*o)++] = src[i];
}

void item_card_pic_url(const char *tmpl, int w, int h, char *out, size_t n)
{
    /* Live previews come in any size, but only the usual ones are fresh: an odd size (352x198) gave a
     * stale picture of an offline channel, measured 2026-12-15. 320x180 is 20 KB against 136 KB and
     * needs no scaling in img.c when the card is 320x180. Clip thumbnails ("-480x272.jpg") and videos
     * stay at 800x450: other sizes can turn into Twitch's grey 404 picture there. */
    static const int sz[][2] = {{320, 180}, {440, 248}, {640, 360}};
    if (tmpl && strstr(tmpl, "previews-ttv") && strstr(tmpl, "{width}"))
        for (size_t i = 0; i < sizeof sz / sizeof sz[0]; i++)
            if (sz[i][0] >= w && sz[i][1] >= h) { item_pic_url(tmpl, sz[i][0], sz[i][1], out, n); return; }
    item_pic_url(tmpl, 800, 450, out, n);
}

void item_pic_url(const char *tmpl, int w, int h, char *out, size_t n)
{
    if (!out || !n) return;
    out[0] = 0;
    if (!tmpl) return;
    char ws[16], hs[16];
    snprintf(ws, sizeof ws, "%d", w);
    snprintf(hs, sizeof hs, "%d", h);
    if (strstr(tmpl, "{width}") || strstr(tmpl, "{height}")) {
        /* "{width}x{height}" (streams, box art) and "%{width}x%{height}" (videos) */
        size_t o = 0;
        for (const char *p = tmpl; *p;) {
            const char *rest = *p == '%' ? p + 1 : p;
            if (!strncmp(rest, "{width}", 7)) { put(out, n, &o, ws, strlen(ws)); p = rest + 7; continue; }
            if (!strncmp(rest, "{height}", 8)) { put(out, n, &o, hs, strlen(hs)); p = rest + 8; continue; }
            put(out, n, &o, p, 1);
            p++;
        }
        out[o] = 0;
        return;
    }
    /* An already sized picture "...-52x72.jpg" (box art from search, clip thumbnails): swap the size */
    const char *q = strchr(tmpl, '?');
    size_t end = q ? (size_t)(q - tmpl) : strlen(tmpl);
    size_t dot = end;
    while (dot > 0 && tmpl[dot - 1] != '.' && tmpl[dot - 1] != '/') dot--;
    if (dot > 0 && tmpl[dot - 1] == '.') {
        size_t i = dot - 1, hd = i;
        while (hd > 0 && isdigit((unsigned char)tmpl[hd - 1])) hd--;
        if (hd < i && hd > 0 && tmpl[hd - 1] == 'x') {
            size_t wd = hd - 1;
            while (wd > 0 && isdigit((unsigned char)tmpl[wd - 1])) wd--;
            if (wd < hd - 1 && wd > 0 && tmpl[wd - 1] == '-') {
                size_t o = 0;
                put(out, n, &o, tmpl, wd);
                put(out, n, &o, ws, strlen(ws));
                put(out, n, &o, "x", 1);
                put(out, n, &o, hs, strlen(hs));
                put(out, n, &o, tmpl + i, strlen(tmpl + i));
                out[o] = 0;
                return;
            }
        }
    }
    snprintf(out, n, "%s", tmpl);
}
