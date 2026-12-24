/*
 * What the app says when Twitch ends the sign-in while it runs (account.h acc_login_dead).
 *
 * The home page says it itself (the hero, hero.c). Any other page gets one dialog per lost sign-in, "Sign in again" or
 * "Later" with the focus on "Later". It never comes over a running picture, the start or another overlay: it waits
 * until a page is free, looking every 2 s only while it waits. The side chat of a running stream gets one line instead
 * of silence: reading goes on, writing needs a new sign-in.
 *
 * Also here: the hint after a sign-out Twitch could not be told about (EV_ACC_REVOKE_OPEN).
 */
#include "account.h"
#include "app.h"
#include "dialog.h"
#include "events.h"
#include "player.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "toast.h"
#include "tr.h"

#include <string.h>

/* chatpanel.c (P28): the side chat runs for a live channel; a line of the client itself, its text as given */
int  cp_is_live(void);
void cp_add_system_line(int sys, const char *text);

#define LOOK_MS 2000u
#define HINT_MS 8000

static AppTimer timer;            /* the dialog waits for a free page */

static void on_answer(int choice, const char *text, void *ud)
{
    (void)text; (void)ud;
    if (choice == 1) nav_go(NAV_LOGIN, NULL);
}

static void look(void *ud)
{
    (void)ud;
    timer = 0;
    if (!acc_login_dead()) return;
    const ScreenDef *d = nav_top() ? nav_top()->def : NULL;
    const char *name = d && d->name ? d->name : "";
    if (!strcmp(name, "home") || !strcmp(name, "login")) return;      /* says it itself; already on the way back in */
    if (!d || !(d->flags & SCR_OPAQUE) || (d->flags & SCR_VIDEO) || !strcmp(name, "splash") || player_is_open() ||
        !app_foreground()) {
        timer = app_timer(LOOK_MS, look, NULL);
        return;
    }
    dialog_confirm(tr(S_webos_signin_expired_title), tr(S_webos_signin_expired_text), tr(S_webos_signin_again),
                   tr(S_update_later), 0, on_answer, NULL);
}

static void on_account(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (timer) app_timer_cancel(timer);
    timer = 0;
    if (a || !acc_login_dead()) return;
    if (cp_is_live()) cp_add_system_line(0, tr(S_webos_signin_chat_expired));
    look(NULL);
}

static void on_revoke_open(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data; (void)ud;
    toast_hint(tr(S_webos_signin_revoke_open), HINT_MS);
}

REGISTER_INIT(signin_notice_init, INIT_SCREENS + 40);
int signin_notice_init(void)
{
    app_listen(EV_ACCOUNT, on_account, NULL);
    app_listen(EV_ACC_REVOKE_OPEN, on_revoke_open, NULL);
    return 0;
}
