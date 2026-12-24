/* LINK: model.c */
/* NEEDS-CONTRACT: model.h */
/*
 * Unit test of the clips page's disk form (src/screens/clips/clipsmerge.c, P24): a pool packed
 * with its key comes back field by field, another key or a cut file is refused and leaves the list alone. And the
 * widths of the page's header menus (clips_fit_widths).
 * python tools/build.py test --only test_clipsmerge
 */
#include "clips_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* clips_started_at (clipsmerge.c) is not tested here; clock.c would need SDL */
void fmt_rfc3339_ms(int64_t epoch_ms, int millis, char out[32]) { (void)epoch_ms; (void)millis; out[0] = 0; }

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    ItemList pool = { 0 };
    for (int i = 0; i < 300; i++) {
        Item *it = items_add(&pool);
        it->kind = IT_CLIP;
        it->row = ROW_CLIPS_PAGE;
        snprintf(it->id, sizeof it->id, "SlugAdjectiveEmote-%d-abcdefghijklmnop", i);
        snprintf(it->user_id, sizeof it->user_id, "%d", 1000 + i % 72);
        snprintf(it->login, sizeof it->login, "chan%d", i % 72);
        snprintf(it->name, sizeof it->name, "Chän %d", i % 72);
        snprintf(it->title, sizeof it->title, "Title %d with ünïcode \xF0\x9F\x98\x80", i);
        snprintf(it->game_id, sizeof it->game_id, "%d", 500 + i % 9);
        snprintf(it->game, sizeof it->game, "Game %d", i % 9);
        snprintf(it->language, sizeof it->language, "de");
        snprintf(it->thumb, sizeof it->thumb, "https://example.invalid/clip-%d-preview-480x272.jpg", i);
        snprintf(it->creator, sizeof it->creator, "creator%d", i);
        it->views = 100000LL * i + 7;
        it->duration_s = 5 + i % 55;
        it->offset_s = i % 3 ? 120 * i : -1;
        it->published_ms = 1765000000000LL + i;
        it->vod_id = i % 2 ? 2400000000LL + i : 0;
        it->seen = i % 5 == 0;
        it->dimmed = i % 10 == 0;
    }
    const char *key = "12345|0|1|0||1";
    char *data = NULL;
    size_t n = 0;
    CHECK(clips_pool_pack(key, &pool, &data, &n) == 0 && data && n > 0);
    printf("test_clipsmerge: %d clips packed into %u bytes (%u per clip, an Item is %u)\n", pool.n, (unsigned)n,
           (unsigned)(n / (size_t)pool.n), (unsigned)sizeof(Item));
    CHECK(n < (size_t)pool.n * 400);

    ItemList back = { 0 };
    CHECK(clips_pool_unpack(data, n, key, &back) == 0);
    CHECK(back.n == pool.n);
    int same = back.n == pool.n;
    for (int i = 0; same && i < pool.n; i++) {
        const Item *a = &pool.v[i], *b = &back.v[i];
        same = a->kind == b->kind && a->row == b->row && !strcmp(a->id, b->id) && !strcmp(a->user_id, b->user_id)
            && !strcmp(a->login, b->login) && !strcmp(a->name, b->name) && !strcmp(a->title, b->title)
            && !strcmp(a->game_id, b->game_id) && !strcmp(a->game, b->game) && !strcmp(a->language, b->language)
            && !strcmp(a->thumb, b->thumb) && !strcmp(a->creator, b->creator) && a->views == b->views
            && a->duration_s == b->duration_s && a->offset_s == b->offset_s && a->published_ms == b->published_ms
            && a->vod_id == b->vod_id && a->seen == b->seen && a->dimmed == b->dimmed;
        if (!same) printf("FAIL clip %d differs\n", i);
    }
    CHECK(same);

    /* another key, a cut file, a wrong magic: refused, the list stays */
    CHECK(clips_pool_unpack(data, n, "12345|0|2|0||1", &back) == -1 && back.n == pool.n);
    CHECK(clips_pool_unpack(data, n - 3, key, &back) == -1 && back.n == pool.n);
    CHECK(clips_pool_unpack(data, 8, key, &back) == -1 && back.n == pool.n);
    data[0] = 'X';
    CHECK(clips_pool_unpack(data, n, key, &back) == -1 && back.n == pool.n);
    free(data);

    /* an empty pool packs and comes back empty */
    ItemList none = { 0 };
    CHECK(clips_pool_pack(key, &none, &data, &n) == 0);
    CHECK(clips_pool_unpack(data, n, key, &back) == 0 && back.n == 0);
    free(data);

    /* the header's menus: enough room changes nothing, too little takes from the widest only */
    float w[4] = { 180, 270, 400, 260 };
    clips_fit_widths(w, 4, 1110);
    CHECK(w[0] == 180 && w[1] == 270 && w[2] == 400 && w[3] == 260);
    clips_fit_widths(w, 4, 1000);
    CHECK(w[0] == 180 && w[1] == 270 && w[2] == 290 && w[3] == 260);
    clips_fit_widths(w, 4, 700);
    CHECK(w[0] > 174 && w[0] < 176 && w[1] == w[2] && w[2] == w[3] && w[0] + 3 * w[1] < 701);

    items_free(&pool);
    items_free(&back);
    if (fails) { printf("test_clipsmerge: %d failure(s)\n", fails); return 1; }
    printf("test_clipsmerge: ok\n");
    return 0;
}
