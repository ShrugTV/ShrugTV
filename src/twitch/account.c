/*
 * Sign-in, tokens, refresh, revoke and profile (account.h; P13). Android: TwitchDeviceAuth.kt,
 * Http.kt (authenticator), SessionStore.kt, UserSession.kt, SecretStore.kt (login_misc.md 2-4).
 *
 * Storage: priv/auth.json (store.h private file, never exported), obfuscated (login_misc-24; there is no keystore on
 * webOS, so this only keeps the tokens out of plain sight). It holds what Android keeps in User.xml: both tokens,
 * TOKEN_EXPIRES_AT (0 = unknown), USER_ID, USER_NAME (login), USER_DISPLAY_NAME/USER_DISPLAY_LOGIN (the kept display
 * name, login_misc-7) and USER_LOGGED_OUT. The 0.6.x client kept a plain auth.json in the data folder: it is migrated
 * at the first start. The PC build also writes that plain file as a mirror; tools/build.py's sync_auth used it until
 * 2026-12-21 and now hands back only priv/auth.json, to the portable test app.
 *
 * Threads: the token state sits behind a spin lock (any thread); refreshes are single flight behind one mutex
 * (refresh tokens are single-use); files are written on the main thread through priv_write (app_post) and the io lane.
 */
#include "account.h"
#include "app.h"
#include "clock.h"
#include "crypto.h"
#include "events.h"
#include "fsutil.h"
#include "jobs.h"
#include "jw.h"
#include "log.h"
#include "net.h"
#include "reg.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "twitch.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SHRUG_CLIENT_ID
#define SHRUG_CLIENT_ID ""
#endif

#define TAG "account"
#define SCOPES "user:read:chat user:write:chat user:read:follows"     /* login_misc-4 */
#define REFRESH_MARGIN_MS (15LL * 60 * 1000)
#define REFRESH_EVERY_MS (10u * 60 * 1000)
#define FORM_CT "Content-Type: application/x-www-form-urlencoded; charset=utf-8"
#define OBF_KEY "ShrugTV/webOS/auth/v1"

static struct {
    char access[256], refresh[256];
    int64_t expires_at;                 /* TOKEN_EXPIRES_AT, epoch ms, 0 = unknown (login_misc-v3) */
    char user_id[24], login[64], display[96], avatar[320];
    char kept_name[96], kept_login[64]; /* USER_DISPLAY_NAME / USER_DISPLAY_LOGIN */
    int logged_out, profile_loaded;
} A;
static SDL_SpinLock lock;
static SDL_mutex *refresh_mx;
static SDL_SpinLock refresh_mx_init;
static int legacy_present;              /* the 0.6.x auth.json was there at start (TV: removed once migrated) */
/* The refresh token Twitch refused (a 4xx answer to the refresh grant, e.g. 400 "Invalid refresh token"), memory only,
 * behind `lock`: it is not sent again in this process, so a dead sign-in costs one token POST instead of one per Helix
 * 401 (7 POSTs in 30 s on the TV). A new refresh token (sign-in, a newer mirror) differs and is
 * tried; no answer and 5xx are not a refusal. Tokens stay stored as before (login_misc-8); a restart tries once more. */
static char refused[256];
static unsigned refresh_posts;          /* token POSTs of the refresh grant, behind `lock` (testdrive acc_refresh_posts) */
static Account snapshot;                /* acc_get() */

static void cp(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

const char *acc__client_id(void) { return SHRUG_CLIENT_ID; }

void tw__form_enc(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t k = 0;
    for (; s && *s && k + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '*' || c == '_')
            out[k++] = (char)c;
        else if (c == ' ') out[k++] = '+';
        else { out[k++] = '%'; out[k++] = hex[c >> 4]; out[k++] = hex[c & 15]; }
    }
    if (n) out[k < n ? k : n - 1] = 0;
}

static SDL_mutex *rmx(void)
{
    if (!refresh_mx) {
        SDL_AtomicLock(&refresh_mx_init);
        if (!refresh_mx) refresh_mx = SDL_CreateMutex();
        SDL_AtomicUnlock(&refresh_mx_init);
    }
    return refresh_mx;
}

/* SessionStore.keptDisplayName: the kept name only if it belongs to this login (ignoring case). */
static const char *kept_for(const char *login, const char *name, const char *klogin)
{
    if (!login[0] || strlen(klogin) != strlen(login)) return "";
    for (size_t i = 0; login[i]; i++) {                 /* equals(ignoreCase); logins are ASCII */
        char a = login[i], b = klogin[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return "";
    }
    return name;
}

/* ---- obfuscation: XOR with SHA-256(key | nonce | block counter), base64 ---- */

static void keystream_xor(const unsigned char nonce[16], unsigned char *d, size_t n)
{
    unsigned char in[sizeof OBF_KEY - 1 + 16 + 4], ks[32];
    memcpy(in, OBF_KEY, sizeof OBF_KEY - 1);
    memcpy(in + sizeof OBF_KEY - 1, nonce, 16);
    for (size_t off = 0, blk = 0; off < n; off += 32, blk++) {
        unsigned char *c = in + sizeof OBF_KEY - 1 + 16;
        c[0] = (unsigned char)(blk >> 24); c[1] = (unsigned char)(blk >> 16); c[2] = (unsigned char)(blk >> 8); c[3] = (unsigned char)blk;
        sha256(in, sizeof in, ks);
        for (size_t i = 0; i < 32 && off + i < n; i++) d[off + i] ^= ks[i];
    }
}

char *acc__obfuscate(const char *plain)
{
    size_t n = strlen(plain);
    unsigned char nonce[16];
    if (rand_bytes(nonce, sizeof nonce) != 0) for (int i = 0; i < 16; i++) nonce[i] = (unsigned char)(rand() & 255);
    unsigned char *d = malloc(n ? n : 1);
    size_t cap = n * 4 / 3 + 128;
    char *b = malloc(cap), nb[32];
    char *out = malloc(cap + 64);
    if (!d || !b || !out) { free(d); free(b); free(out); return NULL; }
    memcpy(d, plain, n);
    keystream_xor(nonce, d, n);
    base64_enc(nonce, sizeof nonce, nb, sizeof nb);
    base64_enc(d, n, b, cap);
    snprintf(out, cap + 64, "{\"v\":1,\"n\":\"%s\",\"d\":\"%s\"}", nb, b);
    free(d);
    free(b);
    return out;
}

/* NULL when the text is not ours or broken (SecretStore: a value that cannot be decrypted reads as empty). */
char *acc__deobfuscate(const char *text)
{
    Sj *o = sj_parse(text);
    if (!o || sj_num(o, "v") != 1) { sj_free(o); return NULL; }
    unsigned char nonce[16];
    const char *d64 = sj_str(o, "d");
    size_t cap = strlen(d64) + 4;
    unsigned char *d = malloc(cap + 1);
    int nn = base64_dec(sj_str(o, "n"), nonce, sizeof nonce);
    int dn = d ? base64_dec(d64, d, cap) : -1;
    sj_free(o);
    if (nn != 16 || dn < 0) { free(d); return NULL; }
    keystream_xor(nonce, d, (size_t)dn);
    d[dn] = 0;
    return (char *)d;
}

/* ---- persistence ---- */

typedef struct { char *priv; char *mirror; int remove_mirror; } SaveSnap;

static char *legacy_path(char *out, size_t n) { return fs_join(out, n, app_data_dir(), "auth.json"); }

#ifdef SHRUG_DESKTOP
static void io_write_mirror(void *ud)
{
    char *text = ud, p[1024];
    legacy_path(p, sizeof p);
    if (fs_write_atomic(p, text, strlen(text)) != 0) LOGW(TAG, "could not write the auth.json mirror");
    free(text);
}

static void io_remove_mirror(void *ud)
{
    (void)ud;
    char p[1024];
    fs_remove(legacy_path(p, sizeof p));
}
#else
/* TV: the 0.6.x file goes only when the private file is on disk (the io lane writes in order). */
static void io_drop_legacy(void *ud)
{
    (void)ud;
    char p[1024], d[1024], q[1024];
    fs_join(d, sizeof d, app_data_dir(), "priv");
    if (fs_exists(fs_join(q, sizeof q, d, "auth.json"))) fs_remove(legacy_path(p, sizeof p));
}
#endif

static void save_main(void *ud)
{
    SaveSnap *s = ud;
    if (s->priv && priv_write("auth", s->priv) != 0) LOGE(TAG, "could not store the sign-in");
#ifdef SHRUG_DESKTOP
    if (s->mirror) { io_submit(io_write_mirror, s->mirror); s->mirror = NULL; }
    else if (s->remove_mirror) io_submit(io_remove_mirror, NULL);
#else
    if (legacy_present) { io_submit(io_drop_legacy, NULL); legacy_present = 0; }
#endif
    free(s->priv);
    free(s->mirror);
    free(s);
}

/* Any thread: writes the current state (priv file, PC mirror) through the main thread. */
static void save(void)
{
    int64_t now = wall_ms();
    JsonW w, m;
    jw_init(&w, 0);
    jw_init(&m, 0);
    SDL_AtomicLock(&lock);
    jw_obj(&w);
    jw_kstr(&w, "access", A.access);
    jw_kstr(&w, "refresh", A.refresh);
    jw_kint(&w, "expiresAt", A.expires_at);
    jw_kstr(&w, "userId", A.user_id);
    jw_kstr(&w, "login", A.login);
    jw_kstr(&w, "keptDisplayName", A.kept_name);
    jw_kstr(&w, "keptDisplayLogin", A.kept_login);
    jw_kbool(&w, "loggedOut", A.logged_out);
    jw_kint(&w, "savedAt", now);
    jw_end(&w);
    int mirror = A.access[0] && !A.logged_out;
    if (mirror) {                                     /* the 0.6.x form: expiresAt in seconds, userName = display */
        jw_obj(&m);
        jw_kstr(&m, "access", A.access);
        jw_kstr(&m, "refresh", A.refresh);
        jw_kint(&m, "expiresAt", A.expires_at / 1000);
        jw_kstr(&m, "userId", A.user_id);
        jw_kstr(&m, "userName", A.display);
        jw_kint(&m, "savedAt", now);
        jw_end(&m);
    }
    SDL_AtomicUnlock(&lock);
    SaveSnap *s = calloc(1, sizeof *s);
    char *plain = jw_take(&w, NULL);
    if (s && plain) {
        s->priv = acc__obfuscate(plain);
#ifdef SHRUG_DESKTOP
#ifdef SHRUG_WINDOWS
        mirror = 0;                  /* the plain copy is for the PC test build's tools */
#endif
        if (mirror) s->mirror = jw_take(&m, NULL);
        else s->remove_mirror = 1;
#endif
    }
    if (plain) { memset(plain, 0, strlen(plain)); free(plain); }
    jw_free(&w);
    jw_free(&m);
    if (s) app_post(save_main, s);
}

static void load_from_priv(const Sj *o)
{
    cp(A.access, sizeof A.access, sj_str(o, "access"));
    cp(A.refresh, sizeof A.refresh, sj_str(o, "refresh"));
    A.expires_at = sj_ll(o, "expiresAt", 0);
    cp(A.user_id, sizeof A.user_id, sj_str(o, "userId"));
    cp(A.login, sizeof A.login, sj_str(o, "login"));
    cp(A.kept_name, sizeof A.kept_name, sj_str(o, "keptDisplayName"));
    cp(A.kept_login, sizeof A.kept_login, sj_str(o, "keptDisplayLogin"));
    A.logged_out = sj_bool(o, "loggedOut", 0);
    /* SessionStore.loadFromPrefs: the kept name shows at once unless signed out */
    cp(A.display, sizeof A.display, A.logged_out ? "" : kept_for(A.login, A.kept_name, A.kept_login));
}

/* The 0.6.x auth.json (twitch.c): access, refresh, expiresAt (s), userId, userName (display name); the PC mirror adds
 * savedAt (ms). The login was not kept: the start profile request fills it. */
static void load_from_legacy(const Sj *o)
{
    memset(&A, 0, sizeof A);
    cp(A.access, sizeof A.access, sj_str(o, "access"));
    cp(A.refresh, sizeof A.refresh, sj_str(o, "refresh"));
    long long s = sj_ll(o, "expiresAt", 0);
    A.expires_at = s > 0 ? s * 1000 : 0;
    cp(A.user_id, sizeof A.user_id, sj_str(o, "userId"));
    cp(A.display, sizeof A.display, sj_str(o, "userName"));
}

/* Which file holds the sign-in: priv/auth.json, unless (PC) the mirror is newer - a drive walk handed a refreshed
 * token back through it - or (both builds) there is no private file yet (first start after 0.6.x). */
static void load(void)
{
    char *t = NULL, p[1024];
    memset(&A, 0, sizeof A);
    Sj *pv = NULL, *lg = NULL;
    if (priv_read("auth", &t) == 0 && t) {
        char *plain = acc__deobfuscate(t);
        if (plain) { pv = sj_parse(plain); memset(plain, 0, strlen(plain)); free(plain); }
        else LOGW(TAG, "priv/auth.json does not decode: signed out");
    }
    free(t);
    t = fs_read_all(legacy_path(p, sizeof p), NULL);
    if (t) { lg = sj_parse(t); memset(t, 0, strlen(t)); free(t); }
    legacy_present = lg != NULL;
    int use_legacy = lg && sj_str(lg, "access")[0] && (!pv
#ifdef SHRUG_DESKTOP
        || !sj_has(lg, "savedAt") || sj_ll(lg, "savedAt", 0) > sj_ll(pv, "savedAt", 0)
#endif
        );
    if (use_legacy) {
        LOGI(TAG, "sign-in taken from auth.json%s", pv ? " (newer than priv/auth.json)" : " (0.6.x)");
        load_from_legacy(lg);
    } else if (pv) {
        load_from_priv(pv);
    }
    sj_free(pv);
    sj_free(lg);
    if (use_legacy) save();
#ifndef SHRUG_DESKTOP
    else if (legacy_present && pv) { io_submit(io_drop_legacy, NULL); legacy_present = 0; }
#endif
}

/* ---- token state ---- */

static void fill(Account *a)
{
    memset(a, 0, sizeof *a);
    a->signed_in = A.access[0] && !A.logged_out;      /* Session.isLoggedIn */
    cp(a->user_id, sizeof a->user_id, A.user_id);
    cp(a->login, sizeof a->login, A.login);
    cp(a->display_name, sizeof a->display_name, A.display);
    cp(a->avatar, sizeof a->avatar, A.avatar);
    cp(a->kept_display_name, sizeof a->kept_display_name, kept_for(A.login, A.kept_name, A.kept_login));
}

const Account *acc_get(void)
{
    ASSERT_MAIN();
    SDL_AtomicLock(&lock);
    fill(&snapshot);
    SDL_AtomicUnlock(&lock);
    return &snapshot;
}

void acc_copy(Account *out)
{
    SDL_AtomicLock(&lock);
    fill(out);
    SDL_AtomicUnlock(&lock);
}

int acc_signed_in(void)
{
    SDL_AtomicLock(&lock);
    int r = A.access[0] && !A.logged_out;
    SDL_AtomicUnlock(&lock);
    return r;
}

int acc_profile_loaded(void)
{
    SDL_AtomicLock(&lock);
    int r = A.profile_loaded;
    SDL_AtomicUnlock(&lock);
    return r;
}

int acc_token(char *out, size_t n)
{
    SDL_AtomicLock(&lock);
    int ok = A.access[0] && !A.logged_out;
    if (out && n) cp(out, n, ok ? A.access : "");
    SDL_AtomicUnlock(&lock);
    return ok ? 0 : -1;
}

/* TwitchDeviceAuth.save: new access token, the refresh token if one came, expiry (0 when none), logged-out off. */
static void apply_tokens(const Sj *o)
{
    long long in = sj_ll(o, "expires_in", 0);
    int64_t now = wall_ms();
    SDL_AtomicLock(&lock);
    cp(A.access, sizeof A.access, sj_str(o, "access_token"));
    if (sj_has(o, "refresh_token")) cp(A.refresh, sizeof A.refresh, sj_str(o, "refresh_token"));
    A.expires_at = in > 0 ? now + in * 1000 : 0;
    A.logged_out = 0;
    SDL_AtomicUnlock(&lock);
    LOGI(TAG, "token saved, valid %lld s", in);
    save();
}

/* POST a form to id.twitch.tv; the parsed answer or NULL (no answer, empty or not JSON: Android post() -> null). */
static Sj *post_form(const char *url, const char *body, NetPrio prio, long *status)
{
    static const char *const h[] = { FORM_CT, NULL };
    NetOpts o = { prio, 15000, h, body, NULL, 0 };     /* Http.kt: connect 10 s, read 15 s */
    Buf b;
    memset(&b, 0, sizeof b);
    net_request_ex(url, &o, &b);
    if (status) *status = b.status;
    Sj *r = b.data && b.len ? sj_parse_n(b.data, b.len) : NULL;
    if (b.data) memset(b.data, 0, b.len);
    buf_free(&b);
    if (r && r->type != SJ_OBJ) { sj_free(r); r = NULL; }
    return r;
}

/* A 4xx answer of id.twitch.tv to the refresh grant: Twitch refused this token (400 "Invalid refresh token"); a
 * timeout (408) and rate limiting (429) are not about the token. */
static int refusal(long st) { return st >= 400 && st < 500 && st != 408 && st != 429; }

/* With refresh_mx held: 1 when this refresh token was refused before. */
static int is_refused(const char *refresh)
{
    SDL_AtomicLock(&lock);
    int r = refused[0] && !strcmp(refused, refresh);
    SDL_AtomicUnlock(&lock);
    return r;
}

/* refreshNow (with refresh_mx held): success saves like a login; failure only logs - tokens are never deleted. A token
 * Twitch refused is remembered and not sent again (is_refused). */
static int do_refresh(const char *refresh)
{
    if (is_refused(refresh)) return -1;
    /* a test copy of someone's sign-in must never refresh: Twitch hands out a new refresh token and the old one, still
     * in the original, is dead from then on */
    const char *nr = getenv("SHRUG_NO_TOKEN_REFRESH");
    if (nr && nr[0] && strcmp(nr, "0")) {
        LOGW(TAG, "refresh skipped (SHRUG_NO_TOKEN_REFRESH)");
        return -1;
    }
    char cid[96], ref[768], body[1024];
    tw__form_enc(acc__client_id(), cid, sizeof cid);
    tw__form_enc(refresh, ref, sizeof ref);
    snprintf(body, sizeof body, "client_id=%s&grant_type=refresh_token&refresh_token=%s", cid, ref);
    long st = 0;
    SDL_AtomicLock(&lock);
    refresh_posts++;
    SDL_AtomicUnlock(&lock);
    Sj *o = post_form("https://id.twitch.tv/oauth2/token", body, NETP_VISIBLE, &st);
    memset(body, 0, sizeof body);
    if (o && sj_has(o, "access_token")) {
        apply_tokens(o);
        sj_free(o);
        return 0;
    }
    int no = refusal(st);
    LOGW(TAG, "refresh failed: %s%s", o && sj_has(o, "message") ? sj_str(o, "message") : st ? "HTTP error" : "network",
         no ? " (refused: not sent again until a new sign-in)" : "");
    if (no) {
        SDL_AtomicLock(&lock);
        cp(refused, sizeof refused, refresh);
        SDL_AtomicUnlock(&lock);
    }
    sj_free(o);
    return -1;
}

int acc__refresh_on_401(const char *failed, char *fresh, size_t n)
{
    if (fresh && n) fresh[0] = 0;
    SDL_LockMutex(rmx());
    char cur[256], ref[256];
    SDL_AtomicLock(&lock);
    cp(cur, sizeof cur, A.logged_out ? "" : A.access);
    cp(ref, sizeof ref, A.refresh);
    SDL_AtomicUnlock(&lock);
    int rc = -1;
    if (cur[0] && strcmp(cur, failed ? failed : "")) {
        cp(fresh, n, cur);                              /* another thread refreshed meanwhile */
        rc = 0;
    } else if (ref[0] && do_refresh(ref) == 0) {
        acc_token(fresh, n);
        rc = 0;
    }
    SDL_UnlockMutex(rmx());
    memset(ref, 0, sizeof ref);
    return rc;
}

int acc_refresh_now(void)
{
    char cur[256], fresh[256];
    acc_token(cur, sizeof cur);
    int r = acc__refresh_on_401(cur, fresh, sizeof fresh);
    memset(fresh, 0, sizeof fresh);
    return r;
}

/* refreshIfNeeded: only with a known expiry, both tokens, and less than 15 min left. */
static int refresh_if_needed(void)
{
    SDL_LockMutex(rmx());
    char ref[256];
    SDL_AtomicLock(&lock);
    int64_t exp = A.expires_at;
    int have = A.access[0] && A.refresh[0];
    cp(ref, sizeof ref, A.refresh);
    SDL_AtomicUnlock(&lock);
    int r = 0;
    if (exp != 0 && have && exp - wall_ms() <= REFRESH_MARGIN_MS) r = do_refresh(ref) == 0 ? 1 : -1;
    SDL_UnlockMutex(rmx());
    memset(ref, 0, sizeof ref);
    return r;
}

/* Before a Helix request (tapi.c): a token at or past its expiry is refreshed first, on the
 * calling worker. The 10 min timer runs as a background job, so after a long standby the first requests of a start went
 * out with the dead token: 4 of 33 starts sent three Helix requests of ~230 ms each into a 401, then refreshed. Single
 * flight like the 401 path: the first caller refreshes under refresh_mx, the others wait and find the new expiry. After
 * a failed attempt (no network, a refused token) the next one waits EXPIRED_RETRY_MS, so a dead sign-in does not put a
 * token POST in front of every request; the 401 path still runs as before. 1 = refreshed, 0 = nothing to do, -1 =
 * failed. */
#define EXPIRED_MARGIN_MS (60LL * 1000)
#define EXPIRED_RETRY_MS (30LL * 1000)
static int64_t expired_failed_at;       /* wall_ms of the last failed attempt, behind `lock` */

int acc__refresh_if_expired(void)
{
    int64_t now = wall_ms();
    SDL_AtomicLock(&lock);
    int due = A.expires_at != 0 && A.access[0] && A.refresh[0] && !A.logged_out &&
              A.expires_at - now <= EXPIRED_MARGIN_MS &&
              (!expired_failed_at || now - expired_failed_at >= EXPIRED_RETRY_MS);
    SDL_AtomicUnlock(&lock);
    if (!due) return 0;
    SDL_LockMutex(rmx());
    char ref[256];
    SDL_AtomicLock(&lock);
    int64_t exp = A.expires_at;
    int have = A.access[0] && A.refresh[0] && !A.logged_out;
    /* the holder may have just failed (no network): do not queue one 15 s POST per waiter behind it */
    int paused = expired_failed_at && wall_ms() - expired_failed_at < EXPIRED_RETRY_MS;
    cp(ref, sizeof ref, A.refresh);
    SDL_AtomicUnlock(&lock);
    int r = 0;
    if (!paused && exp != 0 && have && exp - wall_ms() <= EXPIRED_MARGIN_MS) {   /* still due: nobody refreshed meanwhile */
        r = do_refresh(ref) == 0 ? 1 : -1;
        SDL_AtomicLock(&lock);
        expired_failed_at = r < 0 ? wall_ms() : 0;
        SDL_AtomicUnlock(&lock);
        LOGI(TAG, "token expired before a request: refresh %s", r > 0 ? "ok" : "failed");
    }
    SDL_UnlockMutex(rmx());
    memset(ref, 0, sizeof ref);
    return r;
}

static void refresh_run(void *ud) { (void)ud; refresh_if_needed(); }
static void no_done(void *ud, int dropped) { (void)ud; (void)dropped; }

/* startAutoRefresh: first run at once, then every 10 min for the whole process life (also in the background). */
static void refresh_tick(void *ud)
{
    (void)ud;
    jobs_submit(JP_BACKGROUND, 0, "acc-refresh", refresh_run, no_done, NULL);
}

/* ---- profile (UserSession.loadUserProfile, HomeData.loadProfile) ---- */

int acc_load_profile(char *err, size_t n)
{
    if (err && n) err[0] = 0;
    if (acc_token(NULL, 0) != 0) return 0;              /* no token: LoggedOut without a request */
    TapiOpts o = { NETP_VISIBLE, 3000, 0 };       /* HelixApi TIMEOUT_MS */
    Buf b;
    tapi__helix_raw(&o, "GET", "users", NULL, &b);
    long st = b.status;
    if (st == 0) { buf_free(&b); return -2; }
    if (st == 401) { buf_free(&b); return 0; }
    Sj *root = b.data && b.len ? sj_parse_n(b.data, b.len) : NULL;
    buf_free(&b);
    int r;
    if (st != 200) {
        const char *m = sj_str(root, "message");
        if (m[0]) cp(err, n, m);
        else if (err && n) snprintf(err, n, "HTTP %ld", st);
        r = -1;
    } else if (!root) {
        r = acc_profile_loaded() ? 1 : 0;               /* empty answer */
    } else if (sj_get(root, "error")) {
        if (sj_ll(root, "status", 0) == 401) r = 0;
        else { cp(err, n, sj_str(root, "message")); r = -1; }
    } else {
        Sj *u = sj_at(sj_get(root, "data"), 0);
        if (!u || u->type != SJ_OBJ) {
            r = acc_profile_loaded() ? 1 : 0;           /* empty data: nothing changes (UserSession.kt:186-188) */
        } else {
            SDL_AtomicLock(&lock);
            cp(A.user_id, sizeof A.user_id, sj_str(u, "id"));
            cp(A.login, sizeof A.login, sj_str(u, "login"));
            cp(A.display, sizeof A.display, sj_str(u, "display_name"));
            cp(A.avatar, sizeof A.avatar, sj_str(u, "profile_image_url"));
            if (A.display[0]) {                         /* the pair kept for the next start's greeting */
                cp(A.kept_name, sizeof A.kept_name, A.display);
                cp(A.kept_login, sizeof A.kept_login, A.login);
            }
            A.profile_loaded = 1;
            SDL_AtomicUnlock(&lock);
            save();
            app_emit(EV_ACCOUNT, 1, NULL, NULL);
            r = 1;
        }
    }
    sj_free(root);
    return r;
}

static void profile_run(void *ud) { char e[160]; (void)ud; acc_load_profile(e, sizeof e); }

/* ---- sign-out (Dialogs.logOut, TwitchDeviceAuth.forgetTokens/revoke) ---- */

typedef struct { char access[256], refresh[256]; } RevokePair;

static void revoke_run(void *ud)
{
    RevokePair *p = ud;
    char cid[96], tok[768], body[1024];
    tw__form_enc(acc__client_id(), cid, sizeof cid);
    const char *list[2] = { p->access, p->refresh };
    for (int i = 0; i < 2; i++) {
        if (!list[i][0]) continue;
        tw__form_enc(list[i], tok, sizeof tok);
        snprintf(body, sizeof body, "client_id=%s&token=%s", cid, tok);
        long st = 0;
        Sj *o = post_form("https://id.twitch.tv/oauth2/revoke", body, NETP_BACKGROUND, &st);
        sj_free(o);
        LOGI(TAG, "revoke: HTTP %ld", st);
    }
    memset(body, 0, sizeof body);
    memset(tok, 0, sizeof tok);
}

static void revoke_done(void *ud, int dropped)
{
    (void)dropped;
    memset(ud, 0, sizeof(RevokePair));
    free(ud);
}

void acc_sign_out(int revoke)
{
    RevokePair *p = calloc(1, sizeof *p);
    SDL_AtomicLock(&lock);
    if (p) { cp(p->access, sizeof p->access, A.access); cp(p->refresh, sizeof p->refresh, A.refresh); }
    memset(A.access, 0, sizeof A.access);
    memset(A.refresh, 0, sizeof A.refresh);
    A.expires_at = 0;
    A.user_id[0] = A.login[0] = A.display[0] = 0;
    A.kept_name[0] = A.kept_login[0] = 0;
    A.logged_out = 1;
    memset(refused, 0, sizeof refused);
    /* Android does not reset userProfileLoaded or the avatar here (login_misc.md 3.2): kept 1:1 */
    SDL_AtomicUnlock(&lock);
    save();
    if (p && revoke && (p->access[0] || p->refresh[0])) {
        if (!jobs_submit(JP_BACKGROUND, 0, NULL, revoke_run, revoke_done, p)) revoke_done(p, 1);
    } else if (p) {
        revoke_done(p, 1);
    }
    app_emit(EV_ACCOUNT, 0, NULL, NULL);
}

/* ---- device code grant (TwitchDeviceAuth.requestCode / poll) ---- */

int acc__device_request(DeviceCode *dc)
{
    memset(dc, 0, sizeof *dc);
    char cid[96], sc[160], body[400];
    tw__form_enc(acc__client_id(), cid, sizeof cid);
    tw__form_enc(SCOPES, sc, sizeof sc);
    snprintf(body, sizeof body, "client_id=%s&scopes=%s", cid, sc);
    Sj *o = post_form("https://id.twitch.tv/oauth2/device", body, NETP_VISIBLE, NULL);
    if (!o || !sj_has(o, "device_code")) {
        LOGW(TAG, "no device code");
        sj_free(o);
        return -1;
    }
    cp(dc->device_code, sizeof dc->device_code, sj_str(o, "device_code"));
    cp(dc->user_code, sizeof dc->user_code, sj_str(o, "user_code"));
    cp(dc->verification_uri, sizeof dc->verification_uri, sj_str(o, "verification_uri"));
    dc->interval = sj_has(o, "interval") ? (int)sj_ll(o, "interval", 5) : 5;
    dc->expires_in = sj_has(o, "expires_in") ? (int)sj_ll(o, "expires_in", 0) : 0;
    dc->expires_at_ms = wall_ms() + (int64_t)dc->expires_in * 1000;
    sj_free(o);
    return 0;
}

AccPoll acc__device_poll(const DeviceCode *dc)
{
    if (wall_ms() > dc->expires_at_ms) return ACC_POLL_EXPIRED;
    char cid[96], sc[160], dcode[400], gt[120], body[1024];
    tw__form_enc(acc__client_id(), cid, sizeof cid);
    tw__form_enc(SCOPES, sc, sizeof sc);
    tw__form_enc(dc->device_code, dcode, sizeof dcode);
    tw__form_enc("urn:ietf:params:oauth:grant-type:device_code", gt, sizeof gt);
    snprintf(body, sizeof body, "client_id=%s&scopes=%s&device_code=%s&grant_type=%s", cid, sc, dcode, gt);
    Sj *o = post_form("https://id.twitch.tv/oauth2/token", body, NETP_VISIBLE, NULL);
    if (!o) return ACC_POLL_ERROR;
    AccPoll r;
    if (sj_has(o, "access_token")) {
        apply_tokens(o);
        r = ACC_POLL_OK;
    } else {
        const char *m = sj_str(o, "message");
        if (strstr(m, "authorization_pending")) r = ACC_POLL_PENDING;
        else if (strstr(m, "slow_down")) r = ACC_POLL_SLOW_DOWN;
        else if (strstr(m, "denied")) r = ACC_POLL_DENIED;
        else if (strstr(m, "invalid device code") || strstr(m, "expired")) r = ACC_POLL_EXPIRED;
        else { LOGW(TAG, "unexpected response: %s", m); r = ACC_POLL_ERROR; }
    }
    sj_free(o);
    return r;
}

/* ---- the login page's loop as a step machine (LoginActivity.kt:98-146, login_misc-3, login_misc-v4) ----
 * Main thread. Each network step is a JP_VISIBLE job on the ui lane, each pause an app timer, so no thread blocks
 * while the page is open. A generation number drops the results of a cancelled run. */

static struct {
    unsigned gen;
    int running;
    DeviceFlow st;
    DeviceCode code;
    int have_code;
    int spacing_s;
    int64_t code_at;               /* wall_ms() when the code arrived: the 15 s clock of the pill is keyed on it */
    AppTimer timer;
} F;

typedef struct { unsigned gen; DeviceCode dc; int ok; AccPoll poll; } FlowJob;

static void flow_request(void);
static void flow_poll(void);

static void timer_request(void *ud) { (void)ud; F.timer = 0; flow_request(); }
static void timer_poll(void *ud) { (void)ud; F.timer = 0; flow_poll(); }

static void request_run(void *ud) { FlowJob *j = ud; j->ok = acc__device_request(&j->dc) == 0; }

static void request_done(void *ud, int dropped)
{
    FlowJob *j = ud;
    if (!dropped && F.running && j->gen == F.gen) {
        if (!j->ok) {
            /* login_status_unreachable; the last code (if any) stays on screen; 5 s, then again */
            F.st.status = DF_ERROR;
            cp(F.st.error, sizeof F.st.error, "Twitch is not reachable");
            if (F.timer) app_timer_cancel(F.timer);
            F.timer = app_timer(5000, timer_request, NULL);
        } else {
            F.code = j->dc;
            F.have_code = 1;
            F.code_at = wall_ms();
            F.spacing_s = j->dc.interval > 2 ? j->dc.interval : 2;   /* max(interval, 2) */
            F.st.status = DF_WAITING;
            F.st.error[0] = 0;
            cp(F.st.user_code, sizeof F.st.user_code, j->dc.user_code);
            cp(F.st.verification_uri, sizeof F.st.verification_uri, j->dc.verification_uri);
            F.st.interval_s = F.spacing_s;
            F.st.expires_at_ms = j->dc.expires_at_ms;
            if (F.timer) app_timer_cancel(F.timer);
            F.timer = app_timer((Uint32)F.spacing_s * 1000, timer_poll, NULL);
        }
        app_dirty();
    }
    free(j);
}

static void flow_request(void)
{
    FlowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->gen = F.gen;
    if (!jobs_submit(JP_VISIBLE, 0, NULL, request_run, request_done, j)) free(j);
}

static void poll_run(void *ud) { FlowJob *j = ud; j->poll = acc__device_poll(&j->dc); }

static void poll_done(void *ud, int dropped)
{
    FlowJob *j = ud;
    if (!dropped && F.running && j->gen == F.gen) {
        switch (j->poll) {
        case ACC_POLL_OK:
            F.st.status = DF_DONE;                       /* the page closes; the next home load fetches the profile */
            F.running = 0;
            app_emit(EV_ACCOUNT, 1, NULL, NULL);
            break;
        case ACC_POLL_SLOW_DOWN:                         /* spacing += 5; the status text stays */
            F.spacing_s += 5;
            F.st.interval_s = F.spacing_s;
            F.timer = app_timer((Uint32)F.spacing_s * 1000, timer_poll, NULL);
            break;
        case ACC_POLL_DENIED:
        case ACC_POLL_EXPIRED:                           /* new code at once; old code and QR stay until it comes */
            F.st.status = j->poll == ACC_POLL_DENIED ? DF_DENIED : DF_EXPIRED;
            flow_request();
            break;
        case ACC_POLL_PENDING:
            F.st.status = DF_WAITING;
            F.timer = app_timer((Uint32)F.spacing_s * 1000, timer_poll, NULL);
            break;
        default:                                         /* ERROR: keep polling the same code */
            F.timer = app_timer((Uint32)F.spacing_s * 1000, timer_poll, NULL);
            break;
        }
        app_dirty();
    }
    free(j);
}

static void flow_poll(void)
{
    FlowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->gen = F.gen;
    j->dc = F.code;
    if (!jobs_submit(JP_VISIBLE, 0, NULL, poll_run, poll_done, j)) free(j);
}

void acc_login_start(void)
{
    ASSERT_MAIN();
    acc_login_cancel();
    F.running = 1;
    F.st.status = DF_REQUESTING;                         /* login_status_requesting */
    flow_request();
}

void acc_login_cancel(void)
{
    ASSERT_MAIN();
    F.gen++;
    if (F.timer) app_timer_cancel(F.timer);
    unsigned gen = F.gen;
    memset(&F, 0, sizeof F);
    F.gen = gen;
    F.st.status = DF_IDLE;
}

void acc_login_state(DeviceFlow *out)
{
    ASSERT_MAIN();
    *out = F.st;
    out->remaining_min = 0;
    if (F.have_code) {
        /* login_code_valid(rest): rest = floor((expiresAt - t) / 60000) >= 0, t stepping every 15 s from the code */
        int64_t since = wall_ms() - F.code_at;
        if (since < 0) since = 0;
        int64_t t = F.code_at + since / 15000 * 15000;
        int64_t rest = (F.st.expires_at_ms - t) / 60000;
        if (F.st.expires_at_ms - t < 0) rest = 0;
        out->remaining_min = (int)rest;
    }
}

#ifdef SHRUG_DESKTOP
#include "testdrive.h"

/* testdrive "acc_refresh_posts": reports the token POSTs of the refresh grant so far as the metric acc_refresh_posts
 * (`assert acc_refresh_posts <= 1`, tests/drive/P13/refused_refresh.td). */
REGISTER_TD("acc_refresh_posts", td_acc_refresh_posts);
int td_acc_refresh_posts(const char *td_args_)
{
    (void)td_args_;
    SDL_AtomicLock(&lock);
    unsigned n = refresh_posts;
    SDL_AtomicUnlock(&lock);
    td_metric("acc_refresh_posts", (double)n);
    return 0;
}
#endif

/* ---- start ---- */

int acc_init(void)
{
    load();
    app_every(REFRESH_EVERY_MS, refresh_tick, NULL);
    refresh_tick(NULL);
    /* MainApp.kt:70-77: a token but no user id -> profile in the background (also after the 0.6.x migration, which
     * kept no login) */
    SDL_AtomicLock(&lock);
    int need = A.access[0] && !A.logged_out && (!A.user_id[0] || !A.login[0]);
    SDL_AtomicUnlock(&lock);
    if (need) jobs_submit(JP_BACKGROUND, 0, "acc-profile", profile_run, no_done, NULL);
    return 0;
}
REGISTER_INIT(acc_init, INIT_ACCOUNT);
