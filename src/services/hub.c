/*
 * The playback hub (hub.h; companion.md 4.1/5.2, login_misc.md 7, uncovered.md U6), port of PlaybackStateHub.kt,
 * HubCommandRouter.kt and HubSnapshot.kt:
 *  - one snapshot of what plays, copied under a lock (any thread reads it); a change schedules the WebSocket "state"
 *    push 300 ms later (Android: StateFlow.debounce(300) per phone, equal snapshots are conflated);
 *  - the state JSON in Android's member order with explicit nulls, plus the members the companion server appends
 *    (CompanionServer.buildState: chat_allowed, favorite from the favourites table, player_open, settings_allowed,
 *    log_allowed);
 *  - events {"event_type":type, ...data} to every phone (WS "event") and to MQTT (EV_PKG(16, 0), mqtt.c);
 *  - the command parser, line by line HubCommandRouter.parse with Gson's JsonElement.getAsX rules, and the dispatch:
 *    hub_dispatch (any thread) -> EV_HUB_CMD -> main thread -> REGISTER_HUB sinks while a player is open; without a
 *    player only "watch" (starts the player) and "notify" (a system toast) act, like HubCommandRouter.run, and
 *    "chat_message" is answered as not sent.
 *  - hub_fill_item: HubSnapshot.of, the item part of the snapshot (U6).
 */
#include "hub.h"
#include "app.h"
#include "chatpanel.h"
#include "events.h"
#include "reg.h"
#include "scr.h"
#include "model.h"
#include "player.h"
#include "httpd.h"
#include "toast.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "store.h"
#include "clock.h"
#include "log.h"
#include "jw.h"
#include "sj.h"
#include "utf.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#define TAG "HubCommands"
#define STATE_DEBOUNCE_MS 300

/* Not in hub.h yet (cr_P16.md 1): the item part of HubSnapshot.of for the player modes' fill_hub. */
void hub_fill_item(HubState *s, const Item *m, int vod, long long pos_ms, long long dur_ms, long long live_offset_ms);
void hub_idle(HubState *s);

/* ------------------------------------------------------------------------------------------------ snapshot */

static HubState state;
static int state_init;
static int fav_cur;              /* the snapshot's user id is a favourite (main thread computes it) */
static int player_seen_open;     /* EV_PLAYER opened/closed: Android "commands != null" */
static unsigned state_gen;
static SDL_SpinLock lock;
static AppTimer push_timer;

void hub_idle(HubState *s)
{
    /* PlaybackSnapshot.IDLE: status idle, kind none, strings null, viewers 0, qualities [], behind 0, volume 100 */
    memset(s, 0, sizeof *s);
    s->status = HUB_IDLE;
    s->volume = 100;
    s->behind_live_s = 0;
    s->position_s = s->duration_s = -1;
}

static void ensure_init(void)
{
    if (state_init) return;
    hub_idle(&state);
    state_init = 1;
}

static int str_eq(const char *a, const char *b) { return strcmp(a, b) == 0; }

/* data class equality of the published values (StateFlow conflates equal snapshots) */
static int state_equal(const HubState *a, const HubState *b)
{
    if (a->status != b->status || a->playing != b->playing || a->paused != b->paused || a->is_vod != b->is_vod ||
        a->is_clip != b->is_clip || a->audio_only != b->audio_only || a->chat_visible != b->chat_visible ||
        a->multiview != b->multiview || a->followed != b->followed || a->favorite != b->favorite ||
        a->player_open != b->player_open || a->volume != b->volume || a->n_qualities != b->n_qualities ||
        a->viewers != b->viewers || a->started_at_ms != b->started_at_ms || a->behind_live_s != b->behind_live_s ||
        a->vod_id != b->vod_id || a->position_s != b->position_s || a->duration_s != b->duration_s)
        return 0;
    if (!str_eq(a->login, b->login) || !str_eq(a->name, b->name) || !str_eq(a->user_id, b->user_id) ||
        !str_eq(a->title, b->title) || !str_eq(a->category, b->category) || !str_eq(a->language, b->language) ||
        !str_eq(a->avatar_url, b->avatar_url) || !str_eq(a->thumbnail_url, b->thumbnail_url) ||
        !str_eq(a->quality, b->quality) || !str_eq(a->chat_layout, b->chat_layout) || !str_eq(a->clip, b->clip))
        return 0;
    for (int i = 0; i < a->n_qualities && i < 16; i++)
        if (!str_eq(a->qualities[i], b->qualities[i])) return 0;
    return 1;
}

/* Copies with every string terminated, whatever the producer left in the buffers. */
static void sanitize(HubState *s)
{
#define TERM(f) s->f[sizeof s->f - 1] = 0
    TERM(login); TERM(name); TERM(user_id); TERM(title); TERM(category); TERM(language);
    TERM(avatar_url); TERM(thumbnail_url); TERM(quality); TERM(chat_layout); TERM(clip);
#undef TERM
    if (s->n_qualities < 0) s->n_qualities = 0;
    if (s->n_qualities > 16) s->n_qualities = 16;
    for (int i = 0; i < s->n_qualities; i++) s->qualities[i][sizeof s->qualities[i] - 1] = 0;
    if (s->status < HUB_IDLE || s->status > HUB_ERROR) s->status = HUB_IDLE;
}

static void push_state(void *ud)
{
    (void)ud;
    push_timer = 0;
    JsonW w;
    jw_init(&w, 0);
    hub_state_json(&w);
    if (!w.oom) ws_broadcast("state", jw_cstr(&w));
    jw_free(&w);
}

static void schedule_push(void *ud)
{
    (void)ud;
    if (push_timer) app_timer_cancel(push_timer);
    push_timer = app_timer(STATE_DEBOUNCE_MS, push_state, NULL);
}

static void refresh_fav(void)
{
    /* main thread: fav_has belongs to it; the httpd thread reads the result under the lock */
    char uid[24];
    SDL_AtomicLock(&lock);
    ensure_init();
    memcpy(uid, state.user_id, sizeof uid);
    SDL_AtomicUnlock(&lock);
    int f = uid[0] ? fav_has(uid) : 0;
    SDL_AtomicLock(&lock);
    fav_cur = f;
    SDL_AtomicUnlock(&lock);
}

static void store_state(const HubState *s)
{
    HubState copy = *s;
    sanitize(&copy);
    SDL_AtomicLock(&lock);
    ensure_init();
    int changed = !state_equal(&state, &copy);
    if (changed) {
        state = copy;
        state_gen++;
    }
    SDL_AtomicUnlock(&lock);
    if (!changed) return;
    if (app_is_main_thread()) {
        refresh_fav();
        schedule_push(NULL);
    } else {
        app_post(schedule_push, NULL);
    }
}

void hub_publish(const HubState *s)
{
    if (s) store_state(s);
}

void hub_get(HubState *out)
{
    SDL_AtomicLock(&lock);
    ensure_init();
    *out = state;
    SDL_AtomicUnlock(&lock);
}

void hub_clear(void)
{
    HubState idle;
    hub_idle(&idle);
    store_state(&idle);
}

static int has_item(const HubState *s)
{
    return s->login[0] || s->name[0] || s->user_id[0] || s->vod_id || s->clip[0] || s->is_vod || s->is_clip;
}

static void kstr_or_null(JsonW *w, const char *k, const char *v) { jw_kstr(w, k, v && v[0] ? v : NULL); }

int hub_state_json(struct JsonW *w)
{
    static const char *const ST[] = { "idle", "buffering", "playing", "paused", "ended", "error" };
    HubState s;
    int fav, open;
    SDL_AtomicLock(&lock);
    ensure_init();
    s = state;
    fav = fav_cur;
    open = player_seen_open;
    SDL_AtomicUnlock(&lock);

    /* PlaybackSnapshot.toJson (HUB:54-81): kind none only for the IDLE snapshot (no item) */
    int active = has_item(&s);
    int vod = active && (s.is_vod || s.is_clip);
    jw_obj(w);
    jw_kstr(w, "status", ST[s.status]);
    jw_kstr(w, "kind", !active ? "none" : vod ? "vod" : "live");
    kstr_or_null(w, "channel", s.name[0] ? s.name : s.login);
    kstr_or_null(w, "login", s.login);
    kstr_or_null(w, "user_id", s.user_id);
    kstr_or_null(w, "title", s.title);
    kstr_or_null(w, "category", s.category);
    jw_kint(w, "viewers", (int)s.viewers);
    if (s.started_at_ms > 0) {
        long long up = (long long)((wall_ms() - s.started_at_ms) / 60000);
        jw_kint(w, "uptime_min", up < 0 ? 0 : up);
    } else {
        jw_knull(w, "uptime_min");
    }
    kstr_or_null(w, "language", s.language);
    kstr_or_null(w, "avatar_url", s.avatar_url);
    kstr_or_null(w, "thumbnail_url", s.thumbnail_url);
    kstr_or_null(w, "quality", s.quality);
    jw_key(w, "qualities");
    jw_arr(w);
    for (int i = 0; i < s.n_qualities; i++) jw_str(w, s.qualities[i]);
    jw_end(w);
    jw_kint(w, "behind_live_s", s.behind_live_s > 0 ? s.behind_live_s : 0);
    /* vodId = videoId of a recording or clip (0 for a clip without its recording), null for live */
    if (vod) jw_kint(w, "vod_id", s.vod_id);
    else jw_knull(w, "vod_id");
    if (vod && s.position_s >= 0) jw_kint(w, "vod_position_s", s.position_s);
    else jw_knull(w, "vod_position_s");
    if (vod && s.duration_s >= 0) jw_kint(w, "vod_length_s", s.duration_s);
    else jw_knull(w, "vod_length_s");
    jw_kbool(w, "chat_visible", s.chat_visible);
    kstr_or_null(w, "chat_layout", s.chat_layout);
    jw_kbool(w, "multiview", s.multiview);
    jw_kint(w, "volume", s.volume >= 0 ? s.volume : 100);
    jw_kbool(w, "audio_only", s.audio_only);
    jw_kbool(w, "followed", s.followed);
    /* CompanionServer.buildState replaces favorite in place when the user id is set (Gson keeps the order) */
    jw_kbool(w, "favorite", s.user_id[0] ? fav : s.favorite);
    jw_kstr(w, "app_version", app_version());
    jw_kbool(w, "chat_allowed", pref_bool(PREF_pref_companion_chat));
    jw_kbool(w, "player_open", open || s.player_open);
    jw_kbool(w, "settings_allowed", pref_bool(PREF_pref_companion_settings));
    jw_kbool(w, "log_allowed", pref_bool(PREF_pref_companion_log));
    jw_end(w);
    return w->oom ? -1 : 0;
}

/* HubEvent.toJson: {"event_type":type} followed by the members of data in their order and JSON types. */
void hub_event(const char *type, const char *data_obj_json)
{
    if (!type || !*type) return;
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kstr(&w, "event_type", type);
    jw_end(&w);
    char *head = jw_take(&w, NULL);
    if (!head) return;
    size_t hl = strlen(head);                       /* ends with '}' */
    const char *in = NULL;
    size_t il = 0;
    if (data_obj_json) {
        const char *a = data_obj_json;
        while (*a == ' ' || *a == '\t' || *a == '\n' || *a == '\r') a++;
        const char *b = a + strlen(a);
        while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\n' || b[-1] == '\r')) b--;
        if (b - a >= 2 && *a == '{' && b[-1] == '}') {
            in = a + 1;
            il = (size_t)(b - a - 2);
            while (il && (*in == ' ' || *in == '\n' || *in == '\t' || *in == '\r')) { in++; il--; }
        }
    }
    char *out = malloc(hl + il + 2);
    if (!out) { free(head); return; }
    memcpy(out, head, hl - 1);
    size_t n = hl - 1;
    if (il) {
        out[n++] = ',';
        memcpy(out + n, in, il);
        n += il;
    }
    out[n++] = '}';
    out[n] = 0;
    free(head);
    ws_broadcast("event", out);
    /* the MQTT bridge (P33) publishes it on <base>/event: package event EV_PKG(16, 0), the bus frees out */
    app_emit(EV_PKG(16, 0), 0, out, free);
}

/* --------------------------------------------------------------------------------- HubSnapshot.of (U6) */

static void cpy(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

static int is_blank(const char *s)
{
    const char *p = s;
    int c;
    while ((c = utf8_next(&p)) >= 0)
        if (!(c == ' ' || (c >= 9 && c <= 13) || (c >= 28 && c <= 31) || c == 0xA0 || c == 0x1680 ||
              (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
              c == 0x3000))
            return 0;
    return 1;
}

/* Movie.setVideoIdFromString: the first run of ASCII digits that fits a long, 0 when none. */
static long long digits_id(const char *s)
{
    for (const char *p = s; *p;) {
        if (*p < '0' || *p > '9') { p++; continue; }
        const char *q = p;
        while (*q >= '0' && *q <= '9') q++;
        if (q - p <= 19) {
            char buf[20];
            memcpy(buf, p, (size_t)(q - p));
            buf[q - p] = 0;
            unsigned long long v = strtoull(buf, NULL, 10);
            if (v <= (unsigned long long)LLONG_MAX) return (long long)v;
        }
        p = q;
    }
    return 0;
}

/* The item fields of the snapshot (HubSnapshot.of). The player-state fields (status, avatar_url, quality, qualities,
 * chat, multiview, volume, audio_only, followed, player_open) stay as the caller set them; m NULL = IDLE.
 * live_offset_ms < 0 = unknown (C.TIME_UNSET). */
void hub_fill_item(HubState *s, const Item *m, int vod, long long pos_ms, long long dur_ms, long long live_offset_ms)
{
    if (!m) {
        int open = s->player_open;
        hub_idle(s);
        s->player_open = open;
        return;
    }
    s->is_clip = m->kind == IT_CLIP;
    s->is_vod = vod && !s->is_clip;
    if (s->is_clip) vod = 1;
    cpy(s->name, sizeof s->name, m->name[0] ? m->name : m->login);      /* displayName.ifEmpty { login } */
    cpy(s->login, sizeof s->login, m->login);
    cpy(s->user_id, sizeof s->user_id, atoll(m->user_id) > 0 ? m->user_id : "");
    cpy(s->title, sizeof s->title, m->title);
    cpy(s->category, sizeof s->category, m->game);                       /* gameName.ifEmpty { null } */
    s->viewers = m->viewers;
    s->started_at_ms = vod ? 0 : m->started_ms;
    cpy(s->language, sizeof s->language,
        !is_blank(m->language) && strcmp(m->language, "N/A") ? m->language : "");   /* StreamInfoText.language */
    cpy(s->thumbnail_url, sizeof s->thumbnail_url, m->thumb[0] ? m->thumb : m->box_art);   /* cardImageUrl */
    s->behind_live_s = vod || live_offset_ms < 0 ? 0 : (long)(live_offset_ms / 1000);
    if (vod) {
        s->vod_id = m->kind == IT_VOD ? (m->vod_id > 0 ? m->vod_id : digits_id(m->id)) : m->vod_id;
        s->position_s = (long)(pos_ms / 1000);
        s->duration_s = dur_ms > 0 ? (long)(dur_ms / 1000) : -1;
    } else {
        s->vod_id = 0;
        s->position_s = s->duration_s = -1;
    }
    cpy(s->clip, sizeof s->clip, s->is_clip ? m->id : "");
    s->favorite = m->favorite;
}

/* ------------------------------------------------------------------------------- HubCommandRouter.parse */

static const char *const NAMES[] = {
    "play_pause", "play", "pause", "live", "next", "previous", "close", "watch", "quality",
    "chat", "chat_layout", "volume", "chat_message", "notify", "replay", "audio_only"
};

static int kt_space(int c)   /* Kotlin Char.isWhitespace */
{
    return c == ' ' || (c >= 9 && c <= 13) || (c >= 28 && c <= 31) || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* String.trim() into a fresh buffer (caller frees) */
static char *kt_trim(const char *s)
{
    const char *p = s, *start = NULL, *end = s;
    for (;;) {
        const char *at = p;
        int c = utf8_next(&p);
        if (c < 0) break;
        if (!kt_space(c)) {
            if (!start) start = at;
            end = p;
        }
    }
    if (!start) start = end = s;
    size_t n = (size_t)(end - start);
    char *o = malloc(n + 1);
    if (!o) return NULL;
    memcpy(o, start, n);
    o[n] = 0;
    return o;
}

/* p.uppercase() in ON/TRUE/1 -> 1, OFF/FALSE/0 -> 0, else -1. The only non-ASCII characters whose uppercase gives
 * these letters are U+017F (long s -> S) and U+FB00 (ff ligature -> FF). */
static int on_off(const char *p)
{
    char up[16];
    size_t n = 0;
    const char *s = p;
    int c;
    while ((c = utf8_next(&s)) >= 0) {
        const char *add;
        char one[2] = { 0, 0 };
        if (c >= 'a' && c <= 'z') { one[0] = (char)(c - 32); add = one; }
        else if (c < 0x80) { one[0] = (char)c; add = one; }
        else if (c == 0x17F) add = "S";
        else if (c == 0xFB00) add = "FF";
        else return -1;
        size_t l = strlen(add);
        if (n + l >= sizeof up) return -1;
        memcpy(up + n, add, l);
        n += l;
    }
    up[n] = 0;
    if (!strcmp(up, "ON") || !strcmp(up, "TRUE") || !strcmp(up, "1")) return 1;
    if (!strcmp(up, "OFF") || !strcmp(up, "FALSE") || !strcmp(up, "0")) return 0;
    return -1;
}

static int is_login(const char *s)   /* ^[A-Za-z0-9_]{1,25}$ */
{
    size_t n = strlen(s);
    if (n < 1 || n > 25) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

static int is_slug(const char *s)    /* ^[A-Za-z0-9_-]{5,120}$ */
{
    size_t n = strlen(s);
    if (n < 5 || n > 120) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static void lower_ascii(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32); }

/* Kotlin take(n) on a UTF-16 string, never splitting a surrogate pair, into a buffer of `size` bytes (cut further at
 * a code point when the bytes do not fit). */
static void take_u16(char *dst, size_t size, const char *src, int max_u16)
{
    char *t = malloc(strlen(src) + 1);
    if (!t) { dst[0] = 0; return; }
    strcpy(t, src);
    utf8_truncate_u16(t, max_u16);
    size_t n = strlen(t);
    if (n >= size) {
        n = size - 1;
        while (n && ((unsigned char)t[n] & 0xC0) == 0x80) n--;   /* back to a code point start */
    }
    memcpy(dst, t, n);
    dst[n] = 0;
    free(t);
}

/* ---- Gson JsonElement.getAsString / getAsLong / getAsInt (JsonNull filtered by the caller) ---- */

/* 0 = ok; -1 = Gson throws (object, array of size != 1) */
static int g_str(const Sj *v, const char **out)
{
    switch (v->type) {
    case SJ_STR: *out = v->str ? v->str : ""; return 0;
    case SJ_NUM: *out = v->str ? v->str : "0"; return 0;   /* LazilyParsedNumber.toString = the source text */
    case SJ_BOOL: *out = v->num ? "true" : "false"; return 0;
    case SJ_ARR: return sj_len(v) == 1 && sj_at(v, 0)->type != SJ_NULL ? g_str(sj_at(v, 0), out) : -1;
    default: return -1;
    }
}

static int parse_java_long(const char *s, long long *out)   /* Long.parseLong */
{
    const char *p = s;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if (!*p) return -1;
    unsigned long long v = 0, lim = neg ? (unsigned long long)LLONG_MAX + 1 : (unsigned long long)LLONG_MAX;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        unsigned d = (unsigned)(*p - '0');
        if (v > (lim - d) / 10) return -1;
        v = v * 10 + d;
    }
    *out = neg ? (long long)(0 - v) : (long long)v;
    return 0;
}

/* BigDecimal(text).longValue(): the integer part, low 64 bits */
static long long big_long(const char *text)
{
    double d = strtod(text, NULL);
    if (isnan(d)) return 0;
    d = trunc(d);
    if (d >= 9.2233720368547758e18 || d <= -9.2233720368547758e18) return (long long)fmod(d, 18446744073709551616.0);
    return (long long)d;
}

static int g_long(const Sj *v, long long *out)
{
    switch (v->type) {
    case SJ_NUM:
        if (parse_java_long(v->str ? v->str : "0", out) != 0) *out = big_long(v->str ? v->str : "0");
        return 0;
    case SJ_STR: return parse_java_long(v->str ? v->str : "", out);
    case SJ_BOOL: return -1;                                   /* Long.parseLong("true") */
    case SJ_ARR: return sj_len(v) == 1 && sj_at(v, 0)->type != SJ_NULL ? g_long(sj_at(v, 0), out) : -1;
    default: return -1;
    }
}

static int g_int(const Sj *v, int *out)
{
    long long l;
    switch (v->type) {
    case SJ_NUM:
        /* LazilyParsedNumber.intValue: Integer.parseInt, else (int) Long.parseLong, else BigDecimal.intValue */
        if (parse_java_long(v->str ? v->str : "0", &l) != 0) l = big_long(v->str ? v->str : "0");
        *out = (int)(unsigned)(unsigned long long)l;
        return 0;
    case SJ_STR:                                               /* Integer.parseInt */
        if (parse_java_long(v->str ? v->str : "", &l) != 0 || l > INT_MAX || l < INT_MIN) return -1;
        *out = (int)l;
        return 0;
    case SJ_BOOL: return -1;
    case SJ_ARR: return sj_len(v) == 1 && sj_at(v, 0)->type != SJ_NULL ? g_int(sj_at(v, 0), out) : -1;
    default: return -1;
    }
}

/* o.get(k)?.takeIf { !it.isJsonNull } */
static const Sj *member(const Sj *o, const char *k)
{
    const Sj *v = sj_get(o, k);
    return v && v->type != SJ_NULL ? v : NULL;
}

/* String.toFloatOrNull() then toInt(): Java's float grammar (decimal, NaN, Infinity, hex with p, suffix f/d). */
static int to_float_int(const char *p, int *out)
{
    const char *s = p;
    if (*s == '+' || *s == '-') s++;
    double d;
    if (!strcmp(s, "NaN")) d = NAN;
    else if (!strcmp(s, "Infinity")) d = *p == '-' ? -INFINITY : INFINITY;
    else {
        size_t n = strlen(s);
        if (!n) return -1;
        int hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
        size_t end = n;
        if (s[end - 1] == 'f' || s[end - 1] == 'F' || s[end - 1] == 'd' || s[end - 1] == 'D') end--;
        if (hex) {
            /* HexSignificand: hex digits with at most one '.', at least one digit; then p, a sign, decimal digits */
            size_t i = 2;
            int hd = 0, dot = 0;
            for (; i < end && s[i] != 'p' && s[i] != 'P'; i++) {
                char c = s[i];
                if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) hd++;
                else if (c == '.' && !dot) dot = 1;
                else return -1;
            }
            if (!hd || i >= end) return -1;
            i++;
            if (i < end && (s[i] == '+' || s[i] == '-')) i++;
            if (i >= end) return -1;
            for (; i < end; i++)
                if (s[i] < '0' || s[i] > '9') return -1;
        } else {
            int digits = 0, dot = 0, exp = 0;
            for (size_t i = 0; i < end; i++) {
                char c = s[i];
                if (c >= '0' && c <= '9') digits++;
                else if (c == '.' && !dot && !exp) dot = 1;
                else if ((c == 'e' || c == 'E') && digits && !exp) {
                    exp = 1;
                    if (i + 1 < end && (s[i + 1] == '+' || s[i + 1] == '-')) i++;
                    if (i + 1 >= end) return -1;
                } else return -1;
            }
            if (!digits) return -1;
        }
        char buf[128];
        size_t bl = (size_t)(s - p) + end;
        if (bl >= sizeof buf) {
            /* very long digit strings: strtof on the whole text still gives the float value */
            char *t = malloc(bl + 1);
            if (!t) return -1;
            memcpy(t, p, bl);
            t[bl] = 0;
            d = strtof(t, NULL);
            free(t);
        } else {
            memcpy(buf, p, bl);
            buf[bl] = 0;
            d = strtof(buf, NULL);
        }
    }
    float f = (float)d;
    /* Kotlin Float.toInt(): NaN -> 0, saturating, toward zero */
    if (isnan(f)) *out = 0;
    else if (f >= 2147483647.0f) *out = INT_MAX;
    else if (f <= -2147483648.0f) *out = INT_MIN;
    else *out = (int)f;
    return 0;
}

static int parse_watch(const char *p, HubCmd *c)
{
    if (p[0] == '{') {
        Sj *o = sj_parse(p);
        int ok = -1;
        if (o && o->type == SJ_OBJ) {
            const Sj *v;
            const char *s;
            /* {"clip": "<slug>"} first */
            if ((v = member(o, "clip"))) {
                if (g_str(v, &s) != 0) goto done;                 /* asString throws: invalid */
                char *t = kt_trim(s);
                int good = t && is_slug(t);
                if (good) cpy(c->clip, sizeof c->clip, t);
                free(t);
                if (good) { cpy(c->name, sizeof c->name, "watchClip"); ok = 0; goto done; }
            }
            long long vod = 0;
            int has_vod = 0;
            if ((v = member(o, "vod_id"))) {
                if (g_long(v, &vod) != 0) goto done;
                has_vod = 1;
            }
            if (has_vod && vod > 0) {
                int pos;
                c->vod_id = vod;
                c->position_s = -1;
                if ((v = member(o, "position_s"))) {
                    if (g_int(v, &pos) != 0) goto done;
                    c->position_s = pos;
                }
                cpy(c->name, sizeof c->name, "watchVod");
                ok = 0;
                goto done;
            }
            if ((v = member(o, "login"))) {
                if (g_str(v, &s) != 0) goto done;
                char *t = kt_trim(s);
                const char *l = t ? t : "";
                if (*l == '@') l++;
                if (is_login(l)) {
                    cpy(c->login, sizeof c->login, l);
                    lower_ascii(c->login);
                    cpy(c->name, sizeof c->name, "watch");
                    ok = 0;
                }
                free(t);
            }
        }
    done:
        sj_free(o);
        return ok;
    }
    const char *l = p[0] == '@' ? p + 1 : p;
    if (!is_login(l)) return -1;
    cpy(c->login, sizeof c->login, l);
    lower_ascii(c->login);
    cpy(c->name, sizeof c->name, "watch");
    return 0;
}

static int parse_notice(const char *p, HubCmd *c)
{
    c->seconds = 8;
    if (p[0] != '{') {
        if (!p[0]) return -1;
        take_u16(c->title, sizeof c->title, p, 80);
        c->on = 0;
        return 0;
    }
    Sj *o = sj_parse(p);
    int ok = -1;
    if (o && o->type == SJ_OBJ) {
        const Sj *v;
        const char *s;
        if (!(v = member(o, "title")) || g_str(v, &s) != 0) goto done;
        take_u16(c->title, sizeof c->title, s, 80);
        c->on = 0;
        if ((v = member(o, "text"))) {
            if (g_str(v, &s) != 0) goto done;
            take_u16(c->text, sizeof c->text, s, 200);
            c->on = 1;                                         /* text given (null vs "" for the toast) */
        }
        if ((v = member(o, "image_url"))) {
            if (g_str(v, &s) != 0) goto done;
            if (!strncmp(s, "http", 4)) {
                if (strlen(s) < sizeof c->image) cpy(c->image, sizeof c->image, s);
                else LOGW(TAG, "notice picture URL too long (%u bytes), left out", (unsigned)strlen(s));
            }
        }
        if ((v = member(o, "seconds"))) {
            int sec;
            if (g_int(v, &sec) != 0) goto done;
            c->seconds = sec;
        }
        if (c->seconds < 2) c->seconds = 2;
        if (c->seconds > 60) c->seconds = 60;
        ok = 0;
    }
done:
    sj_free(o);
    return ok;
}

int hub_parse(const char *name, const char *payload_json, HubCmd *out)
{
    memset(out, 0, sizeof *out);
    out->on = out->volume = out->seconds = -1;
    out->position_s = -1;
    if (!name) return -1;
    int known = 0;
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) known |= !strcmp(name, NAMES[i]);
    if (!known) return -1;
    cpy(out->name, sizeof out->name, name);
    char *p = kt_trim(payload_json ? payload_json : "");
    if (!p) return -1;
    int r = 0;
    if (!strcmp(name, "audio_only") || !strcmp(name, "chat")) {
        out->on = on_off(p);
        r = out->on < 0 ? -1 : 0;
    } else if (!strcmp(name, "watch")) {
        r = parse_watch(p, out);
    } else if (!strcmp(name, "quality")) {
        int n = utf16_len(p, -1);
        if (n < 1 || n > 40) r = -1;
        else cpy(out->text, sizeof out->text, p);
    } else if (!strcmp(name, "chat_layout")) {
        if (strcmp(p, "side_by_side") && strcmp(p, "overlay") && strcmp(p, "transparent")) r = -1;
        else cpy(out->text, sizeof out->text, p);
    } else if (!strcmp(name, "volume")) {
        int v;
        if (to_float_int(p, &v) != 0) r = -1;
        else out->volume = v < 0 ? 0 : v > 100 ? 100 : v;
    } else if (!strcmp(name, "chat_message")) {
        if (!p[0]) r = -1;
        else take_u16(out->text, sizeof out->text, p, 500);
    } else if (!strcmp(name, "notify")) {
        r = parse_notice(p, out);
    }
    free(p);
    if (r != 0) {
        HubCmd blank;
        memset(&blank, 0, sizeof blank);
        *out = blank;
        out->on = out->volume = out->seconds = -1;
        out->position_s = -1;
    }
    return r;
}

#ifdef SHRUG_DESKTOP
static int n_ignored, n_dispatched;
#endif

void hub_dispatch(const char *name, const char *payload_json)
{
    HubCmd *c = malloc(sizeof *c);
    if (!c) return;
    if (hub_parse(name, payload_json, c) != 0) {
        LOGW(TAG, "Ignored command %s", name ? name : "");
#ifdef SHRUG_DESKTOP
        if (app_is_main_thread()) td_metric("hub_ignored", ++n_ignored);
#endif
        free(c);
        return;
    }
    app_emit(EV_HUB_CMD, 0, c, free);
}

/* ------------------------------------------------------------------------- HubCommandRouter.run (main) */

#ifdef SHRUG_DESKTOP
static int n_started, n_toasts, n_sunk;
#endif

static void start_player(const Item *it)
{
    /* PlayerActivity with the item as extra: no queue, no start position (the resume rule applies) */
    player_switch(it, NULL, 0, -1);
#ifdef SHRUG_DESKTOP
    td_metric("hub_started", ++n_started);
#endif
}

void hub__run(const HubCmd *c)
{
    if (player_is_open()) {
        for (int i = 0; i < reg_n_hub; i++)
            if (reg_hub[i].name && !strcmp(reg_hub[i].name, c->name) && reg_hub[i].fn && reg_hub[i].fn(c)) {
#ifdef SHRUG_DESKTOP
                td_metric("hub_sunk", ++n_sunk);
#endif
                return;
            }
        LOGD(TAG, "No player command for %s", c->name);
        return;
    }
    /* No player: start one, or show a notice as a toast; everything else needs a player */
    Item it;
    memset(&it, 0, sizeof it);
    it.offset_s = -1;
    it.progress_pct = -1;
    if (!strcmp(c->name, "watch")) {
        it.kind = IT_STREAM;
        cpy(it.login, sizeof it.login, c->login);
        cpy(it.name, sizeof it.name, c->login);
        start_player(&it);
    } else if (!strcmp(c->name, "watchVod")) {
        it.kind = IT_VOD;
        snprintf(it.id, sizeof it.id, "%lld", c->vod_id);
        it.vod_id = c->vod_id;
        start_player(&it);
    } else if (!strcmp(c->name, "watchClip")) {
        it.kind = IT_CLIP;
        cpy(it.id, sizeof it.id, c->clip);
        start_player(&it);
    } else if (!strcmp(c->name, "notify")) {
        /* listOfNotNull(title, text).joinToString(": "), Toast.LENGTH_LONG */
        char msg[sizeof c->title + sizeof c->text + 4];
        if (c->on == 1) snprintf(msg, sizeof msg, "%s: %s", c->title, c->text);
        else snprintf(msg, sizeof msg, "%s", c->title);
        toast_system(msg);
#ifdef SHRUG_DESKTOP
        td_metric("hub_toasts", ++n_toasts);
#endif
    } else if (!strcmp(c->name, "chat_message")) {
        chat_panel_send(c->text, 0, 0);         /* no chat is open: says so */
    } else {
        LOGD(TAG, "No player open for %s", c->name);
    }
}

static void on_hub_cmd(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)ud;
    if (data) hub__run((const HubCmd *)data);
#ifdef SHRUG_DESKTOP
    td_metric("hub_dispatched", ++n_dispatched);
#endif
}

static void on_player(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (a == PEV_OPENED) {
        SDL_AtomicLock(&lock);
        player_seen_open = 1;
        SDL_AtomicUnlock(&lock);
    } else if (a == PEV_CLOSED) {
        /* PlaybackStateHub.clear(owner): commands gone, snapshot IDLE */
        SDL_AtomicLock(&lock);
        player_seen_open = 0;
        SDL_AtomicUnlock(&lock);
        hub_clear();
    }
}

static void on_store(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (a == ST_FAVORITES) refresh_fav();
}

REGISTER_INIT(hub_init, INIT_SERVICES);
int hub_init(void)
{
    SDL_AtomicLock(&lock);
    ensure_init();
    SDL_AtomicUnlock(&lock);
    app_listen(EV_HUB_CMD, on_hub_cmd, NULL);
    app_listen(EV_PLAYER, on_player, NULL);
    app_listen(EV_STORE, on_store, NULL);
    return 0;
}

#ifdef SHRUG_DESKTOP
/* hub_cmd <name> [payload]: as if a phone or Home Assistant sent the command */
REGISTER_TD("hub_cmd", td_hub_cmd);
int td_hub_cmd(const char *td_args_)
{
    char *argv[3], buf[2048];
    int n = td_args(td_args_ ? td_args_ : "", argv, 3, buf, sizeof buf);
    if (n < 1) return 1;
    hub_dispatch(argv[0], n > 1 ? argv[1] : "");
    return 0;
}

/* hub_state: logs the state JSON and reports its length as the metric hub_state_len */
REGISTER_TD("hub_state", td_hub_state);
int td_hub_state(const char *td_args_)
{
    (void)td_args_;
    JsonW w;
    jw_init(&w, 0);
    hub_state_json(&w);
    td_log("hub state %s", jw_cstr(&w));
    td_metric("hub_state_len", (double)w.len);
    jw_free(&w);
    return 0;
}
#endif
