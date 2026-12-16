/* The Windows build's additions to media.h: the picture is drawn by the app itself, behind the
 * UI in the same window. Called by app.c only, main thread. */
#ifndef SHRUG_MEDIA_WINDOWS_H
#define SHRUG_MEDIA_WINDOWS_H

#include <SDL2/SDL.h>

void media_windows_bind(SDL_Window *w, SDL_Renderer *r);   /* once, after the renderer exists */
void media_compose(void);      /* after the UI is drawn, before the present: the video where the UI left alpha 0 */
void media_presented(void);    /* after the present */

#endif
