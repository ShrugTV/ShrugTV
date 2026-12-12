/*
 * testdrive words of P31 (PC build only; scripts in tests/drive/P31/):
 *   p31_live key=value ...   one newly live followed channel as a poll after the first would hand it on (notify.c
 *                            notify_newly_live): user_id login name game title avatar fav (0/1)
 *   p31_poll                 polls now (net replay or live network; the first answer only takes stock)
 *   p31_fg <0|1>             the app goes to the background / comes back (EV_FOREGROUND as app.c emits it)
 *   p31_is <what> <value>    card (0/1), card_login, cards (shown so far), toast (0/1), ticker (0/1), first (0/1),
 *                            polls (answers taken in), resumed (1 last channel, 2 restored, -1 offline, 0 none),
 *                            written (restore record, 0/1), linger (companion linger armed, 0/1)
 *   p31_crash [signal]       raises a fatal signal (default SIGSEGV) to check last_crash.txt (crash.c); by hand only,
 *                            never in a committed script (the run ends there)
 */
#include "livecard.h"

#include "app.h"
#include "events.h"
#include "reg.h"
#include "testdrive.h"
#include "toast.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int notify__polls(void);
int notify__first(void);
void notify__poll_now(void);
int livecard__shown_total(void);
int startres__resumed(void);
int startres__written(void);
int lifecycle__linger_armed(void);

static void kv(Item *it, const char *a)
{
    const char *eq = strchr(a, '=');
    if (!eq) return;
    size_t k = (size_t)(eq - a);
    const char *v = eq + 1;
#define F(name, field) if (k == strlen(name) && !strncmp(a, name, k)) { snprintf(it->field, sizeof it->field, "%s", v); return; }
    F("user_id", user_id) F("login", login) F("name", name) F("game", game) F("title", title) F("avatar", avatar)
#undef F
    if (k == 3 && !strncmp(a, "fav", 3)) it->favorite = atoi(v) ? 1 : 0;
}

REGISTER_TD("p31_live", td_p31_live);
int td_p31_live(const char *td_args_)
{
    char buf[2048], *argv[16];
    int n = td_args(td_args_, argv, 16, buf, sizeof buf);
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = IT_STREAM;
    it.row = ROW_FOLLOWED_LIVE;
    it.live = 1;
    it.offset_s = it.progress_pct = -1;
    for (int i = 0; i < n; i++) kv(&it, argv[i]);
    notify_newly_live(&it);
    return 0;
}

REGISTER_TD("p31_poll", td_p31_poll);
int td_p31_poll(const char *td_args_)
{
    (void)td_args_;
    notify__poll_now();
    return 0;
}

REGISTER_TD("p31_fg", td_p31_fg);
int td_p31_fg(const char *td_args_)
{
    app_emit(EV_FOREGROUND, atoi(td_args_) ? 1 : 0, NULL, NULL);
    return 0;
}

REGISTER_TD("p31_is", td_p31_is);
int td_p31_is(const char *td_args_)
{
    char buf[512], *argv[4];
    if (td_args(td_args_, argv, 4, buf, sizeof buf) < 2) { td_fail("p31_is <what> <value>"); return 2; }
    const char *w = argv[0], *want = argv[1];
    char got[128] = "";
    Item card;
    if (!strcmp(w, "card")) snprintf(got, sizeof got, "%d", livecard_shown(NULL));
    else if (!strcmp(w, "card_login")) snprintf(got, sizeof got, "%s", livecard_shown(&card) ? card.login : "-");
    else if (!strcmp(w, "cards")) snprintf(got, sizeof got, "%d", livecard__shown_total());
    else if (!strcmp(w, "toast")) snprintf(got, sizeof got, "%d", toast_active());
    else if (!strcmp(w, "ticker")) snprintf(got, sizeof got, "%d", notify_running());
    else if (!strcmp(w, "first")) snprintf(got, sizeof got, "%d", notify__first());
    else if (!strcmp(w, "polls")) snprintf(got, sizeof got, "%d", notify__polls());
    else if (!strcmp(w, "resumed")) snprintf(got, sizeof got, "%d", startres__resumed());
    else if (!strcmp(w, "written")) snprintf(got, sizeof got, "%d", startres__written());
    else if (!strcmp(w, "linger")) snprintf(got, sizeof got, "%d", lifecycle__linger_armed());
    else { td_fail("p31_is: unknown %s", w); return 2; }
    if (strcmp(got, want)) { td_fail("p31_is %s: %s, expected %s", w, got, want); return 1; }
    td_log("p31_is %s = %s", w, got);
    return 0;
}

REGISTER_TD("p31_crash", td_p31_crash);
int td_p31_crash(const char *td_args_)
{
    int sig = td_args_ && *td_args_ ? atoi(td_args_) : SIGSEGV;
    raise(sig);
    return 0;
}
