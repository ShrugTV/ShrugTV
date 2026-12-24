/* What a Windows program needs around the core; Windows app only, main thread unless noted. */
#ifndef SHRUG_WINAPP_H
#define SHRUG_WINAPP_H

#include <SDL2/SDL.h>

/* Before anything is opened: 1 = ShrugTV runs already and took over the launch parameters, this process ends. */
int  winapp_handed_over(const char *params);
/* Next: one thread starts the graphics driver, another shows a plain window in the page's colour
 * where the app's will come. winapp_window waits for the driver, winapp_drawn (after the first present) takes the plain
 * window away. */
void winapp_start(void);
void winapp_drawn(void);
SDL_Window *winapp_window(void);            /* the window where it was left: maximised and full screen included */
void winapp_toggle_fullscreen(SDL_Window *w);
void winapp_raise(SDL_Window *w);           /* shown, restored and in front */
/* A second drawing surface for a GL context used in another thread (media_windows.c): Windows wants
 * a device context of its own per drawing thread. Main thread; a hidden window with w's pixel format, NULL = failed.
 * winapp_gl_use, in that thread: makes the SDL_GLContext current on it (NULL ends it), 1 = done. */
void *winapp_gl_surface(SDL_Window *w);
int  winapp_gl_use(void *surface, void *context);
int  winapp_unseen(SDL_Window *w);          /* 1 = minimised or hidden: nobody sees a picture drawn now */
void winapp_event(SDL_Window *w, const SDL_Event *e);   /* every event: pointer, window place */
/* playing: a video plays on a visible player screen (not a page's preview): hides the pointer when it rests, keeps
 * the display on */
void winapp_tick(SDL_Window *w, Uint32 now, int playing);
void winapp_save(SDL_Window *w);            /* before the window goes */
/* Own title bar. Before a frame: the canvas (logical size) and the UI's viewport for this
 * window, the bar as a strip above the UI on pages, over the picture on the player's screen (video), none in full
 * screen. The UI takes the window's shape and the "Interface size" (SCREEN_W/SCREEN_H, #624, #630); EV_UI_RESIZE
 * follows a change. */
void winapp_layout(SDL_Window *w, SDL_Renderer *r, int video);
void winapp_draw_bar(SDL_Renderer *r);      /* after the page and the toasts, before the video is composed */
int  winapp_mouse(SDL_Window *w, const SDL_Event *e);   /* 1 = a mouse event of the bar: not the page's */
/* Any thread after the first call (app_run makes it at the start): where disposable data goes (pictures, emote
 * lists, clip pools), ends with '\\'. %LOCALAPPDATA%\ShrugTV\cache\, not the roaming data folder; with
 * SHRUG_DATA_DIR (tests) that folder; portable: <exe folder>\data\cache\. */
const char *winapp_cache_dir(void);
/* The second copy of the data (datamirror.c): %LOCALAPPDATA%\ShrugTV\backup\, portable
 * <exe folder>\data\copy\; NULL with SHRUG_DATA_DIR (tests) or without a local profile. Main thread. */
const char *winapp_backup_dir(void);
/* Portable mode: with portable.txt beside shrugtv.exe (and no SHRUG_DATA_DIR) the data folder
 * <exe folder>\data\ (made, and checked writable: otherwise a message and the process ends), else NULL. Decided at
 * the first call (winapp_handed_over), the same answer from any thread afterwards. With it the cache is
 * <exe folder>\data\cache\ and the update notice names the ZIP instead of Chocolatey. */
const char *winapp_portable_dir(void);
/* Once at the start: removes the caches older versions kept in the roaming data folder (images, emotes, clips),
 * on a thread of its own. Settings and sign-in stay. */
void winapp_drop_old_caches(void);

#endif
