/* LINK: emotes.c utf.c unicode_tables.c crypto.c */
/*
 * Unit test of src/chat/sevenws.c and the pure part of src/chat/emote_anim.c (P36; chat-22, chat-23, chat-24, U5):
 * WebSocket frames and the handshake check, the reconnect backoff, 7TV colours, paints and badge files, the
 * subscriptions, 7TV dispatches (pushed/pulled/updated emotes of the channel set, other sets ignored, entitlements,
 * personal sets loaded on the first message), BTTV socket messages, the frame clock of animated emotes (40 ms grid,
 * GIF delays), the animated file of an emote, paint gradients and the frame meter. Sockets, kernel and network are
 * faked; the messages are shaped like those of the real sockets (recorded 2026-12-08, names and ids replaced).
 */
#include "emotes.h"
#include "chat.h"
#include "net.h"
#include "sj.h"
#include "tapi.h"
#include "app.h"
#define SEVENWS_DECLS_ONLY
#include "sevenws.c"
#define EMOTE_ANIM_PURE
#include "emote_anim.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
unsigned netstat_gen(void);
unsigned netstat_gen(void) { return 0; }   /* the network status service (netstat.c): never back */

/* the lists on disk: no disk in this test, every list comes from the faked network */
const char *app_data_dir(void) { return "unused/"; }
char *fs_join(char *out, size_t n, const char *dir, const char *name) { snprintf(out, n, "%s%s", dir, name); return out; }
int fs_mkdirs(const char *dir) { (void)dir; return 0; }
char *fs_read_all(const char *path, size_t *n) { (void)path; if (n) *n = 0; return NULL; }
int fs_write_atomic(const char *path, const void *data, size_t n) { (void)path; (void)data; (void)n; return -1; }


static int checks, failures;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- fakes ---- */
static volatile LONG set_fetches;
static char last_set_url[200];
long long wall_ms(void) { return 1700000000000LL; }
void app_emit(int ev, int a, void *data, void (*free_fn)(void *))
{
    (void)ev; (void)a;
    if (free_fn) free_fn(data);
}
int net_request(const char *url, const char *const *headers, const char *body, Buf *out)
{
    (void)url; (void)headers; (void)body;
    memset(out, 0, sizeof *out);
    out->status = 404;
    return 0;
}
int net_request_ex(const char *url, const NetOpts *o, Buf *out)
{
    (void)o;
    memset(out, 0, sizeof *out);
    snprintf(last_set_url, sizeof last_set_url, "%s", url);
    const char *a = "{\"id\":\"PSET1\",\"emotes\":[{\"id\":\"p1\",\"name\":\"MyOwn\",\"data\":{\"animated\":false,"
                    "\"host\":{\"url\":\"//cdn.7tv.app/emote/P1\",\"files\":[{\"name\":\"2x.webp\",\"width\":64,"
                    "\"height\":64,\"format\":\"WEBP\"}]}}}]}";
    out->len = strlen(a);
    out->data = malloc(out->len + 1);
    memcpy(out->data, a, out->len + 1);
    out->status = 200;
    InterlockedIncrement(&set_fetches);
    return 0;
}
void buf_free(Buf *b) { free(b->data); b->data = NULL; }
int net_replaying(void) { return 1; }
void *net_curl_fn(const char *name) { (void)name; return NULL; }
const char *net_ca_path(void) { return ""; }
int acc_signed_in(void) { return 1; }   /* the badge lists are asked signed in only */
int tapi_helix(const TapiOpts *o, const char *path_query, Sj **root) { (void)o; (void)path_query; *root = NULL; return 404; }
void chat_add_history(const char *login, const char *const *lines, int n) { (void)login; (void)lines; (void)n; }
AppTimer app_every(Uint32 ms, void (*fn)(void *), void *ud) { (void)ms; (void)fn; (void)ud; return 1; }
void app_timer_cancel(AppTimer id) { (void)id; }
/* sevenws.c's testdrive word */
void td_metric(const char *n, double v) { (void)n; (void)v; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

static void wait_for(volatile LONG *v, LONG want)
{
    for (int i = 0; i < 300 && *v < want; i++) Sleep(10);
    Sleep(20);
}

static int has(int provider, const char *name)
{
    EmoteList l = { 0 };
    emotes_channel_get(provider, &l);
    int found = 0;
    for (int i = 0; i < l.n; i++)
        if (!strcmp(l.v[i].name, name)) found = 1;
    emote_list_free(&l);
    return found;
}

/* a 7TV active emote as in emote_set.update (shortened) */
#define SEVEN_EMOTE(id, name, anim) \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"flags\":0,\"data\":{\"id\":\"" id "\",\"name\":\"" name "\"," \
    "\"animated\":" anim ",\"host\":{\"url\":\"//cdn.7tv.app/emote/" id "\",\"files\":[{\"name\":\"2x.webp\"," \
    "\"static_name\":\"2x_static.webp\",\"width\":64,\"height\":64,\"frame_count\":1,\"format\":\"WEBP\"}]}}}"

#define USER(twitch_id) \
    "{\"id\":\"U7\",\"username\":\"someone\",\"connections\":[{\"id\":\"" twitch_id "\",\"platform\":\"TWITCH\"," \
    "\"username\":\"someone\",\"emote_set_id\":\"ESX\"}]}"

static void test_frames(void)
{
    unsigned char mask[4] = { 1, 2, 3, 4 }, buf[70000];
    const char *msg = "{\"op\":35}";
    size_t n = sw_ws_frame(1, msg, strlen(msg), mask, buf, sizeof buf);
    CHECK(n == 2 + 4 + strlen(msg));
    CHECK(buf[0] == 0x81 && buf[1] == (0x80 | strlen(msg)));
    CHECK((buf[6] ^ mask[0]) == '{');
    /* a server frame (no mask) parses back */
    unsigned char srv[300];
    srv[0] = 0x81;
    srv[1] = 5;
    memcpy(srv + 2, "hello", 5);
    int fin = 0, op = 0;
    const unsigned char *p = NULL;
    size_t len = 0;
    CHECK(sw_ws_parse(srv, 7, &fin, &op, &p, &len) == 7);
    CHECK(fin == 1 && op == 1 && len == 5 && !memcmp(p, "hello", 5));
    CHECK(sw_ws_parse(srv, 4, &fin, &op, &p, &len) == 0);        /* incomplete */
    /* 16-bit length */
    static unsigned char big[300];
    big[0] = 0x02;              /* binary, not final (fragment) */
    big[1] = 126;
    big[2] = 0;
    big[3] = 200;
    memset(big + 4, 'x', 200);
    CHECK(sw_ws_parse(big, 204, &fin, &op, &p, &len) == 204);
    CHECK(fin == 0 && op == 2 && len == 200);
    /* client frame with 16-bit length */
    char text[1000];
    memset(text, 'a', sizeof text);
    n = sw_ws_frame(1, text, sizeof text, mask, buf, sizeof buf);
    CHECK(n == 2 + 2 + 4 + sizeof text && buf[1] == (0x80 | 126) && buf[2] == 3 && buf[3] == 0xE8);
    CHECK(sw_ws_frame(1, text, sizeof text, mask, buf, 100) == 0);   /* no room */
    /* the RFC 6455 example: key dGhlIHNhbXBsZSBub25jZQ== -> s3pPLMBiTxaQ9kYGzzhZRbK+xOo= */
    CHECK(sw_ws_accept_ok("dGhlIHNhbXBsZSBub25jZQ==",
                          "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n"));
    CHECK(sw_ws_accept_ok("dGhlIHNhbXBsZSBub25jZQ==",
                          "HTTP/1.1 101 Switching Protocols\r\nsec-websocket-accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n"));
    CHECK(!sw_ws_accept_ok("dGhlIHNhbXBsZSBub25jZQ==",
                           "HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: AAAA\r\n\r\n"));
    CHECK(!sw_ws_accept_ok("dGhlIHNhbXBsZSBub25jZQ==", "HTTP/1.1 400 Bad Request\r\n\r\n"));
}

static void test_backoff(void)
{
    CHECK(sw_backoff_s(0) == 5);
    CHECK(sw_backoff_s(1) == 10);
    CHECK(sw_backoff_s(4) == 80);
    CHECK(sw_backoff_s(5) == 120);
    CHECK(sw_backoff_s(50) == 120);
}

static void test_paints_badges(void)
{
    /* 7TV colours are RGBA in a signed int32 */
    CHECK(sw_argb(-5635841) == 0xFFFFAA00u);       /* 0xFFAA00FF: orange, opaque */
    CHECK(sw_argb(0x11223344) == 0x44112233u);
    CHECK(sw_argb(-1) == 0xFFFFFFFFu);
    /* a radial paint as recorded */
    Sj *d = sj_parse("{\"id\":\"PA\",\"name\":\"Kinetic\",\"color\":null,\"function\":\"RADIAL_GRADIENT\",\"repeat\":false,"
                     "\"angle\":0,\"shape\":\"ellipse\",\"stops\":[{\"at\":0.0,\"color\":1923263743},{\"at\":0.3,"
                     "\"color\":1434356735},{\"at\":0.45,\"color\":16515071},{\"at\":0.6,\"color\":1434356735}]}");
    SwPaint p;
    CHECK(sw_parse_paint("PA", d, &p) && p.n == 4 && p.radial && !p.repeat);
    CHECK(p.argb[0] == sw_argb(1923263743) && p.pos[2] > 0.44f && p.pos[2] < 0.46f);
    sj_free(d);
    d = sj_parse("{\"function\":\"LINEAR_GRADIENT\",\"repeat\":true,\"angle\":45,\"stops\":[{\"at\":0,\"color\":-16776961},"
                 "{\"at\":1,\"color\":65535}]}");
    CHECK(sw_parse_paint("PB", d, &p) && p.n == 2 && !p.radial && p.repeat && p.angle == 45.0f);
    sj_free(d);
    /* an image paint without stops but with a colour: solid */
    d = sj_parse("{\"function\":\"URL\",\"color\":-16776961,\"stops\":[]}");
    CHECK(sw_parse_paint("PC", d, &p) && p.n == 1 && p.argb[0] == 0xFFFF0000u);
    sj_free(d);
    d = sj_parse("{\"function\":\"URL\",\"color\":null,\"stops\":[]}");
    CHECK(!sw_parse_paint("PD", d, &p));
    sj_free(d);

    /* badges: the still PNG; an animated badge has 2x_static, a still one 2x (measured on the CDN) */
    char url[200];
    d = sj_parse("{\"host\":{\"url\":\"//cdn.7tv.app/badge/B1\",\"files\":[{\"name\":\"1x.webp\",\"static_name\":"
                 "\"1x_static.webp\",\"format\":\"WEBP\"},{\"name\":\"2x.webp\",\"static_name\":\"2x_static.webp\","
                 "\"frame_count\":200,\"format\":\"WEBP\"}]}}");
    CHECK(sw_badge_file(d, url, sizeof url) && !strcmp(url, "https://cdn.7tv.app/badge/B1/2x_static.png"));
    sj_free(d);
    d = sj_parse("{\"host\":{\"url\":\"//cdn.7tv.app/badge/B2\",\"files\":[{\"name\":\"2x.webp\",\"static_name\":"
                 "\"2x.webp\",\"frame_count\":1,\"format\":\"WEBP\"}]}}");
    CHECK(sw_badge_file(d, url, sizeof url) && !strcmp(url, "https://cdn.7tv.app/badge/B2/2x.png"));
    sj_free(d);
    d = sj_parse("{\"urls\":[[\"1\",\"https://x/1\"],[\"2\",\"https://x/2\"]]}");
    CHECK(sw_badge_file(d, url, sizeof url) && !strcmp(url, "https://x/2"));
    sj_free(d);
}

static void test_subscriptions(void)
{
    char subs[8][256];
    sw_test_state("71092938", "SETC", "USERC", 0, 0, 0);
    int n = sw_7tv_subscriptions(subs, 8);
    CHECK(n == 2);
    CHECK(strstr(subs[0], "\"emote_set.update\"") && strstr(subs[0], "\"object_id\":\"SETC\""));
    CHECK(strstr(subs[1], "\"user.update\"") && strstr(subs[1], "\"object_id\":\"USERC\""));
    sw_test_state("71092938", "SETC", "USERC", 1, 0, 0);
    n = sw_7tv_subscriptions(subs, 8);
    CHECK(n == 5);
    CHECK(strstr(subs[2], "cosmetic.*") && strstr(subs[2], "\"ctx\":\"channel\"") && strstr(subs[2], "\"id\":\"71092938\""));
    CHECK(strstr(subs[4], "emote_set.*"));
    sw_test_state("71092938", "", "", 0, 0, 0);
    CHECK(sw_7tv_subscriptions(subs, 8) == 0);
}

static void test_dispatch(void)
{
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    EmoteList none = { 0 };
    emotes_channel_set(EMOTES_7TV, &none);
    CHECK(sw_7tv_message("{\"op\":1,\"d\":{\"heartbeat_interval\":48201}}") == 1);
    /* pushed into the channel set */
    CHECK(sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"emote_set.update\",\"body\":{\"id\":\"SETC\",\"pushed\":[{\"key\":"
                         "\"emotes\",\"index\":0,\"value\":" SEVEN_EMOTE("E1", "NewOne", "true") "}]}}}") == 0);
    CHECK(has(EMOTES_7TV, "NewOne"));
    Emote e;
    CHECK(emote_find("NewOne", &e) && e.animated && strstr(e.url, "_static.png"));
    /* renamed */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"emote_set.update\",\"body\":{\"id\":\"SETC\",\"updated\":[{\"key\":"
                   "\"emotes\",\"index\":0,\"old_value\":" SEVEN_EMOTE("E1", "NewOne", "true") ",\"value\":"
                   SEVEN_EMOTE("E1", "Renamed", "true") "}]}}}");
    CHECK(!has(EMOTES_7TV, "NewOne") && has(EMOTES_7TV, "Renamed"));
    /* another set (a chatter's personal one): the channel stays as it is */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"emote_set.update\",\"body\":{\"id\":\"OTHER\",\"pushed\":[{\"key\":"
                   "\"emotes\",\"index\":0,\"value\":" SEVEN_EMOTE("E2", "NotMine", "false") "}]}}}");
    CHECK(!has(EMOTES_7TV, "NotMine"));
    /* the same with no channel set: still ignored (Android takes it; see docs/arch/P36.md) */
    sw_test_state("71092938", "", "", 1, 1, 1);
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"emote_set.update\",\"body\":{\"id\":\"OTHER\",\"pushed\":[{\"key\":"
                   "\"emotes\",\"index\":0,\"value\":" SEVEN_EMOTE("E2", "NotMine", "false") "}]}}}");
    CHECK(!has(EMOTES_7TV, "NotMine"));
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    /* pulled */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"emote_set.update\",\"body\":{\"id\":\"SETC\",\"pulled\":[{\"key\":"
                   "\"emotes\",\"index\":0,\"old_value\":" SEVEN_EMOTE("E1", "Renamed", "true") "}]}}}");
    CHECK(!has(EMOTES_7TV, "Renamed"));
    SwStats st;
    sw_stats(&st);
    CHECK(st.emote_updates == 1 && st.msgs_7tv == 1);    /* counted since the last sw_test_state */
    /* user.update: 7TV reloads */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"user.update\",\"body\":{\"id\":\"USERC\"}}}");
    CHECK(sw_7tv_message("{\"op\":4,\"d\":{}}") == 4);
    CHECK(sw_7tv_message("not json") == -1);
}

static void test_cosmetics(void)
{
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"cosmetic.create\",\"body\":{\"object\":{\"id\":\"PA\",\"kind\":\"PAINT\","
                   "\"data\":{\"id\":\"PA\",\"function\":\"LINEAR_GRADIENT\",\"angle\":90,\"repeat\":false,\"stops\":["
                   "{\"at\":0,\"color\":-16776961},{\"at\":1,\"color\":65535}]}}}}}");
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"cosmetic.create\",\"body\":{\"object\":{\"id\":\"BA\",\"kind\":\"BADGE\","
                   "\"data\":{\"id\":\"BA\",\"host\":{\"url\":\"//cdn.7tv.app/badge/BA\",\"files\":[{\"name\":\"2x.webp\","
                   "\"static_name\":\"2x.webp\",\"format\":\"WEBP\"}]}}}}}}");
    SwPaint p;
    char url[200];
    CHECK(!sw_paint("555", &p));                                    /* nobody has it yet */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"PAINT\","
                   "\"ref_id\":\"PA\",\"user\":" USER("555") "}}}}");
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"BADGE\","
                   "\"ref_id\":\"BA\",\"user\":" USER("555") "}}}}");
    CHECK(sw_paint("555", &p) && p.n == 2 && p.argb[0] == 0xFFFF0000u);
    CHECK(sw_badge_url("555", url, sizeof url) && !strcmp(url, "https://cdn.7tv.app/badge/BA/2x.png"));
    CHECK(!sw_paint("556", &p) && !sw_badge_url("556", url, sizeof url));
    /* delete of another paint keeps it, of this one drops it */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.delete\",\"body\":{\"object\":{\"kind\":\"PAINT\","
                   "\"ref_id\":\"PZ\",\"user\":" USER("555") "}}}}");
    CHECK(sw_paint("555", &p));
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.delete\",\"body\":{\"object\":{\"kind\":\"PAINT\","
                   "\"ref_id\":\"PA\",\"user\":" USER("555") "}}}}");
    CHECK(!sw_paint("555", &p));
    /* cosmetics off: nothing is kept */
    sw_test_state("71092938", "SETC", "USERC", 0, 0, 0);
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"cosmetic.create\",\"body\":{\"object\":{\"id\":\"PA\",\"kind\":\"PAINT\","
                   "\"data\":{\"id\":\"PA\",\"function\":\"LINEAR_GRADIENT\",\"stops\":[{\"at\":0,\"color\":-1},{\"at\":1,"
                   "\"color\":255}]}}}}}");
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"PAINT\","
                   "\"ref_id\":\"PA\",\"user\":" USER("555") "}}}}");
    CHECK(!sw_paint("555", &p));
}

static void test_personal(void)
{
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    EmotePlace pl[4];
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"EMOTE_SET\","
                   "\"ref_id\":\"PSET1\",\"user\":" USER("777") "}}}}");
    CHECK(set_fetches == 0);                          /* nothing loads at the entitlement */
    CHECK(emotes_match("hi MyOwn", "777", EMOTES_ALL, pl, 4) == 0);
    sw_seen("777");                                   /* the user writes: the set loads */
    wait_for(&set_fetches, 1);
    for (int i = 0; i < 100 && emotes_match("hi MyOwn", "777", EMOTES_ALL, pl, 4) == 0; i++) Sleep(10);
    CHECK(set_fetches == 1 && !strcmp(last_set_url, "https://7tv.io/v3/emote-sets/PSET1"));
    CHECK(emotes_match("hi MyOwn", "777", EMOTES_ALL, pl, 4) == 1);
    CHECK(emotes_match("hi MyOwn", "778", EMOTES_ALL, pl, 4) == 0);
    sw_seen("777");                                   /* loaded once */
    Sleep(50);
    CHECK(set_fetches == 1);
    /* a second user with the same set gets it at once */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"EMOTE_SET\","
                   "\"ref_id\":\"PSET1\",\"user\":" USER("778") "}}}}");
    CHECK(emotes_match("hi MyOwn", "778", EMOTES_ALL, pl, 4) == 1);
    /* a change of that set loads it again */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"emote_set.update\",\"body\":{\"id\":\"PSET1\",\"pushed\":[]}}}");
    wait_for(&set_fetches, 2);
    CHECK(set_fetches == 2);
    /* the entitlement ends: the emotes go */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.delete\",\"body\":{\"object\":{\"kind\":\"EMOTE_SET\","
                   "\"ref_id\":\"PSET1\",\"user\":" USER("778") "}}}}");
    CHECK(emotes_match("hi MyOwn", "778", EMOTES_ALL, pl, 4) == 0);
    /* an id that is no 7TV id never becomes a URL */
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"EMOTE_SET\","
                   "\"ref_id\":\"../x?y\",\"user\":" USER("779") "}}}}");
    sw_seen("779");
    Sleep(50);
    CHECK(set_fetches == 2);
    /* personal off: nothing loads */
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 0);
    sw_7tv_message("{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":\"EMOTE_SET\","
                   "\"ref_id\":\"PSET2\",\"user\":" USER("780") "}}}}");
    sw_seen("780");
    Sleep(50);
    CHECK(set_fetches == 2);
    emotes_personal_set("777", NULL);
}

static void test_bttv(void)
{
    sw_test_state("71092938", "", "", 0, 0, 0);
    EmoteList none = { 0 };
    emotes_channel_set(EMOTES_BTTV, &none);
    CHECK(sw_bttv_message("{\"name\":\"emote_create\",\"data\":{\"channel\":\"twitch:71092938\",\"emote\":{\"id\":"
                          "\"b1\",\"code\":\"BtNew\",\"imageType\":\"gif\",\"animated\":true}}}") == 1);
    Emote e;
    CHECK(has(EMOTES_BTTV, "BtNew") && emote_find("BtNew", &e) && e.animated);
    /* an update without imageType keeps "gif" */
    CHECK(sw_bttv_message("{\"name\":\"emote_update\",\"data\":{\"channel\":\"twitch:71092938\",\"emote\":{\"id\":"
                          "\"b1\",\"code\":\"BtRenamed\"}}}") == 1);
    CHECK(!has(EMOTES_BTTV, "BtNew") && emote_find("BtRenamed", &e) && e.animated);
    /* another channel: ignored */
    CHECK(sw_bttv_message("{\"name\":\"emote_create\",\"data\":{\"channel\":\"twitch:1\",\"emote\":{\"id\":\"b2\","
                          "\"code\":\"Elsewhere\",\"imageType\":\"png\"}}}") == 0);
    CHECK(!has(EMOTES_BTTV, "Elsewhere"));
    CHECK(sw_bttv_message("{\"name\":\"emote_delete\",\"data\":{\"channel\":\"twitch:71092938\",\"emoteId\":\"b1\"}}") == 1);
    CHECK(!has(EMOTES_BTTV, "BtRenamed"));
    CHECK(sw_bttv_message("{\"name\":\"lookup_user\",\"data\":{}}") == 0);
}

static void test_anim_clock(void)
{
    CHECK(ea_delay_ms(0) == 100 && ea_delay_ms(10) == 100 && ea_delay_ms(20) == 20 && ea_delay_ms(70) == 70);
    int ends[3] = { 100, 200, 300 };            /* 3 frames of 100 ms */
    CHECK(ea_frame_at(ends, 3, 0) == 0);
    CHECK(ea_frame_at(ends, 3, 99) == 0);
    CHECK(ea_frame_at(ends, 3, 100) == 1);
    CHECK(ea_frame_at(ends, 3, 299) == 2);
    CHECK(ea_frame_at(ends, 3, 300) == 0);      /* loops */
    CHECK(ea_frame_at(ends, 1, 50) == 0);
    /* next step: the next 40 ms grid point with another frame */
    CHECK(ea_next_step(ends, 3, 0) == 120);     /* frame 1 from 100: first grid point 120 */
    CHECK(ea_next_step(ends, 3, 130) == 200);
    /* 20 ms frames never step faster than the grid */
    int fast[10];
    for (int i = 0; i < 10; i++) fast[i] = 20 * (i + 1);
    Uint32 t = 1000, steps = 0;
    while (t < 3000) { t = ea_next_step(fast, 10, t); steps++; }
    CHECK(steps <= 51);
    /* one frame: no steps */
    CHECK(ea_next_step(ends, 1, 500) >= 500 + 100000);
    /* a frame clock whose change falls between grid points every loop: still finite */
    int odd[2] = { 10, 20 };
    CHECK(ea_next_step(odd, 2, 0) > 0);
}

static void test_anim_url(void)
{
    Emote e;
    char out[200];
    memset(&e, 0, sizeof e);
    e.provider = EMOTES_7TV;
    e.animated = 1;
    CHECK(ea_anim_url(&e, "https://cdn.7tv.app/emote/X/2x_static.png", out, sizeof out) &&
          !strcmp(out, "https://cdn.7tv.app/emote/X/2x.gif"));
    e.animated = 0;
    CHECK(!ea_anim_url(&e, "https://cdn.7tv.app/emote/X/2x.png", out, sizeof out));
    e.provider = EMOTES_BTTV;
    e.animated = 1;
    CHECK(ea_anim_url(&e, "https://cdn.betterttv.net/emote/b/2x", out, sizeof out) &&
          !strcmp(out, "https://cdn.betterttv.net/emote/b/2x"));
    e.provider = EMOTES_FFZ;
    CHECK(!ea_anim_url(&e, "https://cdn.frankerfacez.com/emote/1/2", out, sizeof out));
    e.provider = EMOTES_TWITCH;
    e.animated = 0;
    snprintf(e.id, sizeof e.id, "emotesv2_abc");
    CHECK(ea_anim_url(&e, "https://static-cdn.jtvnw.net/emoticons/v2/emotesv2_abc/static/dark/3.0", out, sizeof out) &&
          strstr(out, "/default/"));
    snprintf(e.id, sizeof e.id, "25");
    CHECK(!ea_anim_url(&e, "https://static-cdn.jtvnw.net/emoticons/v2/25/static/dark/3.0", out, sizeof out));
}

static void test_paint_fill(void)
{
    SwPaint p;
    memset(&p, 0, sizeof p);
    p.n = 2;
    p.argb[0] = 0xFFFF0000u;
    p.argb[1] = 0xFF0000FFu;
    p.pos[0] = 0;
    p.pos[1] = 1;
    p.angle = 90;                               /* left to right */
    CHECK(ea_paint_color(&p, 0) == 0xFFFF0000u && ea_paint_color(&p, 1) == 0xFF0000FFu);
    CHECK(ea_paint_color(&p, 0.5f) == 0xFF800080u);
    Uint32 px[81];
    ea_paint_fill(&p, 4, 2, px, 4);
    CHECK(((px[0] >> 16) & 255) > 200 && (px[0] & 255) < 60);       /* left red */
    CHECK(((px[3] >> 16) & 255) < 60 && (px[3] & 255) > 200);        /* right blue */
    CHECK(px[0] == px[4]);                                           /* same in each row */
    p.angle = 180;                              /* top to bottom */
    ea_paint_fill(&p, 2, 4, px, 2);
    CHECK(((px[0] >> 16) & 255) > 200 && ((px[6] >> 16) & 255) < 60);
    /* a translucent stop darkens (MOD) */
    p.n = 1;
    p.argb[0] = 0x80FFFFFFu;
    ea_paint_fill(&p, 1, 1, px, 1);
    CHECK(((px[0] >> 16) & 255) == 128);
    /* radial: centre is the first stop */
    p.n = 2;
    p.argb[0] = 0xFFFF0000u;
    p.radial = 1;
    ea_paint_fill(&p, 9, 9, px, 9);
    CHECK(((px[4 * 9 + 4] >> 16) & 255) > 200);
}

static void test_meter(void)
{
    EaMeter m;
    memset(&m, 0, sizeof m);
    /* 2 emotes for 3 s: one at 25 fps, one at 10 fps */
    for (Uint32 t = 1000; t < 4000; t += 40) ea_meter_tick(&m, 1, t);
    for (Uint32 t = 1000; t < 4000; t += 100) ea_meter_tick(&m, 2, t);
    ea_meter_roll(&m, 4000);
    CHECK(m.emotes == 2);
    CHECK(m.fps > 34.0f && m.fps < 36.0f);
    CHECK(m.fastest > 24.0f && m.fastest < 26.0f);
    ea_meter_roll(&m, 7000);                     /* a still window */
    CHECK(m.emotes == 0 && m.fps == 0);
}

#undef main      /* SDL.h via emote_anim.c */
/*: the maps of a long evening stay bounded. 1100 chatters share one personal set: emotes.c keeps
 * 1024 tables, a dropped chatter gets the set again when writing (sw_seen, no new load); entitlements per kind stop
 * at 30 000. */
static void test_bounds(void)
{
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    char j[512], uid[16];
    for (int i = 0; i < 1100; i++) {
        snprintf(j, sizeof j, "{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":"
                 "\"EMOTE_SET\",\"ref_id\":\"PSHARED\",\"user\":{\"id\":\"U7\",\"connections\":[{\"id\":\"%d\","
                 "\"platform\":\"TWITCH\"}]}}}}}", 900000 + i);
        sw_7tv_message(j);
    }
    sw_personal_loaded("PSHARED", "{\"id\":\"PSHARED\",\"emotes\":[{\"id\":\"s1\",\"name\":\"SharedOne\","
                       "\"data\":{\"animated\":false,\"host\":{\"url\":\"//cdn.7tv.app/emote/S1\",\"files\":"
                       "[{\"name\":\"2x.webp\",\"width\":64,\"height\":64,\"format\":\"WEBP\"}]}}}]}");
    int known = 0, dropped = -1;
    for (int i = 0; i < 1100; i++) {
        snprintf(uid, sizeof uid, "%d", 900000 + i);
        if (emotes_personal_known(uid)) known++;
        else if (dropped < 0) dropped = i;
    }
    CHECK(known == 1024 && dropped >= 0);
    LONG fetches = set_fetches;
    snprintf(uid, sizeof uid, "%d", 900000 + dropped);
    EmotePlace pl[2];
    CHECK(emotes_match("hi SharedOne", uid, EMOTES_ALL, pl, 2) == 0);
    sw_seen(uid);
    CHECK(emotes_personal_known(uid) && emotes_match("hi SharedOne", uid, EMOTES_ALL, pl, 2) == 1);
    Sleep(50);
    CHECK(set_fetches == fetches);                    /* applied from the loaded set, not fetched again */
    SwStats st;
    sw_stats(&st);
    CHECK(st.sets_kept == 1);
    /* entitlements: at most 30 000 per kind */
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    for (int i = 0; i < 30100; i++) {
        snprintf(j, sizeof j, "{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":"
                 "\"PAINT\",\"ref_id\":\"PA\",\"user\":{\"id\":\"U7\",\"connections\":[{\"id\":\"%d\","
                 "\"platform\":\"TWITCH\"}]}}}}}", 100000 + i);
        sw_7tv_message(j);
    }
    sw_stats(&st);
    CHECK(st.users == 30000);
    /* sets: at most 512, the least recently used loaded one goes; a chatter whose table emotes.c still holds does not
     * fetch the dropped set again, one whose table went too does (once) */
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
    char set[16];
    for (int i = 0; i < 520; i++) {
        snprintf(j, sizeof j, "{\"op\":0,\"d\":{\"type\":\"entitlement.create\",\"body\":{\"object\":{\"kind\":"
                 "\"EMOTE_SET\",\"ref_id\":\"PS%d\",\"user\":{\"id\":\"U7\",\"connections\":[{\"id\":\"%d\","
                 "\"platform\":\"TWITCH\"}]}}}}}", i, 800000 + i);
        sw_7tv_message(j);
    }
    for (int i = 0; i < 520; i++) {
        if (i == 508) sw_seen("800000");                 /* PS0 used again: not the oldest any more */
        snprintf(set, sizeof set, "PS%d", i);
        snprintf(j, sizeof j, "{\"id\":\"%s\",\"emotes\":[{\"id\":\"e%d\",\"name\":\"Pers%d\",\"data\":"
                 "{\"animated\":false,\"host\":{\"url\":\"//cdn.7tv.app/emote/E%d\",\"files\":[{\"name\":"
                 "\"2x.webp\",\"width\":64,\"height\":64,\"format\":\"WEBP\"}]}}}]}", set, i, i, i);
        sw_personal_loaded(set, j);
    }
    sw_stats(&st);
    CHECK(st.sets_kept == 512);
    fetches = set_fetches;
    emotes_personal_set("800000", NULL);
    sw_seen("800000");                                /* PS0 stayed (recently used): applied, no fetch */
    CHECK(emotes_personal_known("800000"));
    CHECK(emotes_personal_known("800002"));
    sw_seen("800002");                                /* PS2 went, the table is still there: no fetch */
    Sleep(50);
    CHECK(set_fetches == fetches);
    emotes_personal_set("800001", NULL);
    sw_seen("800001");                                /* PS1 went with the table: fetched again */
    wait_for(&set_fetches, fetches + 1);
    CHECK(set_fetches == fetches + 1 && !strcmp(last_set_url, "https://7tv.io/v3/emote-sets/PS1"));
    sw_test_state("71092938", "SETC", "USERC", 1, 1, 1);
}

int main(void)
{
    EmotesConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.emote_px = 32;
    cfg.badge_px = 32;
    cfg.providers = EMOTES_ALL;
    emotes_configure(&cfg);
    test_frames();
    test_backoff();
    test_paints_badges();
    test_subscriptions();
    test_dispatch();
    test_cosmetics();
    test_personal();
    test_bounds();
    test_bttv();
    test_anim_clock();
    test_anim_url();
    test_paint_fill();
    test_meter();
    printf("test_sevenws: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
