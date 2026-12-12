/* Pairing of phones and remembered devices of the companion (P15; docs/parity/companion.md 2).
 * Ports companion/Pairing.kt (one-time offer: 32-hex token for the QR link and a 6-digit PIN, valid 120 s; sessions of
 * 48 hex in memory, at most 3; 5 wrong PINs per address lock that address, 20 in total end the offer) and
 * companion/TrustedDevices.kt (a remembered device keeps a 64-hex key as its cookie; only the SHA-256 hex of the key is
 * stored, in priv/companion_devices.json with Gson's field names; at most 10, 90 days without use expire, "last seen"
 * written at most every 60 s). Everything here is guarded by one mutex: the gate reads it on the httpd thread, the pair
 * and devices screens call the pair_* functions on the main thread.
 *
 * Internal functions used by httpd.c and ws.c are declared in those files (P15 owns no private header). */
#include "httpd.h"

#include "app.h"
#include "clock.h"
#include "crypto.h"
#include "events.h"
#include "jw.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "sj.h"
#include "store.h"
#include "utf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static SRWLOCK lock_ = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&lock_); }
static void unlock(void) { ReleaseSRWLockExclusive(&lock_); }
#else
#include <pthread.h>
static pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&lock_); }
static void unlock(void) { pthread_mutex_unlock(&lock_); }
#endif

/* httpd.c internals */
int  httpd__lan_ipv4(char *out, size_t n);
int  httpd__port(void);
void httpd__restart_soon(void);

#define OFFER_MS 120000LL           /* Pairing.OFFER_MS */
#define MAX_SESSIONS 3              /* Pairing.MAX_SESSIONS */
#define MAX_PIN_TRIES 5             /* Pairing.MAX_PIN_TRIES; 4x that in total ends the offer */
#define MAX_IPS 64                  /* addresses with wrong tries per offer (HashMap on Android) */
#define MAX_DEVICES 10              /* TrustedDevices.MAX_DEVICES */
#define EXPIRES_MS (90LL * 24 * 60 * 60 * 1000)
#define SEEN_SAVE_MS 60000LL
#define DEVICES_FILE "companion_devices"

/* ---- offer and sessions (Pairing.kt) ---- */

static struct {
    int live;
    char token[33], pin[7];
    int64_t expires_at;
    int expired_told;               /* EV_COMPANION 0 sent for this offer */
} offer;
static int pin_tries;
static struct { char ip[48]; int n; } tries[MAX_IPS];
static int n_tries;
static struct { char sid[49]; char ua[512]; int64_t paired_at; } phones[MAX_SESSIONS];
static int n_phones;

static void random_hex(int bytes, char *out)
{
    unsigned char b[32];
    if (rand_bytes(b, (size_t)bytes) != 0) {
        /* No random source: never hand out a guessable key (Android's SecureRandom cannot fail) */
        LOGE("Companion", "no random source");
        memset(b, 0, sizeof b);
        for (int i = 0; i < bytes; i++) b[i] = (unsigned char)(wall_ms() >> (i % 8 * 8)) ^ (unsigned char)(i * 151);
    }
    hex_lower(b, (size_t)bytes, out);
}

/* The first n UTF-16 units of s (Kotlin take(n)) into out. */
static void take_u16(const char *s, int n, char *out, size_t cap)
{
    snprintf(out, cap, "%s", s ? s : "");
    utf8_truncate_u16(out, n);
}

int pairing__new_offer(char *token, char *pin)
{
    lock();
    random_hex(16, offer.token);
    uint32_t r = 0;
    if (rand_bytes(&r, sizeof r) != 0) r = (uint32_t)wall_ms();
    snprintf(offer.pin, sizeof offer.pin, "%06u", (unsigned)(r % 900000u + 100000u));
    offer.expires_at = wall_ms() + OFFER_MS;
    offer.live = 1;
    offer.expired_told = 0;
    pin_tries = 0;
    n_tries = 0;
    if (token) memcpy(token, offer.token, 33);
    if (pin) memcpy(pin, offer.pin, 7);
    unlock();
    return 0;
}

/* Pairing.pair: under the lock, consumes the offer. */
static void pair_locked(const char *ua, char *sid_out)
{
    offer.live = 0;
    while (n_phones >= MAX_SESSIONS) {
        memmove(&phones[0], &phones[1], sizeof phones[0] * (size_t)(n_phones - 1));
        n_phones--;
    }
    random_hex(24, phones[n_phones].sid);
    take_u16(ua, 120, phones[n_phones].ua, sizeof phones[n_phones].ua);
    phones[n_phones].paired_at = wall_ms();
    if (sid_out) memcpy(sid_out, phones[n_phones].sid, 49);
    n_phones++;
}

int pairing__redeem_token(const char *token, const char *ua, char *sid_out)
{
    int ok = 0;
    lock();
    if (offer.live && wall_ms() <= offer.expires_at && token && !strcmp(token, offer.token)) {
        pair_locked(ua, sid_out);
        ok = 1;
    }
    unlock();
    return ok;
}

static int *tries_of(const char *ip, int create)
{
    for (int i = 0; i < n_tries; i++)
        if (!strcmp(tries[i].ip, ip)) return &tries[i].n;
    if (!create) return NULL;
    if (n_tries == MAX_IPS) {                       /* keep the most recent addresses */
        memmove(&tries[0], &tries[1], sizeof tries[0] * (MAX_IPS - 1));
        n_tries--;
    }
    snprintf(tries[n_tries].ip, sizeof tries[n_tries].ip, "%s", ip);
    tries[n_tries].n = 0;
    return &tries[n_tries++].n;
}

/* Kotlin String.trim(): drops chars <= ' ' at both ends. */
static void trim_copy(const char *s, char *out, size_t cap)
{
    while (*s && (unsigned char)*s <= ' ') s++;
    size_t n = strlen(s);
    while (n && (unsigned char)s[n - 1] <= ' ') n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

int pairing__redeem_pin(const char *pin, const char *ua, const char *ip, char *sid_out)
{
    int ok = 0;
    const char *who = ip ? ip : "";
    char t[64];
    trim_copy(pin ? pin : "", t, sizeof t);
    lock();
    if (offer.live && wall_ms() <= offer.expires_at) {
        int *n = tries_of(who, 0);
        if (!n || *n < MAX_PIN_TRIES) {
            if (strcmp(t, offer.pin) != 0) {
                n = tries_of(who, 1);
                (*n)++;
                if (++pin_tries >= MAX_PIN_TRIES * 4) offer.live = 0;
            } else {
                pair_locked(ua, sid_out);
                ok = 1;
            }
        }
    }
    unlock();
    return ok;
}

int pairing__session_valid(const char *sid)
{
    int ok = 0;
    if (!sid || !*sid) return 0;
    lock();
    for (int i = 0; i < n_phones; i++)
        if (!strcmp(phones[i].sid, sid)) ok = 1;
    unlock();
    return ok;
}

int pairing__session_count(void)
{
    lock();
    int n = n_phones;
    unlock();
    return n;
}

void pairing__disconnect_all(void)
{
    lock();
    n_phones = 0;
    memset(phones, 0, sizeof phones);
    offer.live = 0;
    unlock();
}

/* 1 once when the current offer ran out without being used (EV_COMPANION a = 0). */
int pairing__offer_expired_now(void)
{
    int fire = 0;
    lock();
    if (offer.live && !offer.expired_told && wall_ms() > offer.expires_at) {
        offer.expired_told = 1;
        fire = 1;
    }
    unlock();
    return fire;
}

/* ---- names from a user agent ---- */

static int has(const char *ua, const char *s) { return strstr(ua, s) != NULL; }

/* TrustedDevices.deviceName: "Chrome · Windows", "Safari · iPhone", "Firefox · Android (Pixel 8)". */
void pairing__device_name(const char *ua, char *out, size_t n)
{
    const char *browser = NULL;
    if (!ua) ua = "";
    if (has(ua, "Edg/")) browser = "Edge";
    else if (has(ua, "OPR/") || has(ua, "Opera")) browser = "Opera";
    else if (has(ua, "SamsungBrowser")) browser = "Samsung Internet";
    else if (has(ua, "Firefox/") || has(ua, "FxiOS")) browser = "Firefox";
    else if (has(ua, "CriOS") || (has(ua, "Chrome/") && !has(ua, "Chromium"))) browser = "Chrome";
    else if (has(ua, "Chromium")) browser = "Chromium";
    else if (has(ua, "Safari/")) browser = "Safari";
    char sys[160] = "";
    if (has(ua, "iPhone")) snprintf(sys, sizeof sys, "iPhone");
    else if (has(ua, "iPad")) snprintf(sys, sizeof sys, "iPad");
    else if (has(ua, "Android")) {
        /* Regex("Android [0-9.]+; ([^;)]+?)(?: Build|\\))"): the first match in the string */
        snprintf(sys, sizeof sys, "Android");
        for (const char *p = strstr(ua, "Android "); p; p = strstr(p + 1, "Android ")) {
            const char *q = p + 8;
            const char *d = q;
            while (*q == '.' || (*q >= '0' && *q <= '9')) q++;
            if (q == d || q[0] != ';' || q[1] != ' ') continue;
            const char *m = q + 2, *e = m;
            /* lazy group of [^;)] up to the first " Build" or ")" */
            const char *end = NULL;
            for (; *e && *e != ';' && *e != ')'; e++)
                if (e > m && !strncmp(e, " Build", 6)) { end = e; break; }
            if (!end && *e == ')' && e > m) end = e;
            if (!end) continue;
            char model[128];
            size_t l = (size_t)(end - m);
            if (l >= sizeof model) l = sizeof model - 1;
            memcpy(model, m, l);
            model[l] = 0;
            char tm[128];
            trim_copy(model, tm, sizeof tm);
            if (*tm && strcmp(tm, "K") && strncmp(tm, "wv", 2)) snprintf(sys, sizeof sys, "Android (%s)", tm);
            break;
        }
    } else if (has(ua, "Windows")) snprintf(sys, sizeof sys, "Windows");
    else if (has(ua, "Mac OS X") || has(ua, "Macintosh")) snprintf(sys, sizeof sys, "Mac");
    else if (has(ua, "CrOS")) snprintf(sys, sizeof sys, "ChromeOS");
    else if (has(ua, "Linux")) snprintf(sys, sizeof sys, "Linux");
    char all[256];
    if (browser && *sys) snprintf(all, sizeof all, "%s \xC2\xB7 %s", browser, sys);
    else if (browser) snprintf(all, sizeof all, "%s", browser);
    else if (*sys) snprintf(all, sizeof all, "%s", sys);
    else snprintf(all, sizeof all, "Browser");
    take_u16(all, 60, out, n);
}

/* Companion.onPaired: the last ';'-part inside the UA's first "(...)" that is non-empty and starts neither with
 * "Linux" nor with "U", at most 40 chars; "?" otherwise. Kotlin substringAfter/Before keep the whole string when the
 * delimiter is missing. */
void pairing__phone_label(const char *ua, char *out, size_t n)
{
    if (!ua) ua = "";
    const char *a = strchr(ua, '(');
    a = a ? a + 1 : ua;
    const char *b = strchr(a, ')');
    size_t len = b ? (size_t)(b - a) : strlen(a);
    char inner[512];
    if (len >= sizeof inner) len = sizeof inner - 1;
    memcpy(inner, a, len);
    inner[len] = 0;
    char best[512] = "";
    int found = 0;
    for (char *p = inner;;) {
        char *semi = strchr(p, ';');
        if (semi) *semi = 0;
        char t[512];
        trim_copy(p, t, sizeof t);
        if (*t && strncmp(t, "Linux", 5) && t[0] != 'U') { snprintf(best, sizeof best, "%s", t); found = 1; }
        if (!semi) break;
        p = semi + 1;
    }
    if (!found) snprintf(best, sizeof best, "?");
    take_u16(best, 40, out, n);
}

/* ---- remembered devices (TrustedDevices.kt) ---- */

typedef struct {
    char id[13], key_hash[65];
    char name[192];
    int64_t paired_at, last_seen;
    char last_ip[48];               /* "" = null (omitted in the file) */
} Device;

static Device devs[MAX_DEVICES + 1];
static int n_devs;
static int64_t last_save;
static int loaded;

static void hash_key(const char *key, char out[65])
{
    unsigned char d[32];
    sha256(key, strlen(key), d);
    hex_lower(d, 32, out);
}

/* Gson().toJson(list): field order of the data class, lastIp omitted when null. Caller frees. */
static char *devices_json_locked(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_arr(&w);
    for (int i = 0; i < n_devs; i++) {
        Device *d = &devs[i];
        jw_obj(&w);
        jw_kstr(&w, "id", d->id);
        jw_kstr(&w, "keyHash", d->key_hash);
        jw_kstr(&w, "name", d->name);
        jw_kint(&w, "pairedAt", d->paired_at);
        jw_kint(&w, "lastSeen", d->last_seen);
        if (*d->last_ip) jw_kstr(&w, "lastIp", d->last_ip);
        jw_end(&w);
    }
    jw_end(&w);
    char *s = jw_take(&w, NULL);
    jw_free(&w);
    return s;
}

static void write_on_main(void *ud)
{
    char *json = ud;
    if (priv_write(DEVICES_FILE, json) != 0) LOGW("Companion", "could not save the remembered devices");
    free(json);
}

static void save_locked(void)
{
    last_save = wall_ms();
    char *json = devices_json_locked();
    if (json) app_post(write_on_main, json);    /* priv_write is main-thread API; it hands the write to the io thread */
}

/* Gson.fromJson into List<Device>: a broken file is ignored silently (no device). Later duplicates of a keyHash
 * replace the earlier entry in place (LinkedHashMap.put). */
void pairing__load_devices(const char *json)
{
    lock();
    n_devs = 0;
    loaded = 1;
    Sj *root = json && *json ? sj_parse(json) : NULL;
    if (root && root->type == SJ_ARR) {
        Device tmp[64];
        int n = 0, bad = 0;
        for (Sj *e = root->child; e && !bad; e = e->next) {
            if (e->type == SJ_NULL) continue;
            if (e->type != SJ_OBJ) { bad = 1; break; }
            Device d;
            memset(&d, 0, sizeof d);
            snprintf(d.id, sizeof d.id, "%s", sj_str(e, "id"));
            snprintf(d.key_hash, sizeof d.key_hash, "%s", sj_str(e, "keyHash"));
            snprintf(d.name, sizeof d.name, "%s", sj_str(e, "name"));
            d.paired_at = sj_ll(e, "pairedAt", 0);
            d.last_seen = sj_ll(e, "lastSeen", 0);
            const char *ip = sj_str_or_null(e, "lastIp");
            snprintf(d.last_ip, sizeof d.last_ip, "%s", ip ? ip : "");
            int at = -1;
            for (int i = 0; i < n; i++) if (!strcmp(tmp[i].key_hash, d.key_hash)) at = i;
            if (at >= 0) tmp[at] = d;
            else if (n < 64) tmp[n++] = d;
        }
        if (!bad) {
            /* Android keeps more than 10 if the file has them; this port keeps the 10 seen last */
            while (n > MAX_DEVICES) {
                int old = 0;
                for (int i = 1; i < n; i++) if (tmp[i].last_seen < tmp[old].last_seen) old = i;
                memmove(&tmp[old], &tmp[old + 1], sizeof tmp[0] * (size_t)(n - old - 1));
                n--;
            }
            memcpy(devs, tmp, sizeof tmp[0] * (size_t)n);
            n_devs = n;
        }
    }
    sj_free(root);
    unlock();
}

char *pairing__devices_json(void)
{
    lock();
    char *s = devices_json_locked();
    unlock();
    return s;
}

static void ensure_loaded(void)
{
    if (loaded) return;
    char *json = NULL;
    if (priv_read(DEVICES_FILE, &json) == 0) pairing__load_devices(json);
    else { lock(); loaded = 1; unlock(); }
    free(json);
}

/* TrustedDevices.add: a new device with a fresh key; the least recently seen goes when there are more than 10. */
int pairing__device_add(const char *ua, const char *ip, char key_out[65], char id_out[13])
{
    char key[65];
    random_hex(32, key);
    lock();
    Device d;
    memset(&d, 0, sizeof d);
    random_hex(6, d.id);
    hash_key(key, d.key_hash);
    pairing__device_name(ua, d.name, sizeof d.name);
    d.paired_at = d.last_seen = wall_ms();
    snprintf(d.last_ip, sizeof d.last_ip, "%s", ip ? ip : "");
    int at = -1;
    for (int i = 0; i < n_devs; i++) if (!strcmp(devs[i].key_hash, d.key_hash)) at = i;
    if (at >= 0) devs[at] = d;
    else devs[n_devs++] = d;
    while (n_devs > MAX_DEVICES) {
        int old = 0;
        for (int i = 1; i < n_devs; i++) if (devs[i].last_seen < devs[old].last_seen) old = i;
        memmove(&devs[old], &devs[old + 1], sizeof devs[0] * (size_t)(n_devs - old - 1));
        n_devs--;
    }
    save_locked();
    unlock();
    if (key_out) memcpy(key_out, key, 65);
    if (id_out) memcpy(id_out, d.id, 13);
    return 0;
}

/* TrustedDevices.find: only 64-char keys; a key unused for 90 days expires; "last seen" saved at most every 60 s. */
int pairing__device_find(const char *key, const char *ip, char id_out[13])
{
    if (!key || strlen(key) != 64) return 0;
    char h[65];
    hash_key(key, h);
    int found = 0;
    lock();
    for (int i = 0; i < n_devs; i++) {
        if (strcmp(devs[i].key_hash, h)) continue;
        int64_t t = wall_ms();
        if (t - devs[i].last_seen > EXPIRES_MS) {
            memmove(&devs[i], &devs[i + 1], sizeof devs[0] * (size_t)(n_devs - i - 1));
            n_devs--;
            save_locked();
            break;
        }
        devs[i].last_seen = t;
        if (ip) snprintf(devs[i].last_ip, sizeof devs[i].last_ip, "%s", ip);
        if (id_out) memcpy(id_out, devs[i].id, 13);
        if (t - last_save > SEEN_SAVE_MS) save_locked();
        found = 1;
        break;
    }
    unlock();
    return found;
}

int pairing__device_count(void)
{
    lock();
    int n = n_devs;
    unlock();
    return n;
}

/* TrustedDevices.remove: every device with that id. */
int pairing__device_remove(const char *id)
{
    int gone = 0;
    lock();
    for (int i = 0; i < n_devs;) {
        if (id && !strcmp(devs[i].id, id)) {
            memmove(&devs[i], &devs[i + 1], sizeof devs[0] * (size_t)(n_devs - i - 1));
            n_devs--;
            gone = 1;
        } else i++;
    }
    if (gone) save_locked();
    unlock();
    return gone;
}

void pairing__device_clear(void)
{
    lock();
    n_devs = 0;
    save_locked();
    unlock();
}

void pairing__reset(void)                    /* tests: a fresh Pairing and an empty TrustedDevices */
{
    lock();
    memset(&offer, 0, sizeof offer);
    pin_tries = n_tries = n_phones = n_devs = 0;
    last_save = 0;
    loaded = 1;
    unlock();
}

int pairing__init(void)
{
    ensure_loaded();
    return 0;
}

/* ---- httpd.h ---- */

int pair_lan_url(char *out, size_t n)
{
    char ip[64];
    if (out && n) out[0] = 0;
    if (httpd__lan_ipv4(ip, sizeof ip) != 0) return -1;
    if (out) snprintf(out, n, "http://%s:%d/", ip, httpd__port());
    return 0;
}

/* Companion.newPairing: starts the server when the switch is on (Companion.start returns at once when it is off);
 * without server or LAN address there is no offer (the screen shows companion_no_network). url gets the QR link
 * http://<ip>:8765/p/<token>. */
int pair_offer(char *pin, size_t pin_n, char *url, size_t url_n)
{
    if (pin && pin_n) pin[0] = 0;
    if (url && url_n) url[0] = 0;
    ensure_loaded();
    if (!httpd_running() && pref_bool(PREF_pref_companion_enabled)) httpd_start(8765);
    if (!httpd_running()) return -1;
    char ip[64];
    if (httpd__lan_ipv4(ip, sizeof ip) != 0) return -1;
    char token[33], p[7];
    pairing__new_offer(token, p);
    if (pin) snprintf(pin, pin_n, "%s", p);
    if (url) snprintf(url, url_n, "http://%s:%d/p/%s", ip, httpd__port(), token);
    return 0;
}

void pair_cancel(void)
{
    lock();
    offer.live = 0;
    unlock();
}

/* The remembered devices, most recently seen first, in /api/devices' element form {id,name,paired,seen}. */
int pair_devices(struct JsonW *w)
{
    ensure_loaded();
    lock();
    int order[MAX_DEVICES + 1];
    int n = n_devs;
    for (int i = 0; i < n; i++) order[i] = i;
    for (int i = 1; i < n; i++) {             /* stable insertion sort by lastSeen descending (sortedByDescending) */
        int v = order[i], j = i - 1;
        while (j >= 0 && devs[order[j]].last_seen < devs[v].last_seen) { order[j + 1] = order[j]; j--; }
        order[j + 1] = v;
    }
    jw_arr(w);
    for (int i = 0; i < n; i++) {
        Device *d = &devs[order[i]];
        jw_obj(w);
        jw_kstr(w, "id", d->id);
        jw_kstr(w, "name", d->name);
        jw_kint(w, "paired", d->paired_at);
        jw_kint(w, "seen", d->last_seen);
        jw_end(w);
    }
    jw_end(w);
    unlock();
    return n;
}

/* Companion.forget(id) / Companion.disconnectAll() (NULL): the device list changes and the server restarts, which ends
 * every open connection and every session (CompanionServer stop -> pairing.disconnectAll). The restart waits 500 ms so
 * an /api/devices/remove answer still reaches the phone (Companion.kt:73). Returns 1 when something was removed. */
int pair_forget(const char *device_id)
{
    ensure_loaded();
    int changed;
    if (device_id) {
        changed = pairing__device_remove(device_id);
    } else {
        pairing__disconnect_all();
        changed = pairing__device_count() > 0;
        pairing__device_clear();
    }
    if (changed || !device_id) {
        httpd__restart_soon();
        app_emit(EV_COMPANION, 2, NULL, NULL);
    }
    return changed;
}
