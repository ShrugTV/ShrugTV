/* Static files of the phone page and /manifest.json (P15; docs/parity/companion.md 3), as
 * CompanionServer.asset/builtAsset/manifest and SkinApi.manifest serve them. The bytes, their rewrites per language,
 * the ETags and the gzip copies come from the build (tools/gen_companion.py -> companion_assets_gen.c), so nothing is
 * computed per request. Runs on the httpd thread. */
#include "httpd.h"

#include "app.h"
#include "companion_assets.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *const LANGS[] = { "en", "de", "es", "fr", "pt", "it", "pl", "tr", "ru", "ja", "ko", "zh" };
#define N_LANGS ((int)(sizeof LANGS / sizeof LANGS[0]))

static const char CSP[] = "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
    "img-src 'self' https: data: blob:; connect-src 'self' ws:; manifest-src 'self'; base-uri 'none'; "
    "form-action 'self'; frame-ancestors 'none'";

/* CompanionServer.pickLanguage: the first comma part (before ';', trimmed, lower case) that equals a page language or
 * starts with "<lang>-"; "en" otherwise. */
const char *static__pick_language(const char *header)
{
    const char *p = header ? header : "";
    for (;;) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char tag[64];
        size_t semi = 0;
        while (semi < len && p[semi] != ';') semi++;
        const char *a = p, *b = p + semi;
        while (a < b && (unsigned char)*a <= ' ') a++;
        while (b > a && (unsigned char)b[-1] <= ' ') b--;
        size_t n = (size_t)(b - a);
        if (n < sizeof tag) {
            for (size_t i = 0; i < n; i++) tag[i] = (char)((a[i] >= 'A' && a[i] <= 'Z') ? a[i] + 32 : a[i]);
            tag[n] = 0;
            for (int i = 0; i < N_LANGS; i++) {
                size_t l = strlen(LANGS[i]);
                if (!strcmp(tag, LANGS[i]) || (!strncmp(tag, LANGS[i], l) && l < n && tag[l] == '-')) return LANGS[i];
            }
        }
        if (!comma) break;
        p = comma + 1;
    }
    return "en";
}

static const CompAsset *find_asset(const char *name, const char *lang)
{
    for (int i = 0; i < comp_n_assets; i++) {
        const CompAsset *a = &comp_assets[i];
        if (!strcmp(a->name, name) && (!*a->lang || !strcmp(a->lang, lang))) return a;
    }
    return NULL;
}

static void text_reply(HttpResp *o, int code, const char *text)
{
    http_status(o, code);
    http_body(o, text, strlen(text), "text/plain; charset=utf-8");
}

/* ---- manifest (SkinApi.manifest) ---- */

static void read_background(void *ud)
{
    to_hex(T.c.background, (char *)ud);
}

static void manifest(HttpResp *o)
{
    char bg[10] = "#0B0B0E";
    if (pref_bool(PREF_pref_companion_skin)) {
        char got[10] = "";
        /* T belongs to the main thread; the httpd thread asks it (1 s at most, defaults otherwise) */
        if (app_call_sync(read_background, got, 1000) == 0 && got[0] == '#') memcpy(bg, got, sizeof bg);
    }
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "name", "ShrugTV");
    jw_kstr(&w, "short_name", "ShrugTV");
    jw_kstr(&w, "description", "Remote, chat and settings for ShrugTV");
    jw_kstr(&w, "id", "/");
    jw_kstr(&w, "start_url", "/");
    jw_kstr(&w, "scope", "/");
    jw_kstr(&w, "display", "standalone");
    jw_kstr(&w, "orientation", "any");              /*; Android's page is portrait only */
    jw_kstr(&w, "background_color", bg);
    jw_kstr(&w, "theme_color", bg);
    jw_key(&w, "icons");
    jw_arr(&w);
    static const char *const icons[3][3] = {
        { "/favicon.png", "192x192", "any" },
        { "/icon-512.png", "512x512", "any" },
        { "/icon-maskable-512.png", "512x512", "maskable" },
    };
    for (int i = 0; i < 3; i++) {
        jw_obj(&w);
        jw_kstr(&w, "src", icons[i][0]);
        jw_kstr(&w, "sizes", icons[i][1]);
        jw_kstr(&w, "type", "image/png");
        jw_kstr(&w, "purpose", icons[i][2]);
        jw_end(&w);
    }
    jw_end(&w);
    jw_end(&w);
    size_t n = 0;
    char *s = jw_take(&w, &n);
    jw_free(&w);
    http_status(o, 200);
    http_body(o, s ? s : "", s ? n : 0, "application/manifest+json; charset=utf-8");
    free(s);
    http_header(o, "Cache-Control", "no-cache");
    http_header(o, "X-Content-Type-Options", "nosniff");
}

/* ---- files ---- */

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

/* Contains "gzip" ignoring case (Kotlin contains(..., ignoreCase = true)). */
static int wants_gzip(const char *accept)
{
    if (!accept) return 0;
    for (const char *p = accept; *p; p++)
        if (!strncasecmp(p, "gzip", 4)) return 1;
    return 0;
}

/* The query has at least one "v" parameter (queryParameters.getAll("v") not empty; "v" alone counts as well). */
static int has_v(const char *query)
{
    for (const char *p = query; p && *p;) {
        if (p[0] == 'v' && (p[1] == '=' || p[1] == '&' || p[1] == 0)) return 1;
        const char *amp = strchr(p, '&');
        p = amp ? amp + 1 : NULL;
    }
    return 0;
}

/* CompanionServer.asset: path = the URL-decoded request path. Always answers (404 text "not found" when unknown). */
int static__serve(const HttpReq *r, HttpResp *o)
{
    const char *uri = r->path ? r->path : "/";
    char name[96];
    if (!strcmp(uri, "/") || !strcmp(uri, "/index.html")) snprintf(name, sizeof name, "index.html");
    else if (!strcmp(uri, "/app.js") || !strcmp(uri, "/app.css") || !strcmp(uri, "/theme.js")) snprintf(name, sizeof name, "%s", uri + 1);
    else if (!strcmp(uri, "/manifest.json")) { manifest(o); return HTTP_DONE; }
    else if (!strcmp(uri, "/favicon.png") || !strcmp(uri, "/favicon.ico")) snprintf(name, sizeof name, "favicon.png");
    else if (!strcmp(uri, "/icon-512.png") || !strcmp(uri, "/icon-maskable-512.png")) snprintf(name, sizeof name, "%s", uri + 1);
    else if (!strncmp(uri, "/fonts/", 7) && (!strcmp(uri + 7, "inter-400.woff2") || !strcmp(uri + 7, "inter-600.woff2")
                                              || !strcmp(uri + 7, "inter-700.woff2"))) snprintf(name, sizeof name, "%s", uri + 1);
    else if (!strncmp(uri, "/i18n/", 6) && ends_with(uri, ".js") && strlen(uri) < sizeof name) {
        char lang[64];
        size_t l = strlen(uri) - 6 - 3;
        if (l >= sizeof lang) { text_reply(o, 404, "not found"); return HTTP_DONE; }
        memcpy(lang, uri + 6, l);
        lang[l] = 0;
        int ok = 0;
        for (int i = 0; i < N_LANGS; i++) ok |= !strcmp(lang, LANGS[i]);
        if (!ok) { text_reply(o, 404, "not found"); return HTTP_DONE; }
        snprintf(name, sizeof name, "%s", uri + 1);
    } else {
        text_reply(o, 404, "not found");
        return HTTP_DONE;
    }
    int page = !strcmp(name, "index.html");
    const CompAsset *a = find_asset(name, static__pick_language(r->accept_lang));
    if (!a) { text_reply(o, 404, "not found"); return HTTP_DONE; }
    /* Files with a checksum in the address never change under it: the browser keeps them for good */
    int versioned = !page && has_v(r->query);
    if (r->if_none_match && !strcmp(r->if_none_match, a->etag)) {
        http_status(o, 304);
        http_body(o, "", 0, a->mime);
    } else if (a->gz && wants_gzip(r->accept_enc)) {
        http_status(o, 200);
        http_body(o, a->gz, a->gz_len, a->mime);
        http_header(o, "Content-Encoding", "gzip");
    } else {
        http_status(o, 200);
        http_body(o, a->data, a->len, a->mime);
    }
    http_header(o, "Cache-Control", versioned ? "public, max-age=31536000, immutable" : "no-cache");
    http_header(o, "ETag", a->etag);
    http_header(o, "Vary", page ? "Accept-Encoding, Accept-Language" : "Accept-Encoding");
    http_header(o, "X-Content-Type-Options", "nosniff");
    http_header(o, "Referrer-Policy", "no-referrer");
    if (page) {
        http_header(o, "Content-Security-Policy", CSP);
        http_header(o, "X-Frame-Options", "DENY");
    }
    return HTTP_DONE;
}
