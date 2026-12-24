/* LINK: theme.c */
/*
 * Unit test of src/ui/skins.c (P08): own skins as CustomSkins.kt does them - CustomSkinsTest.kt ported, the Gson
 * reading rules on the cases of tests/fixtures/P08/custom_skins_cases.txt, the exact JSON Android writes, save /
 * delete / export / import and the tiles of the Appearance page.
 */
#define FAKE_PREFS
#define FAKE_JW
#include "fixtures/P08/fakes.h"
#include "theme.h"

/* not in theme.h v1 (cr_P08.md 1) */
void theme_pick_skin(const char *id);
char *custom_skin_export(const char *name);
int custom_skin_import(const char *text, char *name_out, size_t n);
int custom_value_valid(const char *key, const char *value);
int custom_clean_name(const char *name, char *out, size_t n);
const char *theme_custom_name(int i);

static const char *MINE = "[{\"id\":\"custom_a1\",\"name\":\"Mein Abend\",\"base\":\"nord\",\"values\":"
                          "{\"pref_theme_accent\":\"#FF7A45\",\"pref_theme_corners\":\"0\"}}]";

static int count_of(const char *json)
{
    fp_clear();
    if (json) prefs_raw_set_str("pref_custom_skins", json);
    theme_reload();
    return theme_custom_count();
}

static void test_cases_file(void)
{
    FILE *f = fopen("tests/fixtures/P08/custom_skins_cases.txt", "r");
    CHECK(f != NULL);
    if (!f) return;
    char line[2048];
    int cases = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        line[strcspn(line, "\r\n")] = 0;
        int want = atoi(line);
        const char *json = strchr(line, ' ');
        json = json ? json + 1 : "";
        int got = count_of(json);
        if (got != want) printf("  case %d: %d entries, want %d: %s\n", cases + 1, got, want, json);
        CHECK(got == want);
        cases++;
    }
    fclose(f);
    CHECK(cases >= 20);
}

/* CustomSkinsTest.kt */
static void test_customskins_kt(void)
{
    char err[64];
    const Theme *t;

    /* listSurvivesJson: parse + write gives Android's bytes back */
    CHECK(count_of(MINE) == 1);
    t = theme_custom(0);
    CHECK(t && !strcmp(t->id, "custom_a1") && !strcmp(t->name, "Mein Abend"));
    prefs_raw_set_str("pref_skin", "custom_a1");
    CHECK(custom_skin_delete("custom_zz") == -1);
    char nid[48];
    CHECK(custom_skin_save(NULL, "Zwei", nid, sizeof nid) == 0 && !strcmp(nid, "custom_min3kao0"));
    CHECK(!strcmp(fp_get("pref_custom_skins"),
                  "[{\"id\":\"custom_a1\",\"name\":\"Mein Abend\",\"base\":\"nord\",\"values\":{\"pref_theme_accent\":"
                  "\"#FF7A45\",\"pref_theme_corners\":\"0\"}},{\"id\":\"custom_min3kao0\",\"name\":\"Zwei\",\"base\":"
                  "\"nord\",\"values\":{\"pref_theme_accent\":\"#FF7A45\",\"pref_theme_corners\":\"0\"}}]"));
    CHECK(!strcmp(fp_get("pref_skin"), "custom_min3kao0") && theme_custom_count() == 2);

    /* brokenOrForeignJsonGivesNothing */
    CHECK(count_of("not json") == 0);
    CHECK(count_of("[{\"id\":\"evil\",\"name\":\"x\",\"base\":\"nord\"}]") == 0);

    /* invalidValuesAreDropped: unknown base -> shrugtv, only valid values of override keys stay */
    CHECK(count_of("[{\"id\":\"custom_b\",\"name\":\"B\",\"base\":\"nowhere\",\"values\":{\"pref_theme_accent\":\"#12\","
                   "\"pref_theme_font\":\"mono\",\"pref_other\":\"1\"}}]") == 1);
    t = theme_custom(0);
    CHECK(t->s.font == FONT_MONO && t->c.accent == theme_skin(0)->c.accent && t->c.background == theme_skin(0)->c.background);
    prefs_raw_set_str("pref_skin", "custom_b");
    CHECK(custom_skin_delete("custom_b") == 0);
    CHECK(!strcmp(fp_get("pref_skin"), "shrugtv") && !strcmp(fp_get("pref_theme_font"), "mono"));
    CHECK(!fp_get("pref_theme_accent") && !strcmp(fp_get("pref_custom_skins"), "[]"));

    /* ownSkinResolvesWithOwnChangesOnTop */
    fp_clear();
    prefs_raw_set_str("pref_custom_skins", MINE);
    prefs_raw_set_str("pref_theme_corners", "2.4");
    prefs_raw_set_str("pref_skin", "custom_a1");
    CHECK(!strcmp(T.id, "custom_a1") && T.c.accent == 0xFFFF7A45 && T.c.background == theme_skin(3)->c.background);
    CHECK(T.s.cornerScale == 2.4f && T.s.font == FONT_SANS);
    prefs_raw_set_str("pref_theme_corners", "skin");   /* "skin" falls back to the own skin's value */
    CHECK(T.s.cornerScale == 0.0f);

    /* deletedOwnSkinFallsBackToTheDefault */
    fp_clear();
    prefs_raw_set_str("pref_skin", "custom_gone");
    CHECK(!memcmp(&T.c, &theme_skin(0)->c, sizeof T.c));

    /* exportAndImportGiveTheSameDesign */
    fp_clear();
    prefs_raw_set_str("pref_skin", "dracula");
    prefs_raw_set_str("pref_theme_accent", "#00B8A9");
    prefs_raw_set_str("pref_theme_glass", "0");
    ThemeColors before = T.c;
    char *text = custom_skin_export("Teal Dracula");
    CHECK(text && !strcmp(text, "{\"shrugtv_theme\":1,\"name\":\"Teal Dracula\",\"base\":\"dracula\",\"values\":"
                                "{\"pref_theme_accent\":\"#00B8A9\",\"pref_theme_glass\":\"0\"}}"));
    char name[64];
    CHECK(custom_skin_import(text, name, sizeof name) == 0 && !strcmp(name, "Teal Dracula"));
    free(text);
    CHECK(!strcmp(fp_get("pref_skin"), "custom_min3kao0") && !fp_get("pref_theme_accent") && !fp_get("pref_theme_glass"));
    CHECK(!memcmp(&T.c, &before, sizeof before) && T.s.glass == 0.0f && !strcmp(T.id, "custom_min3kao0"));
    CHECK(theme_custom_count() == 1 && !memcmp(&theme_custom(0)->c, &before, sizeof before));
    text = custom_skin_export("");   /* empty name -> "ShrugTV"; the own skin's values are exported */
    CHECK(text && strstr(text, "\"name\":\"ShrugTV\"") && strstr(text, "\"pref_theme_glass\":\"0\""));
    free(text);

    /* importRefusesOtherFiles */
    CHECK(custom_skin_import("{\"name\":\"x\"}", name, sizeof name) == -1);
    CHECK(custom_skin_import("[]", name, sizeof name) == -1);
    CHECK(custom_skin_import("{\"shrugtv_theme\":2,\"name\":\"x\"}", name, sizeof name) == -1);
    CHECK(custom_skin_import("{\"shrugtv_theme\":1.5,\"name\":\"x\"}", name, sizeof name) == 0);   /* Gson getAsInt truncates */
    CHECK(custom_skin_import("{\"shrugtv_theme\":\"1\",\"name\":\" \"}", name, sizeof name) == -1);
    /* Gson getAsInt: a string goes through Integer.parseInt, a long number keeps its low 32 bits (verifier P08) */
    CHECK(custom_skins_valid("{\"shrugtv_theme\":\"+1\",\"name\":\"x\"}", err, sizeof err));
    CHECK(custom_skins_valid("{\"shrugtv_theme\":\"01\",\"name\":\"x\"}", err, sizeof err));
    CHECK(!custom_skins_valid("{\"shrugtv_theme\":\" 1\",\"name\":\"x\"}", err, sizeof err));
    CHECK(!custom_skins_valid("{\"shrugtv_theme\":\"1.0\",\"name\":\"x\"}", err, sizeof err));
    CHECK(custom_skins_valid("{\"shrugtv_theme\":4294967297,\"name\":\"x\"}", err, sizeof err));
    CHECK(custom_skins_valid("{\"shrugtv_theme\":1.9e0,\"name\":\"x\"}", err, sizeof err));
    CHECK(!custom_skins_valid("{\"shrugtv_theme\":-1,\"name\":\"x\"}", err, sizeof err));

    /* validityFollowsTheResolver */
    CHECK(custom_value_valid("pref_theme_text_scale", "1.2"));
    CHECK(!custom_value_valid("pref_theme_text_scale", "3"));
    CHECK(!custom_value_valid("pref_theme_accent", "skin"));
    CHECK(custom_value_valid("pref_theme_focus_style", "glow"));
    CHECK(!custom_value_valid("pref_skin", "nord") && !custom_value_valid("pref_theme_animations", "On") &&
          custom_value_valid("pref_theme_animations", "none"));

    CHECK(custom_skins_valid(MINE, err, sizeof err) && custom_skins_valid("", err, sizeof err));
    CHECK(custom_skins_valid("{\"shrugtv_theme\":1,\"name\":\"x\",\"base\":\"oled\"}", err, sizeof err));
    CHECK(!custom_skins_valid("[5]", err, sizeof err) && err[0]);
    CHECK(!custom_skins_valid("nope", err, sizeof err) && !custom_skins_valid("{\"name\":\"x\"}", err, sizeof err));
    CHECK(!custom_skins_valid("\"x\"", err, sizeof err));
}

static void test_names_limits_delete(void)
{
    char out[200];
    /* trim (Unicode spaces), control chars out, 40 UTF-16 units */
    CHECK(custom_clean_name("  \xe3\x80\x80Hi\x01 there\t ", out, sizeof out) && !strcmp(out, "Hi there"));
    CHECK(!custom_clean_name(" \x02 ", out, sizeof out) && !custom_clean_name(NULL, out, sizeof out));
    CHECK(custom_clean_name("0123456789012345678901234567890123456789XYZ", out, sizeof out) && strlen(out) == 40);
    /* 39 ASCII + an emoji (2 units) -> the emoji does not fit */
    CHECK(custom_clean_name("012345678901234567890123456789012345678\xf0\x9f\x98\x80", out, sizeof out) &&
          strlen(out) == 39);
    /* 40 CJK characters: 120 bytes; the tile name keeps the whole characters that fit Theme.name */
    char cjk[200] = "";
    for (int i = 0; i < 41; i++) strcat(cjk, "\xe6\xbc\xa2");
    CHECK(custom_clean_name(cjk, out, sizeof out) && strlen(out) == 120);

    /* at most 10 own skins: the 11th save fails, an empty name fails */
    fp_clear();
    theme_reload();
    char id[48];
    for (int i = 0; i < 10; i++) {
        char json[1200];
        /* new ids must differ: the fake clock is fixed, so give each a distinct id by hand */
        const char *cur = fp_get("pref_custom_skins");
        snprintf(json, sizeof json, "%.*s%s{\"id\":\"custom_%d\",\"name\":\"N%d\",\"base\":\"oled\"}]",
                 cur ? (int)strlen(cur) - 1 : 1, cur ? cur : "[", cur && strcmp(cur, "[]") ? "," : "", i, i);
        prefs_raw_set_str("pref_custom_skins", json);
    }
    CHECK(theme_custom_count() == 10);
    CHECK(custom_skin_save(NULL, "Elf", id, sizeof id) == -2 && id[0] == 0);
    CHECK(custom_skin_import("{\"shrugtv_theme\":1,\"name\":\"x\"}", id, sizeof id) == -2);
    fp_clear();
    theme_reload();
    CHECK(custom_skin_save(NULL, " \t", id, sizeof id) == -1);

    /* the tile of an own skin: base + values; long names cut at a whole character */
    fp_clear();
    char json[600];
    snprintf(json, sizeof json, "[{\"id\":\"custom_x\",\"name\":\"%s\",\"base\":\"light\",\"values\":"
             "{\"pref_theme_surface\":\"#202020\",\"pref_theme_surface\":\"#303030\"}}]", cjk);
    prefs_raw_set_str("pref_custom_skins", json);
    const Theme *t = theme_custom(0);
    CHECK(t && t->light && t->c.surface == 0xFF303030 && strlen(t->name) == 45);   /* 15 whole characters < 48 */
    CHECK(theme_custom_name(0) && strlen(theme_custom_name(0)) == 120 && theme_custom_name(1) == NULL);
    CHECK(strcmp(T.id, "custom_x"));   /* listed, not selected */

    /* delete the selected skin: its base takes over, its values become overrides unless an own one exists */
    prefs_raw_set_str("pref_skin", "custom_x");
    prefs_raw_set_str("pref_theme_accent", "#123456");
    CHECK(!strcmp(T.id, "custom_x") && T.c.surface == 0xFF303030 && T.c.accent == 0xFF123456);
    prefs_raw_set_str("pref_custom_skins", "[{\"id\":\"custom_x\",\"name\":\"X\",\"base\":\"light\",\"values\":"
                      "{\"pref_theme_surface\":\"#303030\",\"pref_theme_accent\":\"#654321\"}}]");
    CHECK(custom_skin_delete("custom_x") == 0);
    CHECK(!strcmp(fp_get("pref_skin"), "light") && !strcmp(fp_get("pref_theme_surface"), "#303030"));
    CHECK(!strcmp(fp_get("pref_theme_accent"), "#123456") && T.c.surface == 0xFF303030 && theme_custom_count() == 0);
    fp_clear();
    theme_reload();
}

int main(void)
{
    theme_init();
    test_cases_file();
    test_customskins_kt();
    test_names_limits_delete();
    if (failures) printf("test_skins: %d failure(s)\n", failures);
    else printf("test_skins: ok\n");
    return failures != 0;
}
