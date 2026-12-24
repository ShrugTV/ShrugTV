/*
 * testdrive words of the VOD and clip mode (PC build only; scripts in tests/drive/P27/):
 *   vod_selftest                            the pure logic of vodnav.c against Android's rules (unit tests)
 *   vod_list <helix path>                   fetches recordings or clips from Helix (net replay) into the list
 *   vod_item clear                          empties the list
 *   vod_item key=value ...                  appends one item: kind (vod|clip) id login name user_id title game
 *                                           dur published (epoch s) vod (source id) offset (s)
 *   vod_pick                                the channel on top of the live directory (anonymous GQL, net record/replay):
 *                                           its three newest recordings, then its five most viewed clips of the week
 *   vod_play <index> [row] [start_ms]       opens the list's item in the player (rows: clips, page, link, channel,
 *                                           none; clip rows hand the list over as the queue)
 *   vod_chapters <name>:<pos s>:<dur s> ... sets the chapters without the network
 *   vod_muted <from s>:<to s> ...           the recording's muted parts without its playlist;
 *                                           vod_is muted <n> counts them, vod_is muted_note 0|1|2 none, text, with OK
 *   vod_is <what> <value>                   status (buffering, playing, paused, ended, error), ov (none, speed,
 *                                           chapters), hud (substring, "" = none), chapters, sugg (0-3), queue (n),
 *                                           pos (seconds, +-2), rate, title (0/1 shown), src (0/1), live (0/1),
 *                                           clip (slug), item (id), row (0/1 timeline focused), end (0/1 job)
 *   vod_saved <id> <seconds>                the resume store holds that position (+-2 s)
 *   vod_is sb <idle|loading|ready|none>     the seek previews' storyboard; vod_is sheets <n>
 *                                           counts its uploaded sheets, vod_is preview <0|1> whether it is drawn
 *   vod_debounce <0|1>                      treat the recording as remuxed by the bridge (seek series debounced,
 *); vod_is seeks <n> counts the media_seek calls
 */
#include "pv_int.h"

#include "app.h"
#include "clock.h"
#include "jobs.h"
#include "media.h"
#include "reg.h"
#include "scr.h"
#include "sj.h"
#include "store.h"
#include "tapi.h"
#include "testdrive.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ItemList td_list;
static int td_list_pending;

int pv_dbg_bridged;

REGISTER_TD("vod_debounce", td_vod_debounce);
int td_vod_debounce(const char *td_args_)
{
    pv_dbg_bridged = td_args_ && atoi(td_args_) != 0;
    return 0;
}

/* ---- selftest ---- */

static int fails;

static void check_i(const char *what, long long got, long long want)
{
    if (got == want) return;
    fails++;
    td_log("vod_selftest: %s = %lld, want %lld", what, got, want);
}

static void check_s(const char *what, const char *got, const char *want)
{
    if (!strcmp(got, want)) return;
    fails++;
    td_log("vod_selftest: %s = \"%s\", want \"%s\"", what, got, want);
}

static void test_stepper(void)
{
    SeekStepper s;
    memset(&s, 0, sizeof s);
    static const long want[] = { 10, 10, 10, 20, 30, 60, 120, 180, 300, 300, 300 };
    long total = 0, sum = 0;
    uint32_t t = 1000;
    for (int i = 0; i < 11; i++, t += 500) {
        long st = seek_press(&s, 1, t, &total);
        sum += want[i] * 1000;
        char w[32];
        snprintf(w, sizeof w, "step %d", i);
        check_i(w, st, want[i] * 1000);
        check_i("total", total, sum);
    }
    /* 801 ms later: a new streak; the other direction too */
    check_i("gap reset", seek_press(&s, 1, t + 301, &total), 10000);
    check_i("gap total", total, 10000);
    seek_press(&s, 1, t + 400, &total);
    check_i("direction reset", seek_press(&s, -1, t + 500, &total), -10000);
    check_i("direction total", total, -10000);
    check_i("exactly 800 ms", seek_press(&s, -1, t + 1300, &total), -10000);
    check_i("exactly 800 total", total, -20000);
}

static void test_texts(void)
{
    char b[96];
    seek_hud_text(90000, 6130000, b, sizeof b);
    check_s("hud 90 s", b, "+1:30  \xE2\x86\x92  01:42:10");
    seek_hud_text(-30000, 0, b, sizeof b);
    check_s("hud -30 s", b, "\xE2\x88\x92" "30 s  \xE2\x86\x92  00:00:00");
    seek_hud_text(3600000, 3600000, b, sizeof b);
    check_s("hud 1 h", b, "+1:00:00  \xE2\x86\x92  01:00:00");
    seek_hud_text(600000, 0, b, sizeof b);
    check_s("hud 10 min", b, "+10:00  \xE2\x86\x92  00:00:00");
    vod_format_time(3723000, b, sizeof b);
    check_s("time h", b, "1:02:03");
    /* remaining time at the speed and the end's clock time */
    check_i("left 1x", vod_left_ms(600000, 3000000, 1.0f), 2400000);
    check_i("left 2x", vod_left_ms(600000, 3000000, 2.0f), 1200000);
    check_i("left 0.5x", vod_left_ms(600000, 3000000, 0.5f), 4800000);
    check_i("left 1.5x", vod_left_ms(0, 90000, 1.5f), 60000);
    check_i("left past end", vod_left_ms(3100000, 3000000, 1.0f), 0);
    check_i("left no dur", vod_left_ms(1000, -1, 1.0f), -1);
    check_i("left rate 0", vod_left_ms(0, 5000, 0.0f), 5000);
    vod_clock_hm(23, 5, "H:mm", b, sizeof b);
    check_s("clock 24", b, "23:05");
    vod_clock_hm(9, 5, "H:mm", b, sizeof b);
    check_s("clock 24 short", b, "9:05");
    vod_clock_hm(9, 5, "HH:mm", b, sizeof b);
    check_s("clock 24 padded", b, "09:05");
    vod_clock_hm(21, 5, "h:mm a", b, sizeof b);
    check_s("clock 12 pm", b, "9:05 PM");
    vod_clock_hm(0, 30, "h:mm a", b, sizeof b);
    check_s("clock 12 midnight", b, "12:30 AM");
    vod_clock_hm(12, 0, "h:mm a", b, sizeof b);
    check_s("clock 12 noon", b, "12:00 PM");
    vod_format_time(245000, b, sizeof b);
    check_s("time m", b, "04:05");
    vod_format_time(4000, b, sizeof b);
    check_s("time s", b, "00:04");
    vod_hms(36000, b, sizeof b);
    check_s("hms", b, "10:00:00");
}

static void test_chapters(void)
{
    VodChapter c[3];
    memset(c, 0, sizeof c);
    snprintf(c[0].name, sizeof c[0].name, "Just Chatting");
    c[0].pos_ms = 0;
    snprintf(c[1].name, sizeof c[1].name, "Minecraft");
    c[1].pos_ms = 600000;
    snprintf(c[2].name, sizeof c[2].name, "Fortnite");
    c[2].pos_ms = 1200000;
    c[2].dur_ms = 900000;
    check_i("index before", chapter_index_at(c + 1, 2, 0), -1);
    check_i("index at", chapter_index_at(c, 3, 600000), 1);
    check_i("end mid", chapter_end_ms(c, 3, 0, 3000000), 600000);
    check_i("end last min", chapter_end_ms(c, 3, 2, 1800000), 1800000);
    check_i("end last len", chapter_end_ms(c, 3, 2, 3000000), 2100000);
    check_i("end last no dur", chapter_end_ms(c, 3, 2, 0), 2100000);
    c[2].dur_ms = 0;
    check_i("end last video", chapter_end_ms(c, 3, 2, 3000000), 3000000);
    check_i("end last nothing", chapter_end_ms(c, 3, 2, 0), 1200000);
    check_i("next leeway", chapter_next(c, 3, 599500), 2);
    check_i("next", chapter_next(c, 3, 598000), 1);
    check_i("next none", chapter_next(c, 3, 1300000), -1);
    check_i("prev > 5 s", chapter_previous(c, 3, 606000), 1);
    check_i("prev <= 5 s", chapter_previous(c, 3, 605000), 0);
    check_i("prev first", chapter_previous(c, 3, 1000), 0);
    check_i("prev before", chapter_previous(c + 1, 2, 0), -1);
    check_i("hash hello", java_string_hash("hello"), 99162322);
    check_i("hash JC", java_string_hash("Just Chatting"), -331889926);
    check_i("hash GTA", java_string_hash("Grand Theft Auto V"), 729642842);
    check_i("hash accent", java_string_hash("Pok\xC3\xA9mon"), 1269552559);
    check_i("hash emoji", java_string_hash("\xF0\x9F\x98\x80 Emoji"), -1602168023);
    check_i("hash empty", java_string_hash(""), 0);
    check_i("colour JC", chapter_color("Just Chatting"), 0xFFF6416C);      /* index 2 */
    check_i("colour MC", chapter_color("Minecraft"), 0xFFFF9F45);          /* index 5 */
    check_i("colour FN", chapter_color("Fortnite"), 0xFFC780FA);           /* index 7 */
    check_i("colour emoji", chapter_color("\xF0\x9F\x98\x80 Emoji"), 0xFF00B8A9);   /* index 1 */
    const char *js = "{\"data\":{\"video\":{\"moments\":{\"edges\":["
                     "{\"node\":{\"description\":\"B\",\"positionMilliseconds\":5000,\"durationMilliseconds\":1000,"
                     "\"details\":{\"game\":{\"boxArtURL\":\"https://x/b.jpg\"}}}},"
                     "{\"node\":{\"description\":\"A\",\"positionMilliseconds\":0,\"durationMilliseconds\":5000,"
                     "\"details\":{\"game\":null}}},"
                     "{\"node\":{\"positionMilliseconds\":7000,\"durationMilliseconds\":1000,\"details\":{}}}"
                     "]}}}}";
    Sj *r = sj_parse(js);
    VodChapter out[4];
    int n = vod_parse_chapters(r, out, 4);
    sj_free(r);
    check_i("parse n", n, 2);
    if (n == 2) {
        check_s("parse sorted", out[0].name, "A");
        check_s("parse 404 art", out[0].image, "https://static-cdn.jtvnw.net/ttv-static/404_boxart-285x380.jpg");
        check_i("parse pos", out[1].pos_ms, 5000);
    }
}

static void test_next(void)
{
    VodCandidate c[5] = {
        { 1, 1000, 0 }, { 2, 2000, 95 }, { 3, 3000, 0 }, { 4, 4000, 0 }, { 5, 0, 0 },
    };
    check_i("next newer", vod_next_pick(1, 1000, c, 5), 2);      /* 2 seen -> 3 */
    check_i("next by list time", vod_next_pick(3, 0, c, 5), 3);
    check_i("next older", vod_next_pick(4, 4000, c, 5), 2);      /* newest: the newest older one */
    check_i("next none", vod_next_pick(9, 0, c, 5), -1);
    VodCandidate only[1] = { { 7, 1000, 0 } };
    check_i("next alone", vod_next_pick(7, 1000, only, 1), -1);
}

static void test_queue(void)
{
    Item l[4];
    memset(l, 0, sizeof l);
    for (int i = 0; i < 4; i++) {
        l[i].kind = i == 2 ? IT_VOD : IT_CLIP;
        snprintf(l[i].id, sizeof l[i].id, "c%d", i);
    }
    clipq_set(l, 4);
    check_i("queue clips only", clipq_size(), 3);
    int at = 0, n = 0;
    check_i("position", clipq_position("c1", &at, &n), 1);
    check_i("position i", at, 2);
    check_i("position n", n, 3);
    check_i("neighbour start", clipq_neighbor("c0", -1) == NULL, 1);
    check_s("neighbour", clipq_neighbor("c0", 1)->id, "c1");
    check_s("next", clipq_next("c0", NULL)->id, "c1");
    check_i("next end", clipq_next("c3", NULL) == NULL, 1);
    clipq_set_one(&l[0]);
    check_i("alone", clipq_position("c0", &at, &n), 0);
    clipq_clear();
    char b[64];
    vod_slug_filter("Abc-d_e\"} x", b, sizeof b);
    check_s("slug filter", b, "Abc-d_ex");
    vod_login_filter("Some_User-1", b, sizeof b);
    check_s("login filter", b, "some_user1");
    Sj *r = sj_parse("{\"data\":{\"clip\":{\"title\":\"T\",\"videoOffsetSeconds\":-3,\"video\":{\"id\":\"42\"},"
                     "\"broadcaster\":{\"id\":\"7\",\"login\":\"x\",\"displayName\":\"X\"}}}}");
    ClipSourceInfo ci;
    check_i("source ok", vod_parse_clip_source(r, &ci), 0);
    check_i("source id", ci.video_id, 42);
    check_i("source offset max 0", ci.offset_s, 0);
    check_s("source login", ci.login, "x");
    sj_free(r);
    r = sj_parse("{\"data\":{\"clip\":{\"video\":{\"id\":\"42\"},\"videoOffsetSeconds\":null}}}");
    check_i("source expired", vod_parse_clip_source(r, &ci), -1);
    sj_free(r);
    r = sj_parse("{\"data\":{\"user\":{\"stream\":{\"id\":\"1\"}}}}");
    check_i("live", vod_parse_user_live(r), 1);
    sj_free(r);
    r = sj_parse("{\"data\":{\"user\":{\"stream\":null}}}");
    check_i("offline", vod_parse_user_live(r), 0);
    sj_free(r);
}

static void test_restricted(void)
{
    char names[8][24], urls[8][400];
    const char *tok = "{\"chansub\":{\"restricted_bitrates\":[\"720p60\",\"chunked\",\"audio_only\",\"1080p60\","
                      "\"480p30\",5]}}";
    int n = vod_restricted_qualities("99", tok, "ARCHIVE", "https://d.cloudfront.net/abc/storyboards/99-info.json",
                                     names, urls, 8);
    check_i("restricted n", n, 4);
    if (n == 4) {
        check_s("restricted 0", names[0], "1080p60");
        check_s("restricted 1", names[1], "720p60");
        check_s("restricted 2", names[2], "480p30");
        check_s("restricted 3", names[3], "audio_only");
        check_s("restricted url", urls[0], "https://d.cloudfront.net/abc/1080p60/index-dvr.m3u8");
    }
    n = vod_restricted_qualities("99", "{\"chansub\":{\"restricted_bitrates\":[\"720p60\",\"chunked\"]}}",
                                 "HIGHLIGHT", "https://h/x/storyboards/a", names, urls, 8);
    check_i("restricted chunked n", n, 2);
    if (n == 2) {
        check_s("restricted chunked first", names[0], "chunked");
        check_s("restricted highlight url", urls[1], "https://h/x/720p60/highlight-99.m3u8");
    }
    check_i("restricted no chansub", vod_restricted_qualities("9", "{}", "ARCHIVE", "u", names, urls, 8), 0);
    check_i("restricted marker", vod_restricted_marker("x vod_manifest_restricted y"), 1);
    check_i("restricted none", vod_restricted_marker("#EXTM3U"), 0);
}

/* seek previews: the info file as Twitch serves it (2026-12-16: a 14:24 recording, tiles every
 * 5 s; "low" on one tall sheet, "high" on four sheets of 5 x 10) */
static void test_storyboard(void)
{
    const char *info =
        "[{\"count\":173,\"width\":160,\"rows\":35,\"images\":[\"7-low-0.jpg\"],\"interval\":5,\"quality\":\"low\","
        "\"cols\":5,\"height\":90},{\"count\":173,\"width\":220,\"rows\":10,\"images\":[\"7-high-0.jpg\","
        "\"7-high-1.jpg\",\"7-high-2.jpg\",\"7-high-3.jpg\"],\"interval\":5,\"quality\":\"high\",\"cols\":5,"
        "\"height\":124}]";
    Sj *j = sj_parse(info);
    VodStoryboard sb;
    check_i("sb parse", vod_parse_storyboard(j, &sb), 0);
    sj_free(j);
    check_i("sb high w", sb.w, 220);
    check_i("sb high h", sb.h, 124);
    check_i("sb cols", sb.cols, 5);
    check_i("sb rows", sb.rows, 10);
    check_i("sb count", sb.count, 173);
    check_i("sb interval", sb.interval_ms, 5000);
    check_i("sb sheets", sb.nimg, 4);
    check_s("sb sheet 2", sb.img[2], "7-high-2.jpg");
    int sh = -9, c = -9, r = -9;
    check_i("tile 0", vod_storyboard_tile(&sb, 0, &sh, &c, &r), 0);
    check_i("tile 0 sheet", sh, 0);
    check_i("tile 0 col", c, 0);
    check_i("tile 0 row", r, 0);
    check_i("tile 4.999 s", vod_storyboard_tile(&sb, 4999, &sh, &c, &r), 0);
    check_i("tile 5 s", vod_storyboard_tile(&sb, 5000, &sh, &c, &r), 1);
    check_i("tile 5 s col", c, 1);
    /* 4:07 = tile 49, the last of sheet 0 (col 4, row 9); 4:10 = tile 50, the first of sheet 1 */
    check_i("tile 49", vod_storyboard_tile(&sb, 247000, &sh, &c, &r), 49);
    check_i("tile 49 sheet", sh, 0);
    check_i("tile 49 col", c, 4);
    check_i("tile 49 row", r, 9);
    check_i("tile 50", vod_storyboard_tile(&sb, 250000, &sh, &c, &r), 50);
    check_i("tile 50 sheet", sh, 1);
    check_i("tile 50 col", c, 0);
    check_i("tile 50 row", r, 0);
    check_i("tile 137", vod_storyboard_tile(&sb, 687000, &sh, &c, &r), 137);
    check_i("tile 137 sheet", sh, 2);
    check_i("tile 137 col", c, 2);
    check_i("tile 137 row", r, 7);
    /* past the end: the last tile (172 = sheet 3, col 2, row 4); before the start: the first */
    check_i("tile past end", vod_storyboard_tile(&sb, 99999999, &sh, &c, &r), 172);
    check_i("tile past end sheet", sh, 3);
    check_i("tile past end col", c, 2);
    check_i("tile past end row", r, 4);
    check_i("tile negative", vod_storyboard_tile(&sb, -500, &sh, &c, &r), 0);
    VodStoryboard none;
    memset(&none, 0, sizeof none);
    check_i("tile unusable", vod_storyboard_tile(&none, 1000, &sh, &c, &r), -1);
    /* only "low": taken; fractional interval; count clamped to the sheets' tiles */
    j = sj_parse("[{\"count\":300,\"width\":160,\"rows\":2,\"images\":[\"a.jpg\"],\"interval\":2.5,\"quality\":"
                 "\"low\",\"cols\":5,\"height\":90}]");
    check_i("sb low only", vod_parse_storyboard(j, &sb), 0);
    sj_free(j);
    check_i("sb low w", sb.w, 160);
    check_i("sb low interval", sb.interval_ms, 2500);
    check_i("sb low count clamped", sb.count, 10);
    /* broken: not a list, missing numbers, a file name with a path */
    j = sj_parse("{\"count\":1}");
    check_i("sb object", vod_parse_storyboard(j, &sb), -1);
    sj_free(j);
    j = sj_parse("[{\"count\":10,\"images\":[\"a.jpg\"],\"interval\":5,\"quality\":\"high\"}]");
    check_i("sb no size", vod_parse_storyboard(j, &sb), -1);
    sj_free(j);
    j = sj_parse("[{\"count\":10,\"width\":1,\"height\":1,\"rows\":1,\"cols\":1,\"images\":[\"../x.jpg\"],"
                 "\"interval\":5}]");
    check_i("sb bad file", vod_parse_storyboard(j, &sb), -1);
    sj_free(j);
    check_i("sb null", vod_parse_storyboard(NULL, &sb), -1);
    char u[200];
    check_i("sb url", vod_storyboard_url("https://d.cloudfront.net/abc_x_1_2/storyboards/7-info.json", "7-high-1.jpg",
                                         u, sizeof u), 0);
    check_s("sb url text", u, "https://d.cloudfront.net/abc_x_1_2/storyboards/7-high-1.jpg");
    check_i("sb url http", vod_storyboard_url("http://d/x/7-info.json", "a.jpg", u, sizeof u), -1);
    check_i("sb url slash file", vod_storyboard_url("https://d/x/7-info.json", "y/a.jpg", u, sizeof u), -1);
    check_i("sb url short", vod_storyboard_url("https://d/x/7-info.json", "a.jpg", u, 10), -1);
}

REGISTER_TD("vod_selftest", td_vod_selftest);
int td_vod_selftest(const char *td_args_)
{
    (void)td_args_;
    fails = 0;
    test_stepper();
    test_texts();
    test_chapters();
    test_next();
    test_queue();
    test_restricted();
    test_storyboard();
    td_log("vod_selftest: %d failed", fails);
    return fails ? 1 : 0;
}

/* ---- items ---- */

typedef struct {
    char path[400];
    ItemList l;
} ListJob;

static void list_run(void *ud)
{
    ListJob *j = ud;
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    Sj *root = NULL;
    int st = tapi_helix(&o, j->path, &root);
    if (st >= 200 && st < 300 && root)
        tapi_items(&j->l, sj_get(root, "data"), !strncmp(j->path, "clips", 5) ? tapi_item_clip : tapi_item_video,
                   ROW_NONE);
    sj_free(root);
}

static void list_done(void *ud, int dropped)
{
    ListJob *j = ud;
    if (!dropped) {
        for (int i = 0; i < j->l.n; i++) {
            Item *x = items_add(&td_list);
            if (x) *x = j->l.v[i];
            td_log("vod_list %d: %s %s dur %d vod %lld offset %d", i, j->l.v[i].kind == IT_CLIP ? "clip" : "vod",
                   j->l.v[i].id, j->l.v[i].duration_s, j->l.v[i].vod_id, j->l.v[i].offset_s);
        }
        td_metric("vod_list", td_list.n);
    }
    td_list_pending = 0;
    items_free(&j->l);
    free(j);
}

REGISTER_TD("vod_list", td_vod_list);
int td_vod_list(const char *td_args_)
{
    ListJob *j = calloc(1, sizeof *j);
    if (!j) return 1;
    snprintf(j->path, sizeof j->path, "%s", td_args_ ? td_args_ : "");
    items_free(&td_list);
    memset(&td_list, 0, sizeof td_list);
    td_metric("vod_list", -1);
    td_list_pending = 1;
    if (!jobs_submit(JP_VISIBLE, 0, NULL, list_run, list_done, j)) { free(j); return 1; }
    return 0;
}

/* ---- vod_pick: real public items of the top channel (recorded once into tests/net/P27/) ---- */

static void pick_run(void *ud)
{
    ListJob *j = ud;
    static const char q[] =
        "{\"query\":\"query { streams(first: 1) { edges { node { broadcaster { id login displayName"
        " videos(first: 3, type: ARCHIVE) { edges { node { id title lengthSeconds publishedAt game { name } } } }"
        " clips(first: 5, criteria: { period: LAST_WEEK }) { edges { node { slug title durationSeconds createdAt"
        " videoOffsetSeconds video { id } game { name } } } } } } } } }\"}";
    TapiOpts o = { NETP_VISIBLE, 10000, 1 };
    Sj *root = NULL;
    tapi_gql(&o, q, &root);
    Sj *b = sj_get(sj_get(sj_at(sj_get(sj_get(sj_get(root, "data"), "streams"), "edges"), 0), "node"), "broadcaster");
    for (int pass = 0; pass < 2; pass++) {
        Sj *edges = sj_get(sj_get(b, pass ? "clips" : "videos"), "edges");
        for (int i = 0; i < sj_len(edges); i++) {
            Sj *v = sj_get(sj_at(edges, i), "node");
            Item *it = items_add(&j->l);
            if (!it) break;
            it->kind = pass ? IT_CLIP : IT_VOD;
            snprintf(it->id, sizeof it->id, "%s", sj_str(v, pass ? "slug" : "id"));
            snprintf(it->user_id, sizeof it->user_id, "%s", sj_str(b, "id"));
            snprintf(it->login, sizeof it->login, "%s", sj_str(b, "login"));
            snprintf(it->name, sizeof it->name, "%s", sj_str(b, "displayName"));
            snprintf(it->title, sizeof it->title, "%s", sj_str(v, "title"));
            snprintf(it->game, sizeof it->game, "%s", sj_str(sj_get(v, "game"), "name"));
            it->duration_s = (int)sj_num(v, pass ? "durationSeconds" : "lengthSeconds");
            it->published_ms = parse_rfc3339_ms(sj_str(v, pass ? "createdAt" : "publishedAt"));
            if (pass) {
                it->vod_id = atoll(sj_str(sj_get(v, "video"), "id"));
                it->offset_s = it->vod_id ? (int)sj_num(v, "videoOffsetSeconds") : -1;
            } else {
                it->vod_id = atoll(it->id);
            }
        }
    }
    sj_free(root);
}

REGISTER_TD("vod_pick", td_vod_pick);
int td_vod_pick(const char *td_args_)
{
    (void)td_args_;
    ListJob *j = calloc(1, sizeof *j);
    if (!j) return 1;
    items_free(&td_list);
    memset(&td_list, 0, sizeof td_list);
    td_metric("vod_list", -1);
    td_list_pending = 1;
    if (!jobs_submit(JP_VISIBLE, 0, NULL, pick_run, list_done, j)) { free(j); return 1; }
    return 0;
}

REGISTER_TD("vod_item", td_vod_item);
int td_vod_item(const char *td_args_)
{
    char buf[1024], *argv[24];
    int n = td_args(td_args_, argv, 24, buf, sizeof buf);
    if (n == 1 && !strcmp(argv[0], "clear")) {
        items_free(&td_list);
        memset(&td_list, 0, sizeof td_list);
        return 0;
    }
    Item *it = items_add(&td_list);
    if (!it) return 1;
    it->kind = IT_VOD;
    for (int i = 0; i < n; i++) {
        char *v = strchr(argv[i], '=');
        if (!v) continue;
        *v++ = 0;
        const char *k = argv[i];
        if (!strcmp(k, "kind")) it->kind = !strcmp(v, "clip") ? IT_CLIP : IT_VOD;
        else if (!strcmp(k, "id")) snprintf(it->id, sizeof it->id, "%s", v);
        else if (!strcmp(k, "login")) snprintf(it->login, sizeof it->login, "%s", v);
        else if (!strcmp(k, "name")) snprintf(it->name, sizeof it->name, "%s", v);
        else if (!strcmp(k, "user_id")) snprintf(it->user_id, sizeof it->user_id, "%s", v);
        else if (!strcmp(k, "title")) snprintf(it->title, sizeof it->title, "%s", v);
        else if (!strcmp(k, "game")) snprintf(it->game, sizeof it->game, "%s", v);
        else if (!strcmp(k, "dur")) it->duration_s = atoi(v);
        else if (!strcmp(k, "published")) it->published_ms = atoll(v) * 1000LL;
        else if (!strcmp(k, "vod")) it->vod_id = atoll(v);
        else if (!strcmp(k, "offset")) it->offset_s = atoi(v);
    }
    if (it->kind == IT_VOD && !it->vod_id) it->vod_id = atoll(it->id);
    td_metric("vod_list", td_list.n);
    return 0;
}

static RowType row_of(const char *s)
{
    if (!s) return ROW_NONE;
    if (!strcmp(s, "clips")) return ROW_CLIPS;
    if (!strcmp(s, "page")) return ROW_CLIPS_PAGE;
    if (!strcmp(s, "link")) return ROW_DEEPLINK;
    if (!strcmp(s, "channel")) return ROW_CHANNEL_CLIPS;
    if (!strcmp(s, "continue")) return ROW_CONTINUE;
    return ROW_NONE;
}

REGISTER_TD("vod_play", td_vod_play);
int td_vod_play(const char *td_args_)
{
    char buf[256], *argv[4];
    int n = td_args(td_args_, argv, 4, buf, sizeof buf);
    int i = n > 0 ? atoi(argv[0]) : 0;
    if (td_list_pending || i < 0 || i >= td_list.n) { td_fail("vod_play: no item %d (list %d)", i, td_list.n); return 1; }
    RowType row = row_of(n > 1 ? argv[1] : "none");
    for (int k = 0; k < td_list.n; k++) td_list.v[k].row = row;
    Item it = td_list.v[i];
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &it;
    a.row = row;
    a.index = i;
    a.queue = it.kind == IT_CLIP ? &td_list : NULL;
    a.start_ms = n > 2 ? atol(argv[2]) : -1;
    if (player_is_open()) player_switch(&it, a.queue, i, a.start_ms);
    else nav_go(NAV_PLAYER, &a);
    return 0;
}

REGISTER_TD("vod_chapters", td_vod_chapters);
int td_vod_chapters(const char *td_args_)
{
    char buf[1024], *argv[16];
    int n = td_args(td_args_, argv, 16, buf, sizeof buf);
    pv.nch = 0;
    for (int i = 0; i < n && pv.nch < VOD_CHAPTERS_MAX; i++) {
        char *p = strchr(argv[i], ':');
        if (!p) continue;
        *p++ = 0;
        VodChapter *c = &pv.ch[pv.nch++];
        memset(c, 0, sizeof *c);
        snprintf(c->name, sizeof c->name, "%s", argv[i]);
        c->pos_ms = atol(p) * 1000L;
        char *q = strchr(p, ':');
        c->dur_ms = q ? atol(q + 1) * 1000L : 0;
        snprintf(c->image, sizeof c->image, "https://static-cdn.jtvnw.net/ttv-static/404_boxart-285x380.jpg");
    }
    app_dirty();
    return 0;
}

REGISTER_TD("vod_muted", td_vod_muted);
int td_vod_muted(const char *td_args_)
{
    char buf[512], *argv[16];
    int n = td_args(td_args_, argv, 16, buf, sizeof buf), k = 0;
    PlRange r[16];
    for (int i = 0; i < n; i++) {
        long a, b;
        if (sscanf(argv[i], "%ld:%ld", &a, &b) == 2) r[k++] = (PlRange){ a * 1000, b * 1000 };
    }
    muted_put(pv.vod_id, r, k);
    app_dirty();
    return 0;
}

REGISTER_TD("vod_is", td_vod_is);
int td_vod_is(const char *td_args_)
{
    char buf[512], *argv[3];
    int n = td_args(td_args_, argv, 3, buf, sizeof buf);
    if (n < 1) return 1;
    const char *w = argv[0], *v = n > 1 ? argv[1] : "";
    char got[200] = "";
    int ok;
    static const char *st[] = { "buffering", "playing", "paused", "ended", "error" };
    static const char *ov[] = { "none", "speed", "chapters" };
    if (!strcmp(w, "status")) snprintf(got, sizeof got, "%s", st[pv.status]);
    else if (!strcmp(w, "ov")) snprintf(got, sizeof got, "%s", ov[pv.ov]);
    else if (!strcmp(w, "chapters")) snprintf(got, sizeof got, "%d", pv.nch);
    else if (!strcmp(w, "sugg")) snprintf(got, sizeof got, "%d", pv.sugg_state);
    else if (!strcmp(w, "queue")) snprintf(got, sizeof got, "%d", clipq_size());
    else if (!strcmp(w, "rate")) snprintf(got, sizeof got, "%.2f", pv.rate);
    else if (!strcmp(w, "title")) snprintf(got, sizeof got, "%d", pv.title_fade.to > 0.5f);
    else if (!strcmp(w, "src")) snprintf(got, sizeof got, "%d", pv.src_ready);
    else if (!strcmp(w, "live")) snprintf(got, sizeof got, "%d", pv.chan_live);
    else if (!strcmp(w, "clip") || !strcmp(w, "item")) snprintf(got, sizeof got, "%s", pv.cur.id);
    else if (!strcmp(w, "row")) snprintf(got, sizeof got, "%d", pv.row_focused);
    else if (!strcmp(w, "end")) snprintf(got, sizeof got, "%d", pv.end_at != 0);
    else if (!strcmp(w, "open")) snprintf(got, sizeof got, "%d", pv.open);
    else if (!strcmp(w, "hud")) snprintf(got, sizeof got, "%s", pv.hud_until ? pv.hud : "");
    else if (!strcmp(w, "pos")) snprintf(got, sizeof got, "%ld", pv_position() / 1000);
    else if (!strcmp(w, "muted")) { int m; pv_muted_parts(&m); snprintf(got, sizeof got, "%d", m); }
    else if (!strcmp(w, "muted_note")) snprintf(got, sizeof got, "%d", pv_muted_dbg());
    else if (!strcmp(w, "seeks")) snprintf(got, sizeof got, "%d", pv.seeks_sent);
    else if (!strcmp(w, "sb")) {
        static const char *sbs[] = { "idle", "loading", "ready", "none" };
        snprintf(got, sizeof got, "%s", sbs[pv_preview_state()]);
    }
    else if (!strcmp(w, "sheets")) snprintf(got, sizeof got, "%d", pv_preview_sheets());
    else if (!strcmp(w, "preview")) { float pw, ph; snprintf(got, sizeof got, "%d", pv_preview_size(&pw, &ph)); }
    else if (!strcmp(w, "left")) { if (!pv_left_text(pv.tl_pos, pv.tl_dur, got, sizeof got)) got[0] = 0; }
    else { td_fail("vod_is: unknown %s", w); return 1; }
    if (!strcmp(w, "hud") || !strcmp(w, "left")) ok = v[0] ? strstr(got, v) != NULL : !got[0];
    else if (!strcmp(w, "pos")) ok = labs(atol(got) - atol(v)) <= 2;
    else ok = !strcmp(got, v);
    td_metric("vod_pos_s", (double)(pv_position() / 1000));
    if (!ok) { td_fail("vod_is %s: got \"%s\", want \"%s\"", w, got, v); return 1; }
    return 0;
}

REGISTER_TD("vod_saved", td_vod_saved);
int td_vod_saved(const char *td_args_)
{
    char buf[128], *argv[2];
    if (td_args(td_args_, argv, 2, buf, sizeof buf) < 2) return 1;
    long got = progress_position_ms(atoll(argv[0])) / 1000, want = atol(argv[1]);
    if (labs(got - want) > 2) { td_fail("vod_saved %s: %ld s, want %ld", argv[0], got, want); return 1; }
    return 0;
}
