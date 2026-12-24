/* CONTRACT v1 - owner: P00b, implemented by P12. Destination: src/ui/toast.h.
 * Glass toasts (login_misc.md 6.3, settings.md 4.8): card #EB16161C, stroke 1 dp = 2 px #1FFFFFFF, radius 16 dp =
 * 32 px (fixed, not cornerScale); HINT, SYSTEM and MINIMAL SemiBold, DETAILED's first line Bold; channel name in
 * accent; layouts HINT (bottom centre), MINIMAL, DETAILED (avatar + title), SYSTEM (Android system-toast equivalent,
 * 3.5 s bottom centre: companion "phone connected", hub notify without a player). Positions 0..6 as
 * display_notification_position with no x offset (ToastNotification.kt L127: corner toasts sit flush with the
 * screen edge), y unchanged. An empty text shows nothing (MINIMAL and DETAILED build theirs from `name`).
 * Queue: one toast at a time, each for its full duration (TOAST_QUEUE_POLICY 1 in toast.c, decided 2026-12-08,
 *; 0 = Android's effective behaviour: timer from creation, at most LENGTH_LONG 3.5 s). `tag` drops a toast while
 * one with the same tag is queued or shown.
 * Toasts are not screens: app.c calls toast_draw() after the screen stack; they never take keys. */
#ifndef SHRUG_TOAST_H
#define SHRUG_TOAST_H

#include "types.h"

typedef enum { TOAST_HINT, TOAST_MINIMAL, TOAST_DETAILED, TOAST_SYSTEM } ToastLayout;

typedef struct {
    ToastLayout layout;
    int position;                 /* 0..6 (prefs_notification_position), ignored for HINT/SYSTEM */
    int duration_ms;              /* pref_notification_duration for live toasts */
    int font_sp;                  /* prefs_notification_font_size (14..25), 0 = layout default */
    int animation;                /* accepted and ignored: ToastNotification never reads pref_notification_animation,
                                     every toast uses the system toast fade */
    const char *name;             /* channel name (accent), may be NULL */
    const char *text;             /* HINT, SYSTEM: the text; MINIMAL, DETAILED: the first line with \x01 where the
                                     channel's name goes, NULL = "<name> is live" */
    const char *title;            /* detailed: stream title */
    const char *avatar_url;       /* detailed: avatar */
    const char *tag;              /* one per tag at a time (one toast per channel); NULL = none */
} ToastSpec;

void toast_show(const ToastSpec *t);          /* copies everything */
void toast_hint(const char *text, int ms);    /* settings action hints */
void toast_system(const char *text);          /* 3.5 s, bottom centre */
void toast_clear(void);
int  toast_active(void);
int  toast_tick(Uint32 now);                  /* app.c; 1 = needs redraw */
void toast_draw(void);                        /* app.c, after the screen stack */

#endif
