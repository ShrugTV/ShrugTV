/* LINK: settings_model.c settings_tree_gen.c prefs.c prefs_migrate.c prefs_schema_gen.c tr.c strings_gen.c locale_gen.c syslang.c theme.c skins.c jw.c fsutil.c crypto.c icons_gen.c utf.c unicode_tables.c */
/* NEEDS-CONTRACT: settings_model.h prefs.h tr.h theme.h account.h */
/*
 * Unit test of src/screens/settings/settings_find.c, the search of the settings, over the real
 * tree and texts:
 *  - folding: case, accents, punctuation; "groesse" finds "Größe";
 *  - the hits: titles first, the search words of webos_set_search_words, several words, the groups of the "Rows" page
 *    under their own name, no "Move up", rows that "Show advanced settings" hides are there and marked;
 *  - every key of webos_set_search_words is a row, in all languages the same keys;
 *  - sm_reveal: a hidden row is shown for the visit, nothing beside it.
 */
#include "fixtures/P14/fakes.h"
#include "settings_model.h"
#include "settings_tree_gen.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "tr.h"

int         sf_build(void);
void        sf_free(void);
int         sf_find(const char *query, short *out, int max);
int         sf_advanced(int node);
const char *sf_title(int node);
void        sf_path(int node, char *out, size_t n);
char       *sf_fold(const char *in);

static short hit[400];

/* the place of a row among the hits of a query, from 1; 0 = not found */
static int place(const char *query, const char *key)
{
    int n = sf_find(query, hit, 400);
    for (int i = 0; i < n; i++) if (!strcmp(sm_node(hit[i])->key, key)) return i + 1;
    return 0;
}

static void folds(const char *in, const char *want)
{
    char *f = sf_fold(in);
    CHECKS(f, want);
    free(f);
}

static void test_fold(void)
{
    folds("Größe \"A–Z\", 7TV!", " grosse a z 7tv");
    folds("ŻÓŁTY Çok", " zolty cok");
    folds("Шрифт 設定", " шрифт 設定");
    folds("  ", " ");
    folds(NULL, " ");
}

static void test_hits(void)
{
    tr_set_lang(LANG_DE);
    int n = sf_build();
    CHECK(n > 200);
    CHECK(place("schriftgröße", "pref_theme_text_scale") && place("schriftgröße", "pref_theme_text_scale") <= 2);
    CHECK(place("schriftgröße", "prefs_chat_font_size") && place("schriftgröße", "prefs_chat_font_size") <= 2);
    CHECK(place("SCHRIFTGROESSE", "pref_theme_text_scale") && place("größe schrift", "prefs_chat_font_size"));
    CHECK(place("untertitel", "pref_show_chat") == 1);
    CHECK(place("chat-hoehe", "pref_chat_height") == 1);
    CHECK(place("schrift", "pref_theme_font") == 1);                 /* the title itself before the search words */
    CHECK(place("chat height", "pref_chat_height") == 1);            /* the English title: the remote types a-z */
    CHECK(place("fernbedienung", "pref_companion_enabled"));
    CHECK(place("kanalwechsler", "pref_switcher_screen") == 1);      /* a page before its rows */
    CHECK(place("chat filter", "pref_filter_words"));                /* the group's name finds its rows */
    CHECK(place("datenschutz", "info_privacy") == 1);                /* the info pages are rows of App (#697) */
    CHECK(sf_find("", hit, 400) == 0 && sf_find("  - ", hit, 400) == 0 && sf_find("xyzzy", hit, 400) == 0);
    CHECK(sf_find("chat xyzzy", hit, 400) == 0);                     /* every word has to be there */
    CHECK(sf_find("e", hit, 7) == 7);                                /* no more than asked for */

    /* the "Rows" page: a group is one hit under its own name */
    CHECK(place("top-kategorien", "pref_show_top_games") == 1);
    CHECKS(sf_title(sm_find("pref_show_top_games")), "Top-Kategorien");
    char p[200];
    sf_path(sm_find("pref_show_top_games"), p, sizeof p);
    CHECK(strstr(p, "Reihen") && !strstr(p, "Top-Kategorien"));
    n = sf_find("nach oben", hit, 400);
    for (int i = 0; i < n; i++) CHECK(strncmp(sm_node(hit[i])->key, "pref_row_move_", 14));
    sf_path(sm_find("pref_chat_height"), p, sizeof p);
    CHECK(!strncmp(p, "Chat \xE2\x80\xBA ", 9));

    /* what "Show advanced settings" hides is found and marked */
    CHECK(place("fokusrahmen", "pref_theme_border") == 1 && sf_advanced(sm_find("pref_theme_border")));
    CHECK(!sf_advanced(sm_find("pref_theme_font")));
    pref_set_bool(PREF_pref_show_advanced, 1);
    sf_build();
    CHECK(!sf_advanced(sm_find("pref_theme_border")));
    pref_set_bool(PREF_pref_show_advanced, 0);

    /* another device's rows are not there */
    CHECK(!place("oberflächengröße", "pref_win_ui_scale"));
    sm_set_device(SD_WINDOWS);
    sf_build();
    CHECK(place("oberflächengröße", "pref_win_ui_scale") == 1);
    sm_set_device(SD_PC);
}

static void test_words(void)
{
    static const char *const EN[] = { "font size", "subtitles", "dark mode", "do not disturb" };
    tr_set_lang(LANG_EN);
    sm_set_device(SD_WINDOWS);
    sf_build();
    for (int i = 0; i < 4; i++) CHECK(sf_find(EN[i], hit, 400) > 0);
    int n = tr_arr_len(A_webos_set_search_words);
    CHECK(n > 30);
    for (int i = 0; i < n; i++) {
        char key[64], *b;
        snprintf(key, sizeof key, "%s", tr_arr(A_webos_set_search_words, i));
        CHECK((b = strchr(key, '|')) != NULL);
        if (!b) continue;
        *b = 0;
        int node = sm_find(key), there = 0;
        CHECK(node > 0);
        int m = sf_find(sf_title(node), hit, 400);
        for (int k = 0; k < m; k++) there |= hit[k] == node;
        if (sm_node(node)->flags & SNF_EDITION) there = 1;       /* the other edition's row (the update switches) */
        if (!there) printf("no row for the search words of %s\n", key);
        CHECK(there);
        for (int l = 0; l < LANG__N; l++) {
            const char *w = tr_arr_in((Lang)l, A_webos_set_search_words, i);
            CHECK(!strncmp(w, key, strlen(key)) && w[strlen(key)] == '|' && (unsigned char)w[strlen(key) + 1] > ' ');
        }
    }
    sm_set_device(SD_PC);
}

static void test_reveal(void)
{
    int border = sm_find("pref_theme_border"), scale = sm_find("pref_theme_focus_scale");
    int prefix = sm_find("pref_mqtt_topic_prefix"), page = sm_find("pref_mqtt_advanced");
    CHECK(!sm_visible(border) && !sm_visible(scale) && !sm_visible(page));
    unsigned v = sm_version();
    sm_reveal(border);
    CHECK(sm_visible(border) && !sm_visible(scale) && sm_version() != v);
    sm_reveal(prefix);
    CHECK(sm_visible(prefix) && sm_visible(page) && !sm_visible(border));
    CHECK(!pref_bool(PREF_pref_show_advanced));
    sm_reveal(sm_find("pref_match_frame_rate"));       /* a row nobody shows stays hidden */
    CHECK(!sm_visible(sm_find("pref_match_frame_rate")));
    sm_reveal(-1);
    CHECK(!sm_visible(prefix) && !sm_visible(page));
}

static double ms(LARGE_INTEGER a, LARGE_INTEGER b)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
}

static void test_cost(void)
{
    LARGE_INTEGER a, b, c;
    tr_set_lang(LANG_DE);
    QueryPerformanceCounter(&a);
    int n = sf_build();
    QueryPerformanceCounter(&b);
    for (int i = 0; i < 100; i++) sf_find("schrift", hit, 40);
    QueryPerformanceCounter(&c);
    printf("sf_build %.2f ms for %d entries, sf_find %.3f ms\n", ms(a, b), n, ms(b, c) / 100);
    sf_free();
    CHECK(sf_find("schrift", hit, 40) == 0);
}

int main(void)
{
    fresh_prefs("settings_find");
    test_fold();
    test_hits();
    test_words();
    test_reveal();
    test_cost();
    return finish("test_settings_find");
}
