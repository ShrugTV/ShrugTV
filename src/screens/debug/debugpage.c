/*
 * The debug info page (P29; uncovered.md U8, login_misc.md 17; Android activities/DebugActivity.kt): opened by
 * pressing OK three times on "Build variant" of the developer page (settings_actions.c) or by NAV_DEBUG.
 *
 * Look of the old view-based screen: a translucent window over the settings with the system dim (0.6), four columns
 * 200 x 300 dp side by side from x = 5 dp, each a centred heading (14 sp) and a list of 13 sp rows with 5 dp padding;
 * the headings are hard-coded English in the Android app and stay so. Back closes.
 * Content: webOS equivalents of Android's fields (no Build.* on webOS): App info (version, user id hashed, build type,
 * build time when the build defines SHRUG_BUILD_TIME, application id) and, an addition for the port's perf work, the PerfStats counters the
 * contract asks the debug page to show (app.h); Device info from SDL (platform, CPU, RAM, renderer, display);
 * Network info (IPv4 per interface, POSIX getifaddrs; not on the PC build for Windows); Stream info: Android's five
 * AppState.debug* fields are never written, so they stay empty here too.
 */
#include "settings_int.h"

#include "app.h"
#include "focus.h"
#include "gfx.h"
#include "keys.h"
#include "reg.h"
#include "scr.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <string.h>
#if !defined(_WIN32)
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

/* UserSession's hashed user id (settings_model.c, P14's package function used by the settings) */
const char *sm_hashed_user_id(char out[16]);

#define COLS 4
#define ROWS_MAX 24

typedef struct {
    char rows[COLS][ROWS_MAX][128];
    int n[COLS];
} Dbg;

static void add(Dbg *d, int col, const char *fmt, const char *v)
{
    if (d->n[col] >= ROWS_MAX) return;
    snprintf(d->rows[col][d->n[col]++], 128, fmt, v ? v : "");
}

static void addi(Dbg *d, int col, const char *label, unsigned long long v)
{
    char b[32];
    snprintf(b, sizeof b, "%llu", v);
    char f[96];
    snprintf(f, sizeof f, "%s%%s", label);
    add(d, col, f, b);
}

static void fill(Dbg *d)
{
    memset(d, 0, sizeof *d);
    char b[128];
    add(d, 0, "Version name: %s", app_version());
#ifdef SHRUG_VERSION_CODE
    snprintf(b, sizeof b, "%d", SHRUG_VERSION_CODE);
    add(d, 0, "Version code: %s", b);
#else
    add(d, 0, "Version code: %s", "");
#endif
    char uid[16];
    add(d, 0, "User ID: %s", sm_hashed_user_id(uid));
#ifdef SHRUG_WINDOWS
    add(d, 0, "Build type: %s", "RELEASE (Windows)");     /* */
#else
    add(d, 0, "Build type: %s", app_is_tv() ? "RELEASE" : "DEBUG");
#endif
#ifdef SHRUG_BUILD_TIME
    add(d, 0, "Build time: %s", SHRUG_BUILD_TIME);
#else
    add(d, 0, "Build time: %s", "");          /* reproducible builds: no __DATE__; Android shows a stale constant */
#endif
    add(d, 0, "Application ID: %s", "com.shrug.shrugtv.webos");
    const PerfStats *p = app_perf();
    addi(d, 0, "Frames: ", p->frames);
    addi(d, 0, "Last frame us: ", p->last_frame_us);
    addi(d, 0, "Max frame us: ", p->max_frame_us);
    addi(d, 0, "Text renders: ", p->text_renders);
    addi(d, 0, "Textures: ", p->tex_creations);
    addi(d, 0, "RSS MB: ", (unsigned long long)(p->rss_bytes >> 20));

    add(d, 1, "Platform: %s", SDL_GetPlatform());
    snprintf(b, sizeof b, "%d", SDL_GetCPUCount());
    add(d, 1, "CPU cores: %s", b);
    snprintf(b, sizeof b, "%d MB", SDL_GetSystemRAM());
    add(d, 1, "RAM: %s", b);
    SDL_RendererInfo ri;
    if (gfx_renderer() && SDL_GetRendererInfo(gfx_renderer(), &ri) == 0) add(d, 1, "Renderer: %s", ri.name);
    snprintf(b, sizeof b, "%d x %d", SCREEN_W, SCREEN_H);
    add(d, 1, "Display: %s", b);
    SDL_version v;
    SDL_GetVersion(&v);
    snprintf(b, sizeof b, "%d.%d.%d", v.major, v.minor, v.patch);
    add(d, 1, "SDL: %s", b);

#if !defined(_WIN32)
    struct ifaddrs *ifs = NULL;
    add(d, 2, "Connection Type: %s", "Unknown");
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK)) continue;
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, ip, sizeof ip);
            snprintf(b, sizeof b, "%s - %s", i->ifa_name, ip);
            add(d, 2, "%s", b);
        }
        freeifaddrs(ifs);
    }
#else
    add(d, 2, "Connection Type: %s", "Unknown");
#endif

    add(d, 3, "Platform: %s", "");
    add(d, 3, "Player type: %s", "");
    add(d, 3, "Param: %s", "");
}

extern const ScreenDef debug_def;
/* no focus under this overlay (like dialog.c since): while it is on top the
 * page beneath draws no focus and no hover. focus.c keeps one probe; a dialog above replaces it, so tick (runs before
 * every draw) names ours again while we are on top: two stores, no draw. */
static int dbg_covers(void)
{
    Screen *t = nav_top();
    return t && (t->def == &debug_def);
}

static int dbg_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(dbg_covers);
    return 0;
}

static void dbg_enter(Screen *s, const void *arg)
{
    (void)arg;
    focus_cover(dbg_covers);
    fill(s->st);
}

static int dbg_key(Screen *s, const KeyEv *k)
{
    (void)s;
    if (k->code == K_BACK && k->act == KA_DOWN) nav_pop();
    return 1;
}

static void dbg_draw(Screen *s)
{
    Dbg *d = s->st;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    static const char *const HEAD[COLS] = { "App info", "Device info", "Network info", "Stream info" };
    TextStyle hs = text_style(14, FW_REGULAR), rs = text_style(13, FW_REGULAR);
    hs.family = rs.family = FONT_SANS;
    for (int c = 0; c < COLS; c++) {
        float x = dp(5) + c * (dp(200) + dp(5)), y = 0;
        gfx_push_clip(rectf(x, 0, dp(200), dp(300)));
        float hw = text_measure(HEAD[c], &hs, NULL).w;
        text_draw(HEAD[c], &hs, NULL, x + (dp(200) - hw) / 2, y, 0xFFFFFFFFu);
        y += text_line_height(&hs);
        TextBox tb = { dp(200) - 2 * dp(5), 0, TXT_LEFT };
        for (int i = 0; i < d->n[c]; i++) {
            TextMetrics m = text_draw(d->rows[c][i], &rs, &tb, x + dp(5), y + dp(5), 0xFFFFFFFFu);
            y += m.h + 2 * dp(5);
        }
        gfx_pop_clip();
    }
}

REGISTER_SCREEN(debug_def);
const ScreenDef debug_def = {
    "debug", sizeof(Dbg), SCR_OVERLAY | SCR_MODAL | SCR_SCRIM | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    dbg_enter, NULL, NULL, NULL, dbg_key, NULL, dbg_tick, dbg_draw, NULL, NULL
};

void dbg_open(void) { nav_push(&debug_def, NULL); }

REGISTER_ROUTE(NAV_DEBUG, debug_route, 10);
void debug_route(const struct NavArg *a)
{
    (void)a;
    dbg_open();
}
