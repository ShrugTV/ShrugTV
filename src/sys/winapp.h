/* What a Windows program needs around the core; Windows app only, main thread. */
#ifndef SHRUG_WINAPP_H
#define SHRUG_WINAPP_H

#include <SDL2/SDL.h>

/* Before anything is opened: 1 = ShrugTV runs already and took over the launch parameters, this process ends. */
int  winapp_handed_over(const char *params);
SDL_Window *winapp_window(void);            /* the window where it was left, full screen included */
void winapp_toggle_fullscreen(SDL_Window *w);
void winapp_event(SDL_Window *w, const SDL_Event *e);   /* every event: pointer, window place */
void winapp_tick(SDL_Window *w, Uint32 now, int playing);   /* hides the pointer, keeps the display on while playing */
void winapp_save(SDL_Window *w);            /* before the window goes */

#endif
