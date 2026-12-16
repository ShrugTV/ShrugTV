/* See winapp.h. Compiles to nothing outside the Windows app. */
#ifdef SHRUG_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "winapp.h"
#include "app.h"
#include "events.h"
#include "fsutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MUTEX_NAME "Local\\ShrugTV.app"
#define CLASS_NAME "ShrugTV"
#define POINTER_HIDE_MS 2500

static UINT msg_launch;
static SDL_Rect place = { SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720 };   /* outside full screen */
static int pointer_hidden;
static Uint32 pointer_at;

static const char *launch_file(char *out, size_t n) { snprintf(out, n, "%slaunch.txt", app_data_dir()); return out; }
static const char *place_file(char *out, size_t n) { snprintf(out, n, "%swindow.txt", app_data_dir()); return out; }

/* Two processes would use the same sign-in, whose refresh token is good for one use only: the second one hands its
 * link to the first and leaves. Test runs (a data folder of their own, or a script) are on their own. */
int winapp_handed_over(const char *params)
{
    SDL_RegisterApp(CLASS_NAME, 0, GetModuleHandleA(NULL));   /* before SDL_Init, which registers "SDL_app" otherwise */
    if (getenv("SHRUG_DATA_DIR") || getenv("SHRUG_SCRIPT") || getenv("SHRUG_SCRIPT_FILE")) return 0;
    msg_launch = RegisterWindowMessageA("ShrugTV.launch");
    HANDLE m = CreateMutexA(NULL, TRUE, MUTEX_NAME);       /* held until the process ends */
    if (!m || GetLastError() != ERROR_ALREADY_EXISTS) return 0;
    HWND h = NULL;
    for (int i = 0; i < 50 && !(h = FindWindowA(CLASS_NAME, NULL)); i++) Sleep(100);   /* the first one is starting */
    if (!h) return 1;
    char p[800];
    if (params && *params) fs_write_atomic(launch_file(p, sizeof p), params, strlen(params));
    /* this process was started by the user and may bring a window to the front; the running one may not */
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    SetForegroundWindow(h);
    PostMessageA(h, msg_launch, 0, 0);
    return 1;
}

static void SDLCALL hook(void *ud, void *hwnd, unsigned int msg, Uint64 wp, Sint64 lp)
{
    (void)ud; (void)hwnd; (void)wp; (void)lp;
    if (!msg_launch || msg != msg_launch) return;
    char p[800];
    char *s = fs_read_all(launch_file(p, sizeof p), NULL);
    remove(p);
    if (s && *s) app_emit(EV_LAUNCH, 0, s, free);
    else free(s);
}

SDL_Window *winapp_window(void)
{
    int full = 0;
    char p[800];
    char *s = fs_read_all(place_file(p, sizeof p), NULL);
    SDL_Rect r;
    if (s && sscanf(s, "%d %d %d %d %d", &r.x, &r.y, &r.w, &r.h, &full) == 5 && r.w >= 320 && r.h >= 180) {
        /* only where a display still shows enough of the title bar */
        SDL_Rect bar = { r.x, r.y, r.w, 40 }, b, c;
        for (int i = 0; i < SDL_GetNumVideoDisplays(); i++)
            if (!SDL_GetDisplayUsableBounds(i, &b) && SDL_IntersectRect(&bar, &b, &c) && c.w >= 120 && c.h >= 20) {
                place = r;
                break;
            }
    }
    free(s);
    SDL_Window *w = SDL_CreateWindow("ShrugTV", place.x, place.y, place.w, place.h, SDL_WINDOW_RESIZABLE |
                                     (full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!w) return NULL;
    SDL_SetWindowMinimumSize(w, 480, 270);
    SDL_SetWindowsMessageHook(hook, NULL);
    pointer_at = SDL_GetTicks();
    return w;
}

static int is_full(SDL_Window *w) { return (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0; }

void winapp_toggle_fullscreen(SDL_Window *w) { SDL_SetWindowFullscreen(w, is_full(w) ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP); }

static void note_place(SDL_Window *w)
{
    if (SDL_GetWindowFlags(w) & (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MINIMIZED | SDL_WINDOW_MAXIMIZED)) return;
    SDL_GetWindowPosition(w, &place.x, &place.y);
    SDL_GetWindowSize(w, &place.w, &place.h);
}

void winapp_event(SDL_Window *w, const SDL_Event *e)
{
    if (e->type == SDL_MOUSEMOTION || e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEWHEEL) {
        pointer_at = SDL_GetTicks();
        if (pointer_hidden) { SDL_ShowCursor(SDL_ENABLE); pointer_hidden = 0; }
    } else if (e->type == SDL_WINDOWEVENT && (e->window.event == SDL_WINDOWEVENT_MOVED ||
                                              e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED)) {
        note_place(w);
    }
}

void winapp_tick(SDL_Window *w, Uint32 now, int playing)
{
    (void)w;
    if (playing && !pointer_hidden && now - pointer_at > POINTER_HIDE_MS) {
        SDL_ShowCursor(SDL_DISABLE);
        pointer_hidden = 1;
    } else if (!playing && pointer_hidden) {
        SDL_ShowCursor(SDL_ENABLE);
        pointer_hidden = 0;
    }
    if (playing == (SDL_IsScreenSaverEnabled() == SDL_TRUE)) {
        if (playing) SDL_DisableScreenSaver();
        else SDL_EnableScreenSaver();
    }
}

void winapp_save(SDL_Window *w)
{
    char p[800], b[120];
    int n = snprintf(b, sizeof b, "%d %d %d %d %d\n", place.x, place.y, place.w, place.h, is_full(w));
    fs_write_atomic(place_file(p, sizeof p), b, (size_t)n);
}

#else
typedef int winapp_unused;   /* ISO C: no empty translation unit */
#endif
