/* LINK: settings_api.c settings_model.c settings_tree_gen.c prefs.c prefs_migrate.c prefs_schema_gen.c tr.c strings_gen.c locale_gen.c syslang.c theme.c skins.c jw.c fsutil.c crypto.c icons_gen.c */
/* NEEDS-CONTRACT: settings_model.h prefs.h tr.h theme.h httpd.h account.h */
/*
 * Unit test of src/data/design_api.c (P14), the companion's POST /api/design (SettingsApi.design):
 *  - golden: the export answers of the Android app in the emulator (tests/fixtures/P14/design_export.txt: names with
 *    markup, umlauts, control characters, 40 UTF-16 units, emoji, a number, none) byte for byte; one documented
 *    difference: a name cut inside a surrogate pair (Android writes "?", P08's cleanName drops the half pair);
 *  - Android design files import, also written by hand and read as leniently as Gson (decision (c), data-17):
 *    unquoted names, single quotes, comments, "1" as format version, numbers as values, duplicate keys (last wins),
 *    non-primitive values dropped; a trailing comment or a second document fails like on Android;
 *  - limits: 10 own skins ("full"), 20 000 UTF-16 units ("format"), save/delete/pick, unknown ops;
 *  - the route: disabled -> method -> origin -> size -> bad json.
 */
#include "fixtures/P14/fakes.h"
#include "theme.h"
#include "tr.h"

void dapi_design(const Sj *body, JsonW *w);
int  dapi_handle(const HttpReq *r, JsonW *out);
Sj  *sapi_gson_parse(const char *text, size_t n);

#define FIX "tests/fixtures/P14/"

static char *design(const char *body_json)
{
    Sj *b = sapi_gson_parse(body_json, strlen(body_json));
    JsonW w;
    jw_init(&w, 0);
    dapi_design(b, &w);
    sj_free(b);
    return jw_take(&w, NULL);
}

static void check_design(const char *body, const char *want, int line)
{
    char *got = design(body);
    checks++;
    if (strcmp(got, want)) { printf("FAIL line %d: design %s\n  got  %s\n  want %s\n", line, body, got, want); fails++; }
    free(got);
}
#define DESIGN(b, want) check_design((b), (want), __LINE__)

/* {"op":"import","json":<text as a JSON string>} */
static char *import_body(const char *text)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "op", "import");
    jw_kstr(&w, "json", text);
    jw_end(&w);
    return jw_take(&w, NULL);
}

static void import_expect(const char *text, const char *want, int line)
{
    char *b = import_body(text);
    check_design(b, want, line);
    free(b);
}
#define IMPORT(t, want) import_expect((t), (want), __LINE__)

static const char *raw(const char *key)
{
    int is_bool, b;
    const char *s = NULL;
    return prefs_raw_get(key, &is_bool, &b, &s) && s ? s : "";
}

static void reset(const char *name)
{
    fresh_prefs(name);
    theme_init();
    theme_reload();
}

static void test_export_golden(void)
{
    reset("export");
    char *text = read_file(FIX "design_export.txt");
    CHECK(text != NULL);
    if (!text) return;
    int n = 0, same = 0;
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        if (*line == '#') continue;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        char *got = design(line);
        n++;
        if (!strcmp(got, tab + 1)) same++;
        else if (strstr(line, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\xF0\x9F\x98\x80")) {
            /* Android: "aaa...a?" (39 a + the cut high surrogate written as '?'); P08 drops the half pair */
            CHECKS(got, "{\"ok\":true,\"json\":\"{\\\"shrugtv_theme\\\":1,\\\"name\\\":\\\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                        "\\\",\\\"base\\\":\\\"shrugtv\\\",\\\"values\\\":{}}\"}");
            same++;
        } else {
            printf("FAIL export %s\n  got     %s\n  android %s\n", line, got, tab + 1);
            fails++;
        }
        checks++;
        free(got);
    }
    free(text);
    CHECK(n == 8);
    printf("design export: %d of %d answers as on Android (1 with P08's documented surrogate rule)\n", same, n);
}

static void test_import(void)
{
    reset("import");
    /* an exported design (with values) comes back as an own skin, selected, overrides cleared */
    prefs_raw_set_str("pref_skin", "nord");
    prefs_raw_set_str("pref_theme_accent", "#FF7A45");
    prefs_raw_set_str("pref_theme_corners", "1.6");
    theme_reload();
    char *exp = design("{\"op\":\"export\",\"name\":\"Abend\"}");
    CHECKS(exp, "{\"ok\":true,\"json\":\"{\\\"shrugtv_theme\\\":1,\\\"name\\\":\\\"Abend\\\",\\\"base\\\":\\\"nord\\\","
                "\\\"values\\\":{\\\"pref_theme_accent\\\":\\\"#FF7A45\\\",\\\"pref_theme_corners\\\":\\\"1.6\\\"}}\"}");
    Sj *e = sapi_gson_parse(exp, strlen(exp));
    char *file = strdup(sj_get(e, "json")->str);
    sj_free(e);
    free(exp);
    reset("import2");
    IMPORT(file, "{\"ok\":true,\"name\":\"Abend\"}");
    CHECKS(pref_str(pref_id("pref_skin")), "custom_min3kao0");
    CHECK(!pref_is_set(pref_id("pref_theme_accent")) && theme_custom_count() == 1);
    CHECKS(raw("pref_custom_skins"), "[{\"id\":\"custom_min3kao0\",\"name\":\"Abend\",\"base\":\"nord\",\"values\":"
           "{\"pref_theme_accent\":\"#FF7A45\",\"pref_theme_corners\":\"1.6\"}}]");
    free(file);

    /* written by hand: Gson reads it */
    reset("lenient");
    IMPORT("{shrugtv_theme:'1', /* mine */ name:'Hand', 'base':nord, values:{pref_theme_corners:1.60, "
           "pref_theme_accent:'#88C0D0'; pref_theme_font=>INTER, pref_theme_text:[true], pref_theme_live:null,"
           "pref_theme_border:2, pref_theme_border:'7'}}",
           "{\"ok\":true,\"name\":\"Hand\"}");
    CHECKS(raw("pref_custom_skins"), "[{\"id\":\"custom_min3kao0\",\"name\":\"Hand\",\"base\":\"nord\",\"values\":"
           "{\"pref_theme_corners\":\"1.60\",\"pref_theme_accent\":\"#88C0D0\",\"pref_theme_font\":\"INTER\"}}]");
    /* what Gson refuses */
    reset("refused");
    IMPORT("{\"shrugtv_theme\":1,\"name\":\"A\",\"base\":\"nord\",\"values\":{}} // trailing",
           "{\"ok\":false,\"error\":\"format\"}");
    IMPORT("{\"shrugtv_theme\":1,\"name\":\"A\",\"values\":{}}{}", "{\"ok\":false,\"error\":\"format\"}");
    IMPORT("{\"shrugtv_theme\":2,\"name\":\"A\",\"values\":{}}", "{\"ok\":false,\"error\":\"format\"}");
    IMPORT("{\"shrugtv_theme\":1,\"name\":\"\",\"values\":{}}", "{\"ok\":false,\"error\":\"format\"}");
    IMPORT("[]", "{\"ok\":false,\"error\":\"format\"}");
    IMPORT("", "{\"ok\":false,\"error\":\"format\"}");
    DESIGN("{\"op\":\"import\"}", "{\"ok\":false,\"error\":\"format\"}");
    DESIGN("{\"op\":\"import\",\"json\":{\"shrugtv_theme\":1}}", "{\"ok\":false,\"error\":\"format\"}");
    CHECK(theme_custom_count() == 0);
    /* 20 000 UTF-16 units at most: an emoji counts 2 */
    char *big = malloc(30000);
    const char *head = "{\"shrugtv_theme\":1,\"name\":\"Big\",\"values\":{}}";
    size_t n = strlen(head);
    memcpy(big, head, n);
    memset(big + n, ' ', 20000 - n);
    big[20000] = 0;
    IMPORT(big, "{\"ok\":true,\"name\":\"Big\"}");
    big[20000] = ' ';
    big[20001] = 0;
    IMPORT(big, "{\"ok\":false,\"error\":\"format\"}");          /* 20 001 units */
    head = "{\"shrugtv_theme\":1,\"name\":\"ð\",\"values\":{}}";   /* 4 bytes, 2 units */
    n = strlen(head);
    memcpy(big, head, n);
    memset(big + n, ' ', 20002 - n);
    big[20002] = 0;                                                    /* 20 002 bytes = 20 000 units */
    IMPORT(big, "{\"ok\":true,\"name\":\"ð\"}");
}

static void test_ops(void)
{
    reset("ops");
    fake_wall_step = 1000;                                   /* own skins get different ids */
    DESIGN("{\"op\":\"save\",\"name\":\"  \"}", "{\"ok\":false,\"error\":\"name\"}");
    DESIGN("{\"op\":\"save\"}", "{\"ok\":false,\"error\":\"name\"}");
    DESIGN("{\"op\":\"save\",\"name\":\"One\"}", "{\"ok\":true}");
    CHECK(theme_custom_count() == 1);
    for (int i = 0; i < 9; i++) DESIGN("{\"op\":\"save\",\"name\":7}", "{\"ok\":true}");   /* a number is a name */
    CHECK(theme_custom_count() == 10);
    DESIGN("{\"op\":\"save\",\"name\":\"Eleven\"}", "{\"ok\":false,\"error\":\"full\"}");
    DESIGN("{\"op\":\"save\",\"name\":\"\"}", "{\"ok\":false,\"error\":\"full\"}");     /* full wins over name */
    IMPORT("{\"shrugtv_theme\":1,\"name\":\"X\",\"values\":{}}", "{\"ok\":false,\"error\":\"full\"}");
    IMPORT("nonsense", "{\"ok\":false,\"error\":\"full\"}");
    char id[48];
    snprintf(id, sizeof id, "%s", theme_custom(0)->id);
    char body[128];
    snprintf(body, sizeof body, "{\"op\":\"pick\",\"id\":\"%s\"}", id);
    DESIGN(body, "{\"ok\":true}");
    CHECKS(pref_str(pref_id("pref_skin")), id);
    DESIGN("{\"op\":\"pick\",\"id\":\"dracula\"}", "{\"ok\":true}");
    CHECKS(pref_str(pref_id("pref_skin")), "dracula");
    DESIGN("{\"op\":\"pick\",\"id\":\"custom_nope\"}", "{\"ok\":false}");
    DESIGN("{\"op\":\"pick\"}", "{\"ok\":false}");
    snprintf(body, sizeof body, "{\"op\":\"delete\",\"id\":\"%s\"}", id);
    DESIGN(body, "{\"ok\":true}");
    DESIGN(body, "{\"ok\":false}");
    CHECK(theme_custom_count() == 9);
    DESIGN("{\"op\":\"nope\"}", "{\"ok\":false,\"error\":\"op\"}");
    DESIGN("{\"op\":[\"export\"]}", "{\"ok\":false,\"error\":\"op\"}");
    DESIGN("{}", "{\"ok\":false,\"error\":\"op\"}");
    DESIGN("{\"op\":\"nope\",\"op\":\"export\",\"name\":true}",
           "{\"ok\":true,\"json\":\"{\\\"shrugtv_theme\\\":1,\\\"name\\\":\\\"true\\\",\\\"base\\\":\\\"dracula\\\",\\\"values\\\":{}}\"}");
}

static void test_route(void)
{
    reset("route");
    HttpReq r;
    JsonW w;
    memset(&r, 0, sizeof r);
    r.path = "/api/design";
    r.host = "192.168.0.50:8765";
#define ROUTE(m_, o_, b_, st, want) do { r.method = (m_); r.origin = (o_); r.body = (b_); \
        r.body_len = r.body ? strlen(r.body) : 0; \
        jw_init(&w, 0); CHECK(dapi_handle(&r, &w) == (st)); CHECKS(jw_cstr(&w), (want)); jw_free(&w); } while (0)
    ROUTE("GET", NULL, NULL, 405, "{\"error\":\"method\"}");
    ROUTE("POST", "http://192.168.0.50", "{\"op\":\"x\"}", 403, "{\"error\":\"origin\"}");
    ROUTE("POST", NULL, "{op:x} // c", 400, "{\"error\":\"bad json\"}");
    ROUTE("POST", NULL, "\xEF\xBB\xBF{op:x}", 200, "{\"ok\":false,\"error\":\"op\"}");
    ROUTE("POST", "http://192.168.0.50:8765", "{\"op\":\"pick\",\"id\":\"oled\"}", 200, "{\"ok\":true}");
    prefs_raw_set_bool("pref_companion_settings", 0);
    ROUTE("POST", NULL, "{\"op\":\"x\"}", 403, "{\"error\":\"disabled\"}");
    prefs_raw_set_bool("pref_companion_settings", 1);
#undef ROUTE
}

int main(void)
{
    tr_set_lang(LANG_EN);
    test_export_golden();
    test_import();
    test_ops();
    test_route();
    return finish("test_design_api");
}
