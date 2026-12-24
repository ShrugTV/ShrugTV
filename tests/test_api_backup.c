/* LINK: store.c store_vod.c store_stats.c clock.c settings_api.c design_api.c settings_model.c settings_tree_gen.c prefs.c prefs_migrate.c prefs_schema_gen.c tr.c strings_gen.c locale_gen.c syslang.c theme.c skins.c jw.c fsutil.c crypto.c icons_gen.c */
/* NEEDS-CONTRACT: settings_model.h prefs.h tr.h theme.h httpd.h account.h store.h */
/*
 * Unit test of src/companion/api_backup.c on the real stores and preferences: the file of one
 * device goes onto another in the pieces the page sends, own skins and the row order come along, nothing secret is in
 * it, and the route's answers. The merge rules themselves: tests/test_store.c.
 */
#define wall_ms p14_wall_ms          /* the real clock.c is linked */
#define http_json p14_http_json      /* the answers are looked at */
#include "fixtures/P14/fakes.h"
#undef wall_ms
#undef http_json
#include "clock.h"
#include "prefs_ids.h"
#include "store.h"
#include "theme.h"

void api_backup_export(void *json_w);
int  api_backup(const struct HttpReq *req_, struct HttpResp *resp_);

const char *app_data_dir(void) { return fake_dir; }
Uint32 SDL_GetTicks(void) { return 0; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

static char *answer;
static int status;
void http_json(HttpResp *o, int code, struct JsonW *w) { (void)o; free(answer); answer = jw_take(w, NULL); status = code; }
void http_err(HttpResp *o, int code, const char *e) { (void)o; free(answer); answer = strdup(e); status = code; }

static void device(const char *name)
{
    static const char *const FILES[] = { "favorites.json", "vod.json", "clips_seen.json", "watch_stats.json" };
    char p[800];
    fresh_prefs(name);
    for (int i = 0; i < 4; i++) fs_remove(fs_join(p, sizeof p, fake_dir, FILES[i]));
    store_init();
}

static int call(const char *method, const char *body, const char *origin)
{
    HttpReq r;
    memset(&r, 0, sizeof r);
    r.method = method;
    r.path = "/api/backup";
    r.host = "192.168.0.50:8765";
    r.origin = origin;
    r.body = body;
    r.body_len = body ? strlen(body) : 0;
    api_backup(&r, (HttpResp *)&r);                       /* opaque: only handed on to http_json/http_err above */
    return status;
}

int main(void)
{
    const char *SKIN = "{\"id\":\"custom_mf3k2a1b\",\"name\":\"Abend\",\"base\":\"nord\",\"values\":{}}";
    char skins[200], body[400];
    device("a");
    fav_set("123", 1);
    livehist_add("7");
    clipsseen_mark("Slug-1");
    snprintf(skins, sizeof skins, "[%s]", SKIN);
    pref_set_str(PREF_pref_custom_skins, skins);
    pref_set_str(PREF_pref_row_order, "clips,followed_live");
    pref_set_str(PREF_pref_start_last_login, "somechannel");
    prefs_raw_set_str("pref_mqtt_password", "hunter2");
    priv_write("auth", "{\"token\":\"secret\"}");
    CHECK(call("GET", NULL, NULL) == 200);
    char *file = answer;
    answer = NULL;
    CHECK(strstr(file, "{\"format\":2,\"platform\":\"pc\",\"state\":{\"row_order\":\"clips,followed_live\",\"last_channel\":\"somechannel\","
                       "\"custom_skins\":[{\"id\":\"custom_mf3k2a1b\"") == file);
    CHECK(strstr(file, "\"live_history\":[\"7\"],\"favorites\":[\"123\"],\"clips_seen\":[\"Slug-1\"],\"vod\":[],\"watch_sessions\":[]}"));
    CHECK(!strstr(file, "hunter2") && !strstr(file, "secret"));

    /* another device, which has an own skin and a last channel already */
    device("b");
    pref_set_str(PREF_pref_custom_skins, "[{\"id\":\"custom_mine0001\",\"name\":\"Mine\",\"base\":\"shrugtv\",\"values\":{}}]");
    pref_set_str(PREF_pref_start_last_login, "newer");
    CHECK(call("POST", file, "http://192.168.0.50:8765") == 200);
    CHECKS(answer, "{\"ok\":true,\"taken\":3}");
    CHECK(fav_has("123") && clipsseen_has("Slug-1"));
    CHECKS(pref_str(PREF_pref_live_stream_history_channel_ids), "7");
    CHECKS(pref_str(PREF_pref_row_order), "clips,followed_live");
    CHECKS(pref_str(PREF_pref_start_last_login), "newer");
    const char *both = pref_str(PREF_pref_custom_skins);
    CHECK(strstr(both, "custom_mine0001") && strstr(both, "custom_mf3k2a1b") && custom_skins_valid(both, NULL, 0));
    CHECK(call("POST", file, NULL) == 200);                                 /* once more: nothing is there twice */
    CHECKS(answer, "{\"ok\":true,\"taken\":0}");
    CHECK(strlen(pref_str(PREF_pref_custom_skins)) == strlen(both));
    free(file);

    /* a piece with one member; nonsense in the state changes nothing */
    CHECK(call("POST", "{\"favorites\":[\"5\"]}", NULL) == 200);
    CHECKS(answer, "{\"ok\":true,\"taken\":1}");
    snprintf(body, sizeof body, "{\"state\":{\"row_order\":\"<b>\",\"custom_skins\":[{\"id\":\"\"},5,{\"id\":\"custom_x\",\"values\":7}]},\"vod\":7}");
    CHECK(call("POST", body, NULL) == 200);
    CHECKS(answer, "{\"ok\":true,\"taken\":0}");
    CHECKS(pref_str(PREF_pref_row_order), "clips,followed_live");
    CHECK(custom_skins_valid(pref_str(PREF_pref_custom_skins), NULL, 0));

    /* the route: switch, method, origin, body */
    CHECK(call("PUT", "{}", NULL) == 405);
    CHECK(call("POST", "{}", "http://evil.test") == 403 && !strcmp(answer, "origin"));
    CHECK(call("POST", "[1]", NULL) == 400 && !strcmp(answer, "bad json"));
    pref_set_bool(PREF_pref_companion_settings, 0);
    CHECK(call("GET", NULL, NULL) == 403 && !strcmp(answer, "disabled"));
    free(answer);
    return finish("test_api_backup");
}
