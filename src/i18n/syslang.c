/*
 * The device language for pref_app_language = "system" (P01, tr.h tr_system_lang, uncovered-4).
 * Android follows the device locale; a language that is not one of the 12 shows English (resource fallback).
 *
 * PC: LC_ALL, LC_MESSAGES, LANG (POSIX precedence), as the 0.6.x build read LANG.
 * TV: the same environment first; then luna://com.webos.settingsservice/getSystemSettings {"keys":["localeInfo"]} is
 * asked once, asynchronously, and its localeInfo.locales.UI ("de-DE") replaces the guess. When that changes the
 * language while the setting is "system", the UI switches like after a change in the settings.
 * [assumption: the service answers an anonymous luna handle and the key path is localeInfo.locales.UI; P37 probes it on
 * the C3. The answer is pumped by media_pump(), which iterates the default GLib context every loop pass.]
 * The answer is kept in tv_locale.txt in the data directory and taken at the next start: the answer comes after the
 * first screens, and switching the language then rebuilt the whole UI, which also closed a player a deep link had
 * opened (measured on the C3, 2026-12-09).
 */
#include "tr.h"
#include "reg.h"

#include <stdlib.h>
#include <string.h>

static char tv_locale[32];      /* localeInfo.locales.UI once luna answered */

static const char *env_locale(void)
{
    static const char *const vars[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (int i = 0; i < 3; i++) {
        const char *v = getenv(vars[i]);
        if (v && *v) return v;
    }
    return NULL;
}

#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)   /* Android: LANG from android_main.c */
#include "app.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"

#include <glib.h>
#include <luna-service2/lunaservice.h>
#include <stdio.h>

static LSHandle *ls;

static void locale_file(char *out, size_t n) { snprintf(out, n, "%stv_locale.txt", app_data_dir()); }

static void save_tv_locale(void)
{
    char path[512], old[32] = "";
    locale_file(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (f) { if (!fgets(old, sizeof old, f)) old[0] = 0; fclose(f); }
    if (!strcmp(old, tv_locale)) return;
    f = fopen(path, "w");
    if (f) { fputs(tv_locale, f); fclose(f); }
}

/* The language the TV reported last time, before any screen is built */
static void load_tv_locale(void)
{
    char path[512];
    locale_file(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char v[32] = "";
    if (fgets(v, sizeof v, f)) {
        v[strcspn(v, "\r\n")] = 0;
        if (v[0]) snprintf(tv_locale, sizeof tv_locale, "%s", v);
    }
    fclose(f);
    const char *p = pref_str(PREF_pref_app_language);
    if (tv_locale[0] && (!p || !*p || !strcmp(p, "system")) && tr_system_lang() != tr_lang()) tr_set_lang(tr_system_lang());
}

static void apply_tv_locale(void *ud)
{
    (void)ud;
    const char *v = pref_str(PREF_pref_app_language);
    if (v && *v && strcmp(v, "system")) return;
    Lang l = tr_system_lang();
    if (l == tr_lang()) return;
    tr_set_lang(l);
    if (app_foreground()) app_restart_ui();
}

static bool on_settings(LSHandle *h, LSMessage *msg, void *ctx)
{
    (void)h; (void)ctx;
    const char *p = LSMessageGetPayload(msg);
    Sj *o = sj_parse(p ? p : "");
    const char *ui = sj_str(sj_get(sj_get(sj_get(o, "settings"), "localeInfo"), "locales"), "UI");
    if (ui && *ui) {
        snprintf(tv_locale, sizeof tv_locale, "%s", ui);
        fprintf(stderr, "syslang: localeInfo UI %s\n", tv_locale);
        save_tv_locale();
        app_post(apply_tv_locale, NULL);
    } else {
        fprintf(stderr, "syslang: no localeInfo in %.200s\n", p ? p : "(null)");
    }
    sj_free(o);
    return true;
}

#endif

/* After tr_init (INIT_TR = 10), before the theme. Registered in the PC build too (gen_registry.py does not evaluate
 * #ifdef), where it does nothing. */
int syslang_init(void);
REGISTER_INIT(syslang_init, 11);

int syslang_init(void)
{
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)   /* Android: LANG from android_main.c */
    load_tv_locale();
    LSError err;
    LSErrorInit(&err);
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    if (!LSRegister(NULL, &ls, &err) || !LSGmainAttach(ls, loop, &err) ||
        !LSCallOneReply(ls, "luna://com.webos.settingsservice/getSystemSettings", "{\"keys\":[\"localeInfo\"]}",
                        on_settings, NULL, NULL, &err)) {
        fprintf(stderr, "syslang: luna: %s\n", err.message ? err.message : "?");
        LSErrorFree(&err);
    }
#endif
    return 0;           /* never fatal: the environment's language stays */
}

Lang tr_system_lang(void)
{
    if (tv_locale[0]) return tr_lang_from_code(tv_locale);
    return tr_lang_from_code(env_locale());
}
