/* LINK: stats_calc.c tr.c strings_gen.c locale_gen.c syslang.c utf.c unicode_tables.c */
/* NEEDS-CONTRACT: store.h player.h tr.h app.h prefs.h */
/*
 * Unit test of P25: the recording (src/services/statstrack.c, WatchSessionTracker) with a fake clock, and the figures
 * of the statistics page (src/screens/stats/stats_calc.c: StatsPrefs.parse, StatsRange, WatchStats.compute, months,
 * dayParts, formatDuration). The cases are the Android unit tests WatchSessionTrackerTest, WatchStatsTest and
 * StatsPrefsTest (app/src/test/java/com/shrug/shrugtv/stats/), plus a timing check of a full year of sessions.
 */
#define SDL_MAIN_HANDLED
#include "stats_calc.h"
#include "store.h"
#include "tr.h"
#include "clock.h"
#include "utf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fixtures/P01/fakes.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); checks++; \
    if (strcmp(g_, w_)) { printf("FAIL line %d: \"%s\", expected \"%s\"\n", __LINE__, esc(g_), esc(w_)); failures++; } } while (0)

/* ---- kernel fakes statstrack.c needs ---- */
int app_listen(int ev, AppListener fn, void *ud) { (void)ev; (void)fn; (void)ud; return 1; }
AppTimer app_every(Uint32 period_ms, void (*fn)(void *ud), void *ud) { (void)period_ms; (void)fn; (void)ud; return 1; }
void app_timer_cancel(AppTimer t) { (void)t; }
int pref_bool(PrefId id) { (void)id; return 1; }
void stats_upsert(const WatchSession *w) { (void)w; }
void stats_checkpoint(const WatchSession *w) { (void)w; }
void livehist_add(const char *user_id) { (void)user_id; }
Uint32 now_ms(void) { return 0; }
int64_t wall_ms(void) { return 0; }
static int zone_offset_h;     /* +1 = Europe/Berlin in November */
void local_time(int64_t epoch_ms, struct tm *out)
{
    epoch_ms += (int64_t)zone_offset_h * 3600000;
    long long days = epoch_ms >= 0 ? epoch_ms / 86400000LL : -((-epoch_ms + 86399999LL) / 86400000LL);
    long long rem = epoch_ms - days * 86400000LL;
    int y, m, d;
    sc_civil_from_days(days, &y, &m, &d);
    memset(out, 0, sizeof *out);
    out->tm_year = y - 1900;
    out->tm_mon = m - 1;
    out->tm_mday = d;
    out->tm_hour = (int)(rem / 3600000);
    out->tm_min = (int)(rem / 60000 % 60);
}

/* ---- the tracker core of statstrack.c ---- */
typedef struct {
    long long (*elapsed_ms)(void);
    long long (*epoch_ms)(void);
    int (*enabled)(void);
    void (*save)(const WatchSession *w);
    void (*checkpoint)(const WatchSession *w);
    void (*local)(long long epoch_ms, struct tm *out);
    int (*hist_on)(void);
    void (*hist_add)(const char *channel_id);
} TrackerEnv;
void wst_set_env(const TrackerEnv *e);
void wst_start(const char *channel_id, const char *login, const char *channel_name, const char *category, int is_vod,
               int playing_now, int is_clip);
void wst_update_channel(const char *channel_id, const char *login, const char *channel_name, const char *category);
void wst_playing(int is_playing);
void wst_tick(void);
void wst_save(void);
void wst_stop(void);
void wst_item_changed(const Item *it, int playing_now);

static long long elapsed, epoch;
static int on;
static WatchSession saved[16];
static int n_saved, n_checkpoints;     /* how many of saved[] were checkpoints */
static int hist_on;
static char hist[256];                 /* the channels added to the live history, "7 8 " */

static long long f_elapsed(void) { return elapsed; }
static long long f_epoch(void) { return epoch; }
static int f_enabled(void) { return on; }
static void f_save(const WatchSession *w) { if (n_saved < 16) saved[n_saved++] = *w; }
static void f_checkpoint(const WatchSession *w) { n_checkpoints++; f_save(w); }
static void f_local(long long ms, struct tm *out) { local_time(ms, out); }
static int f_hist_on(void) { return hist_on; }
static void f_hist_add(const char *id) { size_t n = strlen(hist); snprintf(hist + n, sizeof hist - n, "%s ", id); }

static void reset(void)
{
    elapsed = 0;
    epoch = 1762200000000LL;      /* 2025-11-03 20:00 UTC */
    on = hist_on = 1;
    n_saved = 0;
    zone_offset_h = 0;
    wst_stop();
    n_saved = n_checkpoints = 0;
    hist[0] = 0;
    TrackerEnv e = { f_elapsed, f_epoch, f_enabled, f_save, f_checkpoint, f_local, f_hist_on, f_hist_add };
    wst_set_env(&e);
}
static void begin(int playing, int vod) { wst_start("7", "lirik", "LIRIK", "Just Chatting", vod, playing, 0); }
static void pass(long long sec) { elapsed += sec * 1000; epoch += sec * 1000; }

static Item link_item(const char *user_id, const char *login, const char *name, const char *game)
{
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    snprintf(it.user_id, sizeof it.user_id, "%s", user_id);
    snprintf(it.login, sizeof it.login, "%s", login);
    snprintf(it.name, sizeof it.name, "%s", name);
    snprintf(it.game, sizeof it.game, "%s", game);
    return it;
}

/* Items without an id (a link, the hub's watch, a channel by its id, a raid): the player's
 * announcement of the same channel fills it in, another channel is a session of its own. */
static void test_item_changed(void)
{
    Item a = link_item("", "bonjwa", "bonjwa", ""), a2 = link_item("41", "bonjwa", "Bonjwa", "Just Chatting");
    Item b = link_item("", "forsen", "forsen", ""), raid = link_item("99", "", "Raider", "");
    /* link, then its info: one session with name and category */
    reset(); wst_item_changed(&a, 1); pass(30); wst_item_changed(&a2, 1); pass(40); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].channel_name, "Bonjwa");
    CHECK_STR(saved[0].category, "Just Chatting");
    /* link A, then link B: two sessions, B's time does not count for A */
    reset(); wst_item_changed(&a, 1); pass(70); wst_item_changed(&b, 1); pass(80); wst_stop();
    CHECK(n_saved == 2);
    CHECK_STR(saved[0].channel_login, "bonjwa");
    CHECK(saved[0].played_sec == 70);
    CHECK_STR(saved[1].channel_login, "forsen");
    CHECK(saved[1].played_sec == 80);
    /* a raid after the link's info: a new session under the raid's channel, the link's keeps its name */
    reset(); wst_item_changed(&a, 1); wst_item_changed(&a2, 1); pass(65); wst_item_changed(&raid, 1); pass(90);
    wst_stop();
    CHECK(n_saved == 2);
    CHECK_STR(saved[0].channel_name, "Bonjwa");
    CHECK(saved[0].played_sec == 65);
    CHECK_STR(saved[1].channel_id, "99");
    CHECK_STR(saved[1].channel_name, "Raider");
    /* a raid before the link's info (the link knows no user id yet): also a new session */
    reset(); wst_item_changed(&a, 1); pass(65); wst_item_changed(&raid, 1); pass(60); wst_stop();
    CHECK(n_saved == 2);
    CHECK_STR(saved[0].channel_name, "bonjwa");
    CHECK_STR(saved[1].channel_name, "Raider");
    /* a channel by its id learns login and name: the same session */
    Item r2 = link_item("99", "raider", "Raider", "Chess");
    reset(); wst_item_changed(&raid, 1); pass(30); wst_item_changed(&r2, 1); pass(30); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].channel_login, "raider");
    CHECK_STR(saved[0].category, "Chess");
}

/* "Recently watched live" fills itself */
static void test_live_history(void)
{
    /* after a minute of playing, once a session, also when nothing but the end looks */
    reset(); begin(1, 0); pass(59); wst_tick();
    CHECK_STR(hist, "");
    pass(1); wst_tick();
    CHECK_STR(hist, "7 ");
    for (int i = 0; i < 5; i++) { pass(60); wst_tick(); }
    wst_save(); wst_stop();
    CHECK_STR(hist, "7 ");
    reset(); begin(1, 0); pass(200); wst_stop();
    CHECK_STR(hist, "7 ");
    /* zapped through: not; paused: not; each channel that was watched: in the order watched */
    reset(); begin(1, 0); pass(30); wst_start("8", "zack", "Zack", "", 0, 1, 0); wst_playing(0); pass(300); wst_tick();
    wst_start("9", "a", "A", "", 0, 1, 0); pass(70); wst_start("7", "lirik", "LIRIK", "", 0, 1, 0); pass(80); wst_stop();
    CHECK_STR(hist, "9 7 ");
    /* recordings and clips are not live */
    reset(); begin(1, 1); pass(600); wst_tick(); wst_start("7", "lirik", "LIRIK", "", 1, 1, 1); pass(600); wst_stop();
    CHECK_STR(hist, "");
    /* opened by link: as soon as the channel is known */
    reset(); wst_start("", "bonjwa", "bonjwa", "", 0, 1, 0); pass(90); wst_tick();
    CHECK_STR(hist, "");
    wst_update_channel("41", "bonjwa", "Bonjwa", ""); pass(60); wst_tick(); wst_stop();
    CHECK_STR(hist, "41 ");
    /* its own switch: without the statistics it goes on and nothing else is written; off, only the statistics are */
    reset(); on = 0; begin(1, 0); pass(90); wst_tick(); wst_stop();
    CHECK_STR(hist, "7 ");
    CHECK(n_saved == 0);
    reset(); hist_on = 0; begin(1, 0); pass(90); wst_tick(); wst_stop();
    CHECK_STR(hist, "");
    CHECK(n_saved == 2);
    /* statistics switched on in the middle of a session: what came before stays unrecorded */
    reset(); on = 0; begin(1, 0); pass(600); on = 1; pass(60); wst_tick(); wst_stop();
    CHECK(n_saved == 0);
    /* both off: no session at all */
    reset(); on = hist_on = 0; begin(1, 0); pass(600); hist_on = 1; wst_tick(); wst_stop();
    CHECK_STR(hist, "");
}

static void test_tracker(void)
{
    /* played time counts while playing, not while paused or buffering */
    reset(); begin(1, 0); pass(100); wst_playing(0); pass(500); wst_playing(1); pass(50); wst_stop();
    CHECK(n_saved == 1 && saved[0].played_sec == 150);
    /* a clip counts after five seconds and is marked */
    reset(); wst_start("7", "lirik", "LIRIK", "", 1, 1, 1); pass(4); wst_stop();
    CHECK(n_saved == 0);
    wst_start("7", "lirik", "LIRIK", "", 1, 1, 1); pass(23); wst_stop();
    CHECK(n_saved == 1 && saved[0].played_sec == 23 && saved[0].is_clip && saved[0].is_vod);
    /* a channel that becomes known later is filled in, a known one stays */
    reset(); wst_start("0", "", "", "", 1, 1, 1); pass(10);
    wst_update_channel("22", "forsen", "forsen", ""); wst_update_channel("99", "other", "Other", "Chess"); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].channel_id, "22");
    CHECK_STR(saved[0].channel_name, "forsen");
    CHECK_STR(saved[0].category, "");
    /* a stream opened by link (name = login, no category) learns its display name and category;
     * a known display name and category stay */
    reset(); wst_start("", "bonjwa", "bonjwa", "", 0, 1, 0); pass(30);
    wst_update_channel("41", "bonjwa", "Bonjwa", "Just Chatting"); pass(40); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].channel_id, "41");
    CHECK_STR(saved[0].channel_login, "bonjwa");
    CHECK_STR(saved[0].channel_name, "Bonjwa");
    CHECK_STR(saved[0].category, "Just Chatting");
    reset(); wst_start("8", "zack", "Zackary", "Chess", 0, 1, 0); wst_update_channel("8", "ZACK", "Zack", "Art");
    pass(60); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].channel_name, "Zackary");
    CHECK_STR(saved[0].category, "Chess");
    /* another channel id never renames the session */
    reset(); wst_start("41", "", "Forsen", "", 0, 1, 0); wst_update_channel("99", "", "Raider", "Chess");
    pass(60); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].channel_id, "41");
    CHECK_STR(saved[0].channel_name, "Forsen");
    CHECK_STR(saved[0].category, "");
    test_item_changed();
    test_live_history();
    /* a session under a minute is dropped, one of exactly a minute counts */
    reset(); begin(1, 0); pass(59); wst_stop();
    CHECK(n_saved == 0);
    reset(); begin(1, 0); pass(60); wst_stop();
    CHECK(n_saved == 1 && saved[0].played_sec == 60);
    /* a session that never played is not written */
    reset(); begin(0, 0); pass(600); wst_stop();
    CHECK(n_saved == 0);
    /* a checkpoint writes the running session and the end replaces the same row */
    reset(); begin(1, 0); pass(90); wst_tick(); pass(60); wst_stop();
    CHECK(n_saved == 2 && saved[0].id == saved[1].id && saved[0].played_sec == 90 && saved[1].played_sec == 150);
    CHECK(n_checkpoints == 1);
    /* the timer and the player's checkpoints write once a minute together, and never in a pause */
    reset(); begin(1, 0);
    for (int i = 0; i < 10; i++) { pass(20); wst_tick(); pass(40); wst_tick(); }
    CHECK(n_checkpoints == 10 && saved[0].played_sec == 60 && saved[9].played_sec == 600);
    wst_playing(0); pass(3600); wst_tick(); wst_tick();
    CHECK(n_checkpoints == 10);
    /* to the background: the statistics themselves, and the session runs on */
    wst_save();
    CHECK(n_checkpoints == 10 && n_saved == 11 && saved[10].played_sec == 600);
    wst_playing(1); pass(60); wst_stop();
    CHECK(n_saved == 12 && saved[11].played_sec == 660 && saved[11].id == saved[0].id);
    /* a checkpoint before a minute writes nothing */
    reset(); begin(1, 0); pass(30); wst_tick();
    CHECK(n_saved == 0);
    /* starting the next channel ends the first */
    reset(); begin(1, 0); pass(120); wst_start("8", "zack", "Zack", "Chess", 1, 1, 0); pass(200); wst_stop();
    CHECK(n_saved == 2 && saved[0].played_sec == 120 && saved[1].played_sec == 200);
    CHECK(n_saved == 2 && !saved[0].is_vod && saved[1].is_vod);
    /* nothing is recorded while the switch is off */
    reset(); on = 0; begin(1, 0); pass(600); wst_tick(); wst_stop();
    CHECK(n_saved == 0);
    /* day and hour are the local ones of the start: 20:00 UTC on 2025-11-03 is 21:00 in Berlin */
    reset(); zone_offset_h = 1; wst_start("7", "lirik", "LIRIK", "", 0, 1, 0); pass(120); wst_stop();
    CHECK(n_saved == 1);
    CHECK_STR(saved[0].day, "2025-11-03");
    CHECK(saved[0].hour == 21);
    CHECK(saved[0].id == 1762200000000LL);
    zone_offset_h = 0;
}

/* ---- figures (WatchStatsTest, today = 2026-11-04) ---- */

static long long next_id;
static WatchSession rows[64];
static int nrows;

static long long D(const char *s) { long long d = -1; sc_parse_day(s, &d); return d; }
static long long TODAY(void) { return D("2026-11-04"); }

static void add(const char *day, long long sec, int ch, const char *name, const char *cat, int vod, int hour, int clip)
{
    WatchSession *w = &rows[nrows++];
    memset(w, 0, sizeof *w);
    w->id = ++next_id;
    snprintf(w->channel_id, sizeof w->channel_id, "%d", ch);
    char lower[64];
    utf8_casefold(name, lower, sizeof lower);
    snprintf(w->channel_login, sizeof w->channel_login, "%s", lower);
    snprintf(w->channel_name, sizeof w->channel_name, "%s", name);
    snprintf(w->category, sizeof w->category, "%s", cat);
    w->is_vod = vod;
    w->is_clip = clip;
    w->played_sec = sec;
    snprintf(w->day, sizeof w->day, "%s", day);
    w->hour = hour;
}
static void s_(const char *day, long long sec) { add(day, sec, 1, "A", "Chess", 0, 20, 0); }
static void clip(const char *day, long long sec, int ch, const char *name) { add(day, sec, ch, name, "", 1, 20, 1); }

static PeriodStats P;

static void compute(StatsPeriodKind k, int y, int m, long long oldest)
{
    StatsRange r = stats_range_of(k, y, m);
    if (oldest == -2) {          /* rows.minOfOrNull { it.day } */
        oldest = -1;
        for (int i = 0; i < nrows; i++) { long long d = D(rows[i].day); if (oldest < 0 || d < oldest) oldest = d; }
    }
    CHECK(stats_compute(rows, nrows, &r, TODAY(), oldest, 5, 0, &P) == 0);
}
#define WEEK() compute(SP_WEEK, 0, 0, -2)
static void clear(void) { nrows = 0; }

static void test_compute(void)
{
    /* a session saved without channel ID joins the channel of the same login */
    clear();
    add("2026-11-02", 3360, 42, "ohnePixel", "CS2", 0, 20, 0);
    add("2026-11-03", 1200, 0, "OhnePixel", "CS2", 0, 20, 0);
    snprintf(rows[1].channel_name, sizeof rows[1].channel_name, "%s", "");
    snprintf(rows[1].channel_login, sizeof rows[1].channel_login, "%s", "OhnePixel");
    add("2026-11-03", 600, 0, "Nobody", "Chess", 0, 21, 0);
    clip("2026-11-03", 30, 0, "ohnePixel");
    WEEK();
    CHECK(P.n_channels == 2);
    CHECK_STR(P.top_channels[0].name, "ohnePixel");
    CHECK(P.top_channels[0].seconds == 3360 + 1200 + 30 && P.top_channels[0].sessions == 3);
    CHECK_STR(P.top_channels[1].name, "Nobody");
    CHECK(P.n_clip_channels == 1 && P.top_clip_channels[0].seconds == 30);
    CHECK_STR(P.top_clip_channels[0].name, "ohnePixel");

    /* clips are counted on their own and are no recordings */
    clear();
    add("2026-11-02", 3600, 1, "A", "Chess", 1, 20, 0);
    clip("2026-11-02", 30, 1, "A"); clip("2026-11-03", 20, 1, "A"); clip("2026-11-03", 40, 2, "B");
    s_("2026-11-03", 1800);
    WEEK();
    CHECK(P.clip_count == 3 && P.clip_sec == 90 && stats_clip_average(&P) == 30);
    CHECK(P.vod_sec == 3600 && P.live_sec == 1800 && P.total_sec == 3600 + 90 + 1800);
    CHECK(P.n_clip_channels == 2 && P.top_clip_channels[0].sessions == 2);
    CHECK_STR(P.top_clip_channels[0].name, "A");
    CHECK_STR(P.top_clip_channels[1].name, "B");

    /* week grid per weekday and hour, clips per hour on their own (2026-11-02 Monday, 11-04 Wednesday) */
    clear();
    add("2026-11-02", 600, 1, "A", "Chess", 0, 20, 0);
    add("2026-11-04", 300, 1, "A", "Chess", 0, 20, 0);
    clip("2026-11-04", 30, 1, "A");
    WEEK();
    CHECK(P.sec_per_weekday_hour[0][20] == 600 && P.sec_per_weekday_hour[2][20] == 330);
    CHECK(P.clip_sec_per_hour[20] == 30 && P.period_days == 7);
    compute(SP_DAYS_30, 0, 0, -2);
    CHECK(P.period_days == 30);

    /* no clips, no average */
    clear(); s_("2026-11-02", 600); WEEK();
    CHECK(P.clip_count == 0 && stats_clip_average(&P) == 0 && P.n_clip_channels == 0);

    /* week covers seven days up to and including today */
    StatsRange wk = stats_range_of(SP_WEEK, 0, 0);
    long long f, t;
    stats_bounds(&wk, TODAY(), &f, &t);
    CHECK(f == D("2026-10-29") && t == TODAY());
    clear(); s_("2026-10-28", 3600); s_("2026-10-29", 3600); s_("2026-11-04", 3600); s_("2026-11-05", 3600);
    WEEK();
    CHECK(P.total_sec == 7200);

    /* one bar per day, one per month for a year, and the busiest one */
    clear(); s_("2026-10-30", 1800); s_("2026-11-02", 7200); s_("2026-11-02", 600); s_("2026-05-12", 3600);
    WEEK();
    CHECK(!P.bucket_month && P.n_buckets == 7 && P.buckets[6].start == TODAY());
    int b = stats_busiest(&P);
    CHECK(b >= 0 && P.buckets[b].start == D("2026-11-02") && P.buckets[b].seconds == 7800);
    compute(SP_DAYS_30, 0, 0, -2);
    CHECK(P.n_buckets == 30);
    compute(SP_MONTH, 2026, 11, -2);
    CHECK(P.n_buckets == 30);
    compute(SP_YEAR, 0, 0, -2);
    CHECK(P.bucket_month && P.n_buckets == 13);
    for (int i = 0; i < P.n_buckets; i++) {
        if (P.buckets[i].start == D("2026-05-01")) CHECK(P.buckets[i].seconds == 3600);
        if (P.buckets[i].start == D("2026-11-01")) CHECK(P.buckets[i].seconds == 7800);
        if (P.buckets[i].start == D("2026-10-01")) CHECK(P.buckets[i].seconds == 1800);
    }
    clear(); WEEK();
    CHECK(stats_busiest(&P) < 0);

    /* thirty days and a year reach back thirty and 365 days; the previous period sits right before */
    StatsRange d30 = stats_range_of(SP_DAYS_30, 0, 0), yr = stats_range_of(SP_YEAR, 0, 0);
    stats_bounds(&d30, TODAY(), &f, &t); CHECK(f == D("2026-10-06"));
    stats_bounds(&yr, TODAY(), &f, &t); CHECK(f == D("2025-11-05"));
    stats_previous(&wk, TODAY(), &f, &t); CHECK(f == D("2026-10-22") && t == D("2026-10-28"));
    stats_previous(&d30, TODAY(), &f, &t); CHECK(f == D("2026-09-06") && t == D("2026-10-05"));
    /* a calendar month, also February of a leap year */
    StatsRange feb = stats_range_of(SP_MONTH, 2028, 2);
    stats_bounds(&feb, TODAY(), &f, &t); CHECK(f == D("2028-02-01") && t == D("2028-02-29"));
    stats_previous(&feb, TODAY(), &f, &t); CHECK(f == D("2028-01-01") && t == D("2028-01-31"));
    StatsRange jan = stats_range_of(SP_MONTH, 2027, 1);
    stats_previous(&jan, TODAY(), &f, &t); CHECK(f == D("2026-12-01") && t == D("2026-12-31"));
    /* month borders include the first and the last day */
    clear(); s_("2026-09-30", 100); s_("2026-10-01", 200); s_("2026-10-31", 400); s_("2026-11-01", 800);
    compute(SP_MONTH, 2026, 10, -2);
    CHECK(P.total_sec == 600);

    /* days, sessions, longest and the live share add up */
    clear(); s_("2026-11-01", 3600); add("2026-11-01", 1800, 1, "A", "Chess", 1, 20, 0); s_("2026-11-03", 7200);
    WEEK();
    CHECK(P.total_sec == 12600 && P.days_watched == 2 && P.sessions == 3 && P.longest_sec == 7200);
    CHECK(P.live_sec == 10800 && P.vod_sec == 1800);

    /* top channels summed by channel, sorted, cut at five */
    clear();
    for (int i = 1; i <= 7; i++) { char n[8]; snprintf(n, sizeof n, "C%d", i); add("2026-11-02", i * 100, i, n, "Chess", 0, 20, 0); }
    add("2026-11-03", 1000, 7, "C7", "Chess", 0, 20, 0);
    WEEK();
    CHECK(P.n_channels == 5 && P.top_channels[0].seconds == 1700 && P.top_channels[0].sessions == 2);
    CHECK_STR(P.top_channels[0].name, "C7");
    CHECK_STR(P.top_channels[1].name, "C6");

    /* the length of the top list and what it is sorted by */
    clear();
    add("2026-11-02", 5000, 1, "Long", "Chess", 0, 20, 0);
    add("2026-11-03", 100, 2, "Often", "Chess", 0, 20, 0);
    add("2026-11-04", 100, 2, "Often", "Chess", 0, 20, 0);
    add("2026-11-05", 100, 2, "Often", "Chess", 0, 20, 0);
    add("2026-11-02", 50, 3, "Rare", "Chess", 0, 20, 0);
    WEEK();
    CHECK(P.n_channels == 3);
    CHECK_STR(P.top_channels[0].name, "Long"); CHECK_STR(P.top_channels[1].name, "Often");
    CHECK_STR(P.top_channels[2].name, "Rare");
    StatsRange r = stats_range_of(SP_WEEK, 0, 0);
    CHECK(stats_compute(rows, nrows, &r, TODAY(), D("2026-11-02"), 5, 1, &P) == 0);
    CHECK_STR(P.top_channels[0].name, "Often"); CHECK_STR(P.top_channels[1].name, "Long");
    CHECK(stats_compute(rows, nrows, &r, TODAY(), D("2026-11-02"), 2, 0, &P) == 0);
    CHECK(P.n_channels == 2);

    /* the day parts add up six hours each */
    long long hours[24], parts[4];
    for (int i = 0; i < 24; i++) hours[i] = 10;
    hours[3] = 100; hours[8] = 200; hours[13] = 300; hours[22] = 400;
    stats_day_parts(hours, parts);
    CHECK(parts[0] == 150 && parts[1] == 250 && parts[2] == 350 && parts[3] == 450);

    /* a channel without id is grouped by login and a blank category is left out */
    clear(); add("2026-11-02", 100, 0, "Zed", "", 0, 20, 0); add("2026-11-03", 200, 0, "Zed", "", 0, 20, 0);
    WEEK();
    CHECK(P.n_channels == 1 && P.top_channels[0].seconds == 300 && P.top_channels[0].sessions == 2 && P.n_categories == 0);

    /* hours of the day */
    clear();
    add("2026-11-02", 600, 1, "A", "Chess", 0, 20, 0); add("2026-11-03", 900, 1, "A", "Chess", 0, 20, 0);
    add("2026-11-03", 100, 1, "A", "Chess", 0, 7, 0);
    WEEK();
    CHECK(P.sec_per_hour[20] == 1500 && stats_peak_hour(&P) == 20);

    /* the comparison is only offered with data before the period */
    clear(); s_("2026-11-02", 3600); WEEK();
    CHECK(P.previous_total_sec == -1);
    s_("2026-10-25", 1800); WEEK();
    CHECK(P.previous_total_sec == 1800);

    /* an empty period is empty and has no peak hour */
    clear(); WEEK();
    CHECK(P.sessions == 0 && stats_peak_hour(&P) < 0 && P.total_sec == 0);

    /* the month picker runs from the oldest month with data to now */
    int months[64];
    int n = stats_months(D("2026-08-17"), TODAY(), months, 64);
    CHECK(n == 4 && months[0] == 2026 * 12 + 7 && months[3] == 2026 * 12 + 10);
    n = stats_months(-1, TODAY(), months, 64);
    CHECK(n == 1 && months[0] == 2026 * 12 + 10);
    CHECK(stats_months(D("2024-01-01"), TODAY(), months, 64) > 0);

    /* a day that does not parse fails the load (Android: LocalDate.parse throws -> error card) */
    clear(); s_("2026-11-02", 100); snprintf(rows[0].day, sizeof rows[0].day, "2026-13-01");
    CHECK(stats_compute(rows, nrows, &r, TODAY(), -1, 5, 0, &P) == -1);
}

/* a year of sessions, eight a day: what a period switch costs on the main thread */
static void test_speed(void)
{
    static WatchSession big[365 * 8];
    int n = 0;
    for (int d = 0; d < 365; d++)
        for (int k = 0; k < 8; k++) {
            WatchSession *w = &big[n++];
            memset(w, 0, sizeof *w);
            w->id = 1700000000000LL + n;
            snprintf(w->channel_id, sizeof w->channel_id, "%d", 1 + (n * 7) % 40);
            snprintf(w->channel_login, sizeof w->channel_login, "chan%d", 1 + (n * 7) % 40);
            snprintf(w->channel_name, sizeof w->channel_name, "Chan%d", 1 + (n * 7) % 40);
            snprintf(w->category, sizeof w->category, "Game %d", n % 25);
            w->is_vod = k == 3;
            w->is_clip = k == 5;
            w->played_sec = 60 + n % 3000;
            sc_format_day(TODAY() - d, w->day);
            w->hour = (k * 3) % 24;
        }
    StatsRange yr = stats_range_of(SP_YEAR, 0, 0);
    clock_t c0 = clock();
    for (int i = 0; i < 10; i++) CHECK(stats_compute(big, n, &yr, TODAY(), TODAY() - 364, 10, 0, &P) == 0);
    double ms = (double)(clock() - c0) * 1000.0 / CLOCKS_PER_SEC / 10;
    printf("compute of %d sessions (a year): %.2f ms\n", n, ms);
    CHECK(P.sessions == n && P.n_channels == 10);
    CHECK(ms < 20);
}

/* ---- settings and durations (StatsPrefsTest) ---- */

static const char *kv[32][2];
static int nkv;
static const char *s_get(const char *key, void *ud)
{
    (void)ud;
    for (int i = 0; i < nkv; i++) if (!strcmp(kv[i][0], key)) return kv[i][1];
    return NULL;
}
static int b_get(const char *key, int def, void *ud)
{
    (void)ud;
    for (int i = 0; i < nkv; i++) if (!strcmp(kv[i][0], key)) return !strcmp(kv[i][1], "true");
    return def;
}
static void set(const char *k, const char *v) { kv[nkv][0] = k; kv[nkv][1] = v; nkv++; }

static void test_prefs(void)
{
    StatsPrefs p;
    nkv = 0;
    stats_prefs_parse(&p, s_get, b_get, NULL);
    CHECK(p.period == SP_WEEK && p.top_count == 5 && p.show_live && p.compare && p.show_clips && p.style == SS_TILES);
    CHECK(p.time_format == TF_HOURS_MINUTES && !p.rank_sessions && !p.activity_line && p.highlight_busiest);
    set("pref_stats_default_period", "year"); set("pref_stats_time_format", "decimal");
    set("pref_stats_top_count", "8"); set("pref_stats_rank_by", "sessions"); set("pref_stats_activity_style", "line");
    set("pref_stats_hours_style", "dayparts"); set("pref_stats_live_style", "bar");
    set("pref_stats_show_hours", "false"); set("pref_stats_compare", "false"); set("pref_stats_highlight_busiest", "false");
    stats_prefs_parse(&p, s_get, b_get, NULL);
    CHECK(p.period == SP_YEAR && p.time_format == TF_DECIMAL && p.top_count == 8 && p.rank_sessions);
    CHECK(p.activity_line && p.hours_parts && p.live_bar && !p.show_hours && !p.compare && !p.highlight_busiest);
    nkv = 0;
    set("pref_stats_default_period", "decade"); set("pref_stats_top_count", "7"); set("pref_stats_rank_by", "x");
    stats_prefs_parse(&p, s_get, b_get, NULL);
    CHECK(p.period == SP_WEEK && p.top_count == 5 && !p.rank_sessions);
    nkv = 0;
    set("pref_stats_style", "arcade");
    stats_prefs_parse(&p, s_get, b_get, NULL);
    CHECK(p.style == SS_ARCADE);
    CHECK_STR(stats_style_value(SS_CLOCK), "clock");

    char buf[64];
    tr_set_lang(LANG_EN);
    stats_duration(95 * 60, TF_HOURS_MINUTES, buf, sizeof buf); CHECK_STR(buf, "1 h 35 min");
    stats_duration(35 * 60, TF_HOURS_MINUTES, buf, sizeof buf); CHECK_STR(buf, "35 min");
    stats_duration(65 * 60, TF_HOURS_MINUTES, buf, sizeof buf); CHECK_STR(buf, "1 h 05 min");
    stats_duration(95 * 60, TF_COLON, buf, sizeof buf); CHECK_STR(buf, "1:35 h");
    stats_duration(35 * 60, TF_COLON, buf, sizeof buf); CHECK_STR(buf, "0:35 h");
    stats_duration(95 * 60, TF_DECIMAL, buf, sizeof buf); CHECK_STR(buf, "1.6 h");
    stats_duration(40, TF_DECIMAL, buf, sizeof buf); CHECK_STR(buf, "< 1 min");
    stats_short_duration(34, TF_HOURS_MINUTES, buf, sizeof buf); CHECK_STR(buf, "34 s");
    stats_short_duration(95 * 60, TF_COLON, buf, sizeof buf); CHECK_STR(buf, "1:35 h");
    tr_set_lang(LANG_DE);
    stats_duration(95 * 60, TF_DECIMAL, buf, sizeof buf); CHECK_STR(buf, "1,6 h");
    stats_duration(167 * 60 + 20, TF_HOURS_MINUTES, buf, sizeof buf); CHECK_STR(buf, "2 h 47 min");
    tr_set_lang(LANG_EN);
}

static void test_calendar(void)
{
    char d[11];
    CHECK(D("1970-01-01") == 0);
    sc_format_day(D("2026-11-30"), d);
    CHECK_STR(d, "2026-11-30");
    CHECK(sc_weekday(D("2026-11-30")) == 0);    /* a Monday */
    CHECK(sc_weekday(D("2026-11-29")) == 6);
    long long x;
    CHECK(!sc_parse_day("2026-02-29", &x) && sc_parse_day("2028-02-29", &x) && !sc_parse_day("2026-1-01", &x));
}

int main(void)
{
    test_tracker();
    test_compute();
    test_speed();
    test_prefs();
    test_calendar();
    printf("test_statstrack: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
