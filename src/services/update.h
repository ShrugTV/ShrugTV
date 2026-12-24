/*
 * Update notice of the public edition (P38): see update.c. The pure parts are exported for
 * tests/test_updver.c; the companion's Version tab (api_misc.c) reads update_write_json.
 */
#ifndef SHRUG_UPDATE_H
#define SHRUG_UPDATE_H

#include <stddef.h>

struct JsonW;

/* The release file the app asks (the same one the Homebrew Channel reads). */
#define UPDATE_SOURCE   "https://github.com/ShrugTV/ShrugTV/releases/latest/download/apps.json"
#define UPDATE_RELEASES "https://github.com/ShrugTV/ShrugTV/releases"

/* Where the app can put a new release on the device itself: Android hands it to the system's
 * installer, Windows starts the setup; the PC test build plays both. On the LG the Homebrew Channel does it. */
#if defined(SHRUG_ANDROID) || defined(SHRUG_DESKTOP)
#define UPDATE_IN_APP 1
#endif

/* Compares two versions "3.1.0" number by number; a part stops at its first non-digit ("3.0.0-r2" = 3.0.0), a missing
 * part counts 0, text without digits ("dev") is 0.0.0. <0, 0, >0 like strcmp. */
int  upd_vercmp(const char *a, const char *b);
/* The version of packages[0] of an apps.json (its manifest's "version", else the package's own). 0 = found. */
int  upd_parse_apps(const char *json, char *ver, size_t n);
/* The checksum of the file `name` in the text of a SHA256SUMS ("<64 hex digits>  <name>" per line). 0 = found. */
int  upd_sums_find(const char *sums, const char *name, unsigned char sha[32]);
/* The size of that file from the signed comment of the list ("ShrugTV 3.9.0 shrugtv-3.9.0.apk=16279412 ..."), 0 = not
 * named there. */
long upd_comment_size(const char *comment, const char *name);
/* 1 when this build asks at all: a build of the released edition (others are rolled out another way). */
int  update_supported(void);
/* Starts a check now unless one runs (any thread: it posts to the main thread). from_ui = 1: the settings action,
 * which answers with a toast and shows the dialog even for a version already offered. */
void update_check_now(int from_ui);
/* The public key the app checks releases with: UPDATE_PUBKEY, in the PC test build the one of "update_ui". */
const char *update_pubkey(void);
/* The card that downloads, checks and installs `version` (src/screens/update/updcard.c), opened by "Install now". */
void update_card_open(const char *version);
/* The answer of the system's installer (Android), main thread; msg may be empty. */
typedef enum { UPDI_CANCELLED, UPDI_FAILED } UpdInstAnswer;
void update_card_answer(UpdInstAnswer what, const char *msg);
/* The app leaves for the system page of "Install unknown apps", and Android may end it there: the next start offers the
 * version again at once instead of a day later. */
void update_expect_return(void);
/* UpdateApi.info for /api/update (httpd thread; reads a snapshot under the module's lock). install_failed: the page
 * asked /api/update/install, which this edition refuses (phase "error", message "disabled"). */
void update_write_json(struct JsonW *w, int install_failed, const char *version, const char *device, const char *os);

#endif
