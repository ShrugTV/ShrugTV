/*
 * testdrive words of live rewind, instant replay and highlights (P34; PC build only; scripts in tests/drive/P34/):
 *   rw_selftest                         the pure rules of rw_rules.c and hl_rules.c against Android's (unit tests)
 *   rw_live <login> <user_id> [name]    opens the player on that live channel (alone, no zap row)
 *   rw_interval <ms>                    the lookup's minute (6 tries, one every <ms>; default 60000)
 *   rw_do <what> [arg]                  replay | live | step <+1/-1> | chapter <+1/-1> | enter <timeline s> (a seek
 *                                       when in the recording already) | chapters (the live Chapters button) |
 *                                       exit | lookup (the deferred first try now) | pause_pos <timeline s> (moves
 *                                       the noted point of a pause on live)
 *   rw_is <what> <value>                found (video id, 0 none), lookups (count), live, archive, loading, replay,
 *                                       sw (none/archive/live), row (timeline row focused), nch, panel (the live
 *                                       Chapters overlay open, 0/1), hud (substring,
 *                                       "" = none), pos / dur (timeline seconds, +-3 or +- a third
 *                                       argument), item (id or login), kind (stream/vod/clip), paused (the
 *                                       pipeline, 0/1), pause_set (a paused live point noted), offered (pause on
 *                                       live offered), behind (dur - pos, seconds, near), resumes ("<in the live stream>/<into the recording>")
 *   hl_open                             the Highlights button's action
 *   hl_is <what> <value>                state (closed/loading/list/empty/error), count, focus, from (0/1),
 *                                       requests (Helix calls so far)
 * Metrics: rewind_found, rewind_lookups, rewind_to_archive_ms, rewind_to_live_ms, rewind_replay_done,
 * rewind_resumes_live, rewind_resumes_archive.
 */
#include "rw_int.h"

#include "hl_int.h"
#include "pv_ext.h"

#include "clock.h"
#include "media.h"
#include "reg.h"
#include "scr.h"
#include "sj.h"
#include "strings_ids.h"
#include "testdrive.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- selftest ---- */

static int fails;

static void check_i(const char *what, long long got, long long want)
{
    if (got == want) return;
    fails++;
    td_log("rw_selftest: %s = %lld, want %lld", what, got, want);
}

static void check_s(const char *what, const char *got, const char *want)
{
    if (!strcmp(got, want)) return;
    fails++;
    td_log("rw_selftest: %s = \"%s\", want \"%s\"", what, got, want);
}

static void test_match(void)
{
    RwCandidate c[3];
    memset(c, 0, sizeof c);
    c[0].video_id = 1; snprintf(c[0].stream_id, sizeof c[0].stream_id, "s1"); c[0].created_ms = 1000000;
    c[1].video_id = 2; snprintf(c[1].stream_id, sizeof c[1].stream_id, "s2"); c[1].created_ms = 5000000;
    c[2].video_id = 3; c[2].created_ms = 5100000;
    check_i("match by stream id", rw_match("s2", 0, c, 3), 1);
    check_i("stream id wins over time", rw_match("s1", 5050000, c, 3), 0);
    check_i("closest in time", rw_match("x", 5080000, c, 3), 2);
    check_i("equal distance: first", rw_match("", 5050000, c, 3), 1);
    check_i("outside 3 min", rw_match("x", 5100000 + 180001, c, 3), -1);
    check_i("exactly 3 min", rw_match("x", 5100000 + 180000, c, 3), 2);
    check_i("no start", rw_match("x", 0, c, 3), -1);
    c[2].created_ms = 0;
    check_i("no created_at skipped", rw_match("", 5100000, c, 3), 1);
}

static void test_timeline(void)
{
    long p, d;
    rw_live_timeline(10000000, 4000000, 5000, &p, &d);
    check_i("dur", d, 6000000);
    check_i("pos", p, 5995000);
    rw_live_timeline(10000000, 4000000, -1, &p, &d);
    check_i("unknown offset", p, 6000000);
    rw_live_timeline(1000, 4000, 0, &p, &d);
    check_i("start in the future", d, 0);
    rw_live_timeline(10000, 4000, 99999, &p, &d);
    check_i("offset past the start", p, 0);
    check_i("window", rw_window_position(32000, 14000), 18000);
    check_i("window unknown", rw_window_position(32000, -1), 0);
    check_i("window clamp", rw_window_position(32000, 40000), 0);
}

static void test_plans(void)
{
    /* live: 2 h in, window position 30 s */
    RwPlan p = rw_plan_from_live(10000, 7200000, 7200000, 30000);
    check_i("forward stays", p.kind, RWP_IN_WINDOW);
    check_i("forward delta", p.delta_ms, 10000);
    p = rw_plan_from_live(-20000, 7200000, 7200000, 30000);
    check_i("back inside window", p.kind, RWP_IN_WINDOW);
    p = rw_plan_from_live(-28000, 7200000, 7200000, 30000);
    check_i("back to the margin", p.kind, RWP_IN_WINDOW);
    p = rw_plan_from_live(-29000, 7200000, 7200000, 30000);
    check_i("guard: kind", p.kind, RWP_IN_WINDOW);
    check_i("guard: as far as the window", p.delta_ms, -28000);
    p = rw_plan_from_live(-60000, 7200000, 7200000, 30000);
    check_i("into archive", p.kind, RWP_INTO_ARCHIVE);
    check_i("into archive target", p.target_ms, 7140000);
    p = rw_plan_from_live(-9000000, 7200000, 7200000, 30000);
    check_i("into archive clamp 0", p.target_ms, 0);
    /* no live window (TV bridge stream): straight into the recording, at most up to its safe end (#472) */
    p = rw_plan_from_live(-10000, 7200000, 7200000, 0);
    check_i("window unknown: into archive", p.kind, RWP_INTO_ARCHIVE);
    check_i("window unknown: safe end", p.target_ms, 7170000);
    p = rw_plan_from_live(-60000, 7200000, 7200000, 0);
    check_i("window unknown: far back", p.target_ms, 7140000);
    p = rw_plan_from_live(-10000, 20000, 20000, 0);
    check_i("window unknown, short recording: stays", p.kind, RWP_IN_WINDOW);
    check_i("window unknown, short recording: no move", p.delta_ms, 0);
    /* recording */
    p = rw_plan_in_archive(60000, 1000000, 7200000);
    check_i("archive seek", p.kind, RWP_IN_ARCHIVE);
    check_i("archive target", p.target_ms, 1060000);
    p = rw_plan_in_archive(60000, 7130000, 7200000);
    check_i("forward into the last 30 s", p.kind, RWP_BACK_TO_LIVE);
    p = rw_plan_in_archive(-10000, 7195000, 7200000);
    check_i("backwards near the end stays", p.kind, RWP_IN_ARCHIVE);
    check_i("backwards target", p.target_ms, 7185000);
    p = rw_plan_in_archive(-99999999, 50000, 7200000);
    check_i("archive clamp 0", p.target_ms, 0);
    p = rw_plan_in_archive(50000, 0, 0);
    check_i("no duration", p.kind, RWP_IN_ARCHIVE);
    check_i("no duration target", p.target_ms, 0);
    /* going on after a pause on live (#623): 2 h in, window 30 s */
    p = rw_plan_resume(7195000, 7200000, 30000);
    check_i("resume: short pause", p.kind, RWP_IN_WINDOW);
    check_i("resume: short pause, no move", p.delta_ms, 0);
    p = rw_plan_resume(7172000, 7200000, 30000);
    check_i("resume: at the window's margin", p.kind, RWP_IN_WINDOW);
    p = rw_plan_resume(7140000, 7200000, 30000);
    check_i("resume: past the window", p.kind, RWP_INTO_ARCHIVE);
    check_i("resume: at the paused point", p.target_ms, 7140000);
    p = rw_plan_resume(7150000, 7200000, 60000);
    check_i("resume: a longer window holds it", p.kind, RWP_IN_WINDOW);
    p = rw_plan_resume(7180000, 7200000, 0);
    check_i("resume: no window, near the edge", p.kind, RWP_IN_WINDOW);
    p = rw_plan_resume(7170000, 7200000, 0);
    check_i("resume: no window, 30 s back", p.kind, RWP_INTO_ARCHIVE);
    p = rw_plan_resume(-5, 7200000, 0);
    check_i("resume: clamp 0", p.target_ms, 0);
    p = rw_plan_resume(9000000, 7200000, 0);
    check_i("resume: ahead of the edge", p.kind, RWP_IN_WINDOW);
    check_i("leave at 14 s", rw_should_leave_archive(7186000, 7200000), 1);
    check_i("stay at 15 s", rw_should_leave_archive(7185000, 7200000), 0);
    check_i("no duration stays", rw_should_leave_archive(0, 0), 0);
}

static void test_replay(void)
{
    check_i("default", rw_replay_length_ms(0), 30000);
    check_i("45", rw_replay_length_ms(45), 45000);
    check_i("min", rw_replay_length_ms(1), 5000);
    check_i("max", rw_replay_length_ms(999), 120000);
    long played = 0;
    int done = 0;
    for (int i = 0; i < 4; i++) done = rw_replay_tick(&played, 1000, 250, i != 1);
    check_i("paused tick not counted", done, 0);
    check_i("played", played, 750);
    check_i("done", rw_replay_tick(&played, 1000, 250, 1), 1);
}

static void test_parsers(void)
{
    Sj *s = sj_parse("{\"data\":[{\"id\":\"4711\",\"user_id\":\"123\",\"started_at\":\"2026-12-01T10:00:00Z\"}]}");
    char uid[24], sid[32];
    int64_t st = 0;
    check_i("stream ok", rw_parse_stream(s, uid, sid, &st), 0);
    check_s("stream user", uid, "123");
    check_s("stream id", sid, "4711");
    check_i("stream start", st, parse_rfc3339_ms("2026-12-01T10:00:00Z"));
    sj_free(s);
    s = sj_parse("{\"data\":[]}");
    check_i("offline", rw_parse_stream(s, uid, sid, &st), -1);
    sj_free(s);
    s = sj_parse("{\"data\":[{\"id\":\"9\",\"stream_id\":null,\"created_at\":\"2026-12-01T10:01:00Z\"},"
                 "{\"id\":\"x\"},{\"id\":\"8\",\"stream_id\":\"4711\",\"created_at\":\"\"}]}");
    RwCandidate c[5];
    int n = rw_parse_videos(s, c, 5);
    check_i("videos", n, 2);
    check_s("null stream id", c[0].stream_id, "");
    check_i("created", c[0].created_ms, parse_rfc3339_ms("2026-12-01T10:01:00Z"));
    check_i("no created", c[1].created_ms, 0);
    sj_free(s);
}

static void test_highlights(void)
{
    int64_t now = parse_rfc3339_ms("2026-12-01T12:00:00.750Z");
    check_i("since start", hl_since_ms(1000123, now), 1000000);
    check_i("since fallback", hl_since_ms(0, now), parse_rfc3339_ms("2026-12-01T00:00:00Z"));
    char b[96];
    hl_cache_key("42", parse_rfc3339_ms("2026-12-01T10:00:00Z"), b, sizeof b);
    check_s("cache key", b, "42@2026-12-01T10:00:00Z");
    Item in[7];
    memset(in, 0, sizeof in);
    static const long long views[7] = { 5, 50, 0, 50, 7, 900, 1 };
    for (int i = 0; i < 7; i++) { snprintf(in[i].id, sizeof in[i].id, "c%d", i); in[i].views = views[i]; }
    in[5].id[0] = 0;                                 /* no slug: dropped */
    Item out[5];
    int n = hl_pick(in, 7, out, 5);
    check_i("pick count", n, 5);
    check_s("pick 1", out[0].id, "c1");
    check_s("pick 2 (stable)", out[1].id, "c3");
    check_s("pick 3", out[2].id, "c4");
    check_s("pick 5", out[4].id, "c6");
    check_i("into", hl_seconds_into(1065500, 1000000), 65);
    check_i("before start", hl_seconds_into(999000, 1000000), -1);
    check_i("no time", hl_seconds_into(0, 1000000), -1);
    hl_duration(245, b, sizeof b);
    check_s("duration m", b, "4:05");
    hl_duration(3723, b, sizeof b);
    check_s("duration h", b, "1:02:03");
    hl_duration(7, b, sizeof b);
    check_s("duration s", b, "0:07");
    Item c;
    memset(&c, 0, sizeof c);
    c.views = 1234;
    c.published_ms = 1000000 + 245000;
    hl_meta(&c, 1000000, b, sizeof b);
    char want[96];
    if (tr_lang() == LANG_EN) check_s("meta", b, "after 4:05  \xC2\xB7  1.2K views");
    hl_meta(&c, 0, b, sizeof b);
    TRF(want, sizeof want, S_clips_views, TA_S("1.2K"));
    if (tr_lang() == LANG_EN) check_s("meta without start", b, want);
}

REGISTER_TD("rw_selftest", td_rw_selftest);
int td_rw_selftest(const char *td_args_)
{
    (void)td_args_;
    fails = 0;
    test_match();
    test_timeline();
    test_plans();
    test_replay();
    test_parsers();
    test_highlights();
    td_log("rw_selftest: %d failure(s)", fails);
    if (fails) td_fail("rw_selftest: %d failure(s)", fails);
    return 0;
}

/* ---- driving ---- */

REGISTER_TD("rw_live", td_rw_live);
int td_rw_live(const char *td_args_)
{
    char buf[256], *argv[3];
    int n = td_args(td_args_, argv, 3, buf, sizeof buf);
    if (n < 2) { td_fail("rw_live <login> <user_id> [name]"); return 1; }
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    it.offset_s = -1;
    it.progress_pct = -1;
    snprintf(it.login, sizeof it.login, "%s", argv[0]);
    snprintf(it.user_id, sizeof it.user_id, "%s", argv[1]);
    snprintf(it.name, sizeof it.name, "%s", n > 2 ? argv[2] : argv[0]);
    ItemList one = { &it, 1, 1, "", 0 };
    if (player_is_open()) { player_switch(&it, &one, 0, -1); return 0; }
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &it;
    a.queue = &one;
    a.index = 0;
    a.start_ms = -1;
    nav_go(NAV_PLAYER, &a);
    return 0;
}

REGISTER_TD("rw_interval", td_rw_interval);
int td_rw_interval(const char *td_args_)
{
    int v = atoi(td_args_ ? td_args_ : "");
    rw_lookup_interval_ms = v > 0 ? v : RW_LOOKUP_INTERVAL_MS;
    return 0;
}

REGISTER_TD("rw_do", td_rw_do);
int td_rw_do(const char *td_args_)
{
    char buf[128], *argv[2];
    int n = td_args(td_args_, argv, 2, buf, sizeof buf);
    if (n < 1) return 1;
    const char *w = argv[0];
    int v = n > 1 ? atoi(argv[1]) : 0;
    if (!strcmp(w, "replay")) rw_replay();
    else if (!strcmp(w, "live")) rw_jump_to_live();
    else if (!strcmp(w, "step")) rw_seek_step(v >= 0 ? 1 : -1);
    else if (!strcmp(w, "chapter")) rw_jump_chapter(v >= 0 ? 1 : -1);
    else if (!strcmp(w, "enter")) {
        /* in the recording already: a plain seek there (the switch needs the live stream) */
        if (rw.in_archive && !rw.loading) media_seek((long)v * 1000L);
        else rw_enter_archive((long)v * 1000L);
    }
    else if (!strcmp(w, "chapters")) rw_chapters_open();
    else if (!strcmp(w, "exit")) rw_exit_archive();
    else if (!strcmp(w, "lookup")) rw_lookup_now();
    else if (!strcmp(w, "pause_pos")) {
        /* the noted point of a pause on live moved back: the replayed recording does not grow with the fake clock,
         * so a long pause's own point would lie past its end (#623) */
        if (!rw.pause_set) { td_fail("rw_do pause_pos: no pause on live noted"); return 1; }
        rw.pause_pos = (long)v * 1000L;
    }
    else { td_fail("rw_do: unknown %s", w); return 1; }
    app_dirty();
    return 0;
}

REGISTER_TD("rw_is", td_rw_is);
int td_rw_is(const char *td_args_)
{
    char buf[256], *argv[3];
    int n = td_args(td_args_, argv, 3, buf, sizeof buf);
    if (n < 1) return 1;
    const char *w = argv[0], *v = n > 1 ? argv[1] : "";
    static const char *sw[] = { "none", "archive", "live" };
    char got[200] = "";
    long pos, dur;
    rw_timeline(&pos, &dur);
    int near = 0;
    if (!strcmp(w, "found")) snprintf(got, sizeof got, "%lld", rw.found ? rw.arch.video_id : 0LL);
    else if (!strcmp(w, "lookups")) snprintf(got, sizeof got, "%d", rw.n_lookups);
    else if (!strcmp(w, "live")) snprintf(got, sizeof got, "%d", rw.live);
    else if (!strcmp(w, "archive")) snprintf(got, sizeof got, "%d", rw.in_archive);
    else if (!strcmp(w, "loading")) snprintf(got, sizeof got, "%d", rw.loading);
    else if (!strcmp(w, "replay")) snprintf(got, sizeof got, "%d", rw.replay);
    else if (!strcmp(w, "sw")) snprintf(got, sizeof got, "%s", sw[rw.sw]);
    else if (!strcmp(w, "row")) snprintf(got, sizeof got, "%d", rw.row_focused);
    else if (!strcmp(w, "nch")) snprintf(got, sizeof got, "%d", rw.nch);
    else if (!strcmp(w, "panel")) snprintf(got, sizeof got, "%d", pv_chapters_shown());
    else if (!strcmp(w, "hud")) snprintf(got, sizeof got, "%s", rw.hud_until ? rw.hud : "");
    else if (!strcmp(w, "behind")) { snprintf(got, sizeof got, "%ld", (dur - pos) / 1000); near = 1; }
    else if (!strcmp(w, "pos")) { snprintf(got, sizeof got, "%ld", pos / 1000); near = 1; }
    else if (!strcmp(w, "dur")) { snprintf(got, sizeof got, "%ld", dur / 1000); near = 1; }
    else if (!strcmp(w, "item")) snprintf(got, sizeof got, "%s", rw.cur.id[0] ? rw.cur.id : rw.cur.login);
    else if (!strcmp(w, "paused")) snprintf(got, sizeof got, "%d", media_state() == MEDIA_PAUSED);
    else if (!strcmp(w, "pause_set")) snprintf(got, sizeof got, "%d", rw.pause_set);
    else if (!strcmp(w, "offered")) snprintf(got, sizeof got, "%d", rw_pause_offered());
    else if (!strcmp(w, "resumes")) snprintf(got, sizeof got, "%d/%d", rw.n_resumes[0], rw.n_resumes[1]);
    else if (!strcmp(w, "kind")) snprintf(got, sizeof got, "%s", rw.cur.kind == IT_VOD ? "vod" : rw.cur.kind == IT_CLIP ? "clip" : "stream");
    else { td_fail("rw_is: unknown %s", w); return 1; }
    int ok;
    if (!strcmp(w, "hud")) ok = v[0] ? strstr(got, v) != NULL : !got[0];
    else if (near) ok = labs(atol(got) - atol(v)) <= (n > 2 ? atol(argv[2]) : 3);
    else ok = !strcmp(got, v);
    td_metric("rewind_pos_s", (double)(pos / 1000));
    if (!ok) { td_fail("rw_is %s: got \"%s\", want \"%s\"", w, got, v); return 1; }
    return 0;
}

REGISTER_TD("hl_open", td_hl_open);
int td_hl_open(const char *td_args_)
{
    (void)td_args_;
    hl__open();
    return 0;
}

REGISTER_TD("hl_is", td_hl_is);
int td_hl_is(const char *td_args_)
{
    char buf[128], *argv[2];
    int n = td_args(td_args_, argv, 2, buf, sizeof buf);
    if (n < 2) return 1;
    static const char *st[] = { "loading", "list", "empty", "error" };
    char got[64];
    int s = hl__state();
    if (!strcmp(argv[0], "state")) snprintf(got, sizeof got, "%s", s < 0 ? "closed" : st[s]);
    else if (!strcmp(argv[0], "count")) snprintf(got, sizeof got, "%d", hl__count());
    else if (!strcmp(argv[0], "focus")) snprintf(got, sizeof got, "%d", hl__focus());
    else if (!strcmp(argv[0], "from")) snprintf(got, sizeof got, "%d", hl__from_live());
    else if (!strcmp(argv[0], "requests")) snprintf(got, sizeof got, "%d", hl__requests());
    else { td_fail("hl_is: unknown %s", argv[0]); return 1; }
    if (strcmp(got, argv[1])) { td_fail("hl_is %s: got \"%s\", want \"%s\"", argv[0], got, argv[1]); return 1; }
    return 0;
}
