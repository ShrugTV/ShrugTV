/*
 * Sign-out confirmation (P19; login_misc.md 3.2, settings.md 4.7 and 12.1; Android LogoutActivity, Dialogs.kt:48-101).
 *
 * NAV_SIGNOUT (home nav "Profile" while signed in, settings "Account" once the profile is loaded) opens P12's
 * Confirmation over the caller: "Sign out?", the hint text, "Sign out" then "Cancel", the focus on Cancel, black 70 %
 * scrim. "Sign out" runs logOut(): acc_sign_out(1) forgets both tokens, clears the user fields, sets the logged-out
 * flag and revokes both tokens at Twitch on a worker (P13), then EV_ACCOUNT; the caller stays open and reloads on that
 * event (Android: onRestart). Cancel or Back change nothing. The callback runs only while the caller lives
 * (dialog.h), and logOut does not depend on the caller, so ud stays NULL.
 */
#include "account.h"
#include "dialog.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "tr.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#include <stdlib.h>
#endif

static void on_answer(int choice, const char *text, void *ud)
{
    (void)text; (void)ud;
    if (choice == 1) acc_sign_out(1);
}

REGISTER_ROUTE(NAV_SIGNOUT, signout_route, 10);
void signout_route(const struct NavArg *a)
{
    (void)a;
    dialog_confirm(tr(S_dialog_logout_question), tr(S_dialog_logout_text), tr(S_dialog_logout_confirm),
                   tr(S_dialog_cancel), 1, on_answer, NULL);   /* destructive: red */
}

#ifdef SHRUG_DESKTOP
/* signed_in_is <0|1>: acc_signed_in() now */
REGISTER_TD("signed_in_is", td_signed_in_is);
int td_signed_in_is(const char *args)
{
    int want = args ? atoi(args) : 0;
    int got = acc_signed_in() ? 1 : 0;
    if (got != want) { td_fail("signed_in_is: %d, expected %d", got, want); return 1; }
    return 0;
}
#endif
