/* LINK: crypto.c jw.c utf.c unicode_tables.c */
/* Tests for src/companion/pairing.c (P15): Android's PairingTest and TrustedDevicesTest ported, plus the file format of
 * the remembered devices (Gson field names, lastIp omitted when null), the toast label and the pair_* API.
 * python tools/build.py test --pkg P15 --only test_pairing */
#include "fixtures/P15/fakes.h"

/* httpd.c is not linked here */
static int fk_running = 1, fk_restarts, fk_starts;
int  httpd__lan_ipv4(char *out, size_t n) { snprintf(out, n, "192.168.0.77"); return 0; }
int  httpd__port(void) { return 8765; }
void httpd__restart_soon(void) { fk_restarts++; }
int  httpd_running(void) { return fk_running; }
int  httpd_start(int port) { (void)port; fk_starts++; return fk_running ? 0 : -1; }

static int is_hex(const char *s, size_t n)
{
    if (strlen(s) != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}

/* PairingTest */
static void pairing_test(void)
{
    char tok[33], pin[7], sid[49], sid2[49];

    /* token works once and only before it expires */
    pairing__reset();
    fk_now = 1000000;
    pairing__new_offer(tok, pin);
    CHECK(is_hex(tok, 32));
    CHECKI((long long)strlen(pin), 6);
    CHECK(pin[0] >= '1' && pin[0] <= '9');
    CHECK(pairing__redeem_token(tok, "UA", sid));
    CHECK(is_hex(sid, 48));
    CHECK(pairing__session_valid(sid));
    CHECK(!pairing__redeem_token(tok, "UA", sid2));          /* second use */
    pairing__new_offer(tok, pin);
    fk_now += 120000 + 1;
    CHECK(!pairing__redeem_token(tok, "UA", sid2));          /* expired */

    /* exactly at the end it still works (now() > expiresAt is the test) */
    pairing__new_offer(tok, pin);
    fk_now += 120000;
    CHECK(pairing__redeem_token(tok, "UA", sid2));

    /* wrong PINs end the offer (no ip = "") */
    pairing__reset();
    pairing__new_offer(tok, pin);
    for (int i = 0; i < 5; i++) CHECK(!pairing__redeem_pin("000000", "UA", NULL, sid));
    CHECK(!pairing__redeem_pin(pin, "UA", NULL, sid));        /* that address is locked out */

    /* one address cannot use up the offer for the others */
    pairing__reset();
    pairing__new_offer(tok, pin);
    for (int i = 0; i < 5; i++) CHECK(!pairing__redeem_pin("000000", "UA", "192.168.0.66", sid));
    CHECK(!pairing__redeem_pin(pin, "UA", "192.168.0.66", sid));
    CHECK(pairing__redeem_pin(pin, "UA", "192.168.0.23", sid));

    /* 20 wrong tries from many addresses end the offer for everyone */
    pairing__reset();
    pairing__new_offer(tok, pin);
    for (int i = 0; i < 20; i++) {
        char ip[32];
        snprintf(ip, sizeof ip, "10.0.0.%d", i);
        CHECK(!pairing__redeem_pin("000000", "UA", ip, sid));
    }
    CHECK(!pairing__redeem_pin(pin, "UA", "10.0.1.1", sid));

    /* right PIN pairs, also with spaces around it */
    pairing__reset();
    pairing__new_offer(tok, pin);
    char spaced[16];
    snprintf(spaced, sizeof spaced, " %s ", pin);
    CHECK(pairing__redeem_pin(spaced, "UA", NULL, sid));
    CHECK(!pairing__redeem_token(tok, "UA", sid2));           /* the PIN consumed the offer */

    /* max three phones, oldest goes first, disconnect clears */
    pairing__reset();
    char ids[4][49];
    for (int i = 0; i < 4; i++) {
        pairing__new_offer(tok, pin);
        CHECK(pairing__redeem_token(tok, "UA", ids[i]));
    }
    CHECK(!pairing__session_valid(ids[0]));
    for (int i = 1; i < 4; i++) CHECK(pairing__session_valid(ids[i]));
    CHECKI(pairing__session_count(), 3);
    pairing__disconnect_all();
    for (int i = 0; i < 4; i++) CHECK(!pairing__session_valid(ids[i]));
    CHECK(!pairing__session_valid(NULL));
    CHECK(!pairing__session_valid(""));
}

/* TrustedDevicesTest */
static void trusted_devices_test(void)
{
    char key[65], id[13], found[13];
    const char *iphone = "Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X) AppleWebKit Version/17.0 Mobile Safari/604.1";

    /* a paired device is found again, also after a restart */
    pairing__reset();
    free(fk_priv);
    fk_priv = NULL;
    fk_now = 1000000;
    pairing__device_add(iphone, "192.168.0.23", key, id);
    CHECK(is_hex(key, 64));
    CHECK(is_hex(id, 12));
    char *stored = priv_copy();
    CHECK(stored && !strstr(stored, key));                    /* the key itself is never stored */
    unsigned char d[32];
    char h[65];
    sha256(key, 64, d);
    hex_lower(d, 32, h);
    CHECK(stored && strstr(stored, h));                       /* only its SHA-256 hex */
    CHECK(stored && strstr(stored, "\"name\":\"Safari \xC2\xB7 iPhone\""));
    /* Gson field order of the data class */
    CHECK(stored && strstr(stored, "[{\"id\":\""));
    CHECK(stored && strstr(stored, "\",\"keyHash\":\""));
    CHECK(stored && strstr(stored, ",\"pairedAt\":1000000,\"lastSeen\":1000000,\"lastIp\":\"192.168.0.23\"}]"));
    fk_now += 3600000;
    pairing__load_devices(stored);                            /* app restart: a new instance reads the stored list */
    free(stored);
    CHECK(pairing__device_find(key, "192.168.0.24", found));
    CHECKS(found, id);
    stored = pairing__devices_json();
    CHECK(stored && strstr(stored, "\"lastSeen\":4600000,\"lastIp\":\"192.168.0.24\""));
    free(stored);
    char zeros[65];
    memset(zeros, '0', 64);
    zeros[64] = 0;
    CHECK(!pairing__device_find(zeros, NULL, NULL));
    CHECK(!pairing__device_find(NULL, NULL, NULL));
    CHECK(!pairing__device_find("short", NULL, NULL));

    /* a key that was not used for 90 days expires */
    pairing__reset();
    const long long EXPIRES = 90LL * 24 * 60 * 60 * 1000;
    pairing__device_add("UA", "192.168.0.23", key, id);
    fk_now += EXPIRES - 1;
    CHECK(pairing__device_find(key, NULL, NULL));             /* still valid, and used */
    fk_now += EXPIRES - 1;
    CHECK(pairing__device_find(key, NULL, NULL));             /* use renews it */
    fk_now += EXPIRES + 1;
    CHECK(!pairing__device_find(key, NULL, NULL));
    CHECKI(pairing__device_count(), 0);

    /* removing a device ends its access, the list is capped */
    pairing__reset();
    pairing__device_add("Mozilla/5.0 (Windows NT 10.0) Chrome/130.0 Safari/537.36", NULL, key, id);
    stored = pairing__devices_json();
    CHECK(stored && !strstr(stored, "lastIp"));               /* null is omitted in this file (Gson().toJson) */
    free(stored);
    CHECK(pairing__device_remove(id));
    CHECK(!pairing__device_find(key, NULL, NULL));
    CHECK(!pairing__device_remove(id));
    for (int i = 0; i < 10 + 3; i++) {
        fk_now += 1000;
        pairing__device_add("Firefox/130.0 (X11; Linux x86_64)", NULL, key, id);
    }
    CHECKI(pairing__device_count(), 10);
    CHECK(pairing__device_find(key, NULL, NULL));              /* the newest stays */
    pairing__device_clear();
    CHECKI(pairing__device_count(), 0);
    stored = priv_copy();
    CHECKS(stored, "[]");
    free(stored);

    /* "last seen" is written at most every 60 s */
    pairing__reset();
    pairing__device_add("UA", NULL, key, id);
    int before = fk_priv_writes;
    fk_now += 1000;
    CHECK(pairing__device_find(key, NULL, NULL));
    CHECKI(fk_priv_writes, before);
    fk_now += 60001;
    CHECK(pairing__device_find(key, NULL, NULL));
    CHECKI(fk_priv_writes, before + 1);

    /* a broken file is ignored silently */
    pairing__load_devices("{not json");
    CHECKI(pairing__device_count(), 0);
    pairing__load_devices("{\"id\":1}");
    CHECKI(pairing__device_count(), 0);
    /* an Android file reads as it is */
    pairing__load_devices("[{\"id\":\"a1b2c3d4e5f6\",\"keyHash\":\"" "0000000000000000000000000000000000000000000000000000000000000000"
                          "\",\"name\":\"Safari \xC2\xB7 iPhone\",\"pairedAt\":1764460800000,\"lastSeen\":1764464400000,"
                          "\"lastIp\":\"192.168.0.23\"}]");
    CHECKI(pairing__device_count(), 1);
    stored = pairing__devices_json();
    CHECKS(stored, "[{\"id\":\"a1b2c3d4e5f6\",\"keyHash\":\"0000000000000000000000000000000000000000000000000000000000000000"
                   "\",\"name\":\"Safari \xC2\xB7 iPhone\",\"pairedAt\":1764460800000,\"lastSeen\":1764464400000,"
                   "\"lastIp\":\"192.168.0.23\"}]");
    free(stored);
}

static void name_of(const char *ua, const char *want)
{
    char out[128];
    pairing__device_name(ua, out, sizeof out);
    CHECKS(out, want);
}

static void label_of(const char *ua, const char *want)
{
    char out[128];
    pairing__phone_label(ua, out, sizeof out);
    CHECKS(out, want);
}

static void names_test(void)
{
    /* TrustedDevicesTest `device names from user agents` */
    name_of("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0 Safari/537.36",
            "Chrome \xC2\xB7 Windows");
    name_of("Mozilla/5.0 (Windows NT 10.0) AppleWebKit/537.36 Chrome/130.0 Safari/537.36 Edg/130.0", "Edge \xC2\xB7 Windows");
    name_of("Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 Chrome/130.0 Mobile Safari/537.36",
            "Chrome \xC2\xB7 Android (Pixel 8)");
    name_of("Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 Chrome/130.0 Mobile Safari/537.36", "Chrome \xC2\xB7 Android");
    name_of("Mozilla/5.0 (Macintosh; Intel Mac OS X 14.0; rv:130.0) Gecko/20100101 Firefox/130.0", "Firefox \xC2\xB7 Mac");
    name_of("", "Browser");
    /* more of the same rules */
    name_of("Mozilla/5.0 (Linux; Android 13; SM-S911B Build/TP1A) AppleWebKit/537.36 SamsungBrowser/23.0 Chrome/115.0",
            "Samsung Internet \xC2\xB7 Android (SM-S911B)");
    name_of("Mozilla/5.0 (Linux; Android 12; wv) AppleWebKit/537.36 Chrome/120.0", "Chrome \xC2\xB7 Android");
    name_of("Mozilla/5.0 (iPad; CPU OS 17_0 like Mac OS X) AppleWebKit/605.1.15 CriOS/120.0 Mobile/15E148 Safari/604.1",
            "Chrome \xC2\xB7 iPad");
    name_of("Mozilla/5.0 (X11; CrOS x86_64 14541.0.0) AppleWebKit/537.36 Chrome/120.0 Safari/537.36", "Chrome \xC2\xB7 ChromeOS");
    name_of("Mozilla/5.0 (X11; Linux x86_64) Chromium/120.0 Safari/537.36", "Chromium \xC2\xB7 Linux");
    name_of("curl/8.0", "Browser");
    name_of("Opera/9.80 (Windows NT 6.1)", "Opera \xC2\xB7 Windows");

    /* Companion.onPaired label */
    label_of("Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36", "Pixel 8");
    label_of("Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X) AppleWebKit", "CPU iPhone OS 17_0 like Mac OS X");
    label_of("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit", "x64");
    label_of("Mozilla/5.0 (X11; Linux x86_64)", "X11");
    label_of("Mozilla/5.0 (Linux; U)", "?");
    label_of("", "?");
    label_of("plain agent", "plain agent");
}

static void api_test(void)
{
    char pin[16], url[128];
    pairing__reset();
    free(fk_priv);
    fk_priv = NULL;
    fk_running = 0;
    CHECKI(pair_offer(pin, sizeof pin, url, sizeof url), -1);  /* no server: no offer (companion_no_network) */
    CHECKS(pin, "");
    CHECKI(fk_starts, 0);                                       /* switch off: Companion.start does nothing */
    set_pref(PREF_pref_companion_enabled, 1);
    CHECKI(pair_offer(pin, sizeof pin, url, sizeof url), -1);  /* switch on, the start fails: still no offer */
    CHECKI(fk_starts, 1);
    set_pref(PREF_pref_companion_enabled, 0);
    fk_running = 1;
    CHECKI(pair_offer(pin, sizeof pin, url, sizeof url), 0);
    CHECKI((long long)strlen(pin), 6);
    CHECK(!strncmp(url, "http://192.168.0.77:8765/p/", 27) && strlen(url) == 27 + 32);
    char sid[49];
    CHECK(pairing__redeem_token(url + 27, "UA", sid));
    pair_offer(pin, sizeof pin, url, sizeof url);
    pair_cancel();
    CHECK(!pairing__redeem_token(url + 27, "UA", sid));
    CHECK(!pairing__redeem_pin(pin, "UA", NULL, sid));
    char lan[64];
    CHECKI(pair_lan_url(lan, sizeof lan), 0);
    CHECKS(lan, "http://192.168.0.77:8765/");

    /* the devices list for the screen and /api/devices: newest seen first */
    char k1[65], k2[65], i1[13], i2[13];
    fk_now = 5000;
    pairing__device_add("Mozilla/5.0 (Windows NT 10.0) Chrome/130.0", "192.168.0.2", k1, i1);
    fk_now = 6000;
    pairing__device_add("Mozilla/5.0 (Macintosh) Firefox/130.0", NULL, k2, i2);
    JsonW w;
    jw_init(&w, 0);
    CHECKI(pair_devices(&w), 2);
    char want[512];
    snprintf(want, sizeof want, "[{\"id\":\"%s\",\"name\":\"Firefox \xC2\xB7 Mac\",\"paired\":6000,\"seen\":6000},"
             "{\"id\":\"%s\",\"name\":\"Chrome \xC2\xB7 Windows\",\"paired\":5000,\"seen\":5000}]", i2, i1);
    CHECKS(jw_cstr(&w), want);
    jw_free(&w);

    /* forgetting one device restarts the server; forgetting all clears sessions too */
    int r0 = fk_restarts, e0 = fk_events[2];
    CHECKI(pair_forget(i1), 1);
    CHECKI(fk_restarts, r0 + 1);
    CHECKI(fk_events[2], e0 + 1);
    CHECKI(pair_forget("nothing"), 0);
    CHECKI(fk_restarts, r0 + 1);
    pair_offer(pin, sizeof pin, url, sizeof url);
    CHECK(pairing__redeem_token(url + 27, "UA", sid));
    pair_forget(NULL);
    CHECKI(pairing__device_count(), 0);
    CHECK(!pairing__session_valid(sid));
    CHECKI(fk_restarts, r0 + 2);
}

int main(void)
{
    fk_init();
    prefs_defaults();
    pairing_test();
    trusted_devices_test();
    names_test();
    api_test();
    printf("test_pairing: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
