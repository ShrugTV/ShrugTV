/* Fakes of the app and prefs calls tr.c makes, for tests/test_tr.c and tests/test_fmt.c (P01). Included by exactly one
 * file per test program: the definitions below are the real symbols of that program. */
#ifndef P01_FAKES_H
#define P01_FAKES_H

#include "app.h"
#include "events.h"
#include "prefs.h"
#include "prefs_ids.h"

#include <string.h>

static char fake_lang_pref[32] = "system";
static PrefListener fake_listener;
static void *fake_listener_ud;
static int fake_emits, fake_last_ev = -1, fake_last_a = -1, fake_restarts, fake_foreground = 1;
static void (*fake_posted)(void *);
static void *fake_posted_ud;

void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    fake_emits++;
    fake_last_ev = ev;
    fake_last_a = a;
    if (free_fn) free_fn(data);
}

void app_post(void (*fn)(void *ud), void *ud)
{
    fake_posted = fn;
    fake_posted_ud = ud;
}

void app_restart_ui(void) { fake_restarts++; }
int app_foreground(void) { return fake_foreground; }

const char *pref_str(PrefId id) { return id == PREF_pref_app_language ? fake_lang_pref : ""; }

int prefs_listen(const char *key_prefix, PrefListener fn, void *ud)
{
    if (!strcmp(key_prefix, "pref_app_language")) {
        fake_listener = fn;
        fake_listener_ud = ud;
    }
    return 1;
}

/* What prefs.c does on a stored change, then one loop pass of app.c (the posted call). */
static __attribute__((unused)) void fake_set_lang_pref(const char *v)
{
    snprintf(fake_lang_pref, sizeof fake_lang_pref, "%s", v);
    if (fake_listener) fake_listener("pref_app_language", fake_listener_ud);
    if (fake_posted) {
        void (*fn)(void *) = fake_posted;
        fake_posted = NULL;
        fn(fake_posted_ud);
    }
}

/* Failure output in ASCII (build.py reads the test's stdout in the console code page): bytes >= 0x80 as \xNN. */
static __attribute__((unused)) const char *esc(const char *s)
{
    static char ring[4][1024];
    static int k;
    char *o = ring[k++ & 3];
    size_t n = 0;
    for (; s && *s && n + 5 < sizeof ring[0]; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80 || c < 0x20) n += (size_t)snprintf(o + n, 5, "\\x%02X", c);
        else o[n++] = (char)c;
    }
    o[n] = 0;
    return o;
}

#endif
