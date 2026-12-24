/* LINK: crypto.c */
/*
 * src/chat/sevenws.c when memory or threads run out. An allocation that fails while a personal
 * set is entered, or a load that cannot start, leaves no entry behind and touches nothing that was freed (map_put gave
 * the value back, both callers went on with it); the chatter's next message tries again. And libcurl's functions, which
 * the two socket threads ask for at the same time, are looked up once. The file is included with its own calloc,
 * realloc, strdup and pthread_create, the rest of the app is faked. python tools/build.py test --only test_sevenws_mem
 */
#define SDL_MAIN_HANDLED
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <curl/curl.h>

static int fail_at;                 /* the n-th allocation or thread from here on fails, 0 = none */
static int fails(void) { return fail_at > 0 && --fail_at == 0; }
static void *few_calloc(size_t n, size_t s) { return fails() ? NULL : calloc(n, s); }
static void *few_realloc(void *p, size_t n) { return fails() ? NULL : realloc(p, n); }
static char *few_strdup(const char *s) { return fails() ? NULL : strdup(s); }
static int few_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    return fails() ? 11 : pthread_create(t, a, fn, arg);       /* EAGAIN */
}
#define calloc few_calloc
#define realloc few_realloc
#define strdup few_strdup
#define pthread_create few_create
#include "sevenws.c"
#undef calloc
#undef realloc
#undef strdup
#undef pthread_create

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- fakes ---- */
static volatile LONG fetches, lookups;
static int applied;                 /* emotes_personal_set calls */
int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    (void)url; (void)o;
    memset(out, 0, sizeof *out);
    out->status = 404;
    InterlockedIncrement(&fetches);
    return 0;
}
void buf_free(Buf *b) { free(b->data); b->data = NULL; }
int net_replaying(void) { return 1; }
void *net_curl_fn(const char *name) { (void)name; InterlockedIncrement(&lookups); Sleep(2); return NULL; }
const char *net_ca_path(void) { return ""; }
unsigned netstat_gen(void) { return 0; }
AppTimer app_every(Uint32 ms, void (*fn)(void *), void *ud) { (void)ms; (void)fn; (void)ud; return 1; }
void app_timer_cancel(AppTimer id) { (void)id; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
void td_metric(const char *n, double v) { (void)n; (void)v; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }
int emotes_parse_7tv(const char *json, EmoteList *out) { (void)json; (void)out; return 0; }
int emotes_parse_bttv(const char *json, EmoteList *out) { (void)json; (void)out; return 0; }
void emote_list_free(EmoteList *l) { free(l->v); memset(l, 0, sizeof *l); }
int emotes_channel_get(int provider, EmoteList *out) { (void)provider; memset(out, 0, sizeof *out); return 0; }
void emotes_channel_set(int provider, const EmoteList *l) { (void)provider; (void)l; }
void emotes_7tv_ids(char *set_id, char *user_id) { set_id[0] = user_id[0] = 0; }
void emotes_personal_set(const char *uid, const EmoteList *l) { (void)uid; (void)l; applied++; }
int emotes_personal_known(const char *uid) { (void)uid; return 0; }
void emotes_reload(unsigned providers) { (void)providers; }

#define OWNS(set, uid) \
    "{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"EMOTE_SET\",\"ref_id\":\"" set \
    "\",\"user\":{\"id\":\"U7\",\"connections\":[{\"id\":\"" uid "\",\"platform\":\"TWITCH\"}]}}}}}"

static void no_memory(void)
{
    sw_test_state("1", "SETC", "USERC", 1, 1, 1);
    sw_7tv_message(OWNS("PSET1", "777"));
    CHECK(S.u_set.n == 1);
    /* the chatter writes: the set, the map's table, the entry (with the table made), the key (with the table there),
     * the load's job, its thread */
    static const int at[] = { 1, 2, 3, 3, 4, 5 };
    for (int i = 0; i < 6; i++) {
        fail_at = at[i];
        sw_seen("777");
        CHECK(fail_at == 0);
        Sleep(30);                  /* a load runs on a thread of its own */
        CHECK(S.sets.n == 0 && fetches == 0);
    }
    /* the set arrives: the set, its entry, the key */
    for (int k = 1; k <= 3; k++) {
        fail_at = k;
        sw_personal_loaded("PSET1", "{}");
        CHECK(fail_at == 0 && S.sets.n == 0 && S.st.sets_loaded == 0 && applied == 0);
    }
    /* two chatters have it and the list of them fails for the first: the second one still gets the emotes */
    sw_7tv_message(OWNS("PSET1", "778"));
    CHECK(S.u_set.n == 2);
    fail_at = 4;
    sw_personal_loaded("PSET1", "{}");
    CHECK(fail_at == 0 && S.sets.n == 1 && S.st.sets_loaded == 1 && applied == 1);
    /* memory again: everything works */
    sw_personal_loaded("PSET1", "{}");
    CHECK(S.sets.n == 1 && S.st.sets_loaded == 2 && applied == 3);
    sw_7tv_message(OWNS("PSET2", "779"));
    sw_seen("779");
    for (int i = 0; i < 300 && !fetches; i++) Sleep(10);
    CHECK(fetches == 1);
}

static void *ask(void *arg) { return curl_ready() ? arg : NULL; }

static void curl_table(void)
{
    pthread_t t[8];
    for (int i = 0; i < 8; i++) CHECK(pthread_create(&t[i], NULL, ask, t) == 0);
    for (int i = 0; i < 8; i++) {
        void *ready = t;
        pthread_join(t[i], &ready);
        CHECK(ready == NULL);       /* none of the functions is there */
    }
    CHECK(lookups == 7);
}

int main(void)
{
    no_memory();
    curl_table();
    if (failures) printf("test_sevenws_mem: %d failed\n", failures);
    else printf("test_sevenws_mem: ok\n");
    return failures != 0;
}
