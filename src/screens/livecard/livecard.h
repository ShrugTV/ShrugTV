/* Package header of P31 (notify and lifecycle; not a contract: only P31's own files include it).
 *   quiet.c      pure rules: quiet hours (QuietHours.kt), the live card gate (LiveCardGate.kt)
 *   notify.c     the live ticker (LiveNotificationTicker.kt): 60 s poll of the followed live streams while in front,
 *                newly live channels and the category changes of the favorites
 *   livecard.c   the "X is live" card inside the player (a PlayerExt; PlayerCards.kt, PlayerCardsController.kt)
 *   startres.c   "Open the last channel on start" (StartResume.kt) and the 15 min player restore (PlayerRestore)
 *   lifecycle.c  foreground/background: ticker on/off, companion linger 120 s (login_misc-29)
 *   crash.c      last_crash.txt on a fatal signal or exception (CrashReporter.kt); crash.h
 *   crashwatch.c the freeze watchdog, the hint at the next start, GET /api/crash */
#ifndef SHRUG_LIVECARD_H
#define SHRUG_LIVECARD_H

#include "model.h"

enum {
    LIVECARD_GAP_MS = 120000,     /* LiveCardGate.MIN_GAP_MS */
    LIVECARD_SHOW_MS = 10000,     /* LiveCardGate.SHOW_SECONDS */
    NOTIFY_POLL_MS = 60000,       /* LiveNotificationTicker.POLL_INTERVAL_MS */
    COMPANION_LINGER_MS = 120000, /* Companion.LINGER_MS */
    RESTORE_WINDOW_MS = 15 * 60000 /* PlayerRestore.RESUME_WINDOW_MS */
};

/* quiet.c */
int  quiet_is_quiet(int enabled, long long from, long long to, int hour);
int  livecard_gate(long long now_ms, long long last_ms, long long channel_id, long long current_id, int other_card_up);
/* "Only for these categories": list = names separated by commas (or semicolons), "" = every
 * category. An entry fits a name that has it at the start of a word, in any case: "dota" fits "Dota 2", "art" does not
 * fit "Smart". */
int  category_wanted(const char *list, const char *name);

/* notify.c */
void notify_start(void);              /* startTicker: no-op while running; first poll at once */
void notify_stop(void);               /* stopTicker: the known set and the first-poll flag stay (6.1) */
int  notify_running(void);
/* One newly live channel of a poll (after the first): hub event, EV_NOTIFY, then card or toast by the settings. */
void notify_newly_live(const Item *it);

/* One poll answer: the first one only takes stock, later ones are compared with it (takes nothing out of l). */
void notify_answer(ItemList *l);

/* livecard.c: offers a channel to the open player's card, "is live" or, with category, "switched category"; 1 = shown,
 * 0 = refused by the gate (dropped, no toast) */
int  livecard_offer(const Item *it, int category);
int  livecard_shown(Item *out);       /* 1 = a card is up (copied when out != NULL) */

/* startres.c (pure parts, tests/test_startres.c) */
int  startres_valid_login(const char *login, char *out, size_t n);       /* 1 = valid, out = trimmed lower case */
int  startres_should_resume(int enabled, int already_done, int fresh, int launcher, const char *saved_login);
int  startres_restore_ok(long long left_at_ms, long long now_ms);        /* PlayerRestore.resume */
int  startres_is_launcher_start(const char *launch_params);              /* no deep link target in the parameters */
void startres_remember(const Item *it);                                  /* StartResume.remember */

/* lifecycle.c */
void lifecycle_foreground(int on);    /* EV_FOREGROUND, also for testdrive */

#endif
