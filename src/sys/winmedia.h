/* What plays, in Windows' own media controls; Windows app only, main thread. See winmedia.c. */
#ifndef SHRUG_WINMEDIA_H
#define SHRUG_WINMEDIA_H

#include <SDL2/SDL.h>
#include <stdint.h>

void winmedia_tick(void *hwnd);              /* every loop step: tells Windows what changed; hwnd: the app's window */
int  winmedia_key(const SDL_Event *e);       /* every key: 1 = a media key that came through Windows' controls already */
int  winmedia_message(unsigned msg, uintptr_t wp);   /* the window's messages: 1 = a click on a task bar button */

#endif
