/*
 * Update notice of the public edition (P38): see update.c. The pure parts are exported for
 * tests/test_update.c; the companion's Version tab (api_misc.c) reads update_write_json.
 */
#ifndef SHRUG_UPDATE_H
#define SHRUG_UPDATE_H

#include <stddef.h>

struct JsonW;

/* The release file the app asks (the same one the Homebrew Channel reads). */
#define UPDATE_SOURCE   "https://github.com/ShrugTV/ShrugTV/releases/latest/download/apps.json"
#define UPDATE_RELEASES "https://github.com/ShrugTV/ShrugTV/releases"

/* Compares two versions "3.1.0" number by number; a part stops at its first non-digit ("3.0.0-r2" = 3.0.0), a missing
 * part counts 0, text without digits ("dev") is 0.0.0. <0, 0, >0 like strcmp. */
int  upd_vercmp(const char *a, const char *b);
/* The version of packages[0] of an apps.json (its manifest's "version", else the package's own). 0 = found. */
int  upd_parse_apps(const char *json, char *ver, size_t n);
/* 1 when this build asks at all: a build of the released edition (others are rolled out another way). */
int  update_supported(void);
/* Starts a check now unless one runs (any thread: it posts to the main thread). from_ui = 1: the settings action,
 * which answers with a toast and shows the dialog even for a version already offered. */
void update_check_now(int from_ui);
/* UpdateApi.info for /api/update (httpd thread; reads a snapshot under the module's lock). install_failed: the page
 * asked /api/update/install, which this edition refuses (phase "error", message "disabled"). */
void update_write_json(struct JsonW *w, int install_failed, const char *version, const char *device, const char *os);

#endif
