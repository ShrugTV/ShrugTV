/* LINK: tapi.c model.c clock.c crypto.c jw.c fsutil.c utf.c unicode_tables.c */
/*
 * Unit test of sign-in, tokens and profile (src/twitch/account.c), P13: URLEncoder form bodies, the scopes
 * (login_misc-4), the obfuscated priv/auth.json and the 0.6.x migration, the device code grant (TwitchDeviceAuth.poll
 * mapping, no invented expiry), the login page's loop as a step machine on a fake clock (max(interval,2), slow_down +5 s,
 * denied/expired -> new code with the old one kept, unreachable -> 5 s, remaining minutes every 15 s, cancel), the
 * refresh rules (15 min margin, 401 single flight, tokens never deleted, an expired token refreshed before the Helix
 * request), sign-out with revoke, and the profile answers.
 * Network, store and kernel are fakes below; wall time is SHRUG_FAKE_NOW.
 */
#define SDL_MAIN_HANDLED
#include "account.h"
#include "app.h"
#include "clock.h"
#include "events.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "twitch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECKS(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_ ? a_ : "(null)", b_ ? b_ : "(null)")) { printf("FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, a_, b_); fails++; } } while (0)

#define T0 1796061851000LL                     /* 2026-11-30T18:04:11Z */

/* ---- SDL and kernel fakes ---- */
Uint32 SDL_GetTicks(void) { return 0; }
void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
SDL_mutex *SDL_CreateMutex(void) { static int m; return (SDL_mutex *)&m; }
int SDL_LockMutex(SDL_mutex *m) { (void)m; return 0; }
int SDL_UnlockMutex(SDL_mutex *m) { (void)m; return 0; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
int app_is_main_thread(void) { return 1; }
void app_thread_violation(const char *file, int line) { printf("thread violation %s:%d\n", file, line); fails++; }
void app_post(void (*fn)(void *), void *ud) { fn(ud); }
void app_dirty(void) { }
static int acc_events, last_event_a;
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    if (ev == EV_ACCOUNT) { acc_events++; last_event_a = a; }
    if (free_fn) free_fn(data);
}
static char data_dir[600];
const char *app_data_dir(void) { return data_dir; }
void io_submit(void (*fn)(void *), void *ud) { fn(ud); }
int jobs_cancelled(void) { return 0; }

#define MAXT 16
static struct { void (*fn)(void *); void *ud; Uint32 ms, period; } tm[MAXT + 1];
AppTimer app_timer(Uint32 ms, void (*fn)(void *), void *ud)
{
    for (int i = 1; i <= MAXT; i++) if (!tm[i].fn) { tm[i].fn = fn; tm[i].ud = ud; tm[i].ms = ms; tm[i].period = 0; return i; }
    return 0;
}
AppTimer app_every(Uint32 ms, void (*fn)(void *), void *ud)
{
    AppTimer t = app_timer(ms, fn, ud);
    if (t) tm[t].period = ms;
    return t;
}
void app_timer_cancel(AppTimer t) { if (t > 0 && t <= MAXT) tm[t].fn = NULL; }
/* the one-shot timer pending (the flow has at most one), or 0 */
static Uint32 pending_ms(void)
{
    for (int i = 1; i <= MAXT; i++) if (tm[i].fn && !tm[i].period) return tm[i].ms;
    return 0;
}
static void fire_one_shot(void)
{
    for (int i = 1; i <= MAXT; i++)
        if (tm[i].fn && !tm[i].period) {
            void (*f)(void *) = tm[i].fn;
            void *ud = tm[i].ud;
            clock_fake_advance(tm[i].ms);
            tm[i].fn = NULL;
            f(ud);
            return;
        }
}

typedef struct { JobRun run; JobDone done; void *ud; } FJob;
static FJob q[32];
static int nq;
Job *jobs_submit(JobPrio p, unsigned group, const char *tag, JobRun run, JobDone done, void *ud)
{
    (void)p; (void)group; (void)tag;
    q[nq++] = (FJob){ run, done, ud };
    return (Job *)&q[nq - 1];
}
static void run_jobs(void)
{
    while (nq) {
        FJob j = q[0];
        memmove(q, q + 1, sizeof q[0] * (size_t)--nq);
        j.run(j.ud);
        j.done(j.ud, 0);
    }
}

/* priv files in memory */
static char *priv_auth;
int priv_read(const char *name, char **json)
{
    *json = NULL;
    if (strcmp(name, "auth") || !priv_auth) return -1;
    *json = strdup(priv_auth);
    return 0;
}
int priv_write(const char *name, const char *json)
{
    if (strcmp(name, "auth")) return -1;
    free(priv_auth);
    priv_auth = strdup(json);
    return 0;
}

void td_metric(const char *n, double v) { (void)n; (void)v; }   /* account.c's testdrive word */

/* ---- network fake ---- */
typedef struct { const char *match; long status; const char *body; int used; } Ans;
static Ans answers[32];
static int n_answers;
static struct { char url[300], body[1200], headers[400]; } reqs[32];
static int n_reqs;
static void answer(const char *m, long st, const char *body) { answers[n_answers++] = (Ans){ m, st, body, 0 }; }
static void reset_net(void) { n_answers = n_reqs = 0; }
int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    memset(out, 0, sizeof *out);
    if (n_reqs < 32) {
        snprintf(reqs[n_reqs].url, sizeof reqs[0].url, "%s", url);
        snprintf(reqs[n_reqs].body, sizeof reqs[0].body, "%s", o->body ? o->body : "");
        reqs[n_reqs].headers[0] = 0;
        for (int i = 0; o->headers && o->headers[i]; i++) {
            strncat(reqs[n_reqs].headers, o->headers[i], sizeof reqs[0].headers - strlen(reqs[n_reqs].headers) - 2);
            strcat(reqs[n_reqs].headers, "|");
        }
        n_reqs++;
    }
    for (int i = 0; i < n_answers; i++) {
        if (answers[i].used || !strstr(url, answers[i].match)) continue;
        answers[i].used = 1;
        out->status = answers[i].status;
        if (answers[i].body) { out->data = strdup(answers[i].body); out->len = strlen(answers[i].body); }
        return 0;
    }
    return -1;
}
void buf_free(Buf *b) { free(b->data); b->data = NULL; b->len = 0; }

/* ---- helpers ---- */
static void use_dir(const char *name)
{
    char tmp[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(data_dir, sizeof data_dir, "%sshrug_p13_%lu_%s/", tmp, (unsigned long)GetCurrentProcessId(), name);
    fs_mkdirs(data_dir);
    char p[700];
    fs_remove(fs_join(p, sizeof p, data_dir, "auth.json"));
    free(priv_auth);
    priv_auth = NULL;
    memset(tm, 0, sizeof tm);
    nq = 0;
}
static void put_legacy(const char *text)
{
    char p[700];
    fs_write_atomic(fs_join(p, sizeof p, data_dir, "auth.json"), text, strlen(text));
}
static char *read_legacy(void)
{
    char p[700];
    return fs_read_all(fs_join(p, sizeof p, data_dir, "auth.json"), NULL);
}
static Sj *priv_plain(void)
{
    char *t = priv_auth ? acc__deobfuscate(priv_auth) : NULL;
    Sj *o = sj_parse(t);
    free(t);
    return o;
}

/* ---- tests ---- */

static void test_form_and_obfuscation(void)
{
    char out[200];
    tw__form_enc("user:read:chat user:write:chat user:read:follows", out, sizeof out);
    CHECKS(out, "user%3Aread%3Achat+user%3Awrite%3Achat+user%3Aread%3Afollows");
    tw__form_enc("a.b-c*d_e~/=", out, sizeof out);
    CHECKS(out, "a.b-c*d_e%7E%2F%3D");
    const char *plain = "{\"access\":\"secret-token\",\"n\":\"\xc3\xa4\"}";
    char *o = acc__obfuscate(plain);
    CHECK(o && !strstr(o, "secret-token"));
    char *back = acc__deobfuscate(o);
    CHECKS(back, plain);
    free(back);
    char *o2 = acc__obfuscate(plain);
    CHECK(o2 && strcmp(o, o2));                      /* a new nonce every time */
    free(o2);
    free(o);
    CHECK(acc__deobfuscate("{\"access\":\"x\"}") == NULL);
    CHECK(acc__deobfuscate("garbage") == NULL);
}

static void test_migration_and_mirror(void)
{
    use_dir("mig");
    put_legacy("{\"access\":\"a1\",\"refresh\":\"r1\",\"expiresAt\":1796065451,\"userId\":\"42\",\"userName\":\"Rered\xc3\xa4\"}\n");
    reset_net();
    answer("helix/users", 200, "{\"data\":[{\"id\":\"42\",\"login\":\"rered\",\"display_name\":\"ReRed\",\"profile_image_url\":\"https://a/p.png\"}]}");
    acc_events = 0;
    CHECK(acc_init() == 0);
    Account a;
    acc_copy(&a);
    CHECK(a.signed_in);
    CHECKS(a.user_id, "42");
    CHECKS(a.display_name, "Rered\xc3\xa4");                /* 0.6.x name until the profile comes */
    char tok[64];
    CHECK(acc_token(tok, sizeof tok) == 0);
    CHECKS(tok, "a1");
    Sj *p = priv_plain();                            /* migrated into priv/auth.json at once */
    CHECK(p != NULL);
    CHECKS(sj_str(p, "refresh"), "r1");
    CHECK(sj_ll(p, "expiresAt", 0) == 1796065451000LL);
    /* the plain token as a JSON string: a bare "a1" turns up in the random ciphertext now and then */
    CHECK(strstr(priv_auth, "\"a1\"") == NULL);
    sj_free(p);
    char *m = read_legacy();                         /* PC: the plain mirror stays, with savedAt */
    CHECK(m && strstr(m, "\"savedAt\":"));
    free(m);
    /* the start job: the refresh check (expiry in 60 min: nothing) and the profile (no login kept by 0.6.x) */
    run_jobs();
    CHECK(n_reqs == 1);
    CHECKS(reqs[0].url, "https://api.twitch.tv/helix/users");
    acc_copy(&a);
    CHECKS(a.login, "rered"); CHECKS(a.display_name, "ReRed"); CHECKS(a.avatar, "https://a/p.png");
    CHECKS(a.kept_display_name, "ReRed");
    CHECK(acc_profile_loaded() && acc_events == 1);

    /* next start: priv wins over a mirror of the same age; the kept display name shows at once */
    reset_net();
    CHECK(acc_init() == 0);
    acc_copy(&a);
    CHECKS(a.display_name, "ReRed"); CHECKS(a.login, "rered");
    run_jobs();
    CHECK(n_reqs == 0);                              /* login and id known: no profile request at start */

    /* a drive walk handed a refreshed token back through the mirror: newer savedAt wins */
    put_legacy("{\"access\":\"a9\",\"refresh\":\"r9\",\"expiresAt\":0,\"userId\":\"42\",\"userName\":\"ReRed\",\"savedAt\":9999999999999}");
    CHECK(acc_init() == 0);
    CHECK(acc_token(tok, sizeof tok) == 0);
    CHECKS(tok, "a9");
    run_jobs();
    /* an older mirror loses */
    put_legacy("{\"access\":\"old\",\"refresh\":\"r0\",\"expiresAt\":0,\"userId\":\"42\",\"savedAt\":1}");
    CHECK(acc_init() == 0);
    acc_token(tok, sizeof tok);
    CHECKS(tok, "a9");
    run_jobs();
}

static void test_device_grant(void)
{
    use_dir("dev");
    acc_init();
    run_jobs();
    DeviceCode dc;
    reset_net();
    answer("oauth2/device", 200, "{\"device_code\":\"DC\",\"user_code\":\"ABCD-EFGH\",\"verification_uri\":\"https://www.twitch.tv/activate?device-code=ABCD-EFGH\"}");
    CHECK(acc__device_request(&dc) == 0);
    CHECKS(reqs[0].body, "client_id=" SHRUG_CLIENT_ID "&scopes=user%3Aread%3Achat+user%3Awrite%3Achat+user%3Aread%3Afollows");
    CHECKS(reqs[0].headers, "Content-Type: application/x-www-form-urlencoded; charset=utf-8|");
    CHECK(dc.interval == 5 && dc.expires_in == 0 && dc.expires_at_ms == wall_ms());   /* no invented 1800 s */
    CHECKS(dc.user_code, "ABCD-EFGH");
    clock_fake_advance(1);
    reset_net();
    CHECK(acc__device_poll(&dc) == ACC_POLL_EXPIRED && n_reqs == 0);    /* expired before sending */
    dc.expires_at_ms = wall_ms() + 600000;
    const char *msgs[][2] = {
        { "{\"status\":400,\"message\":\"authorization_pending\"}", "pending" },
        { "{\"status\":400,\"message\":\"slow_down\"}", "slow" },
        { "{\"status\":400,\"message\":\"access_denied\"}", "denied" },
        { "{\"status\":400,\"message\":\"invalid device code\"}", "expired" },
        { "{\"status\":400,\"message\":\"something else\"}", "error" },
    };
    AccPoll want[] = { ACC_POLL_PENDING, ACC_POLL_SLOW_DOWN, ACC_POLL_DENIED, ACC_POLL_EXPIRED, ACC_POLL_ERROR };
    for (int i = 0; i < 5; i++) {
        reset_net();
        answer("oauth2/token", 400, msgs[i][0]);
        CHECK(acc__device_poll(&dc) == want[i]);
    }
    CHECK(strstr(reqs[0].body, "&device_code=DC&grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code"));
    reset_net();
    CHECK(acc__device_poll(&dc) == ACC_POLL_ERROR);                    /* no answer */
    reset_net();
    answer("oauth2/token", 200, "{\"access_token\":\"AT\",\"refresh_token\":\"RT\",\"scope\":[\"user:read:chat\"],\"token_type\":\"bearer\"}");
    CHECK(acc__device_poll(&dc) == ACC_POLL_OK);
    char tok[64];
    CHECK(acc_token(tok, sizeof tok) == 0);
    CHECKS(tok, "AT");
    Sj *p = priv_plain();
    CHECK(p && sj_ll(p, "expiresAt", -1) == 0 && !sj_bool(p, "loggedOut", 1));   /* no expires_in: 0 = unknown */
    CHECKS(sj_str(p, "refresh"), "RT");
    sj_free(p);
}

static void test_login_flow(void)
{
    use_dir("flow");
    acc_init();
    run_jobs();
    DeviceFlow f;
    reset_net();
    acc_login_start();
    acc_login_state(&f);
    CHECK(f.status == DF_REQUESTING && !f.user_code[0]);
    answer("oauth2/device", 200, "{\"device_code\":\"D1\",\"user_code\":\"CODE1\",\"verification_uri\":\"https://v/1\",\"interval\":1,\"expires_in\":1800}");
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_WAITING && f.interval_s == 2);                 /* max(interval, 2) */
    CHECKS(f.user_code, "CODE1"); CHECKS(f.verification_uri, "https://v/1");
    CHECK(f.remaining_min == 30);
    CHECK(pending_ms() == 2000);
    /* remaining minutes step every 15 s from the code's arrival */
    clock_fake_advance(14999);
    acc_login_state(&f);
    CHECK(f.remaining_min == 30);
    clock_fake_advance(1);
    acc_login_state(&f);
    CHECK(f.remaining_min == 29);
    /* pending */
    answer("oauth2/token", 400, "{\"message\":\"authorization_pending\"}");
    fire_one_shot();
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_WAITING && pending_ms() == 2000);
    /* slow_down: +5 s, status unchanged */
    answer("oauth2/token", 400, "{\"message\":\"slow_down\"}");
    fire_one_shot();
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_WAITING && f.interval_s == 7 && pending_ms() == 7000);
    /* error: same code, same spacing */
    answer("oauth2/token", 500, "{\"message\":\"internal\"}");
    fire_one_shot();
    run_jobs();
    CHECK(pending_ms() == 7000);
    /* denied: new code at once, the old one stays until it comes */
    reset_net();
    answer("oauth2/token", 400, "{\"message\":\"access_denied\"}");
    fire_one_shot();
    q[0].run(q[0].ud);                                /* only the poll */
    q[0].done(q[0].ud, 0);
    memmove(q, q + 1, sizeof q[0] * (size_t)--nq);
    acc_login_state(&f);
    CHECK(f.status == DF_DENIED && nq == 1 && !pending_ms());
    CHECKS(f.user_code, "CODE1");
    /* the new request finds Twitch unreachable: error, last code kept, again after 5 s */
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_ERROR && pending_ms() == 5000);
    CHECKS(f.user_code, "CODE1");
    answer("oauth2/device", 200, "{\"device_code\":\"D2\",\"user_code\":\"CODE2\",\"verification_uri\":\"https://v/2\",\"expires_in\":600}");
    fire_one_shot();
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_WAITING && f.interval_s == 5 && f.remaining_min == 10);   /* interval missing: 5 */
    CHECKS(f.user_code, "CODE2");
    /* cancel: a late answer is dropped */
    answer("oauth2/token", 200, "{\"access_token\":\"LATE\"}");
    fire_one_shot();
    acc_login_cancel();
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_IDLE && !pending_ms());
    /* the late poll itself still saved its token (the request was sent): only the state machine ignores it */
    /* OK closes the flow and tells the app */
    reset_net();
    acc_events = 0;
    acc_login_start();
    answer("oauth2/device", 200, "{\"device_code\":\"D3\",\"user_code\":\"C3\",\"interval\":5,\"expires_in\":1800}");
    run_jobs();
    answer("oauth2/token", 200, "{\"access_token\":\"AT3\",\"refresh_token\":\"RT3\",\"expires_in\":14400}");
    fire_one_shot();
    run_jobs();
    acc_login_state(&f);
    CHECK(f.status == DF_DONE && acc_events == 1 && !pending_ms());
    char tok[64];
    acc_token(tok, sizeof tok);
    CHECKS(tok, "AT3");
}

static void test_refresh_and_sign_out(void)
{
    use_dir("ref");
    acc_init();
    run_jobs();
    reset_net();
    answer("oauth2/token", 200, "{\"access_token\":\"A1\",\"refresh_token\":\"R1\",\"expires_in\":3600}");
    DeviceCode dc = { "D", "C", "", 5, 600, wall_ms() + 600000 };
    CHECK(acc__device_poll(&dc) == ACC_POLL_OK);
    /* timer run: 60 min left, nothing */
    reset_net();
    for (int i = 1; i <= MAXT; i++) if (tm[i].fn && tm[i].period == 600000) tm[i].fn(tm[i].ud);
    run_jobs();
    CHECK(n_reqs == 0);
    /* 14 min left: refresh */
    clock_fake_advance(46 * 60000);
    answer("oauth2/token", 200, "{\"access_token\":\"A2\",\"refresh_token\":\"R2\",\"expires_in\":3600}");
    for (int i = 1; i <= MAXT; i++) if (tm[i].fn && tm[i].period == 600000) tm[i].fn(tm[i].ud);
    run_jobs();
    CHECK(n_reqs == 1);
    CHECK(strstr(reqs[0].body, "grant_type=refresh_token&refresh_token=R1"));
    char tok[64];
    acc_token(tok, sizeof tok);
    CHECKS(tok, "A2");
    /* 401 with an older token: the stored one, no refresh */
    char fresh[64];
    reset_net();
    CHECK(acc__refresh_on_401("A1", fresh, sizeof fresh) == 0 && n_reqs == 0);
    CHECKS(fresh, "A2");
    /* 401 with the current token: refresh. No answer and 5xx are no refusal: the next 401 tries again */
    CHECK(acc__refresh_on_401("A2", fresh, sizeof fresh) == -1 && n_reqs == 1);
    answer("oauth2/token", 503, "");
    CHECK(acc__refresh_on_401("A2", fresh, sizeof fresh) == -1 && n_reqs == 2);
    answer("oauth2/token", 429, "{\"status\":429,\"message\":\"Too Many Requests\"}");
    CHECK(acc__refresh_on_401("A2", fresh, sizeof fresh) == -1 && n_reqs == 3);
    /* refused (400) keeps both tokens (login_misc-8) and is not sent again */
    answer("oauth2/token", 400, "{\"status\":400,\"message\":\"Invalid refresh token\"}");
    CHECK(acc__refresh_on_401("A2", fresh, sizeof fresh) == -1 && n_reqs == 4);
    CHECK(acc_token(tok, sizeof tok) == 0);
    CHECKS(tok, "A2");
    Sj *p = priv_plain();
    CHECKS(sj_str(p, "refresh"), "R2");
    sj_free(p);
    answer("oauth2/token", 200, "{\"access_token\":\"AX\",\"expires_in\":3600}");
    for (int i = 0; i < 6; i++) CHECK(acc__refresh_on_401("A2", fresh, sizeof fresh) == -1);
    CHECK(acc_refresh_now() == -1);
    clock_fake_advance(60 * 60000);                  /* the timer's refresh (expired) skips it too */
    for (int i = 1; i <= MAXT; i++) if (tm[i].fn && tm[i].period == 600000) tm[i].fn(tm[i].ud);
    run_jobs();
    CHECK(n_reqs == 4);
    acc_token(tok, sizeof tok);
    CHECKS(tok, "A2");
    /* a new sign-in brings a new refresh token: that one is sent */
    reset_net();
    answer("oauth2/token", 200, "{\"access_token\":\"A3\",\"refresh_token\":\"R3\",\"expires_in\":3600}");
    DeviceCode dc2 = { "D", "C", "", 5, 600, wall_ms() + 600000 };
    CHECK(acc__device_poll(&dc2) == ACC_POLL_OK && n_reqs == 1);
    answer("oauth2/token", 200, "{\"access_token\":\"A4\",\"expires_in\":3600}");
    CHECK(acc_refresh_now() == 0 && n_reqs == 2);
    CHECK(strstr(reqs[1].body, "refresh_token=R3") != NULL);
    acc_token(tok, sizeof tok);
    CHECKS(tok, "A4");
    p = priv_plain();
    CHECKS(sj_str(p, "refresh"), "R3");              /* no refresh_token in the answer: the old one stays */
    sj_free(p);

    /* profile answers */
    char err[64];
    reset_net();
    answer("helix/users", 500, "{\"error\":\"Internal\",\"status\":500,\"message\":\"boom\"}");
    CHECK(acc_load_profile(err, sizeof err) == -1);
    CHECKS(err, "boom");
    answer("helix/users", 503, "");
    CHECK(acc_load_profile(err, sizeof err) == -1);
    CHECKS(err, "HTTP 503");
    CHECK(acc_load_profile(err, sizeof err) == -2);   /* no answer */
    answer("helix/users", 200, "{\"data\":[]}");
    CHECK(acc_load_profile(err, sizeof err) == 0 && !acc_profile_loaded());
    answer("helix/users", 401, "{}");
    answer("oauth2/token", 400, "{}");
    CHECK(acc_load_profile(err, sizeof err) == 0);    /* 401 after a failed refresh: signed out, tokens kept */
    CHECK(acc_signed_in());
    answer("helix/users", 200, "{\"data\":[{\"id\":\"7\",\"login\":\"me\",\"display_name\":\"Me\"}]}");
    CHECK(acc_load_profile(err, sizeof err) == 1 && acc_profile_loaded());
    answer("helix/users", 200, "{\"data\":[]}");
    CHECK(acc_load_profile(err, sizeof err) == 1);    /* empty now: signed in, a profile came earlier */

    /* sign-out: tokens and user fields gone, both revoked on a worker, mirror removed */
    reset_net();
    acc_events = 0;
    answer("oauth2/revoke", 200, "");
    answer("oauth2/revoke", 200, "");
    acc_sign_out(1);
    CHECK(!acc_signed_in() && acc_token(tok, sizeof tok) == -1 && acc_events == 1 && last_event_a == 0);
    Account a;
    acc_copy(&a);
    CHECK(!a.user_id[0] && !a.login[0] && !a.display_name[0]);
    CHECK(acc_profile_loaded());                     /* Android keeps userProfileLoaded (login_misc.md 3.2) */
    char *m = read_legacy();
    CHECK(m == NULL);
    free(m);
    p = priv_plain();
    CHECK(p && sj_bool(p, "loggedOut", 0) && !sj_str(p, "access")[0]);
    sj_free(p);
    run_jobs();
    CHECK(n_reqs == 2);
    CHECKS(reqs[0].body, "client_id=" SHRUG_CLIENT_ID "&token=A4");
    CHECKS(reqs[1].body, "client_id=" SHRUG_CLIENT_ID "&token=R3");
    /* after a restart: still signed out */
    acc_init();
    run_jobs();
    CHECK(!acc_signed_in());
}

/*: a token past its expiry is refreshed before the Helix request, not after its 401 */
static void test_expired_before_request(void)
{
    use_dir("exp");
    acc_init();
    run_jobs();
    reset_net();
    answer("oauth2/token", 200, "{\"access_token\":\"E1\",\"refresh_token\":\"S1\",\"expires_in\":3600}");
    DeviceCode dc = { "D", "C", "", 5, 600, wall_ms() + 600000 };
    CHECK(acc__device_poll(&dc) == ACC_POLL_OK);
    char err[64];
    /* valid: no refresh in front */
    reset_net();
    CHECK(acc__refresh_if_expired() == 0 && n_reqs == 0);
    answer("helix/users", 200, "{\"data\":[{\"id\":\"7\",\"login\":\"me\",\"display_name\":\"Me\"}]}");
    CHECK(acc_load_profile(err, sizeof err) == 1 && n_reqs == 1);
    /* expired (the background timer did not run, e.g. after a standby): token first, then one Helix request */
    clock_fake_advance(61 * 60000);
    reset_net();
    answer("oauth2/token", 200, "{\"access_token\":\"E2\",\"refresh_token\":\"S2\",\"expires_in\":3600}");
    answer("helix/users", 200, "{\"data\":[{\"id\":\"7\",\"login\":\"me\",\"display_name\":\"Me\"}]}");
    CHECK(acc_load_profile(err, sizeof err) == 1);
    CHECK(n_reqs == 2);
    CHECK(strstr(reqs[0].url, "oauth2/token") && strstr(reqs[0].body, "refresh_token=S1"));
    CHECK(strstr(reqs[1].url, "helix/users") && strstr(reqs[1].headers, "Bearer E2"));
    /* the next request finds the new expiry: no second POST */
    CHECK(acc__refresh_if_expired() == 0 && n_reqs == 2);
    /* expired again and the refresh fails (5xx): the request still goes, and for 30 s no POST in front of others */
    clock_fake_advance(61 * 60000);
    reset_net();
    answer("oauth2/token", 503, "");
    CHECK(acc__refresh_if_expired() == -1 && n_reqs == 1);
    CHECK(acc__refresh_if_expired() == 0 && n_reqs == 1);
    clock_fake_advance(31 * 1000);
    answer("oauth2/token", 200, "{\"access_token\":\"E3\",\"expires_in\":3600}");
    CHECK(acc__refresh_if_expired() == 1 && n_reqs == 2);
    char tok[64];
    acc_token(tok, sizeof tok);
    CHECKS(tok, "E3");
    /* unknown expiry (0): never in front, only a 401 refreshes (login_misc-v3) */
    reset_net();
    answer("oauth2/token", 200, "{\"access_token\":\"E4\"}");
    CHECK(acc_refresh_now() == 0 && n_reqs == 1);
    clock_fake_advance(24 * 3600000LL);
    CHECK(acc__refresh_if_expired() == 0 && n_reqs == 1);
}

int main(void)
{
    _putenv("SHRUG_FAKE_NOW=1796061851000");
    CHECK(wall_ms() == T0);
    test_form_and_obfuscation();
    test_migration_and_mirror();
    test_device_grant();
    test_login_flow();
    test_refresh_and_sign_out();
    test_expired_before_request();
    printf("test_account: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
