/* CONTRACT v1 - owner: P00b, implemented by P13. Destination: src/twitch/account.h.
 * Sign-in (device code flow), tokens, refresh, revoke, profile (login_misc.md 2-4, 17).
 * Scopes: "user:read:chat user:write:chat user:read:follows" (login_misc-4). Expiry 0 = unknown: only a 401 refreshes
 * (login_misc-v3). A failed refresh never deletes tokens. Tokens live in priv/auth.json (obfuscated, login_misc-24).
 * A sign-in Twitch refuses for good (401 and a refused refresh token) counts as signed out everywhere here;
 * acc_login_dead() tells the two apart. */
#ifndef SHRUG_ACCOUNT_H
#define SHRUG_ACCOUNT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int signed_in;
    char user_id[24], login[64], display_name[96], avatar[320];   /* display names may be CJK (3 B per char) */
    char kept_display_name[96];   /* the "kept display name" pair of User.xml (login_misc-7) */
} Account;

int  acc_init(void);                          /* REGISTER_INIT: loads priv/auth.json, starts the 10 min refresh timer */
const Account *acc_get(void);                 /* main thread */
void acc_copy(Account *out);                  /* any thread */
int  acc_signed_in(void);                     /* any thread */
int  acc_token(char *out, size_t n);          /* any thread; 0 = a user token is available */
/* worker; after a 401: refresh with the current token, 0 = ok. Single flight: refresh tokens are single-use, so when
 * several threads get a 401 at once only the first refreshes; the others wait for it and use its result (a caller
 * whose token is already older than the stored one just retries without refreshing). */
int  acc_refresh_now(void);
/* worker; before a Helix request (tapi.c): a token at or within a minute of its known expiry is
 * refreshed first, single flight; after a failed attempt the next one waits 30 s. 1 = refreshed, 0 = nothing to do,
 * -1 = failed. Expiry 0 (unknown): never, only a 401 refreshes. */
int  acc__refresh_if_expired(void);
void acc_sign_out(int revoke);                /* revokes both tokens at Twitch on a worker (login_misc-6), EV_ACCOUNT;
                                                 not answered: kept in priv/revoke.json and sent again for 7 days */

/* Device code flow as a non-blocking state machine on the ui lane (login_misc-3, login_misc-v4). */
typedef enum {
    DF_IDLE, DF_REQUESTING, DF_WAITING, DF_SLOW_DOWN, DF_DENIED, DF_EXPIRED, DF_ERROR, DF_DONE
} DeviceFlowStatus;
typedef struct {
    DeviceFlowStatus status;
    char user_code[16];
    char verification_uri[160];   /* QR content (login page) */
    int interval_s;               /* max(interval, 2); slow_down adds 5 */
    int64_t expires_at_ms;
    int remaining_min;            /* shown, updated every 15 s */
    char error[128];
} DeviceFlow;
void acc_login_start(void);                   /* denied/expired restart with a new code automatically */
void acc_login_state(DeviceFlow *out);        /* main thread copy */
void acc_login_cancel(void);

/* v1 append (P13, cr_P13.md 1) */
int  acc_load_profile(char *err, size_t n);   /* worker: GET helix/users (3000 ms); 1 signed in, 0 signed out or the
                                                 sign-in expired, -1 error (err = message or "HTTP n"), -2 not
                                                 reachable (also: token expired and id.twitch.tv did not answer) */
int  acc_profile_loaded(void);                /* any thread: AppState.userProfileLoaded */

/* v1 append */
int  acc_login_dead(void);                    /* any thread: 1 = there is a sign-in, but Twitch refused its token and
                                                 the refresh; until a new sign-in, a sign-out or the next start.
                                                 EV_ACCOUNT 0 comes once when it happens */
#define EV_ACC_REVOKE_OPEN (1000 + 100 * 13 + 0)     /* = EV_PKG(13, 0): the user signed out, Twitch did not answer */

#endif
