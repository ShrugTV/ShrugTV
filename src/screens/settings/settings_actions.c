/*
 * What OK on a settings action row does (P29; settings.md 6.5; Android ui/tv/settings/SettingsActions.kt).
 *
 * The screen-side actions (row order, theme reset, developer mode, debug page, clear recording history, phone pairing
 * screens) run here; the actions the companion page can also start (SettingsApi.BROWSER_ACTIONS) are REGISTER_ACTION
 * handlers, so /api/settings/action and the TV run the same code: pref_clear_caches,
 * pref_live_channel_history_clear_history and pref_notification_test are registered in this file;
 * pref_mqtt_status and pref_companion_disconnect belong to their services (P33, P15/P30) and fall back to Android's
 * answer while those are missing. Hints are 2 s toasts (SettingsActions.hint, ToastNotification at position 5).
 * The three click counters are process-wide like Android's static fields: leaving the settings keeps them.
 */
#include "settings_int.h"

#include "app.h"
#include "dialog.h"
#include "img.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scr.h"
#include "settings_model.h"
#include "store.h"
#include "strings_ids.h"
#include "theme.h"
#include "toast.h"
#include "tr.h"

#define EMOTE_ANIM_DECLS_ONLY
#include "emote_anim.c"       /* ea_clear: the animated emotes (P36) */

#include <stdio.h>
#include <string.h>

#define MOVE_PREFIX "pref_row_move_"
#define HINT_MS 2000

static int version_clicks, build_type_clicks, build_variant_clicks;

/* HomeRowOrder.moveUp (settings_model.c, P14's package function, offered for this action in docs/arch/P14.md): one
 * place up, the first row goes to the end; always the complete order of all 11 ids */
void sm_row_move_up(const char *saved, const char *id, char *out, size_t n);

static void move_up(const char *id)
{
    char out[256];
    sm_row_move_up(pref_str(PREF_pref_row_order), id, out, sizeof out);
    if (out[0]) pref_set_str(PREF_pref_row_order, out);
}

static void hint(const char *text) { if (text && *text) toast_hint(text, HINT_MS); }

/* ---- REGISTER_ACTION handlers (also reached from the companion page) ---- */

/* Pictures and the saved home screen (SettingsActions.clearCaches); everything comes back when it is needed. */
REGISTER_ACTION("pref_clear_caches", sa_clear_caches);
int sa_clear_caches(const char *akey, char *msg, size_t n)
{
    (void)akey;
    img_clear_cache();
    ea_clear();
    homecache_clear();
    snprintf(msg, n, "%s", tr(S_settings_caches_cleared));
    return 1;
}

REGISTER_ACTION("pref_live_channel_history_clear_history", sa_clear_live_history);
int sa_clear_live_history(const char *akey, char *msg, size_t n)
{
    (void)akey;
    livehist_clear();
    snprintf(msg, n, "%s", tr(S_settings_live_history_cleared));
    return 1;
}

/* A test live notice with the current notification settings: type 1 = the detailed card, else the plain one with
 * "TestMessage" (SettingsActions.testNotification). The avatar is Android's bundled channel_logo; none here. */
REGISTER_ACTION("pref_notification_test", sa_notification_test);
int sa_notification_test(const char *akey, char *msg, size_t n)
{
    (void)akey;
    if (n) msg[0] = 0;
    ToastSpec t;
    memset(&t, 0, sizeof t);
    int type = (int)pref_int(PREF_prefs_notification_type);
    t.layout = type == 1 ? TOAST_DETAILED : TOAST_MINIMAL;
    t.position = (int)pref_int(PREF_prefs_notification_position);
    t.duration_ms = (int)pref_int(PREF_pref_notification_duration);
    t.font_sp = (int)pref_int(PREF_prefs_notification_font_size);
    t.animation = (int)pref_int(PREF_pref_notification_animation);
    t.name = "TestMessage";
    t.title = type == 1 ? tr(S_test_detailed_title) : NULL;
    toast_show(&t);
    return 1;
}

/* ---- the screen-side actions ---- */

static int registered(const char *key, char *msg, size_t n)
{
    for (int i = 0; i < reg_n_actions; i++)
        if (reg_actions[i].key && !strcmp(reg_actions[i].key, key)) return reg_actions[i].fn(key, msg, n);
    return -1;
}

static void vod_cleared(int choice, const char *text, void *ud)
{
    (void)text; (void)ud;
    if (choice != 1) return;
    vodhist_clear();
    toast_system(tr(S_dialog_vod_history_cleared));
}

static void developer_mode(int on)
{
    pref_set_bool(PREF_pref_developer_mode, on);
    hint(tr(on ? S_settings_developer_mode_on : S_settings_developer_mode_off));
}

int sa_run(struct Screen *s, const char *key)
{
    (void)s;
    if (!key || !*key) return 0;
    if (!strncmp(key, MOVE_PREFIX, sizeof MOVE_PREFIX - 1)) { move_up(key + sizeof MOVE_PREFIX - 1); return 1; }
    if (!strcmp(key, "pref_row_order_reset")) {
        pref_remove(PREF_pref_row_order);
        hint(tr(S_settings_row_order_reset_done));
        return 1;
    }
    if (!strcmp(key, "pref_theme_reset")) { theme_reset_overrides(); return 1; }
    if (!strcmp(key, "pref_companion_pair") || !strcmp(key, "pref_companion_backup")) { nav_go(NAV_PAIR, NULL); return 1; }
    if (!strcmp(key, "pref_companion_devices")) { nav_go(NAV_DEVICES, NULL); return 1; }
    if (!strcmp(key, "pref_clear_vod_history")) {
        /* ClearHistoryActivity: the confirmation of settings.md 4.7, focus on Cancel */
        dialog_confirm(tr(S_dialog_vod_history_question), tr(S_dialog_vod_history_text),
                       tr(S_dialog_vod_history_confirm), tr(S_dialog_cancel), 1, vod_cleared, NULL);
        return 1;
    }
    if (!strcmp(key, "pref_version_code")) {
        if (++version_clicks == 6) { version_clicks = 0; developer_mode(1); }
        return 1;
    }
    if (!strcmp(key, "pref_buildType")) {
        if (++build_type_clicks == 6) { build_type_clicks = 0; developer_mode(0); }
        return 1;
    }
    if (!strcmp(key, "pref_buildVariant")) {
        if (++build_variant_clicks == 3) { build_variant_clicks = 0; dbg_open(); }
        return 1;
    }
    char msg[256] = "";
    int r = registered(key, msg, sizeof msg);
    if (r >= 0) { hint(msg); return r; }
    /* Android's answers while the owning service is not ported yet */
    if (!strcmp(key, "pref_mqtt_status")) {
        char t[128];
        TRF(t, sizeof t, S_settings_mqtt_status_value, TA_S("off"));
        hint(t);
        return 1;
    }
    if (!strcmp(key, "pref_companion_disconnect")) { hint(tr(S_settings_companion_disconnect)); return 1; }
    if (!strcmp(key, "pref_request_draw_over_permission")) { hint(tr(S_settings_permission_granted)); return 1; }
    return 0;                                              /* pref_user_id, pref_version_name, ...: nothing */
}
