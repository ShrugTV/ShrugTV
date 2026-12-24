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
#include "winmedia.h"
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
static void window_look(HWND h);

/* SCREEN_W/SCREEN_H of the Windows app (types.h): the UI's viewport of the last layout, at least 1920x1080 */
int shrug_screen_w = 1920, shrug_screen_h = 1080;

/* A test run nobody sees (SHRUG_HIDDEN=1): the window is never shown, takes no focus and has no button in the task bar,
 * while the app treats it like a visible one. win_minimise (below) plays the minimised state. */
static int test_hidden(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("SHRUG_HIDDEN"); on = e && *e == '1'; }
    return on;
}
static int test_minimised;

int winapp_unseen(SDL_Window *w)
{
    if (!w) return 0;
    if (test_hidden()) return test_minimised;
    return (SDL_GetWindowFlags(w) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0;
}

void winapp_raise(SDL_Window *w)
{
    if (!w || test_hidden()) return;
    SDL_ShowWindow(w);
    SDL_RestoreWindow(w);
    SDL_RaiseWindow(w);
}

/* ---- a drawing surface for a second thread (winapp.h) ----
 * A window class of its own: FindWindowA (winapp_handed_over) looks for the app's. gdi32 and opengl32 are loaded by SDL's
 * OpenGL window, the program does not link them. */
static BOOL (WINAPI *wgl_current)(HDC, HGLRC);

static HWND hidden_window(HDC *dc)
{
    WNDCLASSW c;
    memset(&c, 0, sizeof c);
    c.style = CS_OWNDC;
    c.lpfnWndProc = DefWindowProcW;
    c.hInstance = GetModuleHandleW(NULL);
    c.lpszClassName = L"ShrugTV.video";
    RegisterClassW(&c);
    HWND h = CreateWindowExW(0, c.lpszClassName, L"", WS_POPUP, 0, 0, 8, 8, NULL, NULL, c.hInstance, NULL);
    *dc = h ? GetDC(h) : NULL;
    return h;
}

void *winapp_gl_surface(SDL_Window *w)
{
    typedef int (WINAPI *GetFormat)(HDC);
    typedef int (WINAPI *Describe)(HDC, int, UINT, PIXELFORMATDESCRIPTOR *);
    typedef BOOL (WINAPI *SetFormat)(HDC, int, const PIXELFORMATDESCRIPTOR *);
    HMODULE gdi = GetModuleHandleA("gdi32.dll"), gl = GetModuleHandleA("opengl32.dll");
    SDL_SysWMinfo wi;
    SDL_VERSION(&wi.version);
    if (!gdi || !gl || !SDL_GetWindowWMInfo(w, &wi) || wi.subsystem != SDL_SYSWM_WINDOWS) return NULL;
    GetFormat get = (GetFormat)(void *)GetProcAddress(gdi, "GetPixelFormat");
    Describe describe = (Describe)(void *)GetProcAddress(gdi, "DescribePixelFormat");
    SetFormat set = (SetFormat)(void *)GetProcAddress(gdi, "SetPixelFormat");
    wgl_current = (BOOL (WINAPI *)(HDC, HGLRC))(void *)GetProcAddress(gl, "wglMakeCurrent");
    if (!get || !describe || !set || !wgl_current) return NULL;
    HDC dc;
    HWND h = hidden_window(&dc);
    PIXELFORMATDESCRIPTOR pfd;
    int f = get(wi.info.win.hdc);
    if (!dc || !f || !describe(wi.info.win.hdc, f, sizeof pfd, &pfd) || !set(dc, f, &pfd)) {
        fprintf(stderr, "winapp: no second drawing surface (error %lu)\n", (unsigned long)GetLastError());
        if (h) DestroyWindow(h);
        return NULL;
    }
    return dc;
}

int winapp_gl_use(void *surface, void *context) { return wgl_current && wgl_current((HDC)surface, (HGLRC)context); }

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

/* Windows' "Animation effects" switched off (Settings > Accessibility): "Animations: From the skin" stands still then
 * */
static int no_motion(void)
{
    BOOL on = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) && !on;
}

/* window.txt: "x y w h full maximised colour" of the normal window, the colour is the page's as rrggbb; files of 3.3.0
 * lack the last two fields, those up to 3.8.0 the last one */
static struct { SDL_Rect r; int full, max, known; unsigned colour; } left = { .colour = 0x0B0A12 /* the default skin's */ };

static void read_left(void)
{
    char p[800];
    char *s = fs_read_all(place_file(p, sizeof p), NULL);
    int n = s ? sscanf(s, "%d %d %d %d %d %d %x", &left.r.x, &left.r.y, &left.r.w, &left.r.h, &left.full, &left.max,
                       &left.colour) : 0;
    free(s);
    left.known = n >= 5 && left.r.w >= 320 && left.r.h >= 180;
}

/* ---- the start ----
 * SDL can show a window only when the graphics driver is up (0.2 to 0.4 s, over a second on a busy PC), and that window
 * is black until the first frame. One thread starts the driver while the main thread reads settings and opens the
 * libraries. A second one shows a plain window in the page's colour where the app's will come and removes it once the
 * app has drawn (after 10 s in any case: minimised, the app draws nothing). No plain window at the very first start,
 * whose place nobody knows, and when a shortcut asks for a minimised start. */
static SDL_sem *driver_up;           /* posted when the driver is */
static SDL_atomic_t plain_tid;       /* the plain window's thread, 0 = no such window (yet) */
static SDL_atomic_t drawn;
static Uint32 start_at;

static HWND plain_window(void)
{
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    GetStartupInfoW(&si);
    WORD how = si.dwFlags & STARTF_USESHOWWINDOW ? si.wShowWindow : SW_SHOWNORMAL;
    if (how == SW_SHOWMINIMIZED || how == SW_MINIMIZE || how == SW_SHOWMINNOACTIVE || test_hidden() || !left.known)
        return NULL;
    RECT r = { left.r.x, left.r.y, left.r.x + left.r.w, left.r.y + left.r.h }, bar = { r.left, r.top, r.right, r.top + 40 }, c;
    MONITORINFO mi = { sizeof mi, { 0 }, { 0 }, 0 };
    if (!GetMonitorInfoW(MonitorFromRect(&bar, MONITOR_DEFAULTTONEAREST), &mi) || !IntersectRect(&c, &bar, &mi.rcWork) ||
        c.right - c.left < 120 || c.bottom - c.top < 20)
        return NULL;                 /* winapp_window will not put it there either */
    if (left.full) r = mi.rcMonitor;
    else if (left.max) r = mi.rcWork;
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    HBRUSH (WINAPI *brush)(COLORREF) = gdi ? (HBRUSH (WINAPI *)(COLORREF))(void *)GetProcAddress(gdi, "CreateSolidBrush") : NULL;
    WNDCLASSW k;
    memset(&k, 0, sizeof k);
    k.lpfnWndProc = DefWindowProcW;
    k.hInstance = GetModuleHandleW(NULL);
    k.hCursor = LoadCursorA(NULL, IDC_APPSTARTING);
    k.hbrBackground = brush ? brush(RGB(left.colour >> 16 & 255, left.colour >> 8 & 255, left.colour & 255)) : NULL;
    k.lpszClassName = L"ShrugTV.start";
    if (!k.hbrBackground || !RegisterClassW(&k)) return NULL;
    /* over the app's own window, which comes to the front black; no button in the task bar, never the focus. Shown
     * without ShowWindow: the shortcut's wish (above) is for the first call of that, SDL's. */
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, k.lpszClassName, L"", WS_POPUP, r.left,
                             r.top, r.right - r.left, r.bottom - r.top, NULL, NULL, k.hInstance, NULL);
    if (!h) return NULL;
    if (!left.full && !left.max) window_look(h);
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(h);                 /* painted now: nobody reads its messages while the driver loads */
    return h;
}

static int plain_run(void *ud)
{
    (void)ud;
    HWND h = plain_window();
    if (!h) return 0;
    fprintf(stderr, "boot: plain window after %u ms\n", (unsigned)(SDL_GetTicks() - start_at));
    SDL_AtomicSet(&plain_tid, (int)GetCurrentThreadId());
    SetTimer(h, 1, 10000, NULL);
    MSG m;
    while (!SDL_AtomicGet(&drawn) && GetMessageW(&m, NULL, 0, 0) > 0 && m.message != WM_TIMER) DispatchMessageW(&m);
    HMODULE dwm = GetModuleHandleA("dwmapi.dll");
    HRESULT (WINAPI *flush)(void) = dwm ? (HRESULT (WINAPI *)(void))(void *)GetProcAddress(dwm, "DwmFlush") : NULL;
    for (int i = 0; flush && i < 2; i++) flush();        /* until the app's frame is on the screen */
    DestroyWindow(h);
    return 0;
}

/* Starts the driver as SDL does it for its first OpenGL window: a hidden window, a pixel format, a context that is used
 * once. All of it goes again, the driver stays; SDL then needs 35 to 110 ms instead of 340 to 530. */
static int driver_run(void *ud)
{
    (void)ud;
    HMODULE gdi = LoadLibraryA("gdi32.dll"), gl = LoadLibraryA("opengl32.dll");
    int (WINAPI *choose)(HDC, const PIXELFORMATDESCRIPTOR *) = NULL;
    BOOL (WINAPI *set)(HDC, int, const PIXELFORMATDESCRIPTOR *) = NULL;
    HGLRC (WINAPI *make)(HDC) = NULL;
    BOOL (WINAPI *current)(HDC, HGLRC) = NULL, (WINAPI *drop)(HGLRC) = NULL;
#define L(v, lib, name) *(void **)&v = lib ? (void *)GetProcAddress(lib, name) : NULL
    L(choose, gdi, "ChoosePixelFormat");
    L(set, gdi, "SetPixelFormat");
    L(make, gl, "wglCreateContext");
    L(current, gl, "wglMakeCurrent");
    L(drop, gl, "wglDeleteContext");
#undef L
    HDC dc;
    HWND h = hidden_window(&dc);
    PIXELFORMATDESCRIPTOR f;
    memset(&f, 0, sizeof f);
    f.nSize = sizeof f;
    f.nVersion = 1;
    f.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    f.iPixelType = PFD_TYPE_RGBA;
    f.cColorBits = 32;
    int n = dc && choose && set && make && current && drop ? choose(dc, &f) : 0;
    HGLRC rc = n && set(dc, n, &f) ? make(dc) : NULL;
    if (rc) {
        current(dc, rc);
        current(NULL, NULL);
        drop(rc);
    }
    if (h) DestroyWindow(h);
    fprintf(stderr, "boot: graphics driver up after %u ms\n", (unsigned)(SDL_GetTicks() - start_at));
    SDL_SemPost(driver_up);
    return 0;
}

void winapp_start(void)
{
    /* as the hint of app_run has SDL do it, before the first window of this process */
    BOOL (WINAPI *aware)(HANDLE) =
        (BOOL (WINAPI *)(HANDLE))(void *)GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext");
    if (aware) aware((HANDLE)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */);
    start_at = SDL_GetTicks();       /* SDL's clock starts with its first use: before there is a second thread */
    read_left();
    driver_up = SDL_CreateSemaphore(0);
    SDL_Thread *t = driver_up ? SDL_CreateThread(driver_run, "driver", NULL) : NULL;
    if (t) SDL_DetachThread(t);
    else driver_up = NULL;
    t = SDL_CreateThread(plain_run, "plainwin", NULL);
    if (t) SDL_DetachThread(t);
}

void winapp_drawn(void)
{
    SDL_AtomicSet(&drawn, 1);
    int t = SDL_AtomicGet(&plain_tid);
    if (t) PostThreadMessageW((DWORD)t, WM_QUIT, 0, 0);
}

SDL_Window *winapp_window(void)
{
    theme_system_still(no_motion());           /* before theme_init: the first frame knows it */
    if (left.known) {
        /* only where a display still shows enough of the title bar */
        SDL_Rect bar = { left.r.x, left.r.y, left.r.w, 40 }, b, c;
        for (int i = 0; i < SDL_GetNumVideoDisplays(); i++)
            if (!SDL_GetDisplayUsableBounds(i, &b) && SDL_IntersectRect(&bar, &b, &c) && c.w >= 120 && c.h >= 20) {
                place = left.r;
                break;
            }
    }
    int full = left.full;
    maxed = left.max != 0;
    /* SDL 2.32 makes a borderless window a bare popup unless told otherwise: caption, system menu and thick frame
     * keep snapping, Win+arrows, the minimise animation and resizing */
    SDL_SetHint("SDL_BORDERLESS_WINDOWED_STYLE", "1");
    SDL_SetHint("SDL_BORDERLESS_RESIZABLE_STYLE", "1");
    if (test_hidden()) full = maxed = 0;         /* both would show it */
    if (driver_up) SDL_SemWait(driver_up);
    SDL_Window *w = SDL_CreateWindow("ShrugTV", place.x, place.y, place.w, place.h, SDL_WINDOW_RESIZABLE |
                                     SDL_WINDOW_BORDERLESS | SDL_WINDOW_OPENGL | (full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) |
                                     (test_hidden() ? SDL_WINDOW_HIDDEN : 0));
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
    if (winmedia_message(m, wp)) return 0;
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

/* Windows 11: dark frame, rounded corners and the shadow (older versions ignore the attributes) */
static void window_look(HWND h)
{
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    DwmSetAttr set = dwm ? (DwmSetAttr)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL;
    if (!set) return;
    BOOL dark = TRUE;
    int round = 2;                                         /* DWMWCP_ROUND */
    COLORREF border = RGB(0x2A, 0x2A, 0x30);
    set(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    set(h, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round);
    set(h, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof border);
}

static void frame_setup(SDL_Window *w)
{
    frame_win = w;
    SDL_SysWMinfo wi;
    SDL_VERSION(&wi.version);
    if (!SDL_GetWindowWMInfo(w, &wi) || wi.subsystem != SDL_SYSWM_WINDOWS) return;
    hwnd = wi.info.win.window;
    sdl_proc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)frame_proc);
    window_look(hwnd);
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
        case SDL_WINDOWEVENT_FOCUS_GAINED:   /* perhaps back from Windows' settings */
            theme_system_still(no_motion());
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
    /* a test nobody sees must not take the keyboard's media keys (tools/test_win_media.py asks for it) */
    static int media = -1;
    if (media < 0) media = !test_hidden() || getenv("SHRUG_MEDIA_KEYS");
    if (media) winmedia_tick(hwnd);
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
    int n = snprintf(b, sizeof b, "%d %d %d %d %d %d %06x\n", place.x, place.y, place.w, place.h, is_full(w), max,
                     (unsigned)(T.c.background & 0xFFFFFFu));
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

const char *winapp_backup_dir(void)
{
    static char dir[720];
    const char *env = getenv("SHRUG_DATA_DIR"), *portable = winapp_portable_dir();
    if (env && *env) return NULL;
    wchar_t wbase[400];
    char base[600];
    DWORD k = portable ? 0 : GetEnvironmentVariableW(L"LOCALAPPDATA", wbase, 400);
    if (portable) snprintf(dir, sizeof dir, "%scopy\\", portable);
    else if (k && k < 400 && to_utf8(wbase, base, sizeof base)) snprintf(dir, sizeof dir, "%s\\ShrugTV\\backup\\", base);
    return dir[0] ? dir : NULL;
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

#ifdef SHRUG_DESKTOP
/* Words for test runs of the Windows app (docs/arch/windows.md, "Hidden test runs"):
 *   media_url <url>       the player loads exactly that address, past Twitch and the bridge (tools/test_win_tls.py)
 *   media_info <title>|<channel>|<picture's https address>   of what plays: signed out, a recording opened by link has
 *                         none (tools/test_win_media.py)
 *   win_minimise on|off   the hidden test window counts as minimised, as if the user had done it
 *   win_size <w> <h>      its size in pixels */
#include "media.h"
#include "player.h"
#include "reg.h"
#include <stdio.h>
#include <string.h>

REGISTER_TD("media_url", td_media_url);
int td_media_url(const char *td_args_)
{
    if (!td_args_ || !*td_args_) return 1;
    media_play(td_args_);
    return 0;
}

REGISTER_TD("media_info", td_media_info);
int td_media_info(const char *td_args_)
{
    Item it;
    if (!td_args_ || !player_current(&it) ||
        sscanf(td_args_, "%575[^|]|%95[^|]|%319s", it.title, it.name, it.avatar) != 3)
        return 1;
    player_item_changed(&it);
    return 0;
}

REGISTER_TD("win_minimise", td_win_minimise);
int td_win_minimise(const char *td_args_)
{
#ifdef SHRUG_WINDOWS
    if (!td_args_ || !test_hidden()) return 1;
    test_minimised = !strcmp(td_args_, "on");
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_WINDOWEVENT;
    e.window.windowID = SDL_GetWindowID(frame_win);
    e.window.event = test_minimised ? SDL_WINDOWEVENT_MINIMIZED : SDL_WINDOWEVENT_RESTORED;
    return SDL_PushEvent(&e) == 1 ? 0 : 1;
#else
    (void)td_args_;
    return 1;
#endif
}

REGISTER_TD("win_size", td_win_size);
int td_win_size(const char *td_args_)
{
#ifdef SHRUG_WINDOWS
    int w, h;
    if (!td_args_ || !test_hidden() || sscanf(td_args_, "%d %d", &w, &h) != 2) return 1;
    SDL_SetWindowSize(frame_win, w, h);
    return 0;
#else
    (void)td_args_;
    return 1;
#endif
}
#endif
