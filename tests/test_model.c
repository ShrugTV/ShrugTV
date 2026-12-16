/* NEEDS-CONTRACT: model.h */
/* Unit test of the item model (src/app/model.c, P00b): list growth and defaults, copy, find, dedupe, and the Twitch
 * picture templates of theme.md 5.2 (streams "{width}x{height}", videos "%{width}x%{height}", sized "-WxH.jpg"). */
#include "model.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void pic(const char *tmpl, int w, int h, const char *want)
{
    char out[400];
    item_pic_url(tmpl, w, h, out, sizeof out);
    if (strcmp(out, want)) { printf("FAIL pic %s -> %s (want %s)\n", tmpl, out, want); fails++; }
}

int main(void)
{
    ItemList l;
    memset(&l, 0, sizeof l);
    for (int i = 0; i < 40; i++) {
        Item *it = items_add(&l);
        CHECK(it != NULL);
        CHECK(it->offset_s == -1 && it->progress_pct == -1 && it->id[0] == 0);
        it->kind = i % 2 ? IT_STREAM : IT_CHANNEL;
        snprintf(it->id, sizeof it->id, "%d", i % 20);
    }
    CHECK(l.n == 40 && l.cap >= 40);
    CHECK(items_find(&l, "7") == 7 && items_find(&l, "nope") == -1);

    ItemList c;
    memset(&c, 0, sizeof c);
    snprintf(l.cursor, sizeof l.cursor, "abc");
    items_copy(&c, &l);
    CHECK(c.n == 40 && c.v != l.v && !strcmp(c.cursor, "abc") && !strcmp(c.v[39].id, "19"));

    /* duplicates by kind + id: entries 20..39 repeat 0..19 with the same kinds */
    CHECK(items_dedupe(&c) == 20);
    CHECK(c.n == 20 && !strcmp(c.v[19].id, "19"));
    /* same id, other kind: kept */
    Item *x = items_add(&c);
    x->kind = IT_GAME;
    snprintf(x->id, sizeof x->id, "3");
    CHECK(items_dedupe(&c) == 0 && c.n == 21);

    items_free(&c);
    items_free(&l);
    CHECK(l.v == NULL && l.n == 0 && l.cap == 0);

    pic("https://static-cdn.jtvnw.net/previews-ttv/live_user_x-{width}x{height}.jpg", 800, 450,
        "https://static-cdn.jtvnw.net/previews-ttv/live_user_x-800x450.jpg");
    pic("https://static-cdn.jtvnw.net/cf_vods/d1m7/abc/thumb/thumb0-%{width}x%{height}.jpg", 640, 360,
        "https://static-cdn.jtvnw.net/cf_vods/d1m7/abc/thumb/thumb0-640x360.jpg");
    pic("https://static-cdn.jtvnw.net/ttv-boxart/509658-{width}x{height}.jpg", 384, 536,
        "https://static-cdn.jtvnw.net/ttv-boxart/509658-384x536.jpg");
    pic("https://static-cdn.jtvnw.net/ttv-boxart/509658-52x72.jpg", 384, 536,
        "https://static-cdn.jtvnw.net/ttv-boxart/509658-384x536.jpg");
    pic("https://static-cdn.jtvnw.net/ttv-boxart/509658-52x72.jpg?v=2", 384, 536,
        "https://static-cdn.jtvnw.net/ttv-boxart/509658-384x536.jpg?v=2");
    pic("https://example.invalid/avatar-profile_image-300x300.png", 96, 96,
        "https://example.invalid/avatar-profile_image-96x96.png");
    pic("https://example.invalid/plain.png", 10, 10, "https://example.invalid/plain.png");
    pic("", 10, 10, "");
    {   /* item_card_pic_url (#493): live previews in the smallest usual size, the rest 800x450 */
        char o[300];
        const char *lv = "https://static-cdn.jtvnw.net/previews-ttv/live_user_x-{width}x{height}.jpg";
        item_card_pic_url(lv, 320, 180, o, sizeof o);
        CHECK(!strcmp(o, "https://static-cdn.jtvnw.net/previews-ttv/live_user_x-320x180.jpg"));
        item_card_pic_url(lv, 346, 194, o, sizeof o);
        CHECK(!strcmp(o, "https://static-cdn.jtvnw.net/previews-ttv/live_user_x-440x248.jpg"));
        item_card_pic_url(lv, 700, 394, o, sizeof o);
        CHECK(!strcmp(o, "https://static-cdn.jtvnw.net/previews-ttv/live_user_x-800x450.jpg"));
        item_card_pic_url("https://x.invalid/cf_vods/a/thumb0-%{width}x%{height}.jpg", 320, 180, o, sizeof o);
        CHECK(!strcmp(o, "https://x.invalid/cf_vods/a/thumb0-800x450.jpg"));
        item_card_pic_url("https://clips-media-assets2.twitch.tv/a-preview-480x272.jpg", 320, 180, o, sizeof o);
        CHECK(!strcmp(o, "https://clips-media-assets2.twitch.tv/a-preview-800x450.jpg"));
    }
    char small[8];
    item_pic_url("abc-{width}x{height}.jpg", 1000, 1000, small, sizeof small);
    CHECK(strlen(small) == 7);

    if (fails) { printf("test_model: %d failure(s)\n", fails); return 1; }
    printf("test_model: ok\n");
    return 0;
}
