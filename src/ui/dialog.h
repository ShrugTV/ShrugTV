/* CONTRACT v1 - owner: P00b, implemented by P12. Destination: src/ui/dialog.h.
 * Modal dialogs (settings.md 4, login_misc.md 5): each pushes an SCR_MODAL|SCR_OVERLAY|SCR_SCRIM screen. The callback
 * runs on the main thread after the dialog closed, and only if the screen that opened it is still alive
 * (nav_alive of the opener's gen), so late callbacks never touch a freed page. Consequence for ud: it must belong to
 * the opener (its state, or freed in its leave()), never heap memory that only done() frees.
 * All strings (title, text, labels, fmt) are copied; the caller's buffers may go away after the call. */
#ifndef SHRUG_DIALOG_H
#define SHRUG_DIALOG_H

#include "types.h"

enum { DLG_CANCEL = -1 };

/* choice: DLG_CANCEL or the picked index / 1 for "yes"; text: dialog_text result (NULL otherwise). */
typedef void (*DialogDone)(int choice, const char *text, void *ud);

/* The Confirmation of settings.md 4.7: yes, then Cancel, focus on Cancel, black 70 % over everything (no platform
 * dim). destructive has no look (Android's Confirmation has no destructive colour); no NULL = dialog_cancel. */
void dialog_confirm(const char *title, const char *text, const char *yes, const char *no, int destructive,
                    DialogDone done, void *ud);
/* Guide/info dialog with one OK button; answers 1 for OK. */
void dialog_info(const char *title, const char *text, DialogDone done, void *ud);
/* Choice list with the stored value focused and checked. side = 1: SideDialog (settings.md 4: card left-aligned 32 px
 * from the left edge, vertically centred, NO scrim, so a pinned preview stays visible); 0 = centred with scrim. */
void dialog_choice(const char *title, const char *const *labels, int n, int selected, int side,
                   DialogDone done, void *ud);
/* Number picker (min..max step), value shown with fmt (e.g. "%d %%"); result = the value. With min <= -1 the value
 * -1 cannot be told from DLG_CANCEL (no Android number range goes below 20). */
void dialog_number(const char *title, int value, int min, int max, int step, const char *fmt,
                   DialogDone done, void *ud);
/* Text entry on the on-screen keyboard (osk.h layout), max_u16 = Android's length limit in UTF-16 units. */
void dialog_text(const char *title, const char *initial, int osk_layout, int max_u16, DialogDone done, void *ud);
int  dialog_open(void);           /* a dialog is on top */

/* v1 append (P12, cr_P12.md 1) */
/* Live choice (settings.md 4.1, only pref_theme_* keys on a preview page): focus(index) runs on the main thread for the
 * first focus and for every move, while the opener is alive; Back answers DLG_CANCEL (the caller writes back). */
typedef void (*DialogFocus)(int index, void *ud);
void dialog_choice_live(const char *title, const char *const *labels, int n, int selected, int side,
                        DialogFocus focus, DialogDone done, void *ud);
/* Reset-page confirmation (settings.md 4.5): SurfaceHigh card 520 dp with the dim; Cancel first and focused, then the
 * Bold yes button; answers 1 or DLG_CANCEL. */
void dialog_ask(const char *title, const char *text, const char *yes, DialogDone done, void *ud);
/* NumberDialog with NumberInput's default: an empty or unparsable text counts as `standard` (Save, step). */
void dialog_number_ex(const char *title, int value, int min, int max, int step, int standard, const char *fmt,
                      DialogDone done, void *ud);
/* dialog_text: OR into osk_layout to mask the field (PasswordVisualTransformation, pref_mqtt_password). */
enum { DLG_TEXT_MASKED = 0x100 };

#endif
