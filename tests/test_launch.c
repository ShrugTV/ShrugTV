/* LINK: model.c */
/* Tests for src/services/launch.c (P16, login_misc-22, player_live-v8, player_vod-v5): the URI grammar of
 * DeepLinkActivity.targetFor and PlayerActivity.movieFromDeepLink (stream by login with ?id=, vod, clip with a queue of
 * at most 50, channel://.../startstream/<id>), the webOS launch parameters, and how the player is opened: cold start
 * with NAVF_FROM_DEEPLINK, over the current screen on a relaunch, replacing what plays while a player is open.
 * python tools/build.py test --pkg P16 --only test_launch */
#define SDL_MAIN_HANDLED
#include "app.h"
#include "scr.h"
#include "model.h"
#include "player.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int  launch_parse_uri(const char *uri, Item *it, ItemList *queue);
void launch_params_target(const char *params, char *out, size_t n);
int  launch_open_uri(const char *uri, int cold);
int  launch_relaunch(const char *params);
void launch_early(const char *params);

/* ---- fakes ---- */
static int fk_player_open, fk_navs, fk_switches;
static NavRoute fk_route;
static NavArg fk_arg;
static Item fk_item;
static int fk_has_item, fk_queue_n;
static char fk_queue_ids[64][48];

static void keep(const Item *it, const ItemList *q)
{
    fk_has_item = it != NULL;
    if (it) fk_item = *it;
    fk_queue_n = q ? q->n : 0;
    for (int i = 0; q && i < q->n && i < 64; i++) snprintf(fk_queue_ids[i], 48, "%s", q->v[i].id);
}
void nav_go(NavRoute r, const NavArg *a)
{
    fk_navs++;
    fk_route = r;
    fk_arg = *a;
    keep(a->item, a->queue);
}
static char fk_early[64];
static int fk_earlies;
void ps_prepare_start(const char *login) { fk_earlies++; snprintf(fk_early, sizeof fk_early, "%s", login); }
int player_is_open(void) { return fk_player_open; }
void player_switch(const Item *it, const ItemList *queue, int index, long start_ms)
{
    (void)index; (void)start_ms;
    fk_switches++;
    keep(it, queue);
}
void app_post(void (*fn)(void *ud), void *ud) { (void)fn; (void)ud; }
int app_listen(int ev, AppListener fn, void *ud) { (void)ev; (void)fn; (void)ud; return 1; }   /* EV_LAUNCH, */
void log_write(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }
void td_metric(const char *name, double v) { (void)name; (void)v; }
int td_args(const char *a, char *argv[], int max, char *buf, size_t n) { (void)a; (void)argv; (void)max; (void)buf; (void)n; return 0; }

/* ---- helpers ---- */
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static Item it;
static ItemList q;
static int L(const char *uri) { items_free(&q); return launch_parse_uri(uri, &it, &q); }

static void targets(void)   /* DeepLinkActivity.targetFor */
{
    CHECK(L("shrugtv://stream/somename") == 1);
    CHECK(L("shrugtv://vod/123") == 1);
    CHECK(L("shrugtv://clip/AbcDe-1") == 1);
    CHECK(L("channel://com.shrug.shrugtv/startstream/42/3") == 1);
    CHECK(L("shrugtv://settings/x") == -1);
    CHECK(L("https://www.example.com/somename") == -1);
    CHECK(L("channel://other.app/startstream/42") == -1);
    CHECK(L("SHRUGTV://stream/x") == -1);          /* scheme compared as is */
    CHECK(L("shrugtv:stream/x") == -1);            /* opaque: no host */
    CHECK(L("stream/x") == -1);
    CHECK(L("") == -1);
    CHECK(launch_parse_uri(NULL, &it, NULL) == -1);
    /* before the window: only a link to a stream asks for its token */
    launch_early(NULL);
    launch_early("{\"target\":\"shrugtv://vod/123\"}");
    CHECK(fk_earlies == 0);
    launch_early("{\"event\":\"launch\",\"parameters\":{\"target\":\"shrugtv://stream/somebody?id=5\"}}");
    CHECK(fk_earlies == 1 && !strcmp(fk_early, "somebody"));
    /* accepted, but nothing to play */
    CHECK(L("shrugtv://stream") == 0);
    CHECK(L("shrugtv://stream/") == 0);
    CHECK(L("shrugtv://vod") == 0);
    CHECK(L("shrugtv://clip/%20") == 0);
    CHECK(L("channel://com.shrug.shrugtv") == 0);
}

static void stream(void)
{
    CHECK(L("shrugtv://stream/SomeName?id=12345") == 1);
    CHECK(it.kind == IT_STREAM && !strcmp(it.login, "SomeName") && !strcmp(it.name, "SomeName") &&
          !strcmp(it.user_id, "12345") && it.row == ROW_DEEPLINK && q.n == 0);
    CHECK(L("shrugtv://stream/a/b/last") == 1 && !strcmp(it.login, "last"));    /* lastPathSegment */
    CHECK(L("shrugtv://stream/x?id=abc") == 1 && !it.user_id[0]);              /* toIntOrNull */
    CHECK(L("shrugtv://stream/x?id=99999999999") == 1 && !it.user_id[0]);      /* too big for Int */
    CHECK(L("shrugtv://stream/x?foo=1&id=%2B7") == 1 && !strcmp(it.user_id, "7"));
    CHECK(L("shrugtv://stream/x?id=+7") == 1 && !it.user_id[0]);                /* '+' decodes to a space */
    CHECK(L("shrugtv://stream/caf%C3%A9#frag") == 1 && !strcmp(it.login, "caf\xC3\xA9"));   /* decoded */
    CHECK(L("shrugtv://user@stream:80/x") == 1 && !strcmp(it.login, "x"));      /* host without user and port */
}

static void vod(void)
{
    CHECK(L("shrugtv://vod/v2233445566") == 1 && it.kind == IT_VOD && it.vod_id == 2233445566LL &&
          !strcmp(it.id, "2233445566"));
    CHECK(L("shrugtv://vod/abc") == 1 && it.vod_id == 0);
    CHECK(L("shrugtv://vod/99999999999999999999x5") == 1 && it.vod_id == 5);    /* first run that fits a long */
}

static void clip(void)
{
    CHECK(L("shrugtv://clip/First-1?queue=Second-2,%20Third-3%20,,First-1,Fourth-4") == 1);
    CHECK(it.kind == IT_CLIP && !strcmp(it.id, "First-1"));
    CHECK(q.n == 4 && !strcmp(q.v[0].id, "First-1") && !strcmp(q.v[1].id, "Second-2") &&
          !strcmp(q.v[2].id, "Third-3") && !strcmp(q.v[3].id, "Fourth-4"));
    CHECK(q.v[2].kind == IT_CLIP && q.v[2].row == ROW_DEEPLINK);
    /* at most 50 more */
    char uri[4096] = "shrugtv://clip/c0000?queue=";
    for (int i = 1; i <= 60; i++) {
        char s[16];
        snprintf(s, sizeof s, "%sc%04d", i > 1 ? "," : "", i);
        strcat(uri, s);
    }
    CHECK(L(uri) == 1 && q.n == 51 && !strcmp(q.v[50].id, "c0050"));
    CHECK(L("shrugtv://clip/OnlyOne") == 1 && q.n == 1);
    CHECK(L("shrugtv://clip/A1?queue=") == 1 && q.n == 1);
    CHECK(L("shrugtv://clip/A1?queue=a+b") == 1 && q.n == 2 && !strcmp(q.v[1].id, "a b"));   /* '+' is a space */
}

static void channel(void)
{
    CHECK(L("channel://com.shrug.shrugtv/startstream/42/3") == 1 && it.kind == IT_STREAM &&
          !strcmp(it.user_id, "42") && !it.login[0]);
    CHECK(L("channel://com.shrug.shrugtv/42") == 1 && !strcmp(it.user_id, "42"));   /* single segment (B9) */
    CHECK(L("channel://com.shrug.shrugtv/startstream/x") == 1 && !it.user_id[0]);   /* not a number: 0 */
}

static void params(void)
{
    char out[256];
    launch_params_target("{\"target\":\"shrugtv://vod/1\"}", out, sizeof out);
    CHECK(!strcmp(out, "shrugtv://vod/1"));
    launch_params_target("{\"contentTarget\":\"shrugtv://vod/2\"}", out, sizeof out);
    CHECK(!strcmp(out, "shrugtv://vod/2"));
    launch_params_target("{\"target\":\"shrugtv://vod/3\",\"contentTarget\":\"shrugtv://vod/4\"}", out, sizeof out);
    CHECK(!strcmp(out, "shrugtv://vod/3"));
    launch_params_target("shrugtv://stream/x", out, sizeof out);
    CHECK(!strcmp(out, "shrugtv://stream/x"));
    /* the TV's argv[1] (C3) */
    launch_params_target("{\"event\":\"launch\",\"reason\":\"undefined\",\"appId\":\"com.shrug.shrugtv.webos\","
                         "\"parameters\":{\"target\":\"shrugtv://vod/2946925050\"},\"interfaceVersion\":2}", out, sizeof out);
    CHECK(!strcmp(out, "shrugtv://vod/2946925050"));
    launch_params_target("{\"event\":\"launch\",\"parameters\":{}}", out, sizeof out);
    CHECK(!out[0]);
    launch_params_target("{}", out, sizeof out);
    CHECK(!out[0]);
    launch_params_target("{\"target\":5}", out, sizeof out);
    CHECK(!out[0]);
    launch_params_target("{broken", out, sizeof out);
    CHECK(!out[0]);
    launch_params_target(NULL, out, sizeof out);
    CHECK(!out[0]);
}

static void opening(void)
{
    /* cold start: the player opens with the deep-link flag (Back opens home) */
    fk_player_open = 0;
    fk_navs = fk_switches = 0;
    CHECK(launch_open_uri("shrugtv://clip/A1234?queue=B1234", 1) == 0);
    CHECK(fk_navs == 1 && fk_route == NAV_PLAYER && (fk_arg.flags & NAVF_FROM_DEEPLINK) && fk_arg.row == ROW_DEEPLINK &&
          fk_arg.start_ms == -1 && fk_arg.index == 0 && fk_has_item && fk_queue_n == 2 &&
          !strcmp(fk_queue_ids[1], "B1234"));
    /* relaunch while no player is open: over the current screen, Back returns there */
    CHECK(launch_relaunch("{\"target\":\"shrugtv://stream/abc\"}") == 0);
    CHECK(fk_navs == 2 && !(fk_arg.flags & NAVF_FROM_DEEPLINK) && fk_item.kind == IT_STREAM && fk_queue_n == 0);
    /* a link that names nothing still opens the player, with nothing to play */
    CHECK(launch_open_uri("shrugtv://stream", 1) == 0 && fk_navs == 3 && !fk_has_item);
    /* rejected: nothing happens */
    CHECK(launch_open_uri("shrugtv://nothing/x", 1) == -1 && fk_navs == 3);
    CHECK(launch_relaunch("{}") == -1 && fk_navs == 3);
    /* while a player is open the new link replaces what plays (onNewIntent) */
    fk_player_open = 1;
    CHECK(launch_open_uri("shrugtv://vod/77", 0) == 0 && fk_switches == 1 && fk_navs == 3 && fk_item.vod_id == 77);
    CHECK(launch_open_uri("shrugtv://stream", 0) == 0 && fk_switches == 1);     /* names nothing: no change */
    fk_player_open = 0;
}

int main(void)
{
    targets();
    stream();
    vod();
    clip();
    channel();
    params();
    opening();
    items_free(&q);
    printf("test_launch: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
