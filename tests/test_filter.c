/* LINK: model.c store.c store_vod.c store_stats.c prefs.c prefs_migrate.c prefs_schema_gen.c jw.c fsutil.c clock.c utf.c unicode_tables.c */
/*
 * Unit test of src/data/filter.c (P09): FilterSettings.kt on the pref_filtering_* preferences. Case-insensitive
 * names (also beyond ASCII), display name and category of streams, category items, reruns, the use-filters switch,
 * list membership for the context menu, add/remove keeping the stored case, filter_apply and filter_version.
 */
#include "fixtures/P09/fakes.h"
#include "filter.h"

static Item stream(const char *name, const char *game, const char *type)
{
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    snprintf(it.name, sizeof it.name, "%s", name);
    snprintf(it.login, sizeof it.login, "login_of_%s", name);
    snprintf(it.game, sizeof it.game, "%s", game);
    snprintf(it.type, sizeof it.type, "%s", type);
    return it;
}

static void test_filters(void)
{
    use_dir("filter");
    boot();
    PrefId use = P("pref_filtering_use_filtering"), ch = P("pref_filtering_channels"), ca = P("pref_filtering_categories"),
           rr = P("pref_filtering_reruns");
    Item s = stream("SomeChannel", "Just Chatting", "live");
    CHECK(!filter_hides_item(&s));
    unsigned v0 = filter_version();

    filter_add_channel("somechannel");
    CHECKS(pref_str(ch), "somechannel");
    CHECK(filter_version() != v0);
    CHECK(filter_hides_channel("SOMECHANNEL"));        /* the menu switch: list membership, filters off */
    CHECK(!filter_hides_item(&s));                     /* nothing hidden while "Use filters" is off */
    pref_set_bool(use, 1);
    CHECK(filter_hides_item(&s));
    filter_add_channel("SomeChannel");                 /* already there ignoring case: the list stays */
    CHECKS(pref_str(ch), "somechannel");
    filter_add_channel("Ölfass");
    CHECKS(pref_str(ch), "somechannel;Ölfass");
    Item u = stream("ÖLFASS", "x", "live");
    CHECK(filter_hides_item(&u));                      /* Unicode case: Ö/ö */
    Item g = stream("ΚΑΦΈ", "x", "live");
    filter_add_channel("καφέ");
    CHECK(filter_hides_item(&g));
    filter_remove_channel("SOMECHANNEL");
    CHECKS(pref_str(ch), "Ölfass;καφέ");
    CHECK(!filter_hides_item(&s));

    /* the login is not the display name: only the display name counts */
    Item l = stream("Other", "x", "live");
    snprintf(l.login, sizeof l.login, "ölfass");
    CHECK(!filter_hides_item(&l));

    /* categories: streams by game, category items by their name */
    filter_add_category("just chatting");
    CHECK(filter_hides_item(&s));
    Item cat;
    memset(&cat, 0, sizeof cat);
    cat.kind = IT_GAME;
    snprintf(cat.name, sizeof cat.name, "JUST CHATTING");
    CHECK(filter_hides_item(&cat));
    snprintf(cat.game, sizeof cat.game, "Art");        /* a category item that carries its name in game */
    CHECK(!filter_hides_item(&cat));
    filter_add_category("");                           /* FilterSettings adds the empty name too; it never matches */
    CHECKS(pref_str(ca), "just chatting;");
    CHECK(!filter_hides_category(""));
    filter_remove_category("JUST chatting");
    CHECKS(pref_str(ca), "");

    /* reruns */
    Item r = stream("Fine", "Art", "rerun");
    CHECK(!filter_hides_item(&r));
    pref_set_bool(rr, 1);
    CHECK(filter_hides_item(&r));
    Item live = stream("Fine", "Art", "live");
    CHECK(!filter_hides_item(&live));
    pref_set_bool(use, 0);
    CHECK(!filter_hides_item(&r));                     /* reruns too only with "Use filters" */
    pref_set_bool(use, 1);

    /* a list typed in the settings (';', empty parts, duplicates ignoring case); removing drops every match */
    pref_set_str(ch, ";aa;;BB;Aa;");
    CHECK(filter_hides_channel("AA") && filter_hides_channel("bb") && !filter_hides_channel("a"));
    filter_remove_channel("aa");
    CHECKS(pref_str(ch), "BB");
    filter_add_channel("cc");
    CHECKS(pref_str(ch), "BB;cc");

    /* filter_apply */
    ItemList lst = { 0 };
    const char *names[] = { "BB", "keep1", "CC", "keep2" };
    for (int i = 0; i < 4; i++) { Item *it = items_add(&lst); if (it) *it = stream(names[i], "Art", "live"); }
    Item *rerun = items_add(&lst);
    if (rerun) *rerun = stream("keep3", "Art", "rerun");
    CHECK(filter_apply(&lst) == 3);
    CHECK(lst.n == 2 && !strcmp(lst.v[0].name, "keep1") && !strcmp(lst.v[1].name, "keep2"));
    items_free(&lst);
    /* the keys that change what is hidden */
    CHECK(filter_pref("pref_filtering_channels") && filter_pref("pref_filtering_use_filtering") && filter_pref("*"));
    CHECK(!filter_pref("pref_skin") && !filter_pref("pref_filtering"));
    unsigned v1 = filter_version();
    CHECK(filter_version() == v1);                     /* no change, same version */
    pref_set_bool(rr, 0);
    CHECK(filter_version() != v1);
    prefs_flush();
    io_run_all();
}

int main(void)
{
    tmp_init("filter");
    test_filters();
    rm_tree(tmp_root);
    printf("test_filter: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
