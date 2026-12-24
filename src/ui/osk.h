/* CONTRACT v1 - owner: P00b, implemented by P12. Destination: src/ui/osk.h.
 * On-screen keyboard (search, settings text/colour code, chat send, player search). Native webOS apps get no system
 * IME for SDL (browse-8, to be confirmed on the TV by P37), so the port keeps its own keyboard; a physical keyboard
 * and the phone's text field feed osk_text(). Layout and focus behaviour: browse.md 3.2. */
#ifndef SHRUG_OSK_H
#define SHRUG_OSK_H

#include "types.h"
#include "keys.h"

enum { OSK_LETTERS, OSK_NUMBERS, OSK_HEX, OSK_SEARCH };
#define OSK_TEXT_MAX 512

typedef struct {
    char text[OSK_TEXT_MAX];
    int cursor;                   /* byte offset */
    int row, col;                 /* focused key */
    int layout;                   /* OSK_* */
    int shift, symbols;
    int max_u16;                  /* 0 = OSK_TEXT_MAX */
} Osk;

void  osk_init(Osk *o, int layout, const char *initial, int max_u16);
enum { OSK_NONE, OSK_CHANGED, OSK_SUBMIT, OSK_LEAVE_UP, OSK_LEAVE_DOWN, OSK_MOVED };
int   osk_key(Osk *o, const KeyEv *k);                 /* OK presses the focused key on KA_CLICK; the remote's digits
                                                          type digits */
int   osk_text(Osk *o, const char *utf8);              /* OSK_CHANGED when text was inserted; drops control
                                                          characters, keeps only digits for OSK_NUMBERS */
/* Draws the keyboard panel only (840 px wide, 480 px for four rows); the caller draws the text field and usually
 * puts the panel at (540, 1080 - osk_height). Returns the height. */
float osk_draw(Osk *o, float x, float y, int focused);
float osk_height(const Osk *o);
/* v1 append. Every key is a pointer hit of its own, the panel between them none.
 * osk_click_beside: k is the first arrow of a click beside the open keyboard (at its usual place): the caller hides
 * the keyboard and swallows k, the click goes on from the field, which must then report its own hit rect.
 * osk_paste: Ctrl+V of a PC keyboard puts the clipboard at the cursor (OSK_CHANGED; line breaks become spaces). */
int   osk_click_beside(const Osk *o, const KeyEv *k);
int   osk_paste(Osk *o, const KeyEv *k);

#endif
