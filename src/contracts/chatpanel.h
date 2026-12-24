/* CONTRACT v1 - owner: P00b, implemented by P28 (chat view). Destination: src/contracts/chatpanel.h.
 * The chat panel as the player sees it (chat.md 1-4): side-by-side (default) / overlay / transparent layouts,
 * left/right, height, opacity, enter/exit animation, burn-in drift. Lines come from the chat core (chat.h, P17). */
#ifndef SHRUG_CHATPANEL_H
#define SHRUG_CHATPANEL_H

#include "types.h"
#include "model.h"
#include "keys.h"

typedef enum { CHAT_SIDE_BY_SIDE, CHAT_OVERLAY, CHAT_TRANSPARENT } ChatLayout;

void chat_panel_open(const Item *it);         /* live channel, VOD (replay) or clip (clip chat) */
void chat_panel_close(void);
void chat_panel_set_visible(int on);          /* CAPTIONS toggle (not saved) and the bar's Chat button */
int  chat_panel_visible(void);
ChatLayout chat_panel_layout(void);
int  chat_panel_rect(Rectf *out);             /* 1 = visible; the player shrinks the video for side-by-side */
int  chat_panel_tick(Uint32 now);             /* 1 = needs redraw (<= 4/s unless animating) */
void chat_panel_draw(void);
int  chat_panel_key(const KeyEv *k);          /* overlays of the chat (adjust, send) when open */
void chat_panel_vod_position(long ms);        /* VOD chat replay pacer */
void chat_panel_open_adjust(void);            /* "Adjust chat" overlay (bar "More") */
void chat_panel_open_send(void);              /* send message overlay (needs user:write:chat) */
void chat_panel_reload_emotes(void);
float chat_panel_delay_s(void);               /* stats overlay "Chat delay" (chat-v4), -1 none */

/* v1 append: a message written elsewhere, to the live chat that is open, in the name of the
 * signed-in account. ws > 0: on a paired phone (the caller has checked that), no = the page's number of the message;
 * ws 0: in Home Assistant. Main thread. Each one is answered: the phone gets WS "chat_sent" {"n":no,"ok":bool
 * [,"code","text"]}; for Home Assistant a message that was not sent is the event "chat_not_sent" {"code","reason"} and
 * shows on the screen. */
void chat_panel_send(const char *text, unsigned ws, int no);

#endif
