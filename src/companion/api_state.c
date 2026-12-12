/*
 * Companion routes of what plays and how the page looks (P30; companion.md 4.1, 5.1, theme.md G20; Android
 * companion/CompanionServer.kt api(), stateJson, PhoneSocket.run, SkinApi.theme).
 *
 * - GET /api/state: hub_state_json (P16 writes PlaybackSnapshot.toJson plus buildState's members); any method, like
 *   Android's `when (uri)`. The cookie renewal of a remembered device is httpd.c's.
 * - GET /api/theme: {"on":false}, or the skin in effect with its nine colours (#RRGGBB upper case) when
 *   pref_companion_skin is on. T belongs to the main thread: copied there through app_call_sync (1 s, else "off").
 * - WS "_open": the first "state" right away, and the same state again 300 ms later (the StateFlow collector that
 *   Android starts with debounce(300) replays the current value; the page renders twice, companion.md 5.1).
 * - WS "settings" {"key":k} on every change of a preference whose key starts with "pref" (PhoneSocket.prefListener).
 *   A batch import tells every key once (prefs_batch_end); a "*" key (prefs.h) becomes "pref_skin", so the page
 *   reloads both the settings and its skin.
 * Hub events and later state changes are pushed by hub.c (P16).
 */
#include "app.h"
#include "httpd.h"
#include "hub.h"
#include "jw.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "sj.h"
#include "theme.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- GET /api/state ---- */

REGISTER_HTTP("*", "/api/state", api_state, 0);
int api_state(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    JsonW w;
    jw_init(&w, 0);
    hub_state_json(&w);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}

/* ---- GET /api/theme (SkinApi.theme) ---- */

typedef struct {
    int ok;
    char id[48];
    Argb c[9];
    Argb background;
} ThemeCopy;

static void copy_theme(void *ud)
{
    ThemeCopy *t = ud;
    snprintf(t->id, sizeof t->id, "%s", T.id);
    const ThemeColors *c = &T.c;
    Argb v[9] = { c->background, c->surface, c->surfaceHigh, c->text, c->textMuted, c->accent, c->accentLight,
                  c->onAccent, c->live };
    memcpy(t->c, v, sizeof v);
    t->ok = 1;
}

/* Compose Color.luminance(): sRGB EOTF, then 0.2126 R + 0.7152 G + 0.0722 B */
static double channel_lin(unsigned v)
{
    double s = v / 255.0;
    return s <= 0.04045 ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
}

double api_luminance(Argb c)
{
    return 0.2126 * channel_lin((c >> 16) & 255) + 0.7152 * channel_lin((c >> 8) & 255) + 0.0722 * channel_lin(c & 255);
}

static void hex6(Argb c, char out[8]) { snprintf(out, 8, "#%06X", (unsigned)(c & 0xFFFFFFu)); }

/* The answer for an on/off state and a copied theme (NULL = off); pure, for the tests */
void api_theme_json(JsonW *w, const char *id, const Argb *colors9)
{
    static const char *const K[9] = { "background", "surface", "surfaceHigh", "text", "textMuted", "accent",
                                      "accentLight", "onAccent", "live" };
    jw_obj(w);
    jw_kbool(w, "on", colors9 != NULL);
    if (colors9) {
        jw_kstr(w, "id", id);
        jw_kbool(w, "dark", api_luminance(colors9[0]) < 0.5);
        jw_key(w, "colors");
        jw_obj(w);
        for (int i = 0; i < 9; i++) {
            char h[8];
            hex6(colors9[i], h);
            jw_kstr(w, K[i], h);
        }
        jw_end(w);
    }
    jw_end(w);
}

REGISTER_HTTP("*", "/api/theme", api_theme, 0);
int api_theme(const struct HttpReq *req_, struct HttpResp *resp_)
{
    (void)req_;
    ThemeCopy t;
    memset(&t, 0, sizeof t);
    int on = pref_bool(PREF_pref_companion_skin);
    if (on && app_call_sync(copy_theme, &t, 1000) != 0) t.ok = 0;
    JsonW w;
    jw_init(&w, 0);
    /* a main thread that does not answer within a second: the page keeps its own look this time */
    api_theme_json(&w, t.id, on && t.ok ? t.c : NULL);
    http_json(resp_, 200, &w);
    return HTTP_DONE;
}

/* ---- WS: the first state and its replay ---- */

static void send_state_to(void *ud)
{
    unsigned id = (unsigned)(uintptr_t)ud;
    JsonW w;
    jw_init(&w, 0);
    hub_state_json(&w);
    ws_send_to(id, "state", jw_cstr(&w));
    jw_free(&w);
}

static void replay_later(void *ud) { app_timer(300, send_state_to, ud); }

REGISTER_WS("_open", api_ws_open);
void api_ws_open(struct WsConn *conn_, const struct Sj *msg_)
{
    (void)msg_;
    JsonW w;
    jw_init(&w, 0);
    hub_state_json(&w);
    ws_send(conn_, "state", jw_cstr(&w));
    jw_free(&w);
    app_post(replay_later, (void *)(uintptr_t)ws_id(conn_));
}

/* ---- WS "settings" pushes ---- */

void api_settings_push(const char *key)
{
    if (!key || !httpd_running()) return;
    if (!strcmp(key, "*")) key = "pref_skin";
    else if (strncmp(key, "pref", 4)) return;
    char esc[256];
    sj_escape(key, esc, sizeof esc);
    char d[300];
    snprintf(d, sizeof d, "{\"key\":\"%s\"}", esc);
    ws_broadcast("settings", d);
}

static void on_pref(const char *key, void *ud)
{
    (void)ud;
    api_settings_push(key);
}

REGISTER_INIT(api_state_init, INIT_SERVICES + 60);
int api_state_init(void)
{
    prefs_listen("", on_pref, NULL);
    return 0;
}
