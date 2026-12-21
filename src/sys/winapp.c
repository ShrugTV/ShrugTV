/* See winapp.h. Compiles to nothing outside the Windows app. */
#ifdef SHRUG_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <SDL2/SDL_syswm.h>
#undef FW_REGULAR            /* wingdi.h's font weights; text.h has its own */
#undef FW_MEDIUM
#undef FW_SEMIBOLD
#undef FW_BOLD
#undef FW_EXTRABOLD

#include "winapp.h"
#include "winframe.h"
#include "app.h"
#include "events.h"
#include "focus.h"
#include "fsutil.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "player.h"
#include "portable.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POINTER_HIDE_MS 2500

static UINT msg_launch;
static char inst_mutex[64], inst_class[40];   /* per data folder (portable.h) */
static SDL_Rect place = { SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720 };   /* outside full screen */
static int maxed;            /* maximised when last neither full screen nor minimised */
static int pointer_hidden;
static Uint32 pointer_at;

/* own title bar */
static SDL_Window *frame_win;
static HWND hwnd;
static WNDPROC sdl_proc;
static WfFrame fr;           /* what the hit test sees, refreshed every tick and frame */
static WfLayout lay;
static int video_mode;       /* the player's screen is on top: the bar lies over the video and hides with its bar */
static int hover, pressed;   /* WfZone of a button, 0 = none */
static SDL_Cursor *cur_hand, *cur_arrow;
static int cur_is_hand;

/* Mouse mode: the hand over what a click opens, the arrow elsewhere; set only on a change */
static void cursor_update(void)
{
    int hand = focus_hovered(NULL);
    if (hand == cur_is_hand) return;
    if (!cur_hand) cur_hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
    if (!cur_arrow) cur_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    SDL_Cursor *c = hand ? cur_hand : cur_arrow;
    if (!c) return;
    SDL_SetCursor(c);
    cur_is_hand = hand;
}
static void frame_setup(SDL_Window *w);
static int frame_state(SDL_Window *w);

/* SCREEN_W/SCREEN_H of the Windows app (types.h): the UI's viewport of the last layout, at least 1920x1080 */
int shrug_screen_w = 1920, shrug_screen_h = 1080;

static const char *launch_file(char *out, size_t n) { snprintf(out, n, "%slaunch.txt", app_data_dir()); return out; }
static const char *place_file(char *out, size_t n) { snprintf(out, n, "%swindow.txt", app_data_dir()); return out; }

/* Two processes would use the same sign-in, whose refresh token is good for one use only: the second one hands its
 * link to the first and leaves. Test runs (a data folder of their own, or a script) are on their own;
 * SHRUG_SINGLE_INSTANCE=1 checks a scripted run all the same (the portable test). Mutex and
 * window class belong to the data folder: a portable copy and the installed app run side by side and never take
 * over each other's launches. */
int winapp_handed_over(const char *params)
{
    portable_instance_names(winapp_portable_dir(), inst_mutex, sizeof inst_mutex, inst_class, sizeof inst_class);
    SDL_RegisterApp(inst_class, 0, GetModuleHandleA(NULL));   /* before SDL_Init, which registers "SDL_app" otherwise */
    int scripted = getenv("SHRUG_SCRIPT") || getenv("SHRUG_SCRIPT_FILE");
    if (getenv("SHRUG_DATA_DIR") || (scripted && !getenv("SHRUG_SINGLE_INSTANCE"))) return 0;
    msg_launch = RegisterWindowMessageA("ShrugTV.launch");
    HANDLE m = CreateMutexA(NULL, TRUE, inst_mutex);       /* held until the process ends */
    fprintf(stderr, "winapp: single instance %s\n", inst_mutex);
    if (!m || GetLastError() != ERROR_ALREADY_EXISTS) return 0;
    HWND h = NULL;
    for (int i = 0; i < 50 && !(h = FindWindowA(inst_class, NULL)); i++) Sleep(100);   /* the first one is starting */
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

/* window.txt: "x y w h full maximised" of the normal window; files of 3.3.0 lack the last field */
SDL_Window *winapp_window(void)
{
    int full = 0, max = 0;
    char p[800];
    char *s = fs_read_all(place_file(p, sizeof p), NULL);
    SDL_Rect r;
    if (s && sscanf(s, "%d %d %d %d %d %d", &r.x, &r.y, &r.w, &r.h, &full, &max) >= 5 && r.w >= 320 && r.h >= 180) {
        /* only where a display still shows enough of the title bar */
        SDL_Rect bar = { r.x, r.y, r.w, 40 }, b, c;
        for (int i = 0; i < SDL_GetNumVideoDisplays(); i++)
            if (!SDL_GetDisplayUsableBounds(i, &b) && SDL_IntersectRect(&bar, &b, &c) && c.w >= 120 && c.h >= 20) {
                place = r;
                break;
            }
    }
    free(s);
    maxed = max != 0;
    /* SDL 2.32 makes a borderless window a bare popup unless told otherwise: caption, system menu and thick frame
     * keep snapping, Win+arrows, the minimise animation and resizing */
    SDL_SetHint("SDL_BORDERLESS_WINDOWED_STYLE", "1");
    SDL_SetHint("SDL_BORDERLESS_RESIZABLE_STYLE", "1");
    SDL_Window *w = SDL_CreateWindow("ShrugTV", place.x, place.y, place.w, place.h, SDL_WINDOW_RESIZABLE |
                                     SDL_WINDOW_BORDERLESS | SDL_WINDOW_OPENGL | (full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!w) return NULL;
    SDL_SetWindowMinimumSize(w, 480, 300);
    SDL_SetWindowsMessageHook(hook, NULL);
    frame_setup(w);
    if (maxed && !full) SDL_MaximizeWindow(w);   /* after the frame hook: maximised to the work area */
    pointer_at = SDL_GetTicks();
    return w;
}

/* ---- own title bar ----
 * The window is SDL's borderless one: SDL 2.32 keeps caption, thick frame and the system menu in its style and only
 * reports no non-client area, so Aero snap, Win+arrows, the minimise animation and the caption's system menu stay.
 * SDL_SetWindowHitTest makes the bar a caption (drag, double click maximises) and the edges resize bands; the three
 * buttons are drawn and clicked here. The bar is a strip above the scaled UI (wf_layout), so it covers
 * nothing; over a video it lies on the picture and hides with the player's bar; in full screen it is gone. */

static int dpi_px(int px)
{
    static UINT (WINAPI *for_window)(HWND);
    static int looked;
    if (!looked) {
        looked = 1;
        for_window = (UINT (WINAPI *)(HWND))(void *)GetProcAddress(GetModuleHandleA("user32.dll"), "GetDpiForWindow");
    }
    UINT dpi = for_window && hwnd ? for_window(hwnd) : 96;
    if (!dpi) dpi = 96;
    return (int)(px * (int)dpi / 96.0 + 0.5);
}

/* Maximised, Windows puts a window with a thick frame that much beyond the work area on every side; with no
 * non-client area the picture would reach under the task bar and onto the next display. The client keeps to the
 * work area instead. */
static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_NCCALCSIZE && wp && IsZoomed(h) && (GetWindowLongW(h, GWL_STYLE) & WS_THICKFRAME)) {
        NCCALCSIZE_PARAMS *p = (NCCALCSIZE_PARAMS *)lp;
        MONITORINFO mi = { sizeof mi, { 0 }, { 0 }, 0 };
        RECT r;
        if (GetMonitorInfoW(MonitorFromRect(&p->rgrc[0], MONITOR_DEFAULTTONEAREST), &mi) &&
            IntersectRect(&r, &p->rgrc[0], &mi.rcWork))
            p->rgrc[0] = r;
        return 0;
    }
    return CallWindowProcW(sdl_proc, h, m, wp, lp);
}

static SDL_HitTestResult SDLCALL hit_test(SDL_Window *w, const SDL_Point *p, void *ud)
{
    (void)w; (void)ud;
    switch (wf_zone(&fr, p->x, p->y)) {
    case WFZ_CAPTION:     return SDL_HITTEST_DRAGGABLE;
    case WFZ_TOPLEFT:     return SDL_HITTEST_RESIZE_TOPLEFT;
    case WFZ_TOP:         return SDL_HITTEST_RESIZE_TOP;
    case WFZ_TOPRIGHT:    return SDL_HITTEST_RESIZE_TOPRIGHT;
    case WFZ_RIGHT:       return SDL_HITTEST_RESIZE_RIGHT;
    case WFZ_BOTTOMRIGHT: return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    case WFZ_BOTTOM:      return SDL_HITTEST_RESIZE_BOTTOM;
    case WFZ_BOTTOMLEFT:  return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    case WFZ_LEFT:        return SDL_HITTEST_RESIZE_LEFT;
    default:              return SDL_HITTEST_NORMAL;   /* the page and the three buttons */
    }
}

typedef HRESULT (WINAPI *DwmSetAttr)(HWND, DWORD, LPCVOID, DWORD);

static void frame_setup(SDL_Window *w)
{
    frame_win = w;
    SDL_SysWMinfo wi;
    SDL_VERSION(&wi.version);
    if (!SDL_GetWindowWMInfo(w, &wi) || wi.subsystem != SDL_SYSWM_WINDOWS) return;
    hwnd = wi.info.win.window;
    sdl_proc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)frame_proc);
    /* Windows 11: dark frame, rounded corners and the shadow (older versions ignore the attributes) */
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    DwmSetAttr set = dwm ? (DwmSetAttr)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL;
    if (set) {
        BOOL dark = TRUE;
        int round = 2;                                     /* DWMWCP_ROUND */
        COLORREF border = RGB(0x2A, 0x2A, 0x30);
        set(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
        set(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round);
        set(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof border);
    }
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SDL_SetWindowHitTest(w, hit_test, NULL);
}

static int bar_wanted(void)
{
    return !video_mode || pressed || hover || player_bar_open() || !pointer_hidden;
}

/* fr from the window as it is now; 1 = the bar appeared or went */
static int frame_state(SDL_Window *w)
{
    if (!w) return 0;
    Uint32 f = SDL_GetWindowFlags(w);
    int old = fr.bar;
    SDL_GetWindowSize(w, &fr.w, &fr.h);
    fr.full = (f & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
    fr.maxed = (f & SDL_WINDOW_MAXIMIZED) != 0;
    fr.btn_w = dpi_px(46);
    fr.border = dpi_px(6);
    int px = dpi_px(32);
    if (fr.full || (video_mode && !bar_wanted())) fr.bar = 0;
    else if (!video_mode && lay.bar_l) fr.bar = (int)(lay.bar_l * lay.scale + 0.5);   /* the strip as drawn */
    else fr.bar = px;
    return (old != 0) != (fr.bar != 0);
}

void winapp_layout(SDL_Window *w, SDL_Renderer *r, int video)
{
    video_mode = video;
    int ow, oh;
    if (SDL_GetRendererOutputSize(r, &ow, &oh)) return;
    int full = (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
    /* "Interface size": 80 % lays the UI out on at least 2400x1350, so the same window shows
     * smaller cards and more of them; the window's shape widens or heightens it further (#624) */
    int bw, bh;
    wf_base((int)pref_int(PREF_pref_win_ui_scale), &bw, &bh);
    WfLayout l;
    wf_layout(ow, oh, full || video ? 0 : dpi_px(32), bw, bh, &l);
    int lw, lh;
    SDL_RenderGetLogicalSize(r, &lw, &lh);
    if (lw != l.log_w || lh != l.log_h) SDL_RenderSetLogicalSize(r, l.log_w, l.log_h);
    lay = l;
    SDL_Rect ui = { l.ui.x, l.ui.y, l.ui.w, l.ui.h }, cur;
    SDL_RenderGetViewport(r, &cur);
    if (cur.x != ui.x || cur.y != ui.y || cur.w != ui.w || cur.h != ui.h) SDL_RenderSetViewport(r, &ui);
    if (shrug_screen_w != l.ui.w || shrug_screen_h != l.ui.h) {
        shrug_screen_w = l.ui.w;
        shrug_screen_h = l.ui.h;
        app_emit(EV_UI_RESIZE, 0, NULL, NULL);     /* after this frame: pages with a kept layout lay out anew */
    }
    frame_state(w);
    cursor_update();
}

static Rectf canvas(WfRect r, float k) { return rectf(r.x * k, r.y * k, r.w * k, r.h * k); }

static void draw_button(WfZone b, float k, float d, Argb ink)
{
    Rectf r = canvas(wf_button(&fr, b), k);
    if (hover == (int)b || pressed == (int)b) {
        Argb bg = b == WFZ_CLOSE ? (pressed == (int)b ? 0xFFA32418u : 0xFFC42B1Cu)
                                 : argb_fade(ink, pressed == (int)b ? 0.06f : 0.12f);
        gfx_fill(r, bg);
        if (b == WFZ_CLOSE) ink = 0xFFFFFFFFu;
    }
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2, g = 5 * d, lw = d;   /* 10 px glyphs, 1 px lines */
    switch (b) {
    case WFZ_MIN:
        gfx_line(cx - g, cy, cx + g, cy, lw, 0, ink);
        break;
    case WFZ_MAX:
        if (fr.maxed) {     /* restore: two overlapping windows */
            gfx_rrect_stroke(rectf(cx - g, cy - g + 2 * d, 8 * d, 8 * d), 1.5f * d, lw, ink);
            gfx_line(cx - g + 2 * d, cy - g, cx + g - 1.5f * d, cy - g, lw, 0, ink);
            gfx_line(cx + g, cy - g + 1.5f * d, cx + g, cy + g - 2 * d, lw, 0, ink);
        } else {
            gfx_rrect_stroke(rectf(cx - g, cy - g, 2 * g, 2 * g), 1.5f * d, lw, ink);
        }
        break;
    case WFZ_CLOSE:
        gfx_line(cx - g, cy - g, cx + g, cy + g, lw, 1, ink);
        gfx_line(cx - g, cy + g, cx + g, cy - g, lw, 1, ink);
        break;
    default: break;
    }
}

/* After the page, toasts included: the bar in window pixels converted to canvas units */
void winapp_draw_bar(SDL_Renderer *r)
{
    if (fr.bar <= 0 || lay.scale <= 0) return;
    float k = (float)(1.0 / lay.scale), d = dpi_px(100) / 100.0f * k;   /* canvas units per window px, per DIP */
    SDL_RenderSetViewport(r, NULL);                    /* the whole canvas: the bar spans the window */
    const Theme *t = video_mode ? &TV : &T;
    Rectf bar = rectf(0, 0, lay.log_w, fr.bar * k);
    if (video_mode) {
        Shade s = { 0, 0, 1, 2, { { 0, ARGB(0xC0, 0) }, { 1, ARGB(0x70, 0) } } };
        gfx_shade(bar, &s);
    } else {
        gfx_fill(bar, t->c.background | 0xFF000000u);
        /* a hairline (glass 6 %) parts the bar from a page of the same colour */
        gfx_fill(rectf(0, bar.h - d, bar.w, d), argb_fade(t->c.ink | 0xFF000000u, 0.06f));
    }
    Argb ink = t->c.text | 0xFF000000u;
    float h = bar.h, logo = 16 * d;
    /* white on the dark skins and over video, the skin's ink on a light page (it vanished there) */
    Argb mark = t->light && !video_mode ? t->c.ink | 0xFF000000u : 0xFFFFFFFFu;
    icon_draw(IC_shrugtv_logo, 10 * d, (h - logo) / 2, logo, mark);
    TextStyle st = text_style(0, 500);
    st.px = (int)(12.5f * d + 0.5f);
    st.tracking = 0;
    float th = text_line_height(&st);
    text_draw("ShrugTV", &st, NULL, 10 * d + logo + 8 * d, (h - th) / 2, argb_fade(ink, 0.85f));
    for (int b = WFZ_MIN; b <= WFZ_CLOSE; b++) draw_button((WfZone)b, k, d, ink);
    SDL_Rect ui = { lay.ui.x, lay.ui.y, lay.ui.w, lay.ui.h };
    SDL_RenderSetViewport(r, &ui);                     /* mouse events are read against this viewport */
}

static void set_hover(int z)
{
    if (z == hover) return;
    hover = z;
    app_dirty();
}

int winapp_mouse(SDL_Window *w, const SDL_Event *e)
{
    if (e->type != SDL_MOUSEMOTION && e->type != SDL_MOUSEBUTTONDOWN && e->type != SDL_MOUSEBUTTONUP &&
        e->type != SDL_MOUSEWHEEL)
        return 0;
    int x, y;
    SDL_GetMouseState(&x, &y);                         /* window pixels, as the hit test sees them */
    WfZone z = wf_zone(&fr, x, y);
    int button = z >= WFZ_MIN && z <= WFZ_CLOSE;
    if (e->type == SDL_MOUSEBUTTONUP && pressed && e->button.button == SDL_BUTTON_LEFT) {
        int act = pressed == (int)z ? pressed : 0;
        pressed = 0;
        app_dirty();
        if (act == WFZ_MIN) SDL_MinimizeWindow(w);
        else if (act == WFZ_MAX) { if (fr.maxed) SDL_RestoreWindow(w); else SDL_MaximizeWindow(w); }
        else if (act == WFZ_CLOSE) { SDL_Event q; SDL_zero(q); q.type = SDL_QUIT; SDL_PushEvent(&q); }
        return 1;
    }
    if (fr.bar <= 0 || y >= fr.bar || x < 0 || x >= fr.w) {
        set_hover(0);
        return 0;
    }
    set_hover(button ? (int)z : 0);
    focus_pointer_leave();                             /* off the page: no hover, no hand under the bar */
    if (e->type == SDL_MOUSEBUTTONDOWN && e->button.button == SDL_BUTTON_LEFT && button) {
        pressed = z;
        app_dirty();
    }
    return 1;                                          /* the bar's, never the page's */
}

static int is_full(SDL_Window *w) { return (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0; }

void winapp_toggle_fullscreen(SDL_Window *w)
{
    int leave = is_full(w);
    SDL_SetWindowFullscreen(w, leave ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (leave && maxed) SDL_MaximizeWindow(w);   /* back to the maximised window it came from */
}

static void note_place(SDL_Window *w)
{
    Uint32 f = SDL_GetWindowFlags(w);
    if (f & (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MINIMIZED)) return;
    maxed = (f & SDL_WINDOW_MAXIMIZED) != 0;
    if (maxed) return;           /* the normal place stays what it was before */
    SDL_GetWindowPosition(w, &place.x, &place.y);
    SDL_GetWindowSize(w, &place.w, &place.h);
}

static void pointer_show(int on)
{
    if (on == !pointer_hidden) return;
    SDL_ShowCursor(on ? SDL_ENABLE : SDL_DISABLE);
    pointer_hidden = !on;
    if (frame_state(frame_win)) app_dirty();   /* over a video the bar comes and goes with the pointer */
}

/* The pointer goes with the first key (the keyboard drives, as a remote would) and comes back with the mouse */
void winapp_event(SDL_Window *w, const SDL_Event *e)
{
    if (e->type == SDL_MOUSEMOTION || e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEWHEEL) {
        pointer_at = SDL_GetTicks();
        pointer_show(1);
    } else if (e->type == SDL_KEYDOWN) {
        /* a modifier alone keeps it: Shift+wheel scrolls sideways, Alt+Tab leaves */
        SDL_Keycode k = e->key.keysym.sym;
        if (k != SDLK_LSHIFT && k != SDLK_RSHIFT && k != SDLK_LCTRL && k != SDLK_RCTRL && k != SDLK_LALT &&
            k != SDLK_RALT && k != SDLK_LGUI && k != SDLK_RGUI)
            pointer_show(0);
    } else if (e->type == SDL_WINDOWEVENT) {
        switch (e->window.event) {
        case SDL_WINDOWEVENT_MOVED: case SDL_WINDOWEVENT_SIZE_CHANGED:
        case SDL_WINDOWEVENT_MAXIMIZED: case SDL_WINDOWEVENT_RESTORED:
            note_place(w);
            break;
        case SDL_WINDOWEVENT_ENTER:  /* back over the window: the mouse may be wanted */
            pointer_at = SDL_GetTicks();
            break;
        case SDL_WINDOWEVENT_LEAVE:  /* also onto the caption, which is not the client area for Windows */
            if (hover) { hover = 0; app_dirty(); }
            focus_pointer_leave();
            break;
        default: break;
        }
    }
}

void winapp_tick(SDL_Window *w, Uint32 now, int playing)
{
    if (frame_state(w)) app_dirty();          /* the player's bar opened or closed */
    if (playing && !pointer_hidden && now - pointer_at > POINTER_HIDE_MS) pointer_show(0);
    if (playing == (SDL_IsScreenSaverEnabled() == SDL_TRUE)) {
        if (playing) SDL_DisableScreenSaver();
        else SDL_EnableScreenSaver();
    }
}

void winapp_save(SDL_Window *w)
{
    char p[800], b[120];
    Uint32 f = SDL_GetWindowFlags(w);
    int max = (f & (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MINIMIZED)) ? maxed : (f & SDL_WINDOW_MAXIMIZED) != 0;
    int n = snprintf(b, sizeof b, "%d %d %d %d %d %d\n", place.x, place.y, place.w, place.h, is_full(w), max);
    fs_write_atomic(place_file(p, sizeof p), b, (size_t)n);
}

/* ---- caches ---- */

static int to_utf8(const wchar_t *w, char *out, int n)
{
    int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL);
    return k > 0 && k < n;
}

static int to_wide(const char *s, wchar_t *out, int n) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n) > 0; }

/* ---- portable mode ---- */

/* The folder cannot take the data: say so and end. Falling back to %APPDATA% unasked would put a portable copy's
 * sign-in on this PC, the one thing portable.txt asks not to do. */
static void portable_fail(const char *dir)
{
    fprintf(stderr, "winapp: portable data folder %s is not writable\n", dir);
    if (!getenv("SHRUG_SCRIPT") && !getenv("SHRUG_SCRIPT_FILE")) {
        wchar_t wd[700], msg[1400];
        if (!to_wide(dir, wd, 700)) wcscpy(wd, L"?");
        int de = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN;
        _snwprintf(msg, 1400, de
            ? L"ShrugTV kann nicht in seinen Ordner schreiben:\n\n%ls\n\nportable.txt neben shrugtv.exe legt Anmeldung "
              L"und Einstellungen in diesen Ordner. Verschiebe ShrugTV in einen Ordner, in den du schreiben darfst "
              L"(nicht \u201eProgramme\u201c), oder l\u00f6sche portable.txt, dann nutzt ShrugTV den normalen Datenordner."
            : L"ShrugTV cannot write to its folder:\n\n%ls\n\nportable.txt beside shrugtv.exe keeps the sign-in and "
              L"settings in this folder. Move ShrugTV to a folder you may write to (not \u201cProgram Files\u201d), or "
              L"delete portable.txt to use the normal data folder.", wd);
        msg[1399] = 0;
        MessageBoxW(NULL, msg, L"ShrugTV", MB_OK | MB_ICONERROR);
    }
    exit(2);
}

/* data\ and data\cache\ exist and a file can be made in data\ (a read-only folder may still list fine) */
static int portable_writable(const char *data, const char *cache)
{
    char probe[760];
    wchar_t wp[760];
    if (fs_mkdirs(data) || fs_mkdirs(cache)) return 0;
    snprintf(probe, sizeof probe, "%s.write_test", data);
    if (!to_wide(probe, wp, 760)) return 0;
    HANDLE f = CreateFileW(wp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                           NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(f);
    return 1;
}

const char *winapp_portable_dir(void)
{
    static int done;
    static char dir[700];
    if (done) return dir[0] ? dir : NULL;
    done = 1;
    const char *env = getenv("SHRUG_DATA_DIR");
    if (env && *env) return NULL;   /* a test's own folder wins */
    wchar_t wexe[700], wm[760];
    char exe[1400], marker[1500], data[700], cache[720];
    DWORD k = GetModuleFileNameW(NULL, wexe, 700);
    if (!k || k >= 700 || !to_utf8(wexe, exe, sizeof exe) || portable_marker(exe, marker, sizeof marker)) return NULL;
    if (!to_wide(marker, wm, 760) || GetFileAttributesW(wm) == INVALID_FILE_ATTRIBUTES) return NULL;
    if (portable_data_dir(exe, data, sizeof data) || portable_cache_dir(data, cache, sizeof cache)) portable_fail(exe);
    if (!portable_writable(data, cache)) portable_fail(data);
    snprintf(dir, sizeof dir, "%s", data);
    return dir;
}

const char *winapp_cache_dir(void)
{
    static char dir[700];
    if (dir[0]) return dir;
    const char *env = getenv("SHRUG_DATA_DIR");
    const char *portable = winapp_portable_dir();
    if (portable && !portable_cache_dir(portable, dir, sizeof dir)) return dir;   /* made by winapp_portable_dir */
    wchar_t wbase[400];
    char base[600];
    DWORD k = env && *env ? 0 : GetEnvironmentVariableW(L"LOCALAPPDATA", wbase, 400);
    if (k && k < 400 && to_utf8(wbase, base, sizeof base)) {
        snprintf(dir, sizeof dir, "%s\\ShrugTV\\cache\\", base);
        fs_mkdirs(dir);
    } else {
        snprintf(dir, sizeof dir, "%s", app_data_dir());   /* tests, or no local profile: next to the data */
    }
    return dir;
}

static int drop_old(void *ud)
{
    (void)ud;
    static const char *const names[] = { "images", "emotes", "clips" };
    unsigned files = 0;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char d[800];
        wchar_t wd[800], wf[1100];
        fs_join(d, sizeof d, app_data_dir(), names[i]);
        if (!to_wide(d, wd, 800)) continue;
        _snwprintf(wf, 1100, L"%ls\\*", wd);
        wf[1099] = 0;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wf, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            _snwprintf(wf, 1100, L"%ls\\%ls", wd, fd.cFileName);
            wf[1099] = 0;
            if (DeleteFileW(wf)) files++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        RemoveDirectoryW(wd);
    }
    if (files) fprintf(stderr, "winapp: %u old cache files removed from the roaming folder\n", files);
    return 0;
}

void winapp_drop_old_caches(void)
{
    if (!strcmp(winapp_cache_dir(), app_data_dir())) return;   /* the caches live there still */
    /* only under an absolute data folder (SDL's pref path): the "./" fallback would delete next to the program */
    const char *d = app_data_dir();
    int abs = (((d[0] | 32) >= 'a' && (d[0] | 32) <= 'z') && d[1] == ':') || (d[0] == '\\' && d[1] == '\\');
    if (!abs) return;
    SDL_Thread *t = SDL_CreateThread(drop_old, "oldcache", NULL);
    if (t) SDL_DetachThread(t);
}

#else
typedef int winapp_unused;   /* ISO C: no empty translation unit */
#endif
