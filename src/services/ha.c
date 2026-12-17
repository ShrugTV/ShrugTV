/*
 * Home Assistant side of the MQTT bridge (P33; login_misc.md 8.1, 8.3, 8.5, 8.6, 7.1), the pure parts of Android's
 * ha/MqttSettings.kt (derived values), ha/HaDiscovery.kt (topics, discovery configs, entity counts),
 * ha/FollowedList.kt (the followed-channels message) and PlaybackSnapshot.toJson (the state message). No threads, no
 * I/O: mqtt.c calls these from its own thread and from the main thread; tests/test_mqtt.c checks them against the
 * Android unit tests (HaDiscoveryTest, FollowedListTest) and byte for byte against Gson's output.
 *
 * Gson's JsonElement.toString() is not HTML-safe ('<', '>', '\'' and '=' stay as they are), which is what jw.h writes,
 * so the templates ({{ value_json.channel if value_json.channel else 'none' }}) come out exactly as on Android.
 */
#include "hub.h"
#include "jw.h"
#include "prefs_ids.h"
#include "utf.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- shared with mqtt.c and tests/test_mqtt.c (P33 has no header of its own; cr_P33.md 1) ---- */
enum { HA_INFO = 1, HA_AVATAR = 2, HA_PREVIEW = 4, HA_EVENTS = 8, HA_FOLLOWED = 16, HA_CONTROLS = 32, HA_ALL = 63 };

typedef struct HaDisc {
    char device_id[64], device_name[128], model[96], sw_version[40];
    int commands;
    char topic_prefix[72], discovery_prefix[72];
    unsigned groups;
    /* derived by ha_disc_init */
    char base[144], node_id[80];
    char owner_topic[160], discovery_root[176], availability_topic[176], state_topic[160], event_topic[160];
    char followed_topic[160], command_wildcard[160];
} HaDisc;

typedef struct HaFollowItem {
    const char *login, *name, *game, *title;
    long long viewers;
    int favorite;
} HaFollowItem;

typedef void (*HaConfigFn)(const char *topic, const char *payload, void *ud);

void ha_normalise_url(const char *raw, char *out, size_t n);
int  ha_url_usable(const char *url);
void ha_topic_prefix(const char *raw, char *out, size_t n);
void ha_discovery_prefix(const char *raw, char *out, size_t n);
void ha_device_id_from(const char *name, const char *hash, char *out, size_t n);
void ha_disc_init(HaDisc *d, const char *device_id, const char *device_name, const char *model, const char *sw_version,
                  int commands, const char *topic_prefix, const char *discovery_prefix, unsigned groups);
void ha_command_topic(const HaDisc *d, const char *name, char *out, size_t n);
int  ha_disc_configs(const HaDisc *d, const char (*qualities)[40], int n_qualities, HaConfigFn fn, void *ud);
void ha_disc_counts_json(const HaDisc *d, JsonW *w);
int  ha_disc_count(const HaDisc *d, unsigned group);
char *ha_followed_build(const HaFollowItem *live, int n_live, const HaFollowItem *followed, int n_followed,
                        long long now_ms);
int  ha_state_json(const HubState *s, long long now_ms, const char *app_version, JsonW *w);
int  ha_state_active(const HubState *s);
#define HA_FOLLOWED_MAX_BYTES 14000
#define HA_DEFAULT_TOPIC_PREFIX "shrugtv"
#define HA_DEFAULT_DISCOVERY_PREFIX "homeassistant"

/* ------------------------------------------------------------------------------- MqttSettings derivations */

static int kt_space(unsigned char c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0x1c || c == 0x1d || c == 0x1e || c == 0x1f; }

/* Kotlin trim() for the ASCII whitespace that can reach a settings text field; returns the trimmed length. */
static size_t trimmed(const char *raw, const char **start)
{
    const char *a = raw ? raw : "";
    while (*a && kt_space((unsigned char)*a)) a++;
    size_t len = strlen(a);
    while (len && kt_space((unsigned char)a[len - 1])) len--;
    *start = a;
    return len;
}

static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

/* MqttSettings.normaliseUrl: "192.168.0.10" -> "tcp://192.168.0.10:1883"; keeps tcp:// and ssl:// URLs. */
void ha_normalise_url(const char *raw, char *out, size_t n)
{
    const char *a;
    size_t len = trimmed(raw, &a);
    char u[512];
    if (len >= sizeof u) len = sizeof u - 1;
    memcpy(u, a, len);
    u[len] = 0;
    if (!n) return;
    if (!u[0]) { out[0] = 0; return; }
    if (starts(u, "tcp://") || starts(u, "ssl://")) { snprintf(out, n, "%s", u); return; }
    if (starts(u, "mqtt://")) {
        const char *h = u + 7;
        snprintf(out, n, "tcp://%s%s", h, strchr(h, ':') ? "" : ":1883");
        return;
    }
    if (starts(u, "mqtts://")) {
        const char *h = u + 8;
        snprintf(out, n, "ssl://%s%s", h, strchr(h, ':') ? "" : ":8883");
        return;
    }
    snprintf(out, n, "tcp://%s%s", u, strchr(u, ':') ? "" : ":1883");
}

/* MqttSettings.isUsable without the switch */
int ha_url_usable(const char *url) { return url && (starts(url, "tcp://") || starts(url, "ssl://")); }

/* cleanPath: ^[A-Za-z0-9_\-]+(/[A-Za-z0-9_\-]+)*$ and at most 64 characters, else NULL */
static int clean_path(const char *raw, char *out, size_t n)
{
    const char *a;
    size_t len = trimmed(raw, &a);
    if (!len || len > 64 || len >= n) return 0;
    int seg = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)a[i];
        if (c == '/') {
            if (!seg) return 0;
            seg = 0;
        } else if (isalnum(c) || c == '_' || c == '-') {
            seg++;
        } else {
            return 0;
        }
    }
    if (!seg) return 0;
    memcpy(out, a, len);
    out[len] = 0;
    return 1;
}

/* MqttSettings.FOREIGN_ROOTS: first topic levels of other systems */
static const char *const FOREIGN_ROOTS[] = {
    "homeassistant", "zigbee2mqtt", "zwave", "zwavejs", "zwave2mqtt", "tasmota", "tele", "stat", "cmnd",
    "esphome", "shellies", "shelly", "shellyplus", "frigate", "owntracks", "valetudo", "rtl_433",
    "deconz", "ring", "teslamate", "wled", "openmqttgateway"
};

void ha_topic_prefix(const char *raw, char *out, size_t n)
{
    char p[80];
    if (!clean_path(raw, p, sizeof p)) { snprintf(out, n, "%s", HA_DEFAULT_TOPIC_PREFIX); return; }
    char first[80];
    size_t i = 0;
    for (; p[i] && p[i] != '/'; i++) first[i] = (char)tolower((unsigned char)p[i]);
    first[i] = 0;
    for (size_t k = 0; k < sizeof FOREIGN_ROOTS / sizeof *FOREIGN_ROOTS; k++)
        if (!strcmp(first, FOREIGN_ROOTS[k])) { snprintf(out, n, "%s", HA_DEFAULT_TOPIC_PREFIX); return; }
    snprintf(out, n, "%s", p);
}

void ha_discovery_prefix(const char *raw, char *out, size_t n)
{
    char p[80];
    snprintf(out, n, "%s", clean_path(raw, p, sizeof p) ? p : HA_DEFAULT_DISCOVERY_PREFIX);
}

/*
 * HaDiscovery.deviceIdFrom: lowercase, ä->ae ö->oe ü->ue ß->ss, runs of anything outside [a-z0-9] -> "_", trimmed of
 * "_", at most 32 characters; empty -> "shrugtv_<hash>". Kotlin lowercases first, so Ä Ö Ü and the capital sharp s
 * (U+1E9E, lowercase ß) are replaced too; every other non-ASCII letter ends up in a "_" run either way.
 */
void ha_device_id_from(const char *name, const char *hash, char *out, size_t n)
{
    char slug[512];
    size_t k = 0;
    int run = 0;   /* inside a run of replaced characters */
    const char *p = name ? name : "";
    while (*p && k + 3 < sizeof slug) {
        const char *before = p;
        int cp = utf8_next(&p);
        if (cp < 0) break;
        const char *rep = NULL;
        char one[2] = { 0, 0 };
        if (cp >= 'A' && cp <= 'Z') { one[0] = (char)(cp + 32); rep = one; }
        else if ((cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9')) { one[0] = (char)cp; rep = one; }
        else if (cp == 0xE4 || cp == 0xC4) rep = "ae";
        else if (cp == 0xF6 || cp == 0xD6) rep = "oe";
        else if (cp == 0xFC || cp == 0xDC) rep = "ue";
        else if (cp == 0xDF || cp == 0x1E9E) rep = "ss";
        (void)before;
        if (rep) {
            size_t rl = strlen(rep);
            memcpy(slug + k, rep, rl);
            k += rl;
            run = 0;
        } else if (!run) {
            slug[k++] = '_';
            run = 1;
        }
    }
    slug[k] = 0;
    char *a = slug;
    while (*a == '_') a++;
    size_t len = strlen(a);
    while (len && a[len - 1] == '_') len--;
    if (len > 32) len = 32;
    a[len] = 0;
    if (!len) snprintf(out, n, "shrugtv_%s", hash ? hash : "");
    else snprintf(out, n, "%s", a);
}

/* ------------------------------------------------------------------------------------------ HaDiscovery */

void ha_disc_init(HaDisc *d, const char *device_id, const char *device_name, const char *model, const char *sw_version,
                  int commands, const char *topic_prefix, const char *discovery_prefix, unsigned groups)
{
    memset(d, 0, sizeof *d);
    snprintf(d->device_id, sizeof d->device_id, "%s", device_id ? device_id : "");
    snprintf(d->device_name, sizeof d->device_name, "%s", device_name ? device_name : "");
    snprintf(d->model, sizeof d->model, "%s", model ? model : "");
    snprintf(d->sw_version, sizeof d->sw_version, "%s", sw_version ? sw_version : "");
    d->commands = commands ? 1 : 0;
    snprintf(d->topic_prefix, sizeof d->topic_prefix, "%s", topic_prefix && *topic_prefix ? topic_prefix : HA_DEFAULT_TOPIC_PREFIX);
    snprintf(d->discovery_prefix, sizeof d->discovery_prefix, "%s",
             discovery_prefix && *discovery_prefix ? discovery_prefix : HA_DEFAULT_DISCOVERY_PREFIX);
    d->groups = groups;
    snprintf(d->base, sizeof d->base, "%s/%s", d->topic_prefix, d->device_id);
    /* always starts with "shrugtv": never collides with another MQTT device of the same name */
    if (starts(d->device_id, "shrugtv")) snprintf(d->node_id, sizeof d->node_id, "%s", d->device_id);
    else snprintf(d->node_id, sizeof d->node_id, "shrugtv_%s", d->device_id);
    snprintf(d->owner_topic, sizeof d->owner_topic, "%s/owner", d->base);
    snprintf(d->discovery_root, sizeof d->discovery_root, "%s/+/%s", d->discovery_prefix, d->node_id);
    snprintf(d->availability_topic, sizeof d->availability_topic, "%s/availability", d->base);
    snprintf(d->state_topic, sizeof d->state_topic, "%s/state", d->base);
    snprintf(d->event_topic, sizeof d->event_topic, "%s/event", d->base);
    snprintf(d->followed_topic, sizeof d->followed_topic, "%s/followed", d->base);
    snprintf(d->command_wildcard, sizeof d->command_wildcard, "%s/cmd/#", d->base);
}

void ha_command_topic(const HaDisc *d, const char *name, char *out, size_t n) { snprintf(out, n, "%s/cmd/%s", d->base, name); }

typedef struct {
    const HaDisc *d;
    unsigned group;
    int all;            /* counts(): every entity counts as on */
    int count;
    unsigned count_group;
    HaConfigFn fn;
    void *ud;
    JsonW w;
} Build;

static int group_on(const Build *b)
{
    return b->all || ((b->d->groups & b->group) && (b->group != HA_CONTROLS || b->d->commands));
}

/* entity(): name, unique_id, availability_topic and the device block, in Android's order; the caller adds the
 * component's members and calls end_entity */
static void begin_entity(Build *b, const char *object_id, const char *name)
{
    char uid[160];
    jw_init(&b->w, 0);
    jw_obj(&b->w);
    jw_kstr(&b->w, "name", name);
    snprintf(uid, sizeof uid, "%s_%s", b->d->node_id, object_id);
    jw_kstr(&b->w, "unique_id", uid);
    jw_kstr(&b->w, "availability_topic", b->d->availability_topic);
    jw_key(&b->w, "device");
    jw_obj(&b->w);
    jw_key(&b->w, "identifiers");
    jw_arr(&b->w);
    jw_str(&b->w, b->d->node_id);
    jw_end(&b->w);
    jw_kstr(&b->w, "name", b->d->device_name);
    jw_kstr(&b->w, "manufacturer", "ShrugTV");
    jw_kstr(&b->w, "model", b->d->model);
    jw_kstr(&b->w, "sw_version", b->d->sw_version);
    jw_end(&b->w);
}

static void end_entity(Build *b, const char *component, const char *object_id)
{
    jw_end(&b->w);
    if (b->count_group == 0 || b->count_group == b->group) b->count++;
    if (b->fn) {
        char topic[256];
        snprintf(topic, sizeof topic, "%s/%s/%s/%s/config", b->d->discovery_prefix, component, b->d->node_id, object_id);
        b->fn(topic, group_on(b) && !b->w.oom ? jw_cstr(&b->w) : "", b->ud);
    }
    jw_free(&b->w);
}

static void kstrs(JsonW *w, const char *k, const char *const *v, int n)
{
    jw_key(w, k);
    jw_arr(w);
    for (int i = 0; i < n; i++) jw_str(w, v[i]);
    jw_end(w);
}

static void build(Build *b, const char (*qualities)[40], int nq)
{
    const HaDisc *d = b->d;
    JsonW *w = &b->w;
    char cmd[200];

    b->group = HA_INFO;
    begin_entity(b, "status", "Status");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.status }}");
    jw_kstr(w, "device_class", "enum");
    static const char *const ST[] = { "idle", "buffering", "playing", "paused", "ended", "error" };
    kstrs(w, "options", ST, 6);
    jw_kstr(w, "icon", "mdi:television-play");
    /* why playback failed ("network", "geo", "offline", ...) as the status' attribute "error" */
    jw_kstr(w, "json_attributes_topic", d->state_topic);
    jw_kstr(w, "json_attributes_template", "{{ {'error': value_json.error | default('')} | tojson }}");
    end_entity(b, "sensor", "status");

    begin_entity(b, "channel", "Channel");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.channel if value_json.channel else 'none' }}");
    jw_kstr(w, "json_attributes_topic", d->state_topic);
    jw_kstr(w, "json_attributes_template",
            "{{ {'login': value_json.login, 'title': value_json.title, 'category': value_json.category, "
            "'language': value_json.language, 'kind': value_json.kind, 'vod_id': value_json.vod_id, "
            "'vod_position_s': value_json.vod_position_s} | tojson }}");
    jw_kstr(w, "icon", "mdi:account-voice");
    end_entity(b, "sensor", "channel");

    begin_entity(b, "title", "Title");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ (value_json.title or '')[:250] }}");
    jw_kstr(w, "icon", "mdi:format-title");
    end_entity(b, "sensor", "title");

    begin_entity(b, "category", "Category");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.category or '' }}");
    jw_kstr(w, "icon", "mdi:gamepad-variant");
    end_entity(b, "sensor", "category");

    begin_entity(b, "viewers", "Viewers");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.viewers }}");
    jw_kstr(w, "state_class", "measurement");
    jw_kstr(w, "icon", "mdi:eye");
    end_entity(b, "sensor", "viewers");

    begin_entity(b, "uptime", "Uptime");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.uptime_min if value_json.uptime_min is not none else 0 }}");
    jw_kstr(w, "unit_of_measurement", "min");
    jw_kstr(w, "device_class", "duration");
    jw_kstr(w, "icon", "mdi:timer-outline");
    end_entity(b, "sensor", "uptime");

    b->group = HA_AVATAR;
    begin_entity(b, "avatar", "Channel picture");
    jw_kstr(w, "url_topic", d->state_topic);
    jw_kstr(w, "url_template", "{{ value_json.avatar_url or '' }}");
    end_entity(b, "image", "avatar");

    b->group = HA_PREVIEW;
    begin_entity(b, "preview", "Stream preview");
    jw_kstr(w, "url_topic", d->state_topic);
    jw_kstr(w, "url_template", "{{ value_json.thumbnail_url or '' }}");
    end_entity(b, "image", "preview");

    b->group = HA_EVENTS;
    begin_entity(b, "events", "Events");
    jw_kstr(w, "state_topic", d->event_topic);
    static const char *const EV[] = { "raid", "stream_ended", "followed_live" };
    kstrs(w, "event_types", EV, (int)(sizeof EV / sizeof *EV));
    jw_kstr(w, "icon", "mdi:bell-ring-outline");
    end_entity(b, "event", "events");

    /* followed channels for dashboards: the channel lists are attributes of two sensors */
    b->group = HA_FOLLOWED;
    begin_entity(b, "live_channels", "Live channels");
    jw_kstr(w, "state_topic", d->followed_topic);
    jw_kstr(w, "value_template", "{{ value_json.live_count }}");
    jw_kstr(w, "json_attributes_topic", d->followed_topic);
    jw_kstr(w, "json_attributes_template", "{{ {'channels': value_json.live, 'updated': value_json.updated} | tojson }}");
    jw_kstr(w, "state_class", "measurement");
    jw_kstr(w, "icon", "mdi:broadcast");
    end_entity(b, "sensor", "live_channels");

    begin_entity(b, "followed_channels", "Followed channels");
    jw_kstr(w, "state_topic", d->followed_topic);
    jw_kstr(w, "value_template", "{{ value_json.followed_count }}");
    jw_kstr(w, "json_attributes_topic", d->followed_topic);
    jw_kstr(w, "json_attributes_template",
            "{{ {'channels': value_json.followed, 'updated': value_json.updated} | tojson }}");
    jw_kstr(w, "state_class", "measurement");
    jw_kstr(w, "icon", "mdi:heart-multiple");
    end_entity(b, "sensor", "followed_channels");

    /* controls; removed again (empty config) when commands are switched off */
    b->group = HA_CONTROLS;
    static const char *const BTN[][2] = {
        { "play_pause", "Play/Pause" }, { "live", "Back to live" }, { "next", "Next channel" },
        { "previous", "Previous channel" }, { "close", "Close player" }
    };
    for (int i = 0; i < 5; i++) {
        begin_entity(b, BTN[i][0], BTN[i][1]);
        ha_command_topic(d, BTN[i][0], cmd, sizeof cmd);
        jw_kstr(w, "command_topic", cmd);
        jw_kstr(w, "payload_press", "PRESS");
        end_entity(b, "button", BTN[i][0]);
    }
    begin_entity(b, "chat", "Chat");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ 'ON' if value_json.chat_visible else 'OFF' }}");
    ha_command_topic(d, "chat", cmd, sizeof cmd);
    jw_kstr(w, "command_topic", cmd);
    jw_kstr(w, "icon", "mdi:chat");
    end_entity(b, "switch", "chat");

    begin_entity(b, "chat_layout", "Chat layout");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.chat_layout or 'side_by_side' }}");
    ha_command_topic(d, "chat_layout", cmd, sizeof cmd);
    jw_kstr(w, "command_topic", cmd);
    static const char *const LAY[] = { "side_by_side", "overlay", "transparent" };
    kstrs(w, "options", LAY, 3);
    end_entity(b, "select", "chat_layout");

    begin_entity(b, "quality", "Quality");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.quality or 'Auto' }}");
    ha_command_topic(d, "quality", cmd, sizeof cmd);
    jw_kstr(w, "command_topic", cmd);
    jw_key(w, "options");
    jw_arr(w);
    if (nq <= 0 || !qualities) jw_str(w, "Auto");
    for (int i = 0; qualities && i < nq; i++) jw_str(w, qualities[i]);
    jw_end(w);
    end_entity(b, "select", "quality");

    begin_entity(b, "volume", "Stream volume");
    jw_kstr(w, "state_topic", d->state_topic);
    jw_kstr(w, "value_template", "{{ value_json.volume }}");
    ha_command_topic(d, "volume", cmd, sizeof cmd);
    jw_kstr(w, "command_topic", cmd);
    jw_kint(w, "min", 0);
    jw_kint(w, "max", 100);
    jw_kint(w, "step", 5);
    jw_kstr(w, "mode", "slider");
    jw_kstr(w, "unit_of_measurement", "%");
    end_entity(b, "number", "volume");

    begin_entity(b, "watch", "Watch channel");
    ha_command_topic(d, "watch", cmd, sizeof cmd);
    jw_kstr(w, "command_topic", cmd);
    jw_kint(w, "max", 25);
    jw_kstr(w, "pattern", "^[A-Za-z0-9_]{1,25}$");
    jw_kstr(w, "icon", "mdi:play-box-outline");
    end_entity(b, "text", "watch");

    begin_entity(b, "chat_message", "Send chat message");
    ha_command_topic(d, "chat_message", cmd, sizeof cmd);
    jw_kstr(w, "command_topic", cmd);
    jw_kint(w, "max", 255);
    jw_kstr(w, "icon", "mdi:send");
    end_entity(b, "text", "chat_message");
}

/* HaDiscovery.configs: (config topic, payload) for every entity, an empty payload removes the entity in HA */
int ha_disc_configs(const HaDisc *d, const char (*qualities)[40], int n_qualities, HaConfigFn fn, void *ud)
{
    Build b;
    memset(&b, 0, sizeof b);
    b.d = d;
    b.fn = fn;
    b.ud = ud;
    build(&b, qualities, n_qualities);
    return b.count;
}

/* number of entities of one group, every entity counted (HaDiscovery.counts) */
int ha_disc_count(const HaDisc *d, unsigned group)
{
    Build b;
    memset(&b, 0, sizeof b);
    b.d = d;
    b.all = 1;
    b.count_group = group;
    build(&b, NULL, 0);
    return b.count;
}

/* "counts":{info, avatar, preview, events, followed, controls} in Android's order (groupingBy keeps it) */
void ha_disc_counts_json(const HaDisc *d, JsonW *w)
{
    static const struct { unsigned g; const char *name; } G[] = {
        { HA_INFO, "info" }, { HA_AVATAR, "avatar" }, { HA_PREVIEW, "preview" }, { HA_EVENTS, "events" },
        { HA_FOLLOWED, "followed" }, { HA_CONTROLS, "controls" }
    };
    jw_obj(w);
    for (int i = 0; i < 6; i++) jw_kint(w, G[i].name, ha_disc_count(d, G[i].g));
    jw_end(w);
}

/* ----------------------------------------------------------------------------------------- FollowedList */

static int ascii_ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int is_live_login(const HaFollowItem *live, int n, const char *login)
{
    for (int i = 0; i < n; i++)
        if (ascii_ieq(live[i].login ? live[i].login : "", login ? login : "")) return 1;
    return 0;
}

/* Level 0: titles of 120 UTF-16 units; 1: titles of 40; 2: no titles; 3: no games either. */
static char *followed_json(const HaFollowItem *live, int nl, const HaFollowItem *fol, int nf,
                           const HaFollowItem *all_live, int n_all_live, long long now_ms, int level,
                           int live_count, int followed_count, size_t *bytes)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kint(&w, "updated", now_ms);
    jw_kint(&w, "live_count", live_count);
    jw_kint(&w, "followed_count", followed_count);
    jw_key(&w, "live");
    jw_arr(&w);
    for (int i = 0; i < nl; i++) {
        const HaFollowItem *it = &live[i];
        jw_obj(&w);
        jw_kstr(&w, "login", it->login ? it->login : "");
        jw_kstr(&w, "name", it->name ? it->name : "");
        if (level < 3) jw_kstr(&w, "game", it->game ? it->game : "");
        if (level < 2) {
            char t[600];
            snprintf(t, sizeof t, "%s", it->title ? it->title : "");
            utf8_truncate_u16(t, level == 0 ? 120 : 40);
            jw_kstr(&w, "title", t);
        }
        jw_kint(&w, "viewers", it->viewers);
        if (it->favorite) jw_kbool(&w, "favorite", 1);
        jw_end(&w);
    }
    jw_end(&w);
    jw_key(&w, "followed");
    jw_arr(&w);
    for (int i = 0; i < nf; i++) {
        const HaFollowItem *it = &fol[i];
        jw_obj(&w);
        jw_kstr(&w, "login", it->login ? it->login : "");
        jw_kstr(&w, "name", it->name ? it->name : "");
        jw_kbool(&w, "live", is_live_login(all_live, n_all_live, it->login));
        if (it->favorite) jw_kbool(&w, "favorite", 1);
        jw_end(&w);
    }
    jw_end(&w);
    jw_end(&w);
    if (w.oom) { jw_free(&w); return NULL; }
    return jw_take(&w, bytes);
}

/* FollowedList.build: at or below HA_FOLLOWED_MAX_BYTES (UTF-8); malloc'd, NULL on OOM */
char *ha_followed_build(const HaFollowItem *live, int n_live, const HaFollowItem *followed, int n_followed,
                        long long now_ms)
{
    size_t len = 0;
    for (int level = 0; level <= 3; level++) {
        char *j = followed_json(live, n_live, followed, n_followed, live, n_live, now_ms, level, n_live, n_followed, &len);
        if (!j) return NULL;
        if (len <= HA_FOLLOWED_MAX_BYTES) return j;
        free(j);
    }
    /* still too big: shorten the lists, followed first, until it fits */
    int l = n_live, f = n_followed;
    for (;;) {
        if (f > 20) f = f * 2 / 3;
        else if (l > 10) l = l * 2 / 3;
        else if (f > 0) f = f / 2;
        else l = l / 2;
        char *j = followed_json(live, l, followed, f, live, n_live, now_ms, 3, n_live, n_followed, &len);
        if (!j) return NULL;
        if (len <= HA_FOLLOWED_MAX_BYTES || (l == 0 && f == 0)) return j;
        free(j);
    }
}

/* -------------------------------------------------------------------------------- PlaybackSnapshot.toJson */

/* isActive = kind != none: the snapshot names an item (hub.c has_item) */
int ha_state_active(const HubState *s)
{
    return s->login[0] || s->name[0] || s->user_id[0] || s->vod_id || s->clip[0] || s->is_vod || s->is_clip;
}

static void kstr_or_null(JsonW *w, const char *k, const char *v) { jw_kstr(w, k, v && v[0] ? v : NULL); }

/*
 * The state message on <base>/state: PlaybackSnapshot.toJson(now, VERSION_NAME) exactly, in Android's member order with
 * explicit nulls. Unlike /api/state (hub_state_json) it carries none of the companion's members (chat_allowed,
 * player_open, settings_allowed, log_allowed) and "favorite" is the snapshot's own value, as MqttBridge.publishState.
 */
int ha_state_json(const HubState *s, long long now_ms, const char *app_version, JsonW *w)
{
    static const char *const ST[] = { "idle", "buffering", "playing", "paused", "ended", "error" };
    int active = ha_state_active(s);
    int vod = active && (s->is_vod || s->is_clip);
    int st = (int)s->status;
    if (st < 0 || st > 5) st = 0;
    jw_obj(w);
    jw_kstr(w, "status", ST[st]);
    jw_kstr(w, "kind", !active ? "none" : vod ? "vod" : "live");
    kstr_or_null(w, "channel", s->name[0] ? s->name : s->login);
    kstr_or_null(w, "login", s->login);
    kstr_or_null(w, "user_id", s->user_id);
    kstr_or_null(w, "title", s->title);
    kstr_or_null(w, "category", s->category);
    jw_kint(w, "viewers", (int)s->viewers);
    if (s->started_at_ms > 0) {
        long long up = (now_ms - (long long)s->started_at_ms) / 60000;
        jw_kint(w, "uptime_min", up < 0 ? 0 : up);
    } else {
        jw_knull(w, "uptime_min");
    }
    kstr_or_null(w, "language", s->language);
    kstr_or_null(w, "avatar_url", s->avatar_url);
    kstr_or_null(w, "thumbnail_url", s->thumbnail_url);
    kstr_or_null(w, "quality", s->quality);
    jw_key(w, "qualities");
    jw_arr(w);
    for (int i = 0; i < s->n_qualities && i < 16; i++) jw_str(w, s->qualities[i]);
    jw_end(w);
    jw_kint(w, "behind_live_s", s->behind_live_s > 0 ? s->behind_live_s : 0);
    if (vod) jw_kint(w, "vod_id", s->vod_id);
    else jw_knull(w, "vod_id");
    if (vod && s->position_s >= 0) jw_kint(w, "vod_position_s", s->position_s);
    else jw_knull(w, "vod_position_s");
    if (vod && s->duration_s >= 0) jw_kint(w, "vod_length_s", s->duration_s);
    else jw_knull(w, "vod_length_s");
    jw_kbool(w, "chat_visible", s->chat_visible);
    kstr_or_null(w, "chat_layout", s->chat_layout);
    jw_kbool(w, "multiview", s->multiview);
    jw_kint(w, "volume", s->volume >= 0 ? s->volume : 100);
    jw_kbool(w, "audio_only", s->audio_only);
    jw_kbool(w, "followed", s->followed);
    jw_kbool(w, "favorite", s->favorite);
    jw_kstr(w, "app_version", app_version ? app_version : "");
    /* the cause of a failure; absent while nothing failed, so the snapshot stays Android's */
    if (s->error[0]) jw_kstr(w, "error", s->error);
    jw_end(w);
    return w->oom ? -1 : 0;
}
