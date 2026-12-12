/* LINK: jw.c model.c */
/* NEEDS-CONTRACT: player.h scr.h tapi.h */
/*
 * Unit test of P31's start resume (src/services/startres.c): StartResumeTest and PlayerExitTest (PlayerRestore) of
 * the Android app (app/src/test/java/com/shrug/shrugtv/startup/StartResumeTest.kt, ui/tv/player/PlayerExitTest.kt),
 * the launch-parameter rule (a deep link is no launcher start), remember (live only, lower case, only with the
 * switch), and the start flow with fakes: the 15 min restore window, the last-channel lookup (live, offline, filtered)
 * and that the splash is closed before the player opens.
 * python tools/build.py test --pkg P31 --only test_startres */
#define SDL_MAIN_HANDLED
#include "livecard.h"

#include "app.h"
#include "events.h"
#include "filter.h"
#include "fsutil.h"
#include "jobs.h"
#include "log.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "sj.h"
#include "tapi.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); checks++; \
    if (strcmp(g_, w_)) { printf("FAIL line %d: \"%s\", expected \"%s\"\n", __LINE__, g_, w_); failures++; } } while (0)

void startres__reset(void);
void startres__claim(const char *params);
void startres__player_event(int pev, const Item *it);
void startres__foreground(int on);
int  startres__resumed(void);
int  startres__written(void);

/* ---- fakes ---- */
static int f_switch, f_last_set, f_player_open, f_navs, f_pops, f_closes, f_splash_up, f_filter_all;
static char f_last[64];
static int64_t f_wall = 1765000000000LL;
static char *f_file;                  /* player_restore.json */
static const char *f_answer;          /* helix streams answer, NULL = no answer */
static Item f_nav_item;
static RowType f_nav_row;

const char *app_launch_params(void) { return NULL; }
const char *app_data_dir(void) { return "data/"; }
int app_listen(int ev, AppListener fn, void *ud) { (void)ev; (void)fn; (void)ud; return 1; }
void app_post(void (*fn)(void *ud), void *ud) { fn(ud); }
int64_t wall_ms(void) { return f_wall; }
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

int pref_bool(PrefId id) { return id == PREF_pref_start_last_channel ? f_switch : 0; }
const char *pref_str(PrefId id) { (void)id; return f_last; }
void pref_str_copy(PrefId id, char *out, size_t n) { (void)id; snprintf(out, n, "%s", f_last); }
int pref_is_set(PrefId id) { (void)id; return f_last[0] != 0; }
void pref_set_str(PrefId id, const char *v) { (void)id; snprintf(f_last, sizeof f_last, "%s", v); f_last_set++; }

char *fs_join(char *out, size_t n, const char *dir, const char *name) { snprintf(out, n, "%s%s", dir, name); return out; }
char *fs_read_all(const char *path, size_t *n)
{
    (void)path;
    if (!f_file) return NULL;
    size_t l = strlen(f_file);
    char *c = malloc(l + 1);
    memcpy(c, f_file, l + 1);
    if (n) *n = l;
    return c;
}
int fs_remove(const char *path) { (void)path; free(f_file); f_file = NULL; return 0; }
int fs_write_atomic(const char *path, const void *data, size_t n)
{
    (void)path;
    free(f_file);
    f_file = malloc(n + 1);
    memcpy(f_file, data, n);
    f_file[n] = 0;
    return 0;
}
void io_submit(void (*fn)(void *ud), void *ud) { fn(ud); }
Job *jobs_submit(JobPrio p, unsigned group, const char *tag, JobRun run, JobDone done, void *ud)
{
    (void)p; (void)group; (void)tag;
    run(ud);
    done(ud, 0);
    return (Job *)1;
}

int tapi_helix(const TapiOpts *o, const char *path_query, Sj **root)
{
    (void)o;
    CHECK(!strncmp(path_query, "streams?user_login=", 19));
    if (!f_answer) { *root = NULL; return 0; }
    *root = sj_parse(f_answer);
    return 200;
}
int tapi_item_stream(Item *it, const Sj *s)
{
    it->kind = IT_STREAM;
    it->live = 1;
    snprintf(it->login, sizeof it->login, "%s", sj_str(s, "user_login"));
    snprintf(it->user_id, sizeof it->user_id, "%s", sj_str(s, "user_id"));
    snprintf(it->name, sizeof it->name, "%s", sj_str(s, "user_name"));
    return 0;
}
int tapi_items(ItemList *out, const Sj *arr, int (*parse)(Item *, const Sj *), RowType row)
{
    for (int i = 0; arr && i < sj_len(arr); i++) {
        Item *it = items_add(out);
        if (!it) return -1;
        parse(it, sj_at(arr, i));
        it->row = row;
    }
    return 0;
}
int filter_apply(ItemList *l) { int n = f_filter_all ? l->n : 0; if (f_filter_all) l->n = 0; return n; }

int player_is_open(void) { return f_player_open; }
static const ScreenDef splash_def_fake = { "splash" };
static Screen splash_scr;
const struct ScreenDef *reg_screen_by_name(const char *name) { return !strcmp(name, "splash") ? &splash_def_fake : NULL; }
Screen *nav_find(const ScreenDef *d) { return d == &splash_def_fake && f_splash_up ? &splash_scr : NULL; }
Screen *nav_top(void) { return f_splash_up ? &splash_scr : NULL; }
void nav_pop(void) { f_pops++; f_splash_up = 0; }
void nav_close(Screen *s) { (void)s; f_closes++; f_splash_up = 0; }
void nav_go(NavRoute r, const NavArg *a)
{
    CHECK(r == NAV_PLAYER);
    CHECK(f_splash_up == 0);
    f_navs++;
    f_nav_item = *a->item;
    f_nav_row = a->row;
    CHECK(a->start_ms == -1);
    CHECK(a->flags == 0);
}

static void reset(void)
{
    startres__reset();
    f_switch = f_last_set = f_player_open = f_navs = f_pops = f_closes = f_splash_up = f_filter_all = 0;
    f_last[0] = 0;
    free(f_file);
    f_file = NULL;
    f_answer = NULL;
    memset(&f_nav_item, 0, sizeof f_nav_item);
}

static Item stream(const char *login, const char *id)
{
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    it.live = 1;
    it.offset_s = it.progress_pct = -1;
    it.row = ROW_FOLLOWED_LIVE;
    snprintf(it.login, sizeof it.login, "%s", login);
    snprintf(it.user_id, sizeof it.user_id, "%s", id);
    snprintf(it.name, sizeof it.name, "%s", login);
    return it;
}

int main(void)
{
    char l[64];
    /* StartResumeTest.loginIsNormalisedAndChecked */
    CHECK(startres_valid_login("  PapaPlatte ", l, sizeof l)); CHECK_STR(l, "papaplatte");
    CHECK(startres_valid_login("a_b1", l, sizeof l)); CHECK_STR(l, "a_b1");
    CHECK(!startres_valid_login(NULL, l, sizeof l));
    CHECK(!startres_valid_login("", l, sizeof l));
    CHECK(!startres_valid_login("a&user_login=b", l, sizeof l)); CHECK_STR(l, "");
    CHECK(!startres_valid_login("xxxxxxxxxxxxxxxxxxxxxxxxxx", l, sizeof l));   /* 26 */
    CHECK(startres_valid_login("xxxxxxxxxxxxxxxxxxxxxxxxx", l, sizeof l));     /* 25 */
    CHECK(!startres_valid_login("caf\xc3\xa9", l, sizeof l));

    /* StartResumeTest.resumesOnlyOnAFreshLauncherStartWithTheSettingOn */
    CHECK(startres_should_resume(1, 0, 1, 1, "bonjwa"));
    CHECK(!startres_should_resume(0, 0, 1, 1, "bonjwa"));    /* setting off */
    CHECK(!startres_should_resume(1, 1, 1, 1, "bonjwa"));    /* already handled */
    CHECK(!startres_should_resume(1, 0, 0, 1, "bonjwa"));    /* recreated */
    CHECK(!startres_should_resume(1, 0, 1, 0, "bonjwa"));    /* deep link */
    CHECK(!startres_should_resume(1, 0, 1, 1, NULL));        /* nothing saved */
    CHECK(!startres_should_resume(1, 0, 1, 1, "a b"));       /* bad value */

    /* PlayerExitTest (PlayerRestore.resume) */
    long long left = 1700000000000LL;
    CHECK(startres_restore_ok(left, left + 60000));
    CHECK(startres_restore_ok(left, left + RESTORE_WINDOW_MS - 1));
    CHECK(!startres_restore_ok(left, left + RESTORE_WINDOW_MS));
    CHECK(!startres_restore_ok(left, left + 3 * 3600000LL));
    CHECK(!startres_restore_ok(0, left));
    CHECK(!startres_restore_ok(left, left - 5000));

    /* launch parameters: only a link target is a deep link */
    CHECK(startres_is_launcher_start(NULL));
    CHECK(startres_is_launcher_start(""));
    CHECK(startres_is_launcher_start("{}"));
    CHECK(startres_is_launcher_start("{\"displayAffinity\":0}"));
    CHECK(!startres_is_launcher_start("{\"target\":\"shrugtv://stream/abc\"}"));
    CHECK(!startres_is_launcher_start("{\"contentTarget\":\"shrugtv://vod/1\"}"));
    CHECK(!startres_is_launcher_start("shrugtv://stream/abc"));

    /* remember: live streams only, with the switch, lower case */
    reset();
    Item s = stream("Bonjwa", "42");
    startres_remember(&s);
    CHECK(f_last_set == 0);                                 /* switch off */
    f_switch = 1;
    startres_remember(&s);
    CHECK_STR(f_last, "bonjwa");
    CHECK(f_last_set == 1);
    startres_remember(&s);
    CHECK(f_last_set == 1);                                 /* unchanged: no write */
    Item v = stream("other", "43");
    v.kind = IT_VOD;
    startres_remember(&v);
    Item arch = stream("other", "43");
    arch.vod_id = 99;                                        /* the recording of a live stream */
    startres_remember(&arch);
    Item clip = stream("other", "43");
    clip.kind = IT_CLIP;
    startres_remember(&clip);
    Item bad = stream("a b", "43");
    startres_remember(&bad);
    CHECK_STR(f_last, "bonjwa");
    Item ch = stream("Chan", "44");
    ch.kind = IT_CHANNEL;                                    /* a channel card plays its live stream */
    startres__player_event(PEV_ITEM_CHANGED, &ch);
    CHECK_STR(f_last, "chan");

    /* last channel: live -> the player opens with the stream, row "live history", splash closed first */
    reset();
    f_switch = 1;
    snprintf(f_last, sizeof f_last, "bonjwa");
    f_answer = "{\"data\":[{\"user_login\":\"bonjwa\",\"user_id\":\"42\",\"user_name\":\"Bonjwa\"}]}";
    f_splash_up = 1;
    startres__claim(NULL);
    CHECK(f_navs == 1);
    CHECK(f_pops == 1);
    CHECK_STR(f_nav_item.login, "bonjwa");
    CHECK(f_nav_row == ROW_LIVE_HISTORY);
    CHECK(startres__resumed() == 1);
    startres__claim(NULL);                                    /* once per process */
    CHECK(f_navs == 1);
    /* offline, filtered, no answer, deep link, switch off: home stays */
    reset(); f_switch = 1; snprintf(f_last, sizeof f_last, "bonjwa"); f_answer = "{\"data\":[]}";
    startres__claim(NULL);
    CHECK(f_navs == 0 && startres__resumed() == -1);
    reset(); f_switch = 1; snprintf(f_last, sizeof f_last, "bonjwa");
    f_answer = "{\"data\":[{\"user_login\":\"bonjwa\",\"user_id\":\"42\",\"user_name\":\"Bonjwa\"}]}";
    f_filter_all = 1;
    startres__claim(NULL);
    CHECK(f_navs == 0 && startres__resumed() == -1);
    reset(); f_switch = 1; snprintf(f_last, sizeof f_last, "bonjwa");
    startres__claim(NULL);
    CHECK(f_navs == 0);
    reset(); f_switch = 1; snprintf(f_last, sizeof f_last, "bonjwa");
    f_answer = "{\"data\":[{\"user_login\":\"bonjwa\",\"user_id\":\"42\",\"user_name\":\"Bonjwa\"}]}";
    startres__claim("{\"target\":\"shrugtv://stream/x\"}");
    CHECK(f_navs == 0 && startres__resumed() == 0);
    reset(); snprintf(f_last, sizeof f_last, "bonjwa");
    f_answer = "{\"data\":[{\"user_login\":\"bonjwa\",\"user_id\":\"42\",\"user_name\":\"Bonjwa\"}]}";
    startres__claim(NULL);
    CHECK(f_navs == 0);

    /* player restore: background with a player open writes the record of the opened item; back in front deletes it */
    reset();
    Item opened = stream("zappy", "7");
    Item zapped = stream("next", "8");
    startres__player_event(PEV_OPENED, &opened);
    startres__player_event(PEV_ITEM_CHANGED, &zapped);
    f_player_open = 1;
    startres__foreground(0);
    CHECK(f_file != NULL && startres__written());
    CHECK(f_file && strstr(f_file, "\"login\":\"zappy\""));
    startres__foreground(1);
    CHECK(f_file == NULL && !startres__written());
    startres__foreground(0);
    CHECK(f_file != NULL);
    startres__player_event(PEV_CLOSED, NULL);
    CHECK(f_file == NULL);
    /* hidden without a player: nothing written */
    f_player_open = 0;
    startres__foreground(0);
    CHECK(f_file == NULL);

    /* a fresh process finds the record: within 15 min the player opens again (and "last channel" is skipped) */
    reset();
    startres__player_event(PEV_OPENED, &opened);
    f_player_open = 1;
    startres__foreground(0);
    char *saved = f_file ? strdup(f_file) : NULL;
    reset();
    f_file = saved;
    f_switch = 1;
    snprintf(f_last, sizeof f_last, "bonjwa");
    f_answer = "{\"data\":[{\"user_login\":\"bonjwa\",\"user_id\":\"42\",\"user_name\":\"Bonjwa\"}]}";
    f_wall += RESTORE_WINDOW_MS - 1000;
    f_splash_up = 1;
    startres__claim(NULL);
    CHECK(f_navs == 1 && startres__resumed() == 2);
    CHECK_STR(f_nav_item.login, "zappy");
    CHECK_STR(f_nav_item.user_id, "7");
    CHECK(f_nav_item.kind == IT_STREAM && f_nav_item.live);
    CHECK(f_file == NULL);                                    /* read once */
    /* 15 min or older: home, record deleted; a deep link start ignores it */
    f_wall -= RESTORE_WINDOW_MS - 1000;
    reset();
    startres__player_event(PEV_OPENED, &opened);
    f_player_open = 1;
    startres__foreground(0);
    saved = f_file ? strdup(f_file) : NULL;
    reset();
    f_file = saved;
    f_wall += RESTORE_WINDOW_MS;
    startres__claim(NULL);
    CHECK(f_navs == 0 && f_file == NULL);
    f_wall -= RESTORE_WINDOW_MS;
    reset();
    startres__player_event(PEV_OPENED, &opened);
    f_player_open = 1;
    startres__foreground(0);
    saved = f_file ? strdup(f_file) : NULL;
    reset();
    f_file = saved;
    startres__claim("{\"target\":\"shrugtv://stream/x\"}");
    CHECK(f_navs == 0);
    /* a broken record is ignored */
    reset();
    f_file = strdup("{not json");
    startres__claim(NULL);
    CHECK(f_navs == 0 && f_file == NULL);

    reset();
    printf("test_startres: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
