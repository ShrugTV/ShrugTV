/* See winmedia.h. Compiles to nothing outside the Windows app.
 *
 * Windows shows what plays in the volume display, the quick settings and on the lock screen, and sends the media keys
 * of keyboards and headsets there while another window has the focus. A program takes part through the WinRT object
 * SystemMediaTransportControls. The preview of the task bar button gets three buttons as well (ITaskbarList3).
 *
 * Source: the hub's snapshot (hub.h), which the phone page and Home Assistant read too, and the mini player's stream.
 * What a button does goes through the hub's commands, so it works with any page or dialog open.
 *
 * Threads: Windows is only told on a thread of its own, made with the first video, so a slow answer never holds up a
 * frame. Its hidden window stands for the app; it gets a message when the main thread has noted a change (want).
 *
 * The WinRT functions are called by their place in the object's table and combase.dll is opened at run time: the
 * toolchain has no header for them. The places and ids are those of C:\Windows\System32\WinMetadata\Windows.Media.winmd
 * (read 2026-12-23); they are a frozen interface. */
#ifdef SHRUG_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <shobjidl.h>
#undef FW_REGULAR            /* wingdi.h's font weights; text.h has its own */
#undef FW_MEDIUM
#undef FW_SEMIBOLD
#undef FW_BOLD
#undef FW_EXTRABOLD

#include "winmedia.h"
#include "app.h"
#include "hub.h"
#include "keys.h"
#include "media.h"
#include "model.h"
#include "player.h"
#include "strings_ids.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the main thread's side ---- */

enum { CLOSED = 0, PLAYING = 3, PAUSED = 4 };        /* MediaPlaybackStatus */
enum { B_PLAY = 0, B_PAUSE = 1, B_STOP = 2, B_NEXT = 6, B_PREV = 7 };   /* SystemMediaTransportControlsButton */

typedef struct {
    int status, vod;
    int skips;                       /* previous and next do something */
    char title[576], name[96], picture[320];
    char tip[4][64];                 /* the task bar buttons' texts: previous, play, pause, next */
} Now;

static Now now;                      /* what Windows was told last */
static HWND app_window;
static SDL_Thread *thread;
static Uint32 key_at, button_at;     /* the last media key the window got itself, the last one Windows sent on */

static SDL_mutex *lock;
static Now want;                     /* under lock */
static HWND helper;                  /* the thread's window, under lock */

#define M_CHANGED (WM_APP + 1)
#define M_BUTTONS (WM_APP + 2)

static int worker(void *ud);

static void tell(UINT m)
{
    SDL_LockMutex(lock);
    if (helper) PostMessageW(helper, m, 0, 0);       /* else the thread starts and looks by itself */
    SDL_UnlockMutex(lock);
}

static void put(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src); }

static void look(Now *n)
{
    HubState h;
    Item it;
    memset(n, 0, sizeof *n);
    hub_get(&h);
    if (h.player_open && (h.login[0] || h.name[0] || h.vod_id || h.clip[0])) {
        if (h.status == HUB_ENDED || h.status == HUB_ERROR) return;
        n->status = h.paused ? PAUSED : PLAYING;
        n->vod = h.is_vod;
        n->skips = !h.is_clip;
        put(n->title, sizeof n->title, h.title);
        put(n->name, sizeof n->name, h.name[0] ? h.name : h.login);
        put(n->picture, sizeof n->picture, h.avatar_url);
    } else if (mini_current(&it)) {
        n->status = media_state() == MEDIA_PAUSED ? PAUSED : PLAYING;
        put(n->title, sizeof n->title, it.title);
        put(n->name, sizeof n->name, it.name[0] ? it.name : it.login);
        put(n->picture, sizeof n->picture, it.avatar);
    }
}

void winmedia_tick(void *hwnd)
{
    Now n;
    look(&n);
    if (n.status == now.status && n.vod == now.vod && n.skips == now.skips && !strcmp(n.title, now.title) &&
        !strcmp(n.name, now.name) && !strcmp(n.picture, now.picture))
        return;
    int tip[4] = { n.vod ? S_webos_media_prev_chapter : S_webos_media_prev_channel, S_player_btn_play, S_player_btn_pause,
                   n.vod ? S_webos_media_next_chapter : S_webos_media_next_channel };
    for (int i = 0; i < 4; i++) put(n.tip[i], sizeof n.tip[i], tr(tip[i]));
    now = n;
    app_window = hwnd;
    if (!lock) lock = SDL_CreateMutex();
    SDL_LockMutex(lock);
    want = n;
    SDL_UnlockMutex(lock);
    if (!thread) thread = SDL_CreateThread(worker, "winmedia", NULL);
    else tell(M_CHANGED);
}

/* A press in Windows' controls or on the task bar */
static void press(int b)
{
    if (now.status == CLOSED) return;
    if (b == B_NEXT || b == B_PREV) {
        if (now.vod) keys_inject(b == B_NEXT ? K_NEXT : K_PREV, KS_KEYBOARD);     /* chapters */
        else hub_dispatch(b == B_NEXT ? "next" : "previous", NULL);
    } else if (player_is_open()) {
        hub_dispatch(b == B_PLAY ? "play" : "pause", NULL);
    } else if (b == B_PLAY) {        /* the mini player */
        media_resume();
        app_dirty();
    } else {
        media_pause();
        app_dirty();
    }
}

/* With the focus the window may get a media key itself and Windows' controls send the same press: the first one counts */
enum { SAME_KEY_MS = 400 };

static void on_button(void *ud)
{
    if (key_at && SDL_GetTicks() - key_at < SAME_KEY_MS) return;
    button_at = SDL_GetTicks() | 1;
    press((int)(intptr_t)ud);
}

int winmedia_key(const SDL_Event *e)
{
    SDL_Keycode k = e->key.keysym.sym;
    if (e->type != SDL_KEYDOWN || (k != SDLK_AUDIOPLAY && k != SDLK_AUDIOSTOP && k != SDLK_AUDIONEXT && k != SDLK_AUDIOPREV))
        return 0;
    if (button_at && SDL_GetTicks() - button_at < SAME_KEY_MS) return 1;
    key_at = SDL_GetTicks() | 1;
    return 0;
}

enum { T_PREV = 100, T_PLAY, T_NEXT };               /* the task bar buttons' ids */

int winmedia_message(unsigned msg, uintptr_t wp)
{
    static UINT made;
    if (!made) made = RegisterWindowMessageW(L"TaskbarButtonCreated");
    if (msg == made) {               /* at the start, and again when the task bar was restarted */
        if (thread) tell(M_BUTTONS);
        return 0;
    }
    if (msg != WM_COMMAND || HIWORD(wp) != 0x1800 /* THBN_CLICKED */) return 0;
    int id = LOWORD(wp);
    press(id == T_PREV ? B_PREV : id == T_NEXT ? B_NEXT : now.status == PLAYING ? B_PAUSE : B_PLAY);
    return 1;
}

/* ---- the thread's side ---- */

typedef void *Text;                  /* HSTRING, NULL = empty */
static HRESULT (WINAPI *text_make)(const wchar_t *, UINT32, Text *);
static HRESULT (WINAPI *text_free)(Text);
static HRESULT (WINAPI *factory)(Text, const GUID *, void **);

/* function n of a COM object; the arguments' types follow */
#define FN(o, n, ...) ((HRESULT (STDMETHODCALLTYPE *)(void *, __VA_ARGS__))(*(void ***)(o))[n])
#define FN0(o, n) ((HRESULT (STDMETHODCALLTYPE *)(void *))(*(void ***)(o))[n])
static void drop(void *o) { if (o) FN0(o, 2)(o); }

static const GUID ID_INTEROP =   /* ISystemMediaTransportControlsInterop */
    { 0xddb0472d, 0xc911, 0x4a1f, { 0x86, 0xd9, 0xdc, 0x3d, 0x71, 0xa9, 0x5f, 0x5a } };
static const GUID ID_CONTROLS =  /* ISystemMediaTransportControls */
    { 0x99fa3ff4, 0x1742, 0x42a6, { 0x90, 0x2e, 0x08, 0x7d, 0x41, 0xf9, 0x65, 0xec } };
static const GUID ID_PRESSED =   /* TypedEventHandler<SystemMediaTransportControls, ...ButtonPressedEventArgs> */
    { 0x0557e996, 0x7b23, 0x5bae, { 0xaa, 0x81, 0xea, 0x0d, 0x67, 0x11, 0x43, 0xa4 } };
static const GUID ID_URI =       /* IUriRuntimeClassFactory */
    { 0x44a9796f, 0x723e, 0x4fdf, { 0xa2, 0x18, 0x03, 0x3e, 0x75, 0xb0, 0xc0, 0x84 } };
static const GUID ID_STREAM =    /* IRandomAccessStreamReferenceStatics */
    { 0x857309dc, 0x3fbf, 0x4e7d, { 0x98, 0x6f, 0xef, 0x3b, 0x1a, 0x07, 0xa9, 0x64 } };
static const GUID ID_UNKNOWN = { 0, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID ID_AGILE =     /* IAgileObject: the handler may be called from any thread */
    { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
static const GUID ID_TASKBAR = { 0x56fdf344, 0xfd6d, 0x11d0, { 0x95, 0x8a, 0x00, 0x60, 0x97, 0xc9, 0xa0, 0x90 } };
static const GUID ID_TASKBAR3 = { 0xea1afb91, 0x9e28, 0x4b86, { 0x90, 0xe9, 0x9e, 0x9f, 0x8a, 0x5e, 0xef, 0xaf } };

static void *controls, *display, *taskbar;

static Text text(const char *s)
{
    wchar_t w[600];
    Text t = NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 600);
    if (n > 1) text_make(w, (UINT32)(n - 1), &t);
    return t;
}

static void *get_factory(const char *name, const GUID *id)
{
    void *f = NULL;
    Text t = text(name);
    HRESULT e = factory(t, id, &f);
    text_free(t);
    if (e < 0) fprintf(stderr, "winmedia: %s: 0x%08lx\n", name, (unsigned long)e);
    return e < 0 ? NULL : f;
}

/* The handler of ButtonPressed: one, never freed */
static HRESULT STDMETHODCALLTYPE h_query(void *self, const GUID *id, void **out)
{
    int ok = !memcmp(id, &ID_PRESSED, sizeof *id) || !memcmp(id, &ID_UNKNOWN, sizeof *id) || !memcmp(id, &ID_AGILE, sizeof *id);
    *out = ok ? self : NULL;
    return ok ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE h_ref(void *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE h_invoke(void *self, void *sender, void *args)
{
    (void)self; (void)sender;
    int b = -1;
    if (FN(args, 6, int *)(args, &b) >= 0) app_post(on_button, (void *)(intptr_t)b);       /* get_Button */
    return S_OK;
}
static void *const h_table[] = { (void *)h_query, (void *)h_ref, (void *)h_ref, (void *)h_invoke };
static struct { void *const *table; } handler = { h_table };

static int controls_make(void)
{
    void *in = get_factory("Windows.Media.SystemMediaTransportControls", &ID_INTEROP);
    if (!in) return 0;
    HRESULT e = FN(in, 6, HWND, const GUID *, void **)(in, helper, &ID_CONTROLS, &controls);             /* GetForWindow */
    drop(in);
    int64_t token;
    if (e >= 0) e = FN(controls, 8, void **)(controls, &display);                          /* get_DisplayUpdater */
    if (e >= 0) e = FN(controls, 32, void *, int64_t *)(controls, &handler, &token);       /* add_ButtonPressed */
    if (e >= 0) return 1;
    fprintf(stderr, "winmedia: no media controls: 0x%08lx\n", (unsigned long)e);
    drop(display);
    drop(controls);
    controls = display = NULL;
    return 0;
}

/* Windows fetches the channel's picture itself */
static void *picture(const char *url)
{
    if (strncmp(url, "https://", 8)) return NULL;
    void *f = get_factory("Windows.Foundation.Uri", &ID_URI), *uri = NULL, *ref = NULL;
    Text t = text(url);
    if (f) FN(f, 6, Text, void **)(f, t, &uri);                                            /* CreateUri */
    text_free(t);
    drop(f);
    f = uri ? get_factory("Windows.Storage.Streams.RandomAccessStreamReference", &ID_STREAM) : NULL;
    if (f) FN(f, 7, void *, void **)(f, uri, &ref);                                        /* CreateFromUri */
    drop(f);
    drop(uri);
    return ref;
}

static void show(const Now *n)
{
    static Now last;
    if (!controls) return;
    int on = n->status != CLOSED;
    if (on && (strcmp(n->title, last.title) || strcmp(n->name, last.name) || strcmp(n->picture, last.picture))) {
        /* as "music", like the browsers do: every display knows title and artist */
        void *music = NULL, *pic = picture(n->picture);
        /* opened by a link, neither is known at first */
        Text title = text(n->title[0] ? n->title : n->name[0] ? n->name : "ShrugTV"), name = text(n->name);
        FN(display, 7, int)(display, 1);                                                   /* put_Type(Music) */
        if (FN(display, 12, void **)(display, &music) >= 0 && music) {                     /* get_MusicProperties */
            FN(music, 7, Text)(music, title);
            FN(music, 11, Text)(music, name);                                              /* put_Artist */
        }
        FN(display, 11, void *)(display, pic);                                             /* put_Thumbnail */
        FN0(display, 17)(display);                                                         /* Update */
        text_free(title);
        text_free(name);
        drop(pic);
        drop(music);
        last = *n;
    }
    FN(controls, 13, BOOLEAN)(controls, TRUE);                                             /* put_IsPlayEnabled */
    FN(controls, 17, BOOLEAN)(controls, TRUE);                                             /* put_IsPauseEnabled */
    FN(controls, 25, BOOLEAN)(controls, (BOOLEAN)(n->skips != 0));                         /* put_IsPreviousEnabled */
    FN(controls, 27, BOOLEAN)(controls, (BOOLEAN)(n->skips != 0));                         /* put_IsNextEnabled */
    FN(controls, 7, int)(controls, n->status);                                             /* put_PlaybackStatus */
    HRESULT e = FN(controls, 11, BOOLEAN)(controls, (BOOLEAN)on);                          /* put_IsEnabled */
    if (e < 0) fprintf(stderr, "winmedia: 0x%08lx\n", (unsigned long)e);
}

/* ---- the buttons in the task bar's preview ---- */

/* previous, play, pause, next on 16 x 16 units, white or black on nothing */
static HICON glyph(int what, int px, int light)
{
    size_t size = 40 + (size_t)px * (size_t)px * 4 + (size_t)((px + 31) / 32 * 4) * (size_t)px;
    BYTE *b = calloc(1, size);
    if (!b) return NULL;
    BITMAPINFOHEADER *h = (BITMAPINFOHEADER *)b;
    h->biSize = 40;
    h->biWidth = px;
    h->biHeight = 2 * px;            /* the picture and an empty mask */
    h->biPlanes = 1;
    h->biBitCount = 32;
    for (int i = 0; i < px * px * 16; i++) {         /* 4 x 4 points per pixel */
        int x = i / 16 % px, y = i / 16 / px;
        float u = (x + (i % 4 + 0.5f) / 4) * 16 / px, v = (y + (i / 4 % 4 + 0.5f) / 4) * 16 / px;
        float d = v < 8 ? 8 - v : v - 8, l = what == 0 ? 16 - u : u;
        int in = what == 1 ? u > 4.5f && u < 13 - d * 1.55f
               : what == 2 ? d < 5 && ((u > 4 && u < 7) || (u > 9 && u < 12))
               : d < 5 && ((l > 3 && l < 10.5f - d * 1.5f) || (l > 11 && l < 13));
        BYTE *q = b + 40 + ((px - 1 - y) * px + x) * 4;
        q[0] = q[1] = q[2] = light ? 0 : 255;
        if (in) q[3] = (BYTE)(q[3] > 239 ? 255 : q[3] + 16);
    }
    HICON i = CreateIconFromResourceEx(b, (DWORD)size, TRUE, 0x00030000, px, px, LR_DEFAULTCOLOR);
    free(b);
    return i;
}

static void buttons(const Now *n, int anew)
{
    static HICON icon[4];
    static int light = -1, added;
    if (!taskbar || (n->status == CLOSED && !added)) return;
    DWORD l = 0, size = sizeof l;    /* the task bar is bright: dark signs */
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &l, &size);
    if ((int)l != light) {
        light = (int)l;
        for (int i = 0; i < 4; i++) {
            if (icon[i]) DestroyIcon(icon[i]);
            icon[i] = glyph(i, GetSystemMetrics(SM_CXSMICON), light);
        }
    }
    THUMBBUTTON b[3];
    memset(b, 0, sizeof b);
    for (int i = 0; i < 3; i++) {
        int g = i == 0 ? 0 : i == 2 ? 3 : n->status == PLAYING ? 2 : 1;
        b[i].dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        b[i].iId = (UINT)(T_PREV + i);
        b[i].hIcon = icon[g];
        MultiByteToWideChar(CP_UTF8, 0, n->tip[g], -1, b[i].szTip, 260);
        b[i].dwFlags = n->status == CLOSED ? THBF_HIDDEN : i != 1 && !n->skips ? THBF_DISABLED : THBF_ENABLED;
    }
    /* once per task bar button, changed from then on */
    HRESULT e = FN(taskbar, added && !anew ? 16 : 15, HWND, UINT, THUMBBUTTON *)(taskbar, app_window, 3, b);
    if (!added || e < 0) fprintf(stderr, "winmedia: task bar buttons: 0x%08lx\n", (unsigned long)e);
    if (e >= 0) added = 1;
}

/* ---- the thread ---- */

static LRESULT CALLBACK helper_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m != M_CHANGED && m != M_BUTTONS) return DefWindowProcW(h, m, wp, lp);
    static Now n;
    SDL_LockMutex(lock);
    n = want;
    SDL_UnlockMutex(lock);
    if (m == M_CHANGED) show(&n);
    buttons(&n, m == M_BUTTONS);
    return 0;
}

static int worker(void *ud)
{
    (void)ud;
    Uint32 t = SDL_GetTicks();
    HMODULE c = LoadLibraryA("combase.dll");
    HRESULT (WINAPI *start)(int) = NULL;
    HRESULT (WINAPI *create)(const GUID *, void *, DWORD, const GUID *, void **) = NULL;
#define L(v, name) *(void **)&v = c ? (void *)GetProcAddress(c, name) : NULL
    L(start, "RoInitialize");
    L(factory, "RoGetActivationFactory");
    L(text_make, "WindowsCreateString");
    L(text_free, "WindowsDeleteString");
    L(create, "CoCreateInstance");
#undef L
    WNDCLASSW k;
    memset(&k, 0, sizeof k);
    k.lpfnWndProc = helper_proc;
    k.hInstance = GetModuleHandleW(NULL);
    k.lpszClassName = L"ShrugTV.media";
    RegisterClassW(&k);
    HWND h = CreateWindowExW(0, k.lpszClassName, L"ShrugTV", WS_POPUP, 0, 0, 0, 0, NULL, NULL, k.hInstance, NULL);
    if (!h || !start || !factory || !text_make || !text_free || !create || start(0 /* RO_INIT_SINGLETHREADED */) < 0) {
        fprintf(stderr, "winmedia: Windows has no media controls\n");
        return 0;
    }
    SDL_LockMutex(lock);
    helper = h;
    SDL_UnlockMutex(lock);
    int ok = controls_make();
    if (create(&ID_TASKBAR, NULL, 1 /* CLSCTX_INPROC_SERVER */, &ID_TASKBAR3, &taskbar) < 0 || FN0(taskbar, 3)(taskbar) < 0)
        taskbar = NULL;              /* HrInit */
    helper_proc(h, M_CHANGED, 0, 0);
    fprintf(stderr, "winmedia: media controls %s, task bar %s after %u ms\n", ok ? "on" : "off", taskbar ? "on" : "off",
            (unsigned)(SDL_GetTicks() - t));
    MSG q;
    while (GetMessageW(&q, NULL, 0, 0) > 0) DispatchMessageW(&q);
    return 0;
}

#else
typedef int winmedia_unused;         /* ISO C: no empty translation unit */
#endif
