/* Testdrive words of the settings package (P29, PC build only).
 *   settings_is <token>...      the screen's state (ss_state) contains every token, e.g. "page=pref_appearance_screen"
 *   settings_state              logs the state
 *   settings_search_is <token>...  the search page's state (ssr_state): hits=, sel=<key>, in=<0|1 focus in the hits>, text=
 *   settings_ctrl_k             Ctrl+K as a keyboard sends it
 *   changelog_check             Changelog.read / parts cases of settings.md 9
 *   settings_open <key>         NAV_SETTINGS_PAGE with a page key, or NAV_INFO_PAGE with an info page id
 *   settings_focus <key|reset>  the list focus on that row (as an aim)
 *   settings_rows_fit           every row is high enough for its text at the width drawn now
 *   device <name>               the settings as that device shows them: pc, webos, androidtv,
 *                               firetv or windows - which device rows and whether "This device" is there, its title */
#include "settings_int.h"

#include "keys.h"
#include "reg.h"
#include "scr.h"
#include "settings_model.h"
#include "testdrive.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

int ip_changelog_describe(const char *text, char *out, size_t n);

REGISTER_TD("device", td_device);
int td_device(const char *args)
{
    static const char *const NAMES[] = { "pc", "webos", "androidtv", "firetv", "windows" };   /* SD_* order */
    char buf[32];
    char *av[1];
    if (td_args(args, av, 1, buf, sizeof buf) == 1)
        for (int i = 0; i < 5; i++)
            if (!strcmp(av[0], NAMES[i])) { sm_set_device(i); return 0; }
    td_fail("device: pc|webos|androidtv|firetv|windows");
    return 1;
}

REGISTER_TD("settings_state", td_settings_state);
int td_settings_state(const char *args)
{
    (void)args;
    char s[512];
    ss_state(s, sizeof s);
    td_log("settings: %s", s);
    return 0;
}

static int state_has(const char *word, const char *s, const char *args)
{
    char buf[512];
    char *argv[16];
    int n = td_args(args, argv, 16, buf, sizeof buf);
    for (int i = 0; i < n; i++) {
        char tok[160];
        snprintf(tok, sizeof tok, "%s", argv[i]);
        /* whole tokens: "focus=pref_x" must not match "focus=pref_x_y" */
        const char *p = s;
        int ok = 0;
        size_t tl = strlen(tok);
        while ((p = strstr(p, tok))) {
            if ((p == s || p[-1] == ' ') && (p[tl] == ' ' || !p[tl])) { ok = 1; break; }
            p++;
        }
        if (!ok) { td_fail("%s: '%s' not in '%s'", word, tok, s); return 1; }
    }
    return 0;
}

REGISTER_TD("settings_is", td_settings_is);
int td_settings_is(const char *args)
{
    char s[512];
    ss_state(s, sizeof s);
    return state_has("settings_is", s, args);
}

REGISTER_TD("settings_search_is", td_settings_search_is);
int td_settings_search_is(const char *args)
{
    char s[512];
    ssr_state(s, sizeof s);
    return state_has("settings_search_is", s, args);
}

REGISTER_TD("settings_ctrl_k", td_settings_ctrl_k);
int td_settings_ctrl_k(const char *args)
{
    (void)args;
    SDL_Keymod before = SDL_GetModState();
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_KEYDOWN;
    e.key.keysym.sym = SDLK_k;
    e.key.keysym.scancode = SDL_SCANCODE_K;
    e.key.keysym.mod = KMOD_LCTRL;
    SDL_SetModState((SDL_Keymod)(before | KMOD_LCTRL));
    keys_feed_sdl(&e);
    e.type = SDL_KEYUP;
    keys_feed_sdl(&e);
    SDL_SetModState(before);
    return 0;
}

REGISTER_TD("changelog_check", td_changelog_check);
int td_changelog_check(const char *args)
{
    (void)args;
    static const struct { const char *in, *want; } CASES[] = {
        { "## 1.2.3 \xE2\x80\x93 2026-11-30\n### New\n- one\n  two\n- three\n### Internal\n- x\n",
          "1.2.3[2026-11-30] New:{one two}{three};" },
        { "intro\n## 0.1.0\n### Fixed\n- a\n### Empty\n## Unreleased\n### New\n- lost\n## 0.0.9 - d\n### Changed\n- b\n",
          "0.1.0[] Fixed:{a};0.0.9[d] Changed:{b};" },
        { "## 2.0.0\n- outside\n### New\ntext\n- after\n   cont\nx\n  not\n", "2.0.0[] New:{after cont};" },
        { "## 3.0.0\n### Internal\n- only\n", "" },
        { "## 1.0\n### New\n- no version\n", "" },
    };
    char out[1024];
    int fails = 0;
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        ip_changelog_describe(CASES[i].in, out, sizeof out);
        if (strcmp(out, CASES[i].want)) { td_fail("changelog case %d: '%s' != '%s'", (int)i, out, CASES[i].want); fails++; }
    }
    return fails ? 1 : 0;
}

REGISTER_TD("settings_open", td_settings_open);
int td_settings_open(const char *args)
{
    char buf[128];
    char *argv[2];
    if (td_args(args, argv, 2, buf, sizeof buf) < 1) { td_fail("settings_open <page key | info id>"); return 1; }
    NavArg a;
    memset(&a, 0, sizeof a);
    a.key = argv[0];
    nav_go(ip_by_id(argv[0]) >= 0 ? NAV_INFO_PAGE : NAV_SETTINGS_PAGE, &a);
    return 0;
}

REGISTER_TD("settings_rows_fit", td_settings_rows_fit);
int td_settings_rows_fit(const char *args)
{
    (void)args;
    char s[300];
    int n = ss_rows_short(s, sizeof s);
    if (n) td_fail("settings_rows_fit: %d rows too low, %s", n, s);
    return n != 0;
}

REGISTER_TD("settings_focus", td_settings_focus);
int td_settings_focus(const char *args)
{
    char buf[128];
    char *argv[2];
    if (td_args(args, argv, 2, buf, sizeof buf) < 1 || ss_focus_key(argv[0])) {
        td_fail("settings_focus: no row %s on the open page", args);
        return 1;
    }
    return 0;
}
