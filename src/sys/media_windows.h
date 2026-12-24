/* The Windows build's additions to media.h: the picture is drawn by the app itself, behind the
 * UI in the same window. Called by app.c only, main thread. */
#ifndef SHRUG_MEDIA_WINDOWS_H
#define SHRUG_MEDIA_WINDOWS_H

#include <SDL2/SDL.h>

void media_windows_bind(SDL_Window *w, SDL_Renderer *r);   /* once, after the renderer exists */
void media_compose(void);      /* after the UI is drawn, before the present: the video where the UI left alpha 0 */

/* The neighbour buffered ahead, Windows only, main thread, used by playstart.c:
 * media_warm(url)        the second player plays url muted and unseen at the live edge (NULL stops it); 0 = not now:
 *                        multiview holds the second player, the window is minimised, or url already failed there
 * media_warm_plays(url)  1 = the warm player plays url (its local playlist stays valid while it plays)
 * media_play of the warm url takes that player over (sound, window, picture at once) instead of loading anew. */
int media_warm(const char *url);
int media_warm_plays(const char *url);

/* Between media_windows.c and hlsbridge_windows.c, any thread */
int bridge__win_lead(int slot);   /* the start lead in segments of the slot's last live resolve (bridge_set_live_lead) */

/* Pure helpers, in every build (they sit outside media_windows.c's #ifdef; tests/test_media_windows.c):
 * mpvw_lead_index    FFmpeg's live_start_index for a lead: -2 with low latency, otherwise -3, FFmpeg's own default
 * mpvw_start_pdt     the program date of the segment FFmpeg starts a live playlist with (that index), 0 = none
 * mpvw_bridge_status the local server's status line for Twitch's answer: 401/403/404/410 pass through, no answer at
 *                    all is 504, the rest 502
 * mpvw_cause_line    1 if an mpv log line names a cause (HTTP error, failed to open, codec, timed out ...)
 * mpvw_cert_line     1 if it says that the server's certificate was refused
 * mpvw_pic_plan      what the picture thread does when mpv woke it: PIC_DRAW a picture, PIC_TAKE
 *                    mpv's frame without drawing it, PIC_NONE. fresh: mpv has a new frame; redraw: the current one is
 *                    wanted again (another size, back in sight); seen: somebody sees it and a texture is free;
 *                    ui_first: the last picture was slow and the UI wants to draw, so this one is left out; since_ms:
 *                    the time since the last picture, every_ms: at most one in that time (0 = each frame)
 * mpvw_pic_slow_ms   from when on a picture is slow, at that screen refresh: 30 ms, at least two and a half refreshes
 * mpvw_error_text    "mpv: <what> (<cause>)" for playerr.c: URLs cut out (they carry the token), FFmpeg's
 *                    "HTTP error 403" as "HTTP 403", a 504 also as "timed out" */
int         mpvw_lead_index(int lead);
double      mpvw_start_pdt(const char *text, int lead);
const char *mpvw_bridge_status(long status, int answered);
int         mpvw_cause_line(const char *line);
int         mpvw_cert_line(const char *line);
typedef enum { PIC_NONE, PIC_TAKE, PIC_DRAW } PicPlan;
PicPlan     mpvw_pic_plan(int fresh, int redraw, int seen, int ui_first, unsigned since_ms, unsigned every_ms);
unsigned    mpvw_pic_slow_ms(int hz);
void        mpvw_error_text(const char *what, const char *cause, char *out, size_t n);

#endif
