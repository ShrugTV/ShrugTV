/* PC only (dev_*.c): the unit checks of the pure clips feed parts (clipsmerge.c), run by the testdrive word
 * "clips_selftest" (tests/drive/P24/selftest.td). The same checks as tests/fixtures/P24/test_clipsmerge.c, which waits
 * for the ownership of tests/test_clipsmerge.c (cr_P24.md 1): startedAt, channels, merge, relative scores, categories,
 * grow, duration, the channel line. */
#include "clips_int.h"
#include "reg.h"
#include "testdrive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { td_log("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static Item *clip(ItemList *l, const char *slug, long long views, int dur, long long pub, const char *lang, const char *game)
{
    Item *it = items_add(l);
    it->kind = IT_CLIP;
    snprintf(it->id, sizeof it->id, "%s", slug);
    it->views = views;
    it->duration_s = dur;
    it->published_ms = pub;
    snprintf(it->language, sizeof it->language, "%s", lang);
    snprintf(it->game_id, sizeof it->game_id, "%s", game);
    snprintf(it->game, sizeof it->game, "Game %s", game);
    return it;
}

static void order(const ItemList *l, const char *want)
{
    char got[256] = "";
    for (int i = 0; i < l->n; i++) {
        strcat(got, l->v[i].id);
        if (i + 1 < l->n) strcat(got, ",");
    }
    if (strcmp(got, want)) { td_log("FAIL order %s, expected %s\n", got, want); fails++; }
}

REGISTER_TD("clips_selftest", td_clips_selftest);
int td_clips_selftest(const char *args)
{
    (void)args;
    fails = 0;
    char s[32];
    /* startedAt: now - days, seconds; "all" = none */
    clips_started_at(CP_WEEK, 1764590400123LL, s);                   /* 2025-12-01T12:00:00.123Z */
    CHECK(!strcmp(s, "2025-11-24T12:00:00Z"));
    clips_started_at(CP_DAY, 1764590400999LL, s);
    CHECK(!strcmp(s, "2025-11-30T12:00:00Z"));
    clips_started_at(CP_ALL, 1764590400000LL, s);
    CHECK(s[0] == 0);

    /* channels: favourites first, both in list order; user id > 0; favourites only; at most 100 */
    ItemList f = { 0 }, ch = { 0 };
    const char *ids[] = { "5", "0", "7", "9", "-1", "3" };
    int fav[] = { 0, 1, 1, 0, 1, 1 };
    for (int i = 0; i < 6; i++) {
        Item *it = items_add(&f);
        snprintf(it->user_id, sizeof it->user_id, "%s", ids[i]);
        snprintf(it->id, sizeof it->id, "%s", ids[i]);
        it->favorite = (unsigned)fav[i];
    }
    clips_pick_channels(&f, CSRC_FOLLOWED, &ch);
    order(&ch, "7,3,5,9");
    items_free(&ch);
    memset(&ch, 0, sizeof ch);
    clips_pick_channels(&f, CSRC_FAVORITES, &ch);
    order(&ch, "7,3");
    items_free(&ch);
    memset(&ch, 0, sizeof ch);
    items_free(&f);
    memset(&f, 0, sizeof f);
    for (int i = 0; i < 150; i++) {
        Item *it = items_add(&f);
        snprintf(it->user_id, sizeof it->user_id, "%d", i + 1);
    }
    clips_pick_channels(&f, CSRC_FOLLOWED, &ch);
    CHECK(ch.n == 100);
    items_free(&ch);
    items_free(&f);

    /* merge: distinct by slug (first wins), seen hidden, language, sorts, limit */
    ItemList L[2];
    memset(L, 0, sizeof L);
    clip(&L[0], "a", 100, 30, 1000, "de", "1");
    clip(&L[0], "b", 300, 0, 3000, "en", "1");
    clip(&L[0], "c", 200, 10, 2000, "DE", "2");
    clip(&L[1], "b", 999, 5, 9999, "en", "1");                       /* duplicate: the first one stays */
    clip(&L[1], "d", 50, 10, 4000, "de", "2")->seen = 1;
    ItemList out = { 0 };
    clips_merge(L, 2, CO_VIEWS, 500, 0, "", &out);
    order(&out, "b,c,a,d");
    CHECK(out.v[0].views == 300);
    items_free(&out);
    memset(&out, 0, sizeof out);
    clips_merge(L, 2, CO_VIEWS, 500, 1, "", &out);
    order(&out, "b,c,a");
    items_free(&out);
    memset(&out, 0, sizeof out);
    clips_merge(L, 2, CO_VIEWS, 500, 0, "de", &out);                 /* case-insensitive */
    order(&out, "c,a,d");
    items_free(&out);
    memset(&out, 0, sizeof out);
    clips_merge(L, 2, CO_NEWEST, 2, 0, "", &out);
    order(&out, "d,b");
    items_free(&out);
    memset(&out, 0, sizeof out);
    clips_merge(L, 2, CO_SHORTEST, 500, 0, "", &out);                /* stable for equal lengths, 0 last */
    order(&out, "c,d,a,b");
    items_free(&out);
    memset(&out, 0, sizeof out);

    /* relative: a small channel's hit beats a big channel's usual clip */
    ItemList R[2];
    memset(R, 0, sizeof R);
    clip(&R[0], "big1", 20000, 10, 0, "", "");
    clip(&R[0], "big2", 10000, 10, 0, "", "");
    clip(&R[0], "big3", 10000, 10, 0, "", "");
    clip(&R[0], "big4", 10000, 10, 0, "", "");
    clip(&R[0], "big5", 9000, 10, 0, "", "");
    clip(&R[1], "small1", 3000, 10, 0, "", "");
    clip(&R[1], "small2", 300, 10, 0, "", "");
    CHECK(clips_usual_views(&R[0]) == 10000.0);                       /* median of 5: views[(5 - 1) / 2] */
    CHECK(clips_usual_views(&R[1]) == 1650.0);                        /* fewer than 5: the mean */
    clips_merge(R, 2, CO_RELATIVE, 500, 0, "", &out);
    order(&out, "big1,small1,big2,big3,big4,big5,small2");
    items_free(&out);
    memset(&out, 0, sizeof out);
    ItemList z = { 0 };
    clip(&z, "zero", 0, 1, 0, "", "");
    CHECK(clips_usual_views(&z) == 1.0);
    items_free(&z);

    /* categories: id > 0 with a name, most clips first, stable */
    ItemList pool = { 0 };
    clip(&pool, "1", 1, 1, 0, "", "10");
    clip(&pool, "2", 1, 1, 0, "", "20");
    clip(&pool, "3", 1, 1, 0, "", "20");
    clip(&pool, "4", 1, 1, 0, "", "0");
    clip(&pool, "5", 1, 1, 0, "", "30");
    ClipsCat cats[8];
    int nc = clips_categories(&pool, cats, 8);
    CHECK(nc == 3);
    CHECK(!strcmp(cats[0].id, "20") && cats[0].n == 2);
    CHECK(!strcmp(cats[1].id, "10") && !strcmp(cats[2].id, "30"));
    items_free(&pool);
    for (int i = 0; i < 2; i++) { items_free(&L[i]); items_free(&R[i]); }

    /* grow, duration, join, keys */
    CHECK(clips_grow(20, 20, 500) == 40 && clips_grow(490, 20, 500) == 500 && clips_grow(5, 0, 10) == 6);
    clips_duration(18, s, sizeof s);
    CHECK(!strcmp(s, "0:18"));
    clips_duration(65, s, sizeof s);
    CHECK(!strcmp(s, "1:05"));
    clips_duration(3723, s, sizeof s);
    CHECK(!strcmp(s, "1:02:03"));
    clips_duration(-4, s, sizeof s);
    CHECK(!strcmp(s, "0:00"));
    char line[128];
    clips_join(line, sizeof line, "somechannel", "", "Vor 4 Tagen");
    CHECK(!strcmp(line, "somechannel  \xC2\xB7  Vor 4 Tagen"));
    CHECK(clips_key_index(CLIPS_PERIOD_KEYS, CP__N, "month", CP_WEEK) == CP_MONTH);
    CHECK(clips_key_index(CLIPS_PERIOD_KEYS, CP__N, "bogus", CP_WEEK) == CP_WEEK);
    CHECK(clips_key_index(CLIPS_LAYOUT_KEYS, CL__N, "tv", CL_FINE) == CL_TV);

    printf("%s (%d failures)\n", fails ? "FAILED" : "ok", fails);
    return fails ? 1 : 0;
}

/* "clips_net_delay <ms>": each per-channel clip request of a pool waits that long (clipsfeed.c), so a replay shows the
 * load time of the live pool (tests/drive/P20/clip_lane.td). 0 = off. */
extern int clips_dbg_delay_ms;
REGISTER_TD("clips_net_delay", td_clips_net_delay);
int td_clips_net_delay(const char *args)
{
    clips_dbg_delay_ms = atoi(args);
    td_log("clips: %d ms per channel request", clips_dbg_delay_ms);
    return 0;
}

/* "clips_forget": drops every pool and channel list kept in memory, as a new app run starts (the pools on disk stay;
 * tests/drive/P24/disk.td) */
REGISTER_TD("clips_forget", td_clips_forget);
int td_clips_forget(const char *args)
{
    (void)args;
    clips_pool_forget();
    td_log("clips: pools in memory dropped");
    return 0;
}
