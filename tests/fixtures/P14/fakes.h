/*
 * Kernel fakes for the unit tests of P14 (test_settings_model, test_settings_api, test_design_api): the tests link the
 * real prefs, tr, theme/skins and settings modules and fake only what sits around them - the main loop (posts and
 * app_call_sync run inline, timers never fire, io writes run at once), the companion server's helpers, the account,
 * the action registry and toasts. Include once, first, in each test.
 */
#ifndef P14_FAKES_H
#define P14_FAKES_H

#define SDL_MAIN_HANDLED
#include "types.h"
#include "app.h"
#include "reg.h"
#include "jw.h"
#include "sj.h"
#include "httpd.h"
#include "account.h"
#include "prefs.h"
#include "fsutil.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_ ? a_ : "(null)", b_ ? b_ : "(null)")) { \
        printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_ ? a_ : "(null)", b_ ? b_ : "(null)"); fails++; } } while (0)

/* ---- kernel ---- */
static const char *fake_version = "1.61.1";
static int fake_foreground = 1, fake_restarts, fake_posts;
const char *app_version(void) { return fake_version; }
int app_is_tv(void) { return 0; }
int app_foreground(void) { return fake_foreground; }
int app_is_main_thread(void) { return 1; }
void app_dirty(void) { }
void app_restart_ui(void) { fake_restarts++; }
void app_post(void (*fn)(void *), void *ud) { fake_posts++; fn(ud); }
int app_call_sync(void (*fn)(void *), void *ud, Uint32 ms) { (void)ms; fn(ud); return 0; }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *)) { (void)ev; (void)a; if (free_fn) free_fn(data); }
AppTimer app_timer(Uint32 ms, void (*fn)(void *), void *ud) { (void)ms; (void)fn; (void)ud; return 1; }
void app_timer_cancel(AppTimer t) { (void)t; }
void io_submit(void (*fn)(void *), void *ud) { fn(ud); }
static int64_t fake_wall_step, fake_wall_calls;      /* 0: the clock stands (one id); > 0: every call moves on */
int64_t wall_ms(void) { return 1764590400000LL + fake_wall_step * fake_wall_calls++; }   /* 2025-12-01T12:00:00Z -> custom_min3kao0 */

/* ---- account (sm_hashed_user_id) ---- */
static char fake_login[64] = "";
void acc_copy(Account *out)
{
    memset(out, 0, sizeof *out);
    out->signed_in = fake_login[0] != 0;
    snprintf(out->login, sizeof out->login, "%s", fake_login);
}

/* ---- companion helpers (the routes are tested through sapi_handle/dapi_handle) ---- */
const char *http_query(const HttpReq *r, const char *name, char *buf, size_t n)
{
    if (!r || !r->query || !name || !n) return NULL;
    size_t l = strlen(name);
    for (const char *p = r->query; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
        if (strncmp(p, name, l) || p[l] != '=') continue;
        const char *v = p + l + 1;
        size_t o = 0;
        while (*v && *v != '&' && o + 1 < n) buf[o++] = *v++;
        buf[o] = 0;
        return buf;
    }
    return NULL;
}
void http_json(HttpResp *o, int code, struct JsonW *w) { (void)o; (void)code; jw_free(w); }

/* ---- settings actions and toasts ---- */
static char fake_action_ran[128], fake_toast[256];
static int fake_clear_caches(const char *key, char *msg, size_t n)
{
    snprintf(fake_action_ran, sizeof fake_action_ran, "%s", key);
    snprintf(msg, n, "Caches cleared");
    return 1;
}
const RegAction reg_actions[] = { { "pref_clear_caches", fake_clear_caches }, { "pref_notification_test", fake_clear_caches },
                                  { NULL, NULL } };
const int reg_n_actions = 2;
void toast_hint(const char *text, int ms) { (void)ms; snprintf(fake_toast, sizeof fake_toast, "%s", text); }

/* ---- a fresh data dir for prefs.json per test ---- */
static char fake_dir[600];
static void fresh_prefs(const char *name)
{
    char p[800];
    GetTempPathA(sizeof fake_dir, fake_dir);
    size_t n = strlen(fake_dir);
    snprintf(fake_dir + n, sizeof fake_dir - n, "shrug_p14_%s_%lu/", name, (unsigned long)GetCurrentProcessId());
    for (char *q = fake_dir; *q; q++) if (*q == '\\') *q = '/';
    fs_mkdirs(fake_dir);
    fs_remove(fs_join(p, sizeof p, fake_dir, "prefs.json"));
    prefs_load(fake_dir);
}

static __attribute__((unused)) char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    if (b) b[n] = 0;
    fclose(f);
    return b;
}

static int finish(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, checks, fails);
    return fails ? 1 : 0;
}

#endif
