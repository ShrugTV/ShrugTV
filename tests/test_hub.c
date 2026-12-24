/* LINK: jw.c utf.c unicode_tables.c */
/* Tests for src/services/hub.c (P16): Android's HubCommandRouterTest and HubSnapshotTest ported, plus the parser rules
 * of HubCommandRouter.parse that the Android test leaves out (Gson getAsX, Kotlin trim/uppercase/take/toFloatOrNull),
 * the state JSON byte for byte against Android's member order and nulls (companion.md 4.1), events, the 300 ms state
 * push, and the dispatch without and with a player.
 * python tools/build.py test --pkg P16 --only test_hub */
#define SDL_MAIN_HANDLED
#include "hub.h"
#include "app.h"
#include "chatpanel.h"
#include "events.h"
#include "reg.h"
#include "model.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "jw.h"
#include "sj.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void hub_fill_item(HubState *s, const Item *m, int vod, long long pos_ms, long long dur_ms, long long live_offset_ms);
void hub_idle(HubState *s);
void hub__run(const HubCmd *c);
int  hub_init(void);

/* ---- fakes ---- */
static int64_t fk_wall = 3600000;
static int fk_player_open, fk_fav, fk_chat = 1, fk_settings = 1, fk_log = 1, fk_main = 1;
static char fk_ws_type[16][16], fk_ws_json[16][4096];
static int fk_ws_n;
static void (*fk_timer_fn)(void *);
static Uint32 fk_timer_delay;
static int fk_timers, fk_cancels;
static AppListener fk_listeners[8];
static int fk_listen_ev[8], fk_n_listen;
static Item fk_switched;
static int fk_switches, fk_switch_queue_null;
static long fk_switch_start;
static char fk_toast[2048];
static int fk_toasts;
static void (*fk_posted)(void *);
static int fk_sink_calls;
static HubCmd fk_sink_cmd;

void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
int64_t wall_ms(void) { return fk_wall; }
const char *app_version(void) { return "1.9.2"; }
int app_is_main_thread(void) { return fk_main; }
void app_post(void (*fn)(void *ud), void *ud) { (void)ud; fk_posted = fn; }
AppTimer app_timer(Uint32 delay_ms, void (*fn)(void *ud), void *ud)
{
    (void)ud;
    fk_timer_fn = fn;
    fk_timer_delay = delay_ms;
    return ++fk_timers;
}
void app_timer_cancel(AppTimer t) { (void)t; fk_cancels++; }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    for (int i = 0; i < fk_n_listen; i++)
        if (fk_listen_ev[i] == ev) fk_listeners[i](ev, a, data, NULL);
    if (free_fn) free_fn(data);
}
int app_listen(int ev, AppListener fn, void *ud)
{
    (void)ud;
    fk_listen_ev[fk_n_listen] = ev;
    fk_listeners[fk_n_listen] = fn;
    return ++fk_n_listen;
}
void ws_broadcast(const char *type, const char *json)
{
    if (fk_ws_n < 16) {
        snprintf(fk_ws_type[fk_ws_n], 16, "%s", type);
        snprintf(fk_ws_json[fk_ws_n], 4096, "%s", json);
        fk_ws_n++;
    }
}
int fav_has(const char *id) { (void)id; return fk_fav; }
int pref_bool(PrefId id)
{
    if (id == PREF_pref_companion_chat) return fk_chat;
    if (id == PREF_pref_companion_settings) return fk_settings;
    if (id == PREF_pref_companion_log) return fk_log;
    return 0;
}
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
int player_is_open(void) { return fk_player_open; }
void player_switch(const Item *it, const ItemList *queue, int index, long start_ms)
{
    (void)index;
    fk_switched = *it;
    fk_switch_queue_null = queue == NULL;
    fk_switch_start = start_ms;
    fk_switches++;
}
static char fk_unsent[900];
void chat_panel_send(const char *text, unsigned ws, int no) { snprintf(fk_unsent, sizeof fk_unsent, "%s %u %d", text, ws, no); }
void toast_system(const char *text) { snprintf(fk_toast, sizeof fk_toast, "%s", text); fk_toasts++; }
void td_metric(const char *name, double v) { (void)name; (void)v; }
void td_log(const char *fmt, ...) { (void)fmt; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }

static int sink_volume(const HubCmd *c) { fk_sink_calls++; fk_sink_cmd = *c; return 1; }
static int sink_declines(const HubCmd *c) { (void)c; return 0; }
const RegHub reg_hub[] = { { "volume", sink_volume }, { "pause", sink_declines } };
const int reg_n_hub = 2;

/* ---- helpers ---- */
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) do { checks++; if (strcmp((a), (b))) { fails++; \
    printf("FAIL %s:%d:\n  got  %s\n  want %s\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static HubCmd C;
static int P(const char *name, const char *payload) { return hub_parse(name, payload, &C); }

static void simple_commands(void)   /* HubCommandRouterTest.`simple commands` */
{
    CHECK(P("play_pause", "PRESS") == 0 && !strcmp(C.name, "play_pause"));
    CHECK(P("next", "") == 0 && !strcmp(C.name, "next"));
    CHECK(P("previous", "") == 0 && !strcmp(C.name, "previous"));
    CHECK(P("chat", "ON") == 0 && C.on == 1);
    CHECK(P("chat", "off") == 0 && C.on == 0);
    CHECK(P("chat", "maybe") != 0);
    CHECK(P("volume", "55.0") == 0 && C.volume == 55);
    CHECK(P("volume", "300") == 0 && C.volume == 100);
    CHECK(P("unknown", "x") != 0);
}

static void replay_audio_only(void)
{
    CHECK(P("replay", "PRESS") == 0 && !strcmp(C.name, "replay"));
    CHECK(P("audio_only", "ON") == 0 && C.on == 1);
    CHECK(P("audio_only", "off") == 0 && C.on == 0);
    CHECK(P("audio_only", "toggle") != 0);
}

static void watch_clip(void)
{
    CHECK(P("watch", "{\"clip\":\"SpunkyCharmingMarrowSquadGoals-QL6i6NKeABzgc3JP\"}") == 0 &&
          !strcmp(C.name, "watchClip") && !strcmp(C.clip, "SpunkyCharmingMarrowSquadGoals-QL6i6NKeABzgc3JP"));
    CHECK(P("watch", "{\"clip\":\"bad slug!\"}") != 0);
    CHECK(P("watch", "{\"clip\":\"abc\"}") != 0);
}

static void watch_login_or_json(void)
{
    CHECK(P("watch", "Papaplatte") == 0 && !strcmp(C.name, "watch") && !strcmp(C.login, "papaplatte"));
    CHECK(P("watch", "@papaplatte") == 0 && !strcmp(C.login, "papaplatte"));
    CHECK(P("watch", "{\"login\":\"Bonjwa\"}") == 0 && !strcmp(C.login, "bonjwa"));
    CHECK(P("watch", "{\"vod_id\":123456,\"position_s\":600}") == 0 && !strcmp(C.name, "watchVod") &&
          C.vod_id == 123456 && C.position_s == 600);
    CHECK(P("watch", "rm -rf /") != 0);
    CHECK(P("watch", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") != 0);
    CHECK(P("watch", "{broken") != 0);
}

static void layout_and_notices(void)
{
    CHECK(P("chat_layout", "overlay") == 0 && !strcmp(C.text, "overlay"));
    CHECK(P("chat_layout", "sideways") != 0);
    CHECK(P("notify", "{\"title\":\"Doorbell\",\"text\":\"Front door\",\"image_url\":\"http://ha.lan/cam.jpg\","
                      "\"seconds\":10}") == 0 && !strcmp(C.title, "Doorbell") && !strcmp(C.text, "Front door") &&
          !strcmp(C.image, "http://ha.lan/cam.jpg") && C.seconds == 10 && C.on == 1);
    CHECK(P("notify", "Hi") == 0 && !strcmp(C.title, "Hi") && !C.text[0] && !C.image[0] && C.seconds == 8 && C.on == 0);
    CHECK(P("notify", "{\"title\":\"X\",\"image_url\":\"file:///etc/passwd\",\"seconds\":999}") == 0 &&
          !strcmp(C.title, "X") && !C.image[0] && C.seconds == 60 && C.on == 0);
    char big[801];
    memset(big, 'x', 800);
    big[800] = 0;
    CHECK(P("chat_message", big) == 0 && strlen(C.text) == 500);
}

/* rules of HubCommandRouter.parse beyond the Android test */
static void parser_details(void)
{
    /* payload trimmed with Kotlin's whitespace (incl. NBSP and ideographic space) */
    CHECK(P("watch", " \t\xC2\xA0@Papaplatte\xE3\x80\x80\n") == 0 && !strcmp(C.login, "papaplatte"));
    CHECK(P("chat", "  true ") == 0 && C.on == 1);
    CHECK(P("chat", "1") == 0 && C.on == 1);
    CHECK(P("chat", "False") == 0 && C.on == 0);
    CHECK(P("chat", "o\xEF\xAC\x80") == 0 && C.on == 0);          /* "oﬀ".uppercase() == "OFF" */
    CHECK(P("audio_only", "") != 0);
    /* volume: toFloatOrNull + toInt (truncates), clamp */
    CHECK(P("volume", "55.9") == 0 && C.volume == 55);
    CHECK(P("volume", "-3") == 0 && C.volume == 0);
    CHECK(P("volume", "1e1") == 0 && C.volume == 10);
    CHECK(P("volume", "42f") == 0 && C.volume == 42);
    CHECK(P("volume", "NaN") == 0 && C.volume == 0);
    CHECK(P("volume", "Infinity") == 0 && C.volume == 100);
    CHECK(P("volume", "99.99999999") == 0 && C.volume == 100);    /* float precision: 100.0f */
    CHECK(P("volume", "loud") != 0);
    CHECK(P("volume", "") != 0);
    CHECK(P("volume", "0x10") != 0);                              /* Java needs the p exponent */
    /* Java's HexFloatingPointLiteral exactly: a hex digit before p, digits after it, one '.' */
    CHECK(P("volume", "0x1.8p5") == 0 && C.volume == 48);
    CHECK(P("volume", "-0x1p-1") == 0 && C.volume == 0);
    CHECK(P("volume", "0x.8p+7f") == 0 && C.volume == 64);
    CHECK(P("volume", "0xp1") != 0);
    CHECK(P("volume", "0x.p1") != 0);
    CHECK(P("volume", "0x1p") != 0);
    CHECK(P("volume", "0x1p+") != 0);
    CHECK(P("volume", "0x1..0p1") != 0);
    CHECK(P("volume", "0x1p1.5") != 0);
    /* quality: 1..40 UTF-16 units, not cut */
    CHECK(P("quality", "1080p60") == 0 && !strcmp(C.text, "1080p60"));
    CHECK(P("quality", "") != 0);
    CHECK(P("quality", "0123456789012345678901234567890123456789") == 0);
    CHECK(P("quality", "01234567890123456789012345678901234567890") != 0);
    /* chat_message: cut to 500 UTF-16 units, never inside a pair; empty is invalid */
    CHECK(P("chat_message", "   ") != 0);
    /* watch: JSON order clip -> vod_id > 0 -> login; no fallback to a plain login */
    CHECK(P("watch", "{\"clip\":\"abcde\",\"vod_id\":5}") == 0 && !strcmp(C.name, "watchClip"));
    CHECK(P("watch", "{\"clip\":\"x\",\"vod_id\":5}") == 0 && !strcmp(C.name, "watchVod") && C.position_s == -1);
    CHECK(P("watch", "{\"vod_id\":0,\"login\":\"@Foo_1\"}") == 0 && !strcmp(C.name, "watch") &&
          !strcmp(C.login, "foo_1"));
    CHECK(P("watch", "{\"vod_id\":\"77\"}") == 0 && C.vod_id == 77);          /* asLong of a string */
    CHECK(P("watch", "{\"vod_id\":\"7.5\"}") != 0);                           /* Long.parseLong throws */
    CHECK(P("watch", "{\"vod_id\":12.9}") == 0 && C.vod_id == 12);            /* BigDecimal.longValue */
    CHECK(P("watch", "{\"vod_id\":[9]}") == 0 && C.vod_id == 9);              /* one-element array */
    CHECK(P("watch", "{\"vod_id\":true}") != 0);
    CHECK(P("watch", "{\"vod_id\":9,\"position_s\":\"x\"}") != 0);
    CHECK(P("watch", "{\"vod_id\":9,\"position_s\":null}") == 0 && C.position_s == -1);
    CHECK(P("watch", "{\"clip\":{}}") != 0);                                  /* asString of an object throws */
    CHECK(P("watch", "{\"login\":null}") != 0);
    CHECK(P("watch", "{\"login\":\"bad login\"}") != 0);
    CHECK(P("watch", "[\"papaplatte\"]") != 0);
    CHECK(P("watch", "{}") != 0);
    CHECK(P("watch", "{\"login\":\"a\",\"login\":\"Last\"}") == 0 && !strcmp(C.login, "last"));   /* last wins */
    CHECK(P("watch", "") != 0);
    CHECK(P("watch", "@") != 0);
    CHECK(P("watch", "a_b_1") == 0 && !strcmp(C.login, "a_b_1"));
    /* notify: JSON needs a title; text <= 200, title <= 80, seconds 2..60 */
    CHECK(P("notify", "") != 0);
    CHECK(P("notify", "{\"text\":\"no title\"}") != 0);
    CHECK(P("notify", "{\"title\":null}") != 0);
    CHECK(P("notify", "{\"title\":\"\"}") == 0 && C.seconds == 8);
    CHECK(P("notify", "{\"title\":\"t\",\"seconds\":1}") == 0 && C.seconds == 2);
    CHECK(P("notify", "{\"title\":\"t\",\"seconds\":\"5\"}") == 0 && C.seconds == 5);
    CHECK(P("notify", "{\"title\":\"t\",\"seconds\":\"x\"}") != 0);
    CHECK(P("notify", "{\"title\":\"t\",\"image_url\":\"https://x/y.png\"}") == 0 && !strcmp(C.image, "https://x/y.png"));
    CHECK(P("notify", "{\"title\":42}") == 0 && !strcmp(C.title, "42"));      /* number asString */
    char t[300];
    memset(t, 'T', 299);
    t[299] = 0;
    CHECK(P("notify", t) == 0 && strlen(C.title) == 80);
    char j[400];
    snprintf(j, sizeof j, "{\"title\":\"x\",\"text\":\"%s\"}", t);
    CHECK(P("notify", j) == 0 && strlen(C.text) == 200);
    /* emoji: take(80) counts UTF-16 units, a pair is never split */
    char em[400] = "";
    for (int i = 0; i < 41; i++) strcat(em, "\xF0\x9F\x98\x80");
    CHECK(P("notify", em) == 0 && strlen(C.title) == 40 * 4);
    /* names outside the list, including the internal ones */
    CHECK(P("watchVod", "1") != 0);
    CHECK(P("key", "ok") != 0);
    CHECK(P(NULL, "") != 0);
}

/* ---- state JSON ---- */

static const char *state_json(void)
{
    static char out[4096];
    JsonW w;
    jw_init(&w, 0);
    CHECK(hub_state_json(&w) == 0);
    snprintf(out, sizeof out, "%s", jw_cstr(&w));
    jw_free(&w);
    return out;
}

static void idle_json(void)
{
    hub_clear();
    /* companion.md 4.1: the idle example of the Android server, app_version of this build */
    CHECK_STR(state_json(),
              "{\"status\":\"idle\",\"kind\":\"none\",\"channel\":null,\"login\":null,\"user_id\":null,\"title\":null,"
              "\"category\":null,\"viewers\":0,\"uptime_min\":null,\"language\":null,\"avatar_url\":null,"
              "\"thumbnail_url\":null,\"quality\":null,\"qualities\":[],\"behind_live_s\":0,\"vod_id\":null,"
              "\"vod_position_s\":null,\"vod_length_s\":null,\"chat_visible\":false,\"chat_layout\":null,"
              "\"multiview\":false,\"volume\":100,\"audio_only\":false,\"followed\":false,\"favorite\":false,"
              "\"app_version\":\"1.9.2\",\"chat_allowed\":true,\"player_open\":false,\"settings_allowed\":true,"
              "\"log_allowed\":true}");
    fk_chat = 0; fk_settings = 0; fk_log = 0;
    const char *j = state_json();
    CHECK(strstr(j, "\"chat_allowed\":false,\"player_open\":false,\"settings_allowed\":false,\"log_allowed\":false}"));
    fk_chat = fk_settings = fk_log = 1;
}

static void live_json(void)
{
    HubState s;
    hub_idle(&s);
    Item m;
    memset(&m, 0, sizeof m);
    m.kind = IT_STREAM;
    snprintf(m.login, sizeof m.login, "somename");
    snprintf(m.name, sizeof m.name, "Some Name");
    snprintf(m.user_id, sizeof m.user_id, "12345678");
    snprintf(m.title, sizeof m.title, "Quote \" and \\ and \xC3\xA4 \xF0\x9F\x8E\x89");
    snprintf(m.game, sizeof m.game, "Just Chatting");
    snprintf(m.language, sizeof m.language, "de");
    snprintf(m.thumb, sizeof m.thumb, "https://t/1.jpg");
    m.viewers = 1234;
    fk_wall = 100000000;
    m.started_ms = fk_wall - 95 * 60000 - 5000;
    s.status = HUB_PLAYING;
    hub_fill_item(&s, &m, 0, 5000, 0, 4900);
    snprintf(s.avatar_url, sizeof s.avatar_url, "https://a/1.png");
    snprintf(s.quality, sizeof s.quality, "1080p60");
    const char *q[] = { "Auto", "1080p60", "720p60", "Audio only" };
    for (int i = 0; i < 4; i++) snprintf(s.qualities[i], sizeof s.qualities[i], "%s", q[i]);
    s.n_qualities = 4;
    s.chat_visible = 1;
    snprintf(s.chat_layout, sizeof s.chat_layout, "side_by_side");
    s.followed = 1;
    s.player_open = 1;
    fk_fav = 1;
    hub_publish(&s);
    CHECK_STR(state_json(),
              "{\"status\":\"playing\",\"kind\":\"live\",\"channel\":\"Some Name\",\"login\":\"somename\","
              "\"user_id\":\"12345678\",\"title\":\"Quote \\\" and \\\\ and \xC3\xA4 \xF0\x9F\x8E\x89\","
              "\"category\":\"Just Chatting\",\"viewers\":1234,\"uptime_min\":95,\"language\":\"de\","
              "\"avatar_url\":\"https://a/1.png\",\"thumbnail_url\":\"https://t/1.jpg\",\"quality\":\"1080p60\","
              "\"qualities\":[\"Auto\",\"1080p60\",\"720p60\",\"Audio only\"],\"behind_live_s\":4,\"vod_id\":null,"
              "\"vod_position_s\":null,\"vod_length_s\":null,\"chat_visible\":true,\"chat_layout\":\"side_by_side\","
              "\"multiview\":false,\"volume\":100,\"audio_only\":false,\"followed\":true,\"favorite\":true,"
              "\"app_version\":\"1.9.2\",\"chat_allowed\":true,\"player_open\":true,\"settings_allowed\":true,"
              "\"log_allowed\":true}");
    /* favorite comes from the favourites table when the user id is set, else from the snapshot */
    fk_fav = 0;
    hub_publish(&s);   /* equal: no new state, the old favourite answer stays until favourites change */
    s.viewers = 1235;
    hub_publish(&s);
    CHECK(strstr(state_json(), "\"favorite\":false"));
    s.user_id[0] = 0;
    s.favorite = 1;
    hub_publish(&s);
    CHECK(strstr(state_json(), "\"user_id\":null") && strstr(state_json(), "\"favorite\":true"));
    /* uptime never negative; null without a start */
    s.started_at_ms = fk_wall + 120000;
    hub_publish(&s);
    CHECK(strstr(state_json(), "\"uptime_min\":0,"));
    s.started_at_ms = 0;
    hub_publish(&s);
    CHECK(strstr(state_json(), "\"uptime_min\":null,"));
    /* HubCommandRouterTest `snapshot json`: start 0 ms... C stores 0 as "no start", so 1 ms here */
    fk_wall = 3600000;
    s.started_at_ms = 1;
    hub_publish(&s);
    CHECK(strstr(state_json(), "\"uptime_min\":59,"));
}

static void vod_json(void)
{
    HubState s;
    hub_idle(&s);
    Item m;
    memset(&m, 0, sizeof m);
    m.kind = IT_VOD;
    snprintf(m.login, sizeof m.login, "chan");
    snprintf(m.name, sizeof m.name, "Chan");
    snprintf(m.id, sizeof m.id, "123");
    s.status = HUB_PAUSED;
    hub_fill_item(&s, &m, 1, 125400, 3600000, 9000);
    hub_publish(&s);
    const char *j = state_json();
    CHECK(strstr(j, "{\"status\":\"paused\",\"kind\":\"vod\",\"channel\":\"Chan\","));
    CHECK(strstr(j, "\"behind_live_s\":0,\"vod_id\":123,\"vod_position_s\":125,\"vod_length_s\":3600,"));
    CHECK(strstr(j, "\"uptime_min\":null"));
    /* a clip without its recording: kind vod, vod_id 0 (Android writes videoId 0), length only with a duration */
    memset(&m, 0, sizeof m);
    m.kind = IT_CLIP;
    snprintf(m.id, sizeof m.id, "SlugSlug1");
    snprintf(m.login, sizeof m.login, "c");
    hub_fill_item(&s, &m, 1, 0, 0, -1);
    hub_publish(&s);
    j = state_json();
    CHECK(strstr(j, "\"kind\":\"vod\""));
    CHECK(strstr(j, "\"vod_id\":0,\"vod_position_s\":0,\"vod_length_s\":null,"));
}

/* HubSnapshotTest */
static void snapshot_mapping(void)
{
    HubState s;
    hub_idle(&s);
    s.player_open = 1;
    hub_fill_item(&s, NULL, 0, 0, 0, -1);    /* nothing playing is idle */
    CHECK(s.status == HUB_IDLE && !s.login[0] && s.volume == 100 && s.player_open == 1);

    Item m;
    memset(&m, 0, sizeof m);
    m.kind = IT_STREAM;
    snprintf(m.login, sizeof m.login, "chan");
    snprintf(m.user_id, sizeof m.user_id, "5");
    snprintf(m.game, sizeof m.game, "Chess");
    m.started_ms = 77;
    hub_idle(&s);
    hub_fill_item(&s, &m, 0, 125400, 3600000, 7900);
    CHECK(!s.is_vod && !s.is_clip);
    CHECK(!strcmp(s.name, "chan"));                 /* no display name: the login */
    CHECK(!strcmp(s.user_id, "5"));
    CHECK(!strcmp(s.category, "Chess"));
    CHECK(s.behind_live_s == 7);
    CHECK(s.vod_id == 0 && s.position_s == -1 && s.duration_s == -1);
    CHECK(s.started_at_ms == 77);
    hub_fill_item(&s, &m, 0, 0, 0, -1);
    CHECK(s.behind_live_s == 0);                    /* C.TIME_UNSET */

    memset(&m, 0, sizeof m);
    m.kind = IT_VOD;
    snprintf(m.login, sizeof m.login, "chan");
    snprintf(m.name, sizeof m.name, "Chan");
    snprintf(m.id, sizeof m.id, "v123");
    snprintf(m.user_id, sizeof m.user_id, "0");
    snprintf(m.language, sizeof m.language, "N/A");
    m.started_ms = 99;
    hub_idle(&s);
    hub_fill_item(&s, &m, 1, 125400, 3600000, 9000);
    CHECK(s.is_vod);
    CHECK(!strcmp(s.name, "Chan"));
    CHECK(s.vod_id == 123 && s.position_s == 125 && s.duration_s == 3600);
    CHECK(s.behind_live_s == 0);                    /* a recording is never behind live */
    CHECK(s.started_at_ms == 0);
    CHECK(!s.category[0] && !s.user_id[0] && !s.language[0]);
    snprintf(m.language, sizeof m.language, "  ");
    hub_fill_item(&s, &m, 1, 0, 0, -1);
    CHECK(!s.language[0] && s.duration_s == -1);
    /* thumbnail: cardImageUrl = thumbnail ?: box art */
    snprintf(m.box_art, sizeof m.box_art, "https://box");
    hub_fill_item(&s, &m, 1, 0, 0, -1);
    CHECK(!strcmp(s.thumbnail_url, "https://box"));
}

/* An event without data */
#define EV_NO_DATA "stream_ended"

static void events(void)
{
    fk_ws_n = 0;
    hub_event("raid", "{\"from\":\"a\",\"to\":\"b\",\"to_id\":\"7\"}");
    hub_event("stream_ended", "{\"channel\":null}");
    hub_event(EV_NO_DATA, NULL);
    hub_event("followed_live", " { } ");
    hub_event("", "{}");
    CHECK(fk_ws_n == 4);
    CHECK_STR(fk_ws_type[0], "event");
    CHECK_STR(fk_ws_json[0], "{\"event_type\":\"raid\",\"from\":\"a\",\"to\":\"b\",\"to_id\":\"7\"}");
    CHECK_STR(fk_ws_json[1], "{\"event_type\":\"stream_ended\",\"channel\":null}");
    CHECK_STR(fk_ws_json[2], "{\"event_type\":\"" EV_NO_DATA "\"}");
    CHECK_STR(fk_ws_json[3], "{\"event_type\":\"followed_live\"}");
}

static void state_push(void)
{
    HubState s;
    hub_clear();
    fk_ws_n = 0;
    fk_timer_fn = NULL;
    hub_get(&s);
    s.status = HUB_BUFFERING;
    snprintf(s.login, sizeof s.login, "x");
    int before = fk_timers;
    hub_publish(&s);
    CHECK(fk_timers == before + 1 && fk_timer_delay == 300);
    hub_publish(&s);                                /* equal snapshot: conflated, no new timer */
    CHECK(fk_timers == before + 1);
    s.status = HUB_PLAYING;
    hub_publish(&s);                                /* debounced: the timer starts again */
    CHECK(fk_timers == before + 2 && fk_cancels > 0);
    CHECK(fk_ws_n == 0);
    fk_timer_fn(NULL);
    CHECK(fk_ws_n == 1 && !strcmp(fk_ws_type[0], "state") && strstr(fk_ws_json[0], "\"status\":\"playing\""));
    /* from another thread: the push is scheduled through app_post */
    fk_main = 0;
    fk_posted = NULL;
    s.status = HUB_PAUSED;
    hub_publish(&s);
    CHECK(fk_posted != NULL);
    fk_main = 1;
    /* player closed -> IDLE; opened -> player_open */
    hub_init();
    app_emit(EV_PLAYER, PEV_OPENED, NULL, NULL);
    hub_clear();
    CHECK(strstr(state_json(), "\"player_open\":true"));
    app_emit(EV_PLAYER, PEV_CLOSED, NULL, NULL);
    CHECK(strstr(state_json(), "\"status\":\"idle\",\"kind\":\"none\"") && strstr(state_json(), "\"player_open\":false"));
}

static void dispatch(void)
{
    /* without a player: watch starts it (stream with login = name, VOD without position, clip), notify toasts */
    fk_player_open = 0;
    fk_switches = 0;
    hub_dispatch("watch", "Papaplatte");
    CHECK(fk_switches == 1 && fk_switched.kind == IT_STREAM && !strcmp(fk_switched.login, "papaplatte") &&
          !strcmp(fk_switched.name, "papaplatte") && !fk_switched.user_id[0] && fk_switch_queue_null &&
          fk_switch_start == -1);
    hub_dispatch("watch", "{\"vod_id\":42,\"position_s\":600}");
    CHECK(fk_switches == 2 && fk_switched.kind == IT_VOD && fk_switched.vod_id == 42 &&
          !strcmp(fk_switched.id, "42") && fk_switch_start == -1);
    hub_dispatch("watch", "{\"clip\":\"Abcde-1\"}");
    CHECK(fk_switches == 3 && fk_switched.kind == IT_CLIP && !strcmp(fk_switched.id, "Abcde-1"));
    hub_dispatch("notify", "{\"title\":\"Doorbell\",\"text\":\"Front door\"}");
    CHECK(fk_toasts == 1 && !strcmp(fk_toast, "Doorbell: Front door"));
    hub_dispatch("notify", "{\"title\":\"Doorbell\",\"text\":\"\"}");
    CHECK(fk_toasts == 2 && !strcmp(fk_toast, "Doorbell: "));
    hub_dispatch("notify", "Hi");
    CHECK(fk_toasts == 3 && !strcmp(fk_toast, "Hi"));
    hub_dispatch("chat_message", " hi ");           /* no chat to send to: chatsend.c says so */
    CHECK(!strcmp(fk_unsent, "hi 0 0"));
    hub_dispatch("pause", "");                      /* needs a player: nothing */
    hub_dispatch("volume", "20");
    CHECK(fk_switches == 3 && fk_toasts == 3 && fk_sink_calls == 0);
    hub_dispatch("watch", "rm -rf /");              /* invalid: dropped */
    CHECK(fk_switches == 3);
    /* with a player: the REGISTER_HUB sink of that name; no fallback */
    fk_player_open = 1;
    hub_dispatch("volume", "20.7");
    CHECK(fk_sink_calls == 1 && fk_sink_cmd.volume == 20);
    hub_dispatch("watch", "papaplatte");            /* no sink for watch: nothing (the player would switch) */
    hub_dispatch("notify", "Hi");                   /* no sink: no toast while a player is open */
    hub_dispatch("pause", "");                      /* the sink declines */
    CHECK(fk_switches == 3 && fk_toasts == 3 && fk_sink_calls == 1);
    fk_player_open = 0;
}

int main(void)
{
    simple_commands();
    replay_audio_only();
    watch_clip();
    watch_login_or_json();
    layout_and_notices();
    parser_details();
    idle_json();
    live_json();
    vod_json();
    snapshot_mapping();
    events();
    state_push();
    dispatch();
    printf("test_hub: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
