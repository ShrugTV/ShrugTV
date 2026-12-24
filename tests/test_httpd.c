/* LINK: ws.c pairing.c static.c companion_assets_gen.c crypto.c jw.c utf.c unicode_tables.c */
/* Tests for src/companion/httpd.c and static.c (P15) on a real port of 127.0.0.1: the HTTP cases of Android's
 * CompanionServerTest (gate, pairing by link and PIN, remembered devices, files of the page with ETag/gzip/CSP,
 * manifest, read timeout, bodies, keep-alive), the isPrivateAddress/isAllowedHost/pickLanguage tables, the ?v= values
 * against java.util.zip.CRC32 (tests/fixtures/P06/companion_crc.h) and deferred answers.
 * python tools/build.py test --pkg P15 --only test_httpd */
#include "fixtures/P15/client.h"
#include "fixtures/P06/companion_crc.h"

#include "companion_assets.h"

/* A free port: Windows lets nothing else bind over it (SO_EXCLUSIVEADDRUSE), so the first one that starts is ours. */
static int PORT;
static void start_server(void)
{
    for (PORT = 28765; PORT < 28785; PORT++)
        if (httpd_start(PORT) == 0) return;
    printf("no free port");
    exit(1);
}

void httpd__set_timing(unsigned idle, unsigned ping, unsigned pong, unsigned defer);
int  httpd__private_address(const char *ip);
int  httpd__allowed_host(const char *host);
const char *static__pick_language(const char *header);
int  http_body_chunked(const HttpReq *r);
int  http_same_origin(const HttpReq *r);

/* ---- routes of other packages, as REGISTER_HTTP would list them ---- */

static int api_state(const HttpReq *r, HttpResp *o)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "status", "idle");
    jw_kstr(&w, "device", r->device_id);
    jw_end(&w);
    http_json(o, 200, &w);
    return HTTP_DONE;
}

static int api_log(const HttpReq *r, HttpResp *o) { (void)r; http_err(o, 200, "log"); return HTTP_DONE; }

/* stands in for P14's /api/settings checks on top of the transport */
static int api_settings(const HttpReq *r, HttpResp *o)
{
    if (strcmp(r->method, "POST")) { http_err(o, 405, "method"); return HTTP_DONE; }
    if (!http_same_origin(r)) { http_err(o, 403, "origin"); return HTTP_DONE; }
    if (http_body_chunked(r)) { http_err(o, 411, "length required"); return HTTP_DONE; }
    if (r->body_len > 64000) { http_err(o, 400, "too large"); return HTTP_DONE; }
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kbool(&w, "ok", 1);
    jw_kint(&w, "len", (long long)r->body_len);
    jw_key(&w, "body");
    jw_str_n(&w, r->body ? r->body : "", r->body ? r->body_len : 0);
    jw_end(&w);
    http_json(o, 200, &w);
    return HTTP_DONE;
}

static int api_echo(const HttpReq *r, HttpResp *o)
{
    char q[64];
    const char *v = http_query(r, "q", q, sizeof q);
    const char *tail = http_path_tail(r, "/api/category/");
    char buf[256];
    snprintf(buf, sizeof buf, "%s|%s|%d", v ? v : "(none)", tail ? tail : "", http_body_chunked(r));
    http_status(o, 200);
    http_body(o, buf, strlen(buf), "text/plain; charset=utf-8");
    http_header(o, "X-Test", "1");
    return HTTP_DONE;
}

static HttpDefer *later;
static volatile int later_ms;
static DWORD WINAPI complete_later(LPVOID ud)
{
    (void)ud;
    Sleep((DWORD)later_ms);
    HttpDefer *d = later;
    later = NULL;
    http_defer_err(d, 502, "twitch");
    return 0;
}

static int api_slow(const HttpReq *r, HttpResp *o)
{
    (void)r;
    later = http_defer(o);
    CloseHandle(CreateThread(NULL, 0, complete_later, NULL, 0, NULL));
    return HTTP_DEFERRED;
}

const RegHttp reg_http[] = {
    { "GET", "/api/state", 0, api_state },
    { "*", "/api/log", HTTP_AUTH, api_log },
    { "*", "/api/settings", 0, api_settings },
    { "POST", "/api/echo", HTTP_SAME_ORIGIN | HTTP_BODY_JSON, api_echo },
    { "GET", "/api/category/", HTTP_PREFIX, api_echo },
    { "GET", "/api/slow", 0, api_slow },
    { NULL, NULL, 0, NULL }
};
const int reg_n_http = 6;
const RegWs reg_ws[] = { { NULL, NULL } };
const int reg_n_ws = 0;

/* ---- helpers ---- */

static char cookie_[256];

/* pairedCookie(): the QR link of a new offer; returns "Cookie: shrugtv_sid=...\r\n" */
static const char *paired_cookie(void)
{
    char tok[33], pin[7], path[64];
    pairing__new_offer(tok, pin);
    snprintf(path, sizeof path, "/p/%s", tok);
    Res r;
    get(PORT, path, "", &r);
    CHECKI(r.code, 303);
    char v[512];
    CHECKS(hdr_of(&r, "Location", v, sizeof v), "/");
    hdr_of(&r, "Set-Cookie", v, sizeof v);
    CHECK(strstr(v, "HttpOnly") && strstr(v, "SameSite=Strict") && strstr(v, "Path=/"));
    char *semi = strchr(v, ';');
    if (semi) *semi = 0;
    snprintf(cookie_, sizeof cookie_, "Cookie: %s\r\n", v);
    res_free(&r);
    return cookie_;
}

static int body_has(const Res *r, const char *s) { return r->body && strstr((const char *)r->body, s) != NULL; }

/* ---- the gate tables ---- */

static void gate_tables(void)
{
    /* PairingTest `only private addresses` */
    const char *priv[] = { "192.168.0.5", "10.1.2.3", "172.16.0.1", "172.31.255.255", "127.0.0.1", "::1", "fe80::1",
                           "fd00::5", "::ffff:192.168.1.2" };
    for (size_t i = 0; i < sizeof priv / sizeof priv[0]; i++) CHECK(httpd__private_address(priv[i]));
    const char *pub[] = { "8.8.8.8", "172.32.0.1", "100.64.1.1", "2001:db8::1", "" };
    for (size_t i = 0; i < sizeof pub / sizeof pub[0]; i++) CHECK(!httpd__private_address(pub[i]));
    CHECK(!httpd__private_address(NULL));
    /* textual tests as on Android */
    CHECK(httpd__private_address("fcdn.example"));
    CHECK(!httpd__private_address("172.x.0.1"));
    /* CompanionServerTest `allowed hosts are private IP literals and localhost` */
    const char *ok[] = { "127.0.0.1:8080", "192.168.1.5", "10.0.0.2:80", "localhost", "LOCALHOST:1", "[::1]:8080", "[fe80::1]" };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) CHECK(httpd__allowed_host(ok[i]));
    const char *bad[] = { "", "evil.example", "evil.example:80", "8.8.8.8", "192.168.0.1.evil.example", "tv.local",
                          "[2001:db8::1]:80", "   " };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!httpd__allowed_host(bad[i]));
    CHECK(!httpd__allowed_host(NULL));
    /* `text and the Accept-Language header are picked` */
    CHECKS(static__pick_language("de-DE,de;q=0.9"), "de");
    CHECKS(static__pick_language(NULL), "en");
    CHECKS(static__pick_language("zh-CN,zh;q=0.9,en;q=0.8"), "zh");
    CHECKS(static__pick_language("xx,pt-BR"), "pt");
    CHECKS(static__pick_language("nl,sv;q=0.8"), "en");
    CHECKS(static__pick_language(" FR-ch ; q=1"), "fr");
}

/* ---- the generated page table: Java's CRC32 where a file is still Android's ---- */

static const CompAsset *asset(const char *name, const char *lang)
{
    for (int i = 0; i < comp_n_assets; i++)
        if (!strcmp(comp_assets[i].name, name) && (!*comp_assets[i].lang || !strcmp(comp_assets[i].lang, lang)))
            return &comp_assets[i];
    return NULL;
}

static unsigned crc_of(const char *name)
{
    const CompAsset *a = asset(name, "en");
    return a ? (unsigned)crc32_java(a->data, a->len) : 0;
}

static void assets_table(void)
{
    int same = 0;
    CHECKI(comp_n_assets, 21 + 12);                 /* 21 files + index.html in 12 languages */
    for (size_t i = 0; i < sizeof companion_crc / sizeof companion_crc[0]; i++) {
        const char *path = companion_crc[i].path;
        if (!strcmp(path, "index.html") || !strcmp(path, "app.css")) continue;      /* rewritten */
        const CompAsset *a = asset(path, "en");
        CHECK(a != NULL);
        if (!a) continue;
        char want[32];
        snprintf(want, sizeof want, "\"%x\"", crc32_java(a->data, a->len));
        CHECKS(a->etag, want);
        if ((long)a->len != companion_crc[i].size) continue;      /* the page's code and texts are developed here */
        snprintf(want, sizeof want, "\"%s\"", companion_crc[i].v);
        CHECKS(a->etag, want);                       /* byte-identical: the ETag is Java's CRC of the raw file */
        same++;
    }
    CHECK(same >= 6);                                /* at least the fonts and the icons */
    /* index.html names every rewritten file with its ?v= */
    const CompAsset *de = asset("index.html", "de");
    char tags[200];
    snprintf(tags, sizeof tags, "<script src=\"/i18n/en.js?v=%x\"></script>\n<script src=\"/i18n/de.js?v=%x\"></script>",
             crc_of("i18n/en.js"), crc_of("i18n/de.js"));
    CHECK(de && strstr((const char *)de->data, tags));
    const CompAsset *js = asset("app.js", "");
    char jv[64];
    snprintf(jv, sizeof jv, "\"/app.js?v=%x\"", crc_of("app.js"));
    CHECK(js && strstr((const char *)js->data, "typeof v === 'number' && Number.isFinite(v)"));
    CHECK(de && strstr((const char *)de->data, jv));
    snprintf(jv, sizeof jv, "\"/theme.js?v=%x\"", crc_of("theme.js"));
    CHECK(de && strstr((const char *)de->data, jv));
    const CompAsset *css = asset("app.css", "");
    char v[64];
    snprintf(v, sizeof v, "\"/app.css?v=%x\"", css ? crc32_java(css->data, css->len) : 0);
    CHECK(de && strstr((const char *)de->data, v));
    CHECK(css && strstr((const char *)css->data, "/fonts/inter-400.woff2?v=8fbb9889)"));
    const CompAsset *en = asset("index.html", "en");
    CHECK(en && !strstr((const char *)en->data, "/i18n/de.js") && strstr((const char *)en->data, "/i18n/en.js?v="));
}

/* ---- the server ---- */

static void pairing_routes(void)
{
    set_pref(PREF_pref_companion_require_pin, 1);
    /* `api needs pairing, the QR link pairs` */
    CHECKI(code_of(PORT, "/api/state", ""), 401);
    Res r;
    get(PORT, "/api/state", "", &r);
    CHECKS((char *)r.body, "{\"error\":\"not paired\"}");
    char v[256];
    CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "application/json; charset=utf-8");
    CHECKS(hdr_of(&r, "Cache-Control", v, sizeof v), "no-store");
    res_free(&r);
    int paired0 = fk_events[1];
    const char *ck = paired_cookie();
    CHECKI(fk_events[1], paired0 + 1);
    get(PORT, "/api/state", ck, &r);
    CHECKI(r.code, 200);
    CHECK(body_has(&r, "\"status\":\"idle\""));
    res_free(&r);

    /* `without the PIN switch every LAN request is allowed` */
    set_pref(PREF_pref_companion_require_pin, 0);
    CHECKI(code_of(PORT, "/api/state", ""), 200);
    get(PORT, "/api/state", "", &r);
    CHECK(body_has(&r, "\"device\":\"\""));            /* allowed, but not paired */
    res_free(&r);
    set_pref(PREF_pref_companion_require_pin, 1);
    CHECKI(code_of(PORT, "/api/state", ""), 401);

    /* `used or wrong tokens redirect to the expired page` */
    char tok[33], pin[7], path[64];
    pairing__new_offer(tok, pin);
    snprintf(path, sizeof path, "/p/%s", tok);
    get(PORT, path, "", &r);
    res_free(&r);
    get(PORT, path, "", &r);
    CHECKS(hdr_of(&r, "Location", v, sizeof v), "/?expired=1");
    CHECKS(hdr_of(&r, "Set-Cookie", v, sizeof v), "");
    res_free(&r);
    get(PORT, "/p/nonsense", "", &r);
    CHECKI(r.code, 303);
    CHECKS(hdr_of(&r, "Location", v, sizeof v), "/?expired=1");
    CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "text/html; charset=utf-8");
    res_free(&r);

    /* `wrong PIN is refused, right PIN pairs` */
    pairing__new_offer(tok, pin);
    http_req(PORT, "POST", "/api/pin", NULL, "", "{\"pin\":\"000000\"}", 16, &r);
    CHECKI(r.code, 401);
    CHECKS((char *)r.body, "{\"ok\":false}");
    res_free(&r);
    char body[64];
    snprintf(body, sizeof body, "{\"pin\":%s}", pin);           /* a number is read too (asString) */
    http_req(PORT, "POST", "/api/pin", NULL, "", body, strlen(body), &r);
    CHECKI(r.code, 200);
    CHECKS((char *)r.body, "{\"ok\":true}");
    CHECK(*hdr_of(&r, "Set-Cookie", v, sizeof v));
    res_free(&r);
    CHECKI(code_of(PORT, "/api/pin", ""), 401);                /* GET /api/pin is an /api/ route like any other */

    /* `the log needs a paired phone also without a PIN` (HTTP_AUTH) */
    set_pref(PREF_pref_companion_require_pin, 0);
    CHECKI(code_of(PORT, "/api/state", ""), 200);
    CHECKI(code_of(PORT, "/api/log", ""), 401);
    CHECKI(code_of(PORT, "/api/log", paired_cookie()), 200);
    get(PORT, "/api/state", cookie_, &r);
    CHECK(body_has(&r, "\"device\":\"") && !body_has(&r, "\"device\":\"\""));   /* paired: a device id */
    res_free(&r);
    set_pref(PREF_pref_companion_remember, 0);
    get(PORT, "/api/state", paired_cookie(), &r);
    CHECK(body_has(&r, "\"device\":\"session\""));                                     /* paired: a session */
    res_free(&r);
    set_pref(PREF_pref_companion_remember, 1);
    set_pref(PREF_pref_companion_require_pin, 1);

    /* an unknown /api/ address */
    get(PORT, "/api/nothing", paired_cookie(), &r);
    CHECKI(r.code, 404);
    CHECKS((char *)r.body, "{\"error\":\"unknown\"}");
    res_free(&r);
}

static void remembered_devices(void)
{
    /* `remembered devices come back without a code after a restart` */
    set_pref(PREF_pref_companion_require_pin, 1);
    set_pref(PREF_pref_companion_remember, 1);
    char tok[33], pin[7], path[64], v[512];
    int devices0 = pairing__device_count();
    pairing__new_offer(tok, pin);
    snprintf(path, sizeof path, "/p/%s", tok);
    Res r;
    get(PORT, path, "", &r);
    hdr_of(&r, "Set-Cookie", v, sizeof v);
    CHECK(strstr(v, "; Max-Age=31536000") != NULL);
    res_free(&r);
    char key[80];
    sscanf(v, "shrugtv_sid=%64[0-9a-f]", key);
    CHECKI((long long)strlen(key), 64);
    char ck[128];
    snprintf(ck, sizeof ck, "Cookie: other=1; shrugtv_sid=%s\r\n", key);
    CHECKI(pairing__device_count(), devices0 + 1);
    pairing__disconnect_all();
    fk_now += 1000;                                                /* this device is the one seen last */                                     /* app restart: sessions in memory are gone */
    get(PORT, "/api/state", ck, &r);
    CHECKI(r.code, 200);
    char want[256];
    snprintf(want, sizeof want, "shrugtv_sid=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=31536000", key);
    CHECKS(hdr_of(&r, "Set-Cookie", v, sizeof v), want);         /* renewCookie on /api/state */
    CHECK(body_has(&r, "\"device\":\"") && !body_has(&r, "\"device\":\"session\"") && !body_has(&r, "\"device\":\"\""));
    res_free(&r);
    get(PORT, "/api/log", ck, &r);                                   /* a remembered device is paired */
    CHECKI(r.code, 200);
    res_free(&r);
    /* removed on the TV: the code is needed again */
    JsonW w;
    jw_init(&w, 0);
    pair_devices(&w);
    char id[13] = "";
    const char *p = strstr(jw_cstr(&w), "\"id\":\"");
    if (p) snprintf(id, sizeof id, "%.12s", p + 6);
    jw_free(&w);
    CHECK(pairing__device_remove(id));
    CHECKI(code_of(PORT, "/api/state", ck), 401);
    /* "Remember connected devices" off: a plain session cookie, gone after a restart */
    set_pref(PREF_pref_companion_remember, 0);
    pairing__new_offer(tok, pin);
    snprintf(path, sizeof path, "/p/%s", tok);
    get(PORT, path, "", &r);
    hdr_of(&r, "Set-Cookie", v, sizeof v);
    CHECK(!strstr(v, "Max-Age"));
    res_free(&r);
    char *semi = strchr(v, ';');
    if (semi) *semi = 0;
    snprintf(ck, sizeof ck, "Cookie: %s\r\n", v);
    CHECKI(code_of(PORT, "/api/state", ck), 200);
    pairing__disconnect_all();
    CHECKI(code_of(PORT, "/api/state", ck), 401);
    set_pref(PREF_pref_companion_remember, 1);
}

static void files(void)
{
    Res r;
    char v[1024];
    /* `web app is served, unknown files are not` */
    get(PORT, "/", "", &r);
    CHECKI(r.code, 200);
    CHECK(body_has(&r, "<script src=\"/app.js?v="));
    res_free(&r);
    CHECKI(code_of(PORT, "/app.js", ""), 200);
    CHECKI(code_of(PORT, "/../secrets", ""), 404);
    get(PORT, "/nothing", "", &r);
    CHECKS((char *)r.body, "not found");
    CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "text/plain; charset=utf-8");
    res_free(&r);
    CHECKI(code_of(PORT, "/index.html", ""), 200);
    CHECKI(code_of(PORT, "/%61pp.js", ""), 200);                  /* the path is URL-decoded */

    /* `favicon is served as png under both addresses` */
    const char *fav[] = { "/favicon.png", "/favicon.ico" };
    for (int i = 0; i < 2; i++) {
        get(PORT, fav[i], "", &r);
        CHECKI(r.code, 200);
        CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "image/png");
        CHECK(r.body_len > 8 && r.body[1] == 'P' && r.body[2] == 'N' && r.body[3] == 'G');
        res_free(&r);
    }

    /* `the page names its texts, has no inline script and sets the protective headers` */
    get(PORT, "/", "Accept-Language: de-DE,de;q=0.9,en;q=0.8\r\nAccept-Encoding: identity\r\n", &r);
    CHECK(body_has(&r, "<script src=\"/i18n/en.js?v=") && body_has(&r, "<script src=\"/i18n/de.js?v="));
    CHECK(body_has(&r, "<script src=\"/theme.js?v="));
    CHECK(!body_has(&r, "<script>"));
    hdr_of(&r, "Content-Security-Policy", v, sizeof v);
    CHECKS(v, "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' https: data: blob:; "
              "connect-src 'self' ws:; manifest-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'");
    CHECKS(hdr_of(&r, "X-Frame-Options", v, sizeof v), "DENY");
    CHECKS(hdr_of(&r, "Vary", v, sizeof v), "Accept-Encoding, Accept-Language");
    CHECKS(hdr_of(&r, "Cache-Control", v, sizeof v), "no-cache");
    CHECKS(hdr_of(&r, "Referrer-Policy", v, sizeof v), "no-referrer");
    CHECKS(hdr_of(&r, "X-Content-Type-Options", v, sizeof v), "nosniff");
    CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "text/html; charset=utf-8");
    res_free(&r);
    get(PORT, "/", "Accept-Language: fr-CH\r\n", &r);
    CHECK(body_has(&r, "/i18n/fr.js?v="));
    res_free(&r);
    get(PORT, "/", "Accept-Language: xx\r\n", &r);
    CHECK(!body_has(&r, "/i18n/xx.js") && !body_has(&r, "/i18n/de.js"));
    res_free(&r);
    get(PORT, "/?v=1", "", &r);                                         /* the page itself is never immutable */
    CHECKS(hdr_of(&r, "Cache-Control", v, sizeof v), "no-cache");
    res_free(&r);

    /* `language files exist for every language, others are not served` */
    const char *langs[] = { "en", "de", "es", "fr", "pt", "it", "pl", "tr", "ru", "ja", "ko", "zh" };
    for (int i = 0; i < 12; i++) {
        char path[32], want[32];
        snprintf(path, sizeof path, "/i18n/%s.js", langs[i]);
        snprintf(want, sizeof want, "window.T.%s = {", langs[i]);
        get(PORT, path, "Accept-Encoding: identity\r\n", &r);
        CHECKI(r.code, 200);
        CHECK(body_has(&r, want));
        res_free(&r);
    }
    CHECKI(code_of(PORT, "/i18n/xx.js", ""), 404);

    /* `files come compressed, with an ETag, and files with a checksum are kept for good` */
    Res plain, zipped;
    const CompAsset *js = asset("app.js", "");
    char js_etag[32], js_inm[64], js_inm_bare[64];
    snprintf(js_etag, sizeof js_etag, "\"%x\"", js ? crc32_java(js->data, js->len) : 0);
    snprintf(js_inm, sizeof js_inm, "If-None-Match: %s\r\n", js_etag);
    snprintf(js_inm_bare, sizeof js_inm_bare, "If-None-Match: %x\r\n", js ? crc32_java(js->data, js->len) : 0);
    get(PORT, "/app.js", "Accept-Encoding: identity\r\n", &plain);
    CHECKI((long long)plain.body_len, js ? (long long)js->len : -1);
    CHECKS(hdr_of(&plain, "Content-Encoding", v, sizeof v), "");
    get(PORT, "/app.js", "Accept-Encoding: GZIP, deflate\r\n", &zipped);
    CHECKS(hdr_of(&zipped, "Content-Encoding", v, sizeof v), "gzip");
    CHECK(zipped.body_len < plain.body_len && zipped.body[0] == 0x1f && zipped.body[1] == 0x8b);
    char etag[64];
    hdr_of(&plain, "ETag", etag, sizeof etag);
    CHECKS(etag, js_etag);
    CHECKS(hdr_of(&zipped, "ETag", v, sizeof v), js_etag);
    CHECKS(hdr_of(&plain, "Cache-Control", v, sizeof v), "no-cache");
    CHECKS(hdr_of(&plain, "Vary", v, sizeof v), "Accept-Encoding");
    CHECKS(hdr_of(&plain, "Content-Security-Policy", v, sizeof v), "");
    res_free(&plain);
    res_free(&zipped);
    get(PORT, "/app.js", js_inm, &r);
    CHECKI(r.code, 304);
    CHECKI((long long)r.body_len, 0);
    CHECKS(hdr_of(&r, "ETag", v, sizeof v), js_etag);
    CHECKS(hdr_of(&r, "Cache-Control", v, sizeof v), "no-cache");
    res_free(&r);
    CHECKI(code_of(PORT, "/app.js", js_inm_bare), 200);           /* exact compare, quotes included */
    get(PORT, "/app.js?v=abc123", "Accept-Encoding: identity\r\n", &r);
    CHECK(strstr(hdr_of(&r, "Cache-Control", v, sizeof v), "immutable") != NULL);
    CHECKS(v, "public, max-age=31536000, immutable");
    res_free(&r);

    /* `fonts and large icons are served and named with their checksum` */
    Res css;
    get(PORT, "/app.css", "Accept-Encoding: identity\r\n", &css);
    const char *w3[] = { "400", "600", "700" };
    for (int i = 0; i < 3; i++) {
        char path[64];
        snprintf(path, sizeof path, "/fonts/inter-%s.woff2?v=", w3[i]);
        CHECK(body_has(&css, path));
        snprintf(path, sizeof path, "/fonts/inter-%s.woff2?v=1", w3[i]);
        get(PORT, path, "Accept-Encoding: gzip\r\n", &r);
        CHECKI(r.code, 200);
        CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "font/woff2");
        CHECKS(hdr_of(&r, "Content-Encoding", v, sizeof v), "");            /* already compressed */
        CHECK(r.body_len >= 10000 && r.body_len <= 120000);
        res_free(&r);
    }
    CHECKI(code_of(PORT, "/fonts/other.woff2", ""), 404);
    get(PORT, "/manifest.json", "", &r);
    CHECKS((char *)r.body,
           "{\"name\":\"ShrugTV\",\"short_name\":\"ShrugTV\",\"description\":\"Remote, chat and settings for ShrugTV\","
           "\"id\":\"/\",\"start_url\":\"/\",\"scope\":\"/\",\"display\":\"standalone\",\"orientation\":\"any\","
           "\"background_color\":\"#123456\",\"theme_color\":\"#123456\",\"icons\":["
           "{\"src\":\"/favicon.png\",\"sizes\":\"192x192\",\"type\":\"image/png\",\"purpose\":\"any\"},"
           "{\"src\":\"/icon-512.png\",\"sizes\":\"512x512\",\"type\":\"image/png\",\"purpose\":\"any\"},"
           "{\"src\":\"/icon-maskable-512.png\",\"sizes\":\"512x512\",\"type\":\"image/png\",\"purpose\":\"maskable\"}]}");
    CHECKS(hdr_of(&r, "Content-Type", v, sizeof v), "application/manifest+json; charset=utf-8");
    CHECKS(hdr_of(&r, "Cache-Control", v, sizeof v), "no-cache");
    CHECKS(hdr_of(&r, "ETag", v, sizeof v), "");
    res_free(&r);
    set_pref(PREF_pref_companion_skin, 0);
    get(PORT, "/manifest.json", "", &r);
    CHECK(body_has(&r, "\"background_color\":\"#0B0B0E\",\"theme_color\":\"#0B0B0E\""));
    res_free(&r);
    set_pref(PREF_pref_companion_skin, 1);
    CHECKI(code_of(PORT, "/icon-512.png", ""), 200);
    CHECKI(code_of(PORT, "/icon-maskable-512.png", ""), 200);
    /* The page names app.css with the checksum of what is sent */
    get(PORT, "/", "Accept-Encoding: identity\r\n", &r);
    snprintf(v, sizeof v, "/app.css?v=%x\"", crc32_java(css.body, css.body_len));
    CHECK(body_has(&r, v));
    res_free(&r);
    res_free(&css);

    /* `a Host header is needed for the files too` */
    Res h;
    http_req(PORT, "GET", "/", "evil.example", "", NULL, 0, &h);
    CHECKI(h.code, 403);
    CHECKS((char *)h.body, "host");
    res_free(&h);
    http_req(PORT, "GET", "/", "", "", NULL, 0, &h);                 /* none at all */
    CHECKI(h.code, 403);
    res_free(&h);
}

static void hosts_and_origins(void)
{
    /* `a foreign Host header is refused, so DNS rebinding gets nothing` */
    const char *ck = paired_cookie();
    const char *hosts[][2] = { { "evil.example:%d", "403" }, { "evil.example", "403" }, { "8.8.8.8:%d", "403" },
                               { "127.0.0.1:%d", "200" }, { "192.168.0.50:%d", "200" }, { "localhost:%d", "200" } };
    for (int i = 0; i < 6; i++) {
        Res r;
        char host[64];
        snprintf(host, sizeof host, hosts[i][0], PORT);
        http_req(PORT, "GET", "/api/state", host, ck, NULL, 0, &r);
        CHECKI(r.code, atoi(hosts[i][1]));
        res_free(&r);
    }
    char extra[512];
    snprintf(extra, sizeof extra, "%sOrigin: http://evil.example:%d\r\n", ck, PORT);
    Res r;
    char evil[64];
    snprintf(evil, sizeof evil, "evil.example:%d", PORT);
    http_req(PORT, "POST", "/api/settings", evil, extra, "{\"values\":{}}", 13, &r);
    CHECKI(r.code, 403);
    res_free(&r);
    /* HTTP_SAME_ORIGIN and HTTP_BODY_JSON */
    snprintf(extra, sizeof extra, "%sOrigin: http://evil.example\r\n", ck);
    http_req(PORT, "POST", "/api/echo", NULL, extra, "{}", 2, &r);
    CHECKI(r.code, 403);
    CHECKS((char *)r.body, "{\"error\":\"origin\"}");
    res_free(&r);
    snprintf(extra, sizeof extra, "%sOrigin: http://127.0.0.1:%d\r\n", ck, PORT);
    http_req(PORT, "POST", "/api/echo", NULL, extra, "{bad", 4, &r);
    CHECKI(r.code, 400);
    CHECKS((char *)r.body, "{\"error\":\"bad json\"}");
    res_free(&r);
    http_req(PORT, "POST", "/api/echo?q=a%20b+c", NULL, extra, "{}", 2, &r);
    CHECKI(r.code, 200);
    CHECKS((char *)r.body, "a b c||0");
    CHECKS(hdr_of(&r, "X-Test", extra, sizeof extra), "1");
    res_free(&r);
    CHECKI(code_of(PORT, "/api/echo", ck), 405);                       /* the path is known for POST only */
    get(PORT, "/api/category/509658?q=x", ck, &r);
    CHECKS((char *)r.body, "x|509658|0");
    res_free(&r);
}

static void bodies(void)
{
    const char *ck = paired_cookie();
    char extra[512];
    snprintf(extra, sizeof extra, "%sOrigin: http://127.0.0.1:%d\r\n", ck, PORT);
    /* `a body without a length is answered with 411`: chunked, decoded, and the handler can tell */
    SOCKET s = dial(PORT, 5000);
    char head[1024];
    snprintf(head, sizeof head, "POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%sTransfer-Encoding: chunked\r\n\r\n"
             "2\r\n{}\r\n0\r\n\r\n", PORT, extra);
    send_all(s, head, strlen(head));
    Res r;
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 411);
    CHECKS((char *)r.body, "{\"error\":\"length required\"}");
    res_free(&r);
    /* the same connection goes on */
    snprintf(head, sizeof head, "POST /api/echo HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%sTransfer-Encoding: chunked\r\n\r\n"
             "1\r\n{\r\n1;ext=1\r\n}\r\n0\r\nX-Trailer: 1\r\n\r\n", PORT, extra);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    CHECKS((char *)r.body, "(none)||1");
    res_free(&r);
    closesocket(s);

    /* `a refused body does not spoil the next request on the same connection` */
    size_t big_n = 100000 + 20;
    char *big = malloc(big_n + 1);
    memset(big, 'a', big_n);
    memcpy(big, "{\"values\":{\"x\":\"", 16);
    memcpy(big + big_n - 4, "\"}}", 3);
    big[big_n - 1] = ' ';
    s = dial(PORT, 5000);
    snprintf(head, sizeof head, "POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%sContent-Length: %lu\r\n\r\n",
             PORT, extra, (unsigned long)big_n);
    send_all(s, head, strlen(head));
    send_all(s, big, big_n);
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 400);
    CHECKS((char *)r.body, "{\"error\":\"too large\"}");
    res_free(&r);
    snprintf(head, sizeof head, "POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%sOrigin: http://evil.example\r\n"
             "Content-Length: 13\r\n\r\n{\"values\":{}}", PORT, ck);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 403);
    res_free(&r);
    snprintf(head, sizeof head, "GET /api/state HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s\r\n", PORT, ck);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 200);
    res_free(&r);
    /* a body in two pieces and UTF-8 kept */
    const char *u = "{\"values\":{\"k\":\"\xC3\xA4\xF0\x9F\x98\x80\"}}";
    snprintf(head, sizeof head, "POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%sContent-Length: %lu\r\n\r\n",
             PORT, extra, (unsigned long)strlen(u));
    send_all(s, head, strlen(head));
    Sleep(50);
    send_all(s, u, strlen(u));
    CHECKI(read_res(s, &r), 0);
    CHECK(body_has(&r, "\\\"k\\\":\\\"\xC3\xA4\xF0\x9F\x98\x80\\\""));
    res_free(&r);
    closesocket(s);
    free(big);

    /* keep-alive: two GETs, then an HTTP/1.0 request closes */
    s = dial(PORT, 5000);
    for (int i = 0; i < 2; i++) {
        snprintf(head, sizeof head, "GET /theme.js HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n\r\n", PORT);
        send_all(s, head, strlen(head));
        CHECKI(read_res(s, &r), 0);
        CHECKI(r.code, 200);
        CHECKI((long long)r.body_len, asset("theme.js", "")->len);
        res_free(&r);
    }
    snprintf(head, sizeof head, "GET /theme.js HTTP/1.0\r\nHost: 127.0.0.1:%d\r\n\r\n", PORT);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    char v[64];
    CHECKS(hdr_of(&r, "Connection", v, sizeof v), "close");
    res_free(&r);
    char one;
    CHECKI(recv(s, &one, 1, 0), 0);                                   /* the server closed */
    closesocket(s);

    /* a broken request line */
    s = dial(PORT, 5000);
    send_all(s, "NONSENSE\r\n\r\n", 12);
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 400);
    res_free(&r);
    closesocket(s);
}

static void deferred(void)
{
    const char *ck = paired_cookie();
    /* answered later from another thread; the loop keeps serving meanwhile */
    later_ms = 300;
    SOCKET s = dial(PORT, 5000);
    char head[512];
    snprintf(head, sizeof head, "GET /api/slow HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s\r\n", PORT, ck);
    send_all(s, head, strlen(head));
    CHECKI(code_of(PORT, "/theme.js", ""), 200);
    Res r;
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 502);
    CHECKS((char *)r.body, "{\"error\":\"twitch\"}");
    res_free(&r);
    /* the next request on the connection after a deferred one */
    snprintf(head, sizeof head, "GET /api/state HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s\r\n", PORT, ck);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 200);
    res_free(&r);
    /* too late: 503 {"error":"timeout"} from the server, the later completion only frees */
    httpd__set_timing(0, 0, 0, 200);
    later_ms = 600;
    snprintf(head, sizeof head, "GET /api/slow HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s\r\n", PORT, ck);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 503);
    CHECKS((char *)r.body, "{\"error\":\"timeout\"}");
    res_free(&r);
    Sleep(700);
    snprintf(head, sizeof head, "GET /api/state HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s\r\n", PORT, ck);
    send_all(s, head, strlen(head));
    CHECKI(read_res(s, &r), 0);
    CHECKI(r.code, 200);                                             /* not the late 502 */
    res_free(&r);
    closesocket(s);
    httpd__set_timing(0, 0, 0, 15000);
}

static void read_timeout(void)
{
    /* `a silent HTTP connection is closed after the read timeout` */
    httpd__set_timing(1000, 0, 0, 0);
    SOCKET s = dial(PORT, 5000);
    DWORD t0 = GetTickCount();
    char one;
    int k = recv(s, &one, 1, 0);
    DWORD took = GetTickCount() - t0;
    CHECKI(k, 0);
    CHECK(took >= 800 && took <= 4000);
    closesocket(s);
    httpd__set_timing(60000, 0, 0, 0);
}

static void restart_and_stop(void)
{
    /* removing a device ends every connection 500 ms later, sessions with it */
    const char *ck = paired_cookie();
    SOCKET s = dial(PORT, 5000);
    char head[512];
    snprintf(head, sizeof head, "GET /theme.js HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n\r\n", PORT);
    send_all(s, head, strlen(head));
    Res r;
    CHECKI(read_res(s, &r), 0);
    res_free(&r);
    pair_forget(NULL);
    char one;
    CHECKI(recv(s, &one, 1, 0), 0);
    closesocket(s);
    CHECKI(code_of(PORT, "/api/state", ck), 401);
    /* stop frees the port at once */
    httpd_stop();
    CHECK(!httpd_running());
    CHECK(dial(PORT, 1000) == INVALID_SOCKET);
    CHECKI(httpd_start(PORT), 0);
    CHECKI(code_of(PORT, "/", ""), 200);
    char lan[64];
    CHECKI(pair_lan_url(lan, sizeof lan), 0);
    char want[64];
    snprintf(want, sizeof want, "http://127.0.0.1:%d/", PORT);
    CHECKS(lan, want);                           /* the PC build binds loopback */
}

int main(void)
{
    fk_init();
    net_init();
    prefs_defaults();
    T.c.background = 0xFF123456;
    pairing__reset();
    gate_tables();
    assets_table();
    start_server();
    CHECK(httpd_running());
    CHECKI(httpd_start(PORT), 0);                                    /* already running */
    pairing_routes();
    remembered_devices();
    files();
    hosts_and_origins();
    bodies();
    deferred();
    read_timeout();
    restart_and_stop();
    httpd_stop();
    printf("test_httpd: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
