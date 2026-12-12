/* Shared by the P15 unit tests (tests/test_pairing.c, test_httpd.c, test_ws.c): fakes of the kernel around
 * src/companion/ (prefs, bus, private files, wall clock, theme, log) and a small blocking HTTP/WebSocket client on
 * 127.0.0.1. Included once per test program. The fakes are thread-safe where the server thread calls them. */
#ifndef P15_FAKES_H
#define P15_FAKES_H

#define SDL_MAIN_HANDLED
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "app.h"
#include "clock.h"
#include "crypto.h"
#include "events.h"
#include "httpd.h"
#include "jw.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "store.h"
#include "theme.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define P15_UNUSED __attribute__((unused))

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKI(a, b) do { long long a_ = (a), b_ = (b); checks++; \
    if (a_ != b_) { printf("FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_ ? a_ : "(null)", b_ ? b_ : "(null)")) { printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_ ? a_ : "(null)", b_); fails++; } } while (0)

static CRITICAL_SECTION fk_lock;
static void fk_init(void) { InitializeCriticalSection(&fk_lock); }

/* ---- prefs: only bools are asked by P15 ---- */
static volatile int fk_pref[1024];
static void set_pref(PrefId id, int v) { if (id >= 0 && id < 1024) fk_pref[id] = v; }
static P15_UNUSED void prefs_defaults(void)
{
    /* Prefs.kt defaults of the companion switches */
    set_pref(PREF_pref_companion_enabled, 0);
    set_pref(PREF_pref_companion_require_pin, 0);
    set_pref(PREF_pref_companion_remember, 1);
    set_pref(PREF_pref_companion_chat, 1);
    set_pref(PREF_pref_companion_settings, 1);
    set_pref(PREF_pref_companion_skin, 1);
    set_pref(PREF_pref_companion_log, 1);
}
int pref_bool(PrefId id) { return id >= 0 && id < 1024 ? fk_pref[id] : 0; }
int prefs_listen(const char *key_prefix, PrefListener fn, void *ud) { (void)key_prefix; (void)fn; (void)ud; return 1; }

/* ---- wall clock ---- */
static volatile int64_t fk_now = 1000000;
int64_t wall_ms(void) { return fk_now; }

/* ---- bus ---- */
static volatile int fk_events[3];
static char fk_label[256];
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    EnterCriticalSection(&fk_lock);
    if (ev == EV_COMPANION && a >= 0 && a <= 2) fk_events[a]++;
    if (ev == EV_COMPANION && a == 1 && data) snprintf(fk_label, sizeof fk_label, "%s", (char *)data);
    LeaveCriticalSection(&fk_lock);
    if (free_fn) free_fn(data);
}
void app_post(void (*fn)(void *), void *ud) { fn(ud); }
int app_call_sync(void (*fn)(void *), void *ud, Uint32 timeout_ms) { (void)timeout_ms; fn(ud); return 0; }
const char *app_version(void) { return "0.0.0-test"; }

/* ---- private files ---- */
static char *fk_priv;
static volatile int fk_priv_writes;
int priv_read(const char *name, char **json)
{
    (void)name;
    EnterCriticalSection(&fk_lock);
    *json = fk_priv ? strdup(fk_priv) : NULL;
    LeaveCriticalSection(&fk_lock);
    return *json ? 0 : -1;
}
int priv_write(const char *name, const char *json)
{
    (void)name;
    EnterCriticalSection(&fk_lock);
    free(fk_priv);
    fk_priv = strdup(json);
    fk_priv_writes++;
    LeaveCriticalSection(&fk_lock);
    return 0;
}
static P15_UNUSED char *priv_copy(void)
{
    EnterCriticalSection(&fk_lock);
    char *s = fk_priv ? strdup(fk_priv) : NULL;
    LeaveCriticalSection(&fk_lock);
    return s;
}

/* ---- log, theme ---- */
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
Theme T;
void to_hex(Argb c, char out[10]) { snprintf(out, 10, "#%06X", (unsigned)(c & 0xFFFFFF)); }

/* ---- pairing.c internals ---- */
int  pairing__new_offer(char *token, char *pin);
int  pairing__redeem_token(const char *token, const char *ua, char *sid_out);
int  pairing__redeem_pin(const char *pin, const char *ua, const char *ip, char *sid_out);
int  pairing__session_valid(const char *sid);
int  pairing__session_count(void);
void pairing__disconnect_all(void);
void pairing__device_name(const char *ua, char *out, size_t n);
void pairing__phone_label(const char *ua, char *out, size_t n);
void pairing__load_devices(const char *json);
char *pairing__devices_json(void);
int  pairing__device_add(const char *ua, const char *ip, char key_out[65], char id_out[13]);
int  pairing__device_find(const char *key, const char *ip, char id_out[13]);
int  pairing__device_count(void);
int  pairing__device_remove(const char *id);
void pairing__device_clear(void);
void pairing__reset(void);

#endif
