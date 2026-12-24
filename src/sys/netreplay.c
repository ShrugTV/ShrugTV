/* NEEDS-CONTRACT: net.h */
/*
 * Net record/replay of the PC build (P00a; net.h). net.c asks netreplay_lookup() before every request and hands every
 * real answer to netreplay_store(); both do nothing until replay or recording is switched on, by
 *   SHRUG_NET_REPLAY=<dir>   answer from the recording only: the network is never touched, a request without a
 *                            recording gets status 0 (no answer) and a "netreplay: miss" line on stderr;
 *   SHRUG_NET_RECORD=<dir>   go to the network and write every answer into <dir>;
 * or by net_set_replay() (testdrive "net <scenario>" / "net record <scenario>").
 * SHRUG_NET_OFFLINE=1 (build.py drive, every script that is not live): a request outside a replay is refused with
 * status 0 and counted, and the script fails at its end (netreplay_real_requests).
 * A recording is one file per request, <dir>/<16 hex>.http, named by the FNV-1a 64 hash of the key
 * "<METHOD> <url> <body hash>", plus an index.tsv for humans. No request header and no request body is written (so no
 * token or client id lands on disk); query values named token, sig, client_id, access_token, oauth_token,
 * refresh_token, device_code, code or client_secret become REDACTED in the key, and in the stored answers JSON values
 * of access_token, refresh_token, id_token, device_code and client_secret become "REDACTED" and IPv4 addresses
 * 0.0.0.0 (Twitch's playback tokens carry the viewer's address). Review a recording before committing it
 * (tests/net/README.md). On the TV build all of this compiles to no-ops.
 */
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(SHRUG_DESKTOP) || defined(SHRUG_ANDROID)
#include <ctype.h>
#ifdef _WIN32
#include <windows.h>

static SRWLOCK lock = SRWLOCK_INIT;
#define LOCK() AcquireSRWLockExclusive(&lock)
#define UNLOCK() ReleaseSRWLockExclusive(&lock)
static void mkdir1(const char *p) { CreateDirectoryA(p, NULL); }
static int is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static void replace_file(const char *from, const char *to) { MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING); }
static unsigned long thread_id(void) { return (unsigned long)GetCurrentThreadId(); }
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
/* The Android build replays the same recordings: POSIX in place of Win32 */
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&lock)
#define UNLOCK() pthread_mutex_unlock(&lock)
static void mkdir1(const char *p) { mkdir(p, 0755); }
static int is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static void replace_file(const char *from, const char *to) { rename(from, to); }
static unsigned long thread_id(void) { return (unsigned long)gettid(); }
static void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
#endif
static int configured;          /* env read once */
static int img_ms;              /* net_replay_images: delay of every picture answer */
static int data_ms;             /* net_replay_delay: delay of every other answer */
static char *img_fill;          /* ... and the bytes that answer a picture without a recording */
static size_t img_fill_len;
static int mode;                /* 0 off, 1 replay, 2 record */
static char dir[600];
static int refused;             /* real requests refused under SHRUG_NET_OFFLINE */

static const char *const SECRET_QUERY[] = { "token", "sig", "client_id", "access_token", "oauth_token",
                                            "refresh_token", "device_code", "code", "client_secret", NULL };
static const char *const SECRET_JSON[] = { "access_token", "refresh_token", "id_token", "device_code",
                                           "client_secret", NULL };

static unsigned long long fnv(const char *s, size_t n, unsigned long long h)
{
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
    return h;
}

/* mkdir1 makes only the last level: create every missing parent first (cr_P07.md 2). 0 = the folder exists. */
static int make_dirs(const char *path)
{
    char p[600];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p; *c; c++) {
        if ((*c != '/' && *c != '\\') || c == p || c[-1] == ':') continue;
        char keep = *c;
        *c = 0;
        mkdir1(p);
        *c = keep;
    }
    mkdir1(p);
    return is_dir(p) ? 0 : -1;
}

static void set_locked(const char *d, int record)
{
    configured = 1;
    if (!d || !*d) { mode = 0; dir[0] = 0; return; }
    snprintf(dir, sizeof dir, "%s", d);
    size_t n = strlen(dir);
    while (n && (dir[n - 1] == '/' || dir[n - 1] == '\\')) dir[--n] = 0;
    mode = record ? 2 : 1;
    if (record && make_dirs(dir) != 0) fprintf(stderr, "netreplay: cannot create the recording folder %s\n", dir);
    fprintf(stderr, "netreplay: %s %s\n", record ? "recording into" : "replaying from", dir);
}

void net_set_replay(const char *d, int record)
{
    LOCK();
    set_locked(d, record);
    UNLOCK();
}

static int current(char *out, size_t n)
{
    LOCK();
    if (!configured) {
        const char *rec = getenv("SHRUG_NET_RECORD"), *rep = getenv("SHRUG_NET_REPLAY");
        if (rec && *rec) set_locked(rec, 1);
        else set_locked(rep, 0);
    }
    int m = mode;
    snprintf(out, n, "%s", dir);
    UNLOCK();
    return m;
}

int net_replaying(void)
{
    char d[600];
    return current(d, sizeof d) == 1;
}

/* "<METHOD> <url with secret query values redacted> <body hash>" */
static void make_key(const char *url, const NetOpts *o, char *key, size_t n)
{
    const char *body = o ? o->body : NULL;
    const char *method = o && o->method ? o->method : body ? "POST" : "GET";
    size_t k = (size_t)snprintf(key, n, "%s ", method);
    const char *q = strchr(url, '?');
    size_t head = q ? (size_t)(q - url) + 1 : strlen(url);
    if (k + head >= n) head = n - k - 1;
    memcpy(key + k, url, head);
    k += head;
    key[k] = 0;
    while (q && *++q && k + 1 < n) {
        const char *amp = strchr(q, '&');
        size_t len = amp ? (size_t)(amp - q) : strlen(q);
        const char *eq = memchr(q, '=', len);
        size_t name = eq ? (size_t)(eq - q) : len;
        int secret = 0;
        for (int i = 0; SECRET_QUERY[i]; i++)
            if (strlen(SECRET_QUERY[i]) == name && !strncmp(q, SECRET_QUERY[i], name)) secret = 1;
        int w = secret ? snprintf(key + k, n - k, "%.*s=REDACTED%s", (int)name, q, amp ? "&" : "")
                       : snprintf(key + k, n - k, "%.*s%s", (int)len, q, amp ? "&" : "");
        k += (size_t)w < n - k ? (size_t)w : n - k - 1;
        q = amp;
    }
    snprintf(key + k, n - k, " %016llx", body ? fnv(body, strlen(body), 1469598103934665603ULL) : 0ULL);
}

static void file_of(const char *d, const char *key, char *path, size_t n)
{
    snprintf(path, n, "%s/%016llx.http", d, fnv(key, strlen(key), 1469598103934665603ULL));
}

/* The usher address ends in p = rand() % 6 (tw_playback.c), and which number comes depends on how many starts the thread
 * did before: a recording under any other digit answers too. */
static FILE *open_any_p(const char *d, char *key)
{
    char path[700], *p = strstr(key, "&p=");
    if (!p || p[3] < '0' || p[3] > '9') return NULL;
    char own = p[3];
    FILE *f = NULL;
    for (p[3] = '0'; !f && p[3] <= '9'; p[3]++) {
        file_of(d, key, path, sizeof path);
        f = fopen(path, "rb");
    }
    p[3] = own;
    return f;
}

/* <dir>/default.tsv answers what was never recorded, one line "<status>\t<start of the key>\t<body>": home asks every
 * followed channel for its clips, and "no clips" is another answer than "no network". */
static int default_answer(const char *d, const char *key, Buf *out)
{
    char path[700], line[1024];
    snprintf(path, sizeof path, "%s/default.tsv", d);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    while (!out->data && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *start = strchr(line, '\t'), *body = start ? strchr(start + 1, '\t') : NULL;
        if (!body) continue;
        *start++ = 0;
        *body++ = 0;
        if (strncmp(key, start, strlen(start))) continue;
        out->status = atol(line);
        out->len = strlen(body);
        out->data = malloc(out->len + 1);
        if (out->data) memcpy(out->data, body, out->len + 1);
    }
    fclose(f);
    return out->data != NULL;
}

/* Replayed pictures as over a slow line: every answer to a NETP_IMAGE request waits delay_ms,
 * and one without a recording gets the bytes of fill_path (a JPEG) with status 200 instead of a miss. So a drive script
 * measures the order of the image queue with a row of a hundred cards whose pictures were never recorded. 0/NULL =
 * off. */
void net_replay_images(int delay_ms, const char *fill_path)
{
    char *data = NULL;
    size_t len = 0;
    FILE *f = fill_path && *fill_path ? fopen(fill_path, "rb") : NULL;
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        data = n > 0 ? malloc((size_t)n) : NULL;
        if (data) len = fread(data, 1, (size_t)n, f);
        fclose(f);
    } else if (fill_path && *fill_path) {
        fprintf(stderr, "netreplay: no fill picture %s\n", fill_path);
    }
    LOCK();
    free(img_fill);              /* a thread that copied the old one copied it under the lock */
    img_fill = data;
    img_fill_len = len;
    img_ms = delay_ms > 0 ? delay_ms : 0;
    UNLOCK();
}

void net_replay_delay(int delay_ms)
{
    LOCK();
    data_ms = delay_ms > 0 ? delay_ms : 0;
    UNLOCK();
}

int netreplay_real_requests(void);
int netreplay_real_requests(void)
{
    LOCK();
    int n = refused;
    UNLOCK();
    return n;
}

static int lookup(const char *url, const NetOpts *o, Buf *out)
{
    char d[600], key[2048], path[700];
    int m = current(d, sizeof d);
    if (m == 2) return 0;
    if (m == 0) {
        const char *e = getenv("SHRUG_NET_OFFLINE");
        if (!e || !*e || *e == '0') return 0;
        LOCK();
        refused++;
        UNLOCK();
        make_key(url, o, key, sizeof key);
        fprintf(stderr, "netreplay: real request refused, the script is offline: %s\n", key);
        memset(out, 0, sizeof *out);
        out->data = calloc(1, 1);
        return 1;
    }
    make_key(url, o, key, sizeof key);
    file_of(d, key, path, sizeof path);
    memset(out, 0, sizeof *out);
    int image = o && o->prio == NETP_IMAGE;
    if (image) {
        LOCK();
        int ms = img_ms;
        UNLOCK();
        if (ms) sleep_ms(ms);
    } else {
        LOCK();
        int ms = data_ms;
        UNLOCK();
        if (ms) sleep_ms(ms);
    }
    FILE *f = fopen(path, "rb");
    if (!f) f = open_any_p(d, key);
    if (!f && image) {
        LOCK();
        if (img_fill && (out->data = malloc(img_fill_len + 1)) != NULL) {
            memcpy(out->data, img_fill, img_fill_len);
            out->data[img_fill_len] = 0;
            out->len = img_fill_len;
            out->status = 200;
        }
        UNLOCK();
        if (out->data) return 1;
    }
    if (!f && default_answer(d, key, out)) return 1;
    if (!f) {
        /* a GraphQL key ends in the hash of its body, so say what was asked; other bodies may hold a token */
        const char *q = o && o->body && strstr(url, "//gql.") ? o->body : "";
        fprintf(stderr, "netreplay: miss %s%s%.160s\n", key, *q ? " " : "", q);
        out->data = calloc(1, 1);
        return 1;
    }
    char line[2100];
    long status = 0;
    size_t len = 0;
    while (fgets(line, sizeof line, f) && line[0] != '\n') {
        if (!strncmp(line, "status ", 7)) status = atol(line + 7);
        else if (!strncmp(line, "length ", 7)) len = (size_t)atoll(line + 7);
    }
    out->data = malloc(len + 1);
    if (out->data) {
        out->len = feof(f) || ferror(f) ? 0 : fread(out->data, 1, len, f);
        out->data[out->len] = 0;
    }
    out->status = status;
    fclose(f);
    return 1;
}

/* Requests being answered now, the simulated delay included: the test clock waits for them (testdrive.c td_sleep) */
static int running;
int netreplay_running(void);
int netreplay_running(void) { return __atomic_load_n(&running, __ATOMIC_ACQUIRE); }

int netreplay_lookup(const char *url, const NetOpts *o, Buf *out)
{
    __atomic_add_fetch(&running, 1, __ATOMIC_ACQ_REL);
    int r = lookup(url, o, out);
    __atomic_sub_fetch(&running, 1, __ATOMIC_ACQ_REL);
    return r;
}

/*: a scenario folder that does not exist ("net offline") simulates a network outage, its name
 * the kind ("dns", "timeout", else offline); a miss in a real recording is a plain failure. NetErr values of net.h. */
NetErr netreplay_miss_kind(void);
NetErr netreplay_miss_kind(void)
{
    char d[600];
    if (current(d, sizeof d) != 1) return NETE_OTHER;
    if (is_dir(d)) return NETE_OTHER;
    const char *b = d + strlen(d);
    while (b > d && b[-1] != '/' && b[-1] != '\\') b--;
    if (!strcmp(b, "dns")) return NETE_DNS;
    if (!strcmp(b, "timeout")) return NETE_TIMEOUT;
    return NETE_OFFLINE;
}

/* JSON string values of secret names and IPv4 addresses, replaced in place (the length may only shrink) */
static size_t redact(char *s, size_t n)
{
    for (int i = 0; SECRET_JSON[i]; i++) {
        char pat[48];
        snprintf(pat, sizeof pat, "\"%s\"", SECRET_JSON[i]);
        for (char *p = strstr(s, pat); p; p = strstr(p + 1, pat)) {
            char *v = p + strlen(pat);
            while (*v == ' ' || *v == ':') v++;
            if (*v != '"') continue;
            char *end = v + 1;
            while (*end && *end != '"') end += *end == '\\' && end[1] ? 2 : 1;
            if (!*end || (size_t)(end - v - 1) < 8) continue;
            memcpy(v + 1, "REDACTED", 8);
            memmove(v + 9, end, strlen(end) + 1);
        }
    }
    n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i]) || (i && (isalnum((unsigned char)s[i - 1]) || s[i - 1] == '.'))) continue;
        int parts = 0;
        size_t j = i;
        while (parts < 4) {
            size_t d0 = j;
            while (j < n && isdigit((unsigned char)s[j]) && j - d0 < 3) j++;
            if (j == d0) break;
            parts++;
            if (parts < 4 && j < n && s[j] == '.') j++;
            else break;
        }
        if (parts == 4 && (j >= n || (!isalnum((unsigned char)s[j]) && s[j] != '.'))) {
            memmove(s + i + 7, s + j, n - j + 1);
            memcpy(s + i, "0.0.0.0", 7);
            n = strlen(s);
            i += 6;
        }
    }
    return strlen(s);
}

void netreplay_store(const char *url, const NetOpts *o, const Buf *in)
{
    char d[600], key[2048], path[700], tmp[720];
    if (current(d, sizeof d) != 2 || !in || in->status == 0) return;
    make_key(url, o, key, sizeof key);
    file_of(d, key, path, sizeof path);
    char *body = malloc(in->len + 1);
    if (!body) return;
    memcpy(body, in->data ? in->data : "", in->len);
    body[in->len] = 0;
    size_t len = strlen(body) == in->len ? redact(body, in->len) : in->len;   /* binary answers stay as they are */
    snprintf(tmp, sizeof tmp, "%s.tmp%lu", path, thread_id());
    FILE *f = fopen(tmp, "wb");
    if (f) {
        fprintf(f, "SHRUG-NETREPLAY 1\nstatus %ld\nkey %s\nlength %zu\n\n", in->status, key, len);
        fwrite(body, 1, len, f);
        fclose(f);
        replace_file(tmp, path);
        LOCK();
        char idx[640];
        snprintf(idx, sizeof idx, "%s/index.tsv", d);
        FILE *x = fopen(idx, "ab");
        if (x) {
            const char *base = strrchr(path, '/');
            fprintf(x, "%s\t%ld\t%zu\t%s\n", base ? base + 1 : path, in->status, len, key);
            fclose(x);
        }
        UNLOCK();
    }
    free(body);
}
#else
void net_set_replay(const char *d, int record) { (void)d; (void)record; }
int  net_replaying(void) { return 0; }
int  netreplay_lookup(const char *url, const NetOpts *o, Buf *out) { (void)url; (void)o; (void)out; return 0; }
void net_replay_images(int delay_ms, const char *fill_path) { (void)delay_ms; (void)fill_path; }
void net_replay_delay(int delay_ms) { (void)delay_ms; }
NetErr netreplay_miss_kind(void);
NetErr netreplay_miss_kind(void) { return NETE_OTHER; }
int netreplay_real_requests(void);
int netreplay_real_requests(void) { return 0; }
int netreplay_running(void);
int netreplay_running(void) { return 0; }
void netreplay_store(const char *url, const NetOpts *o, const Buf *in) { (void)url; (void)o; (void)in; }
#endif
