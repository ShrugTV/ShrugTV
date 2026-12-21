/* The listener's volume of the Windows app (volume.h). */
#include "volume.h"
#include "app.h"
#include "keys.h"
#include "media.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"

#include <stdio.h>

static int loaded, level = 100, muted, logical = 100;

static int clamp(int v) { return v < 0 ? 0 : v > 100 ? 100 : v; }

static void load(void)
{
    if (loaded) return;
    loaded = 1;
    level = clamp((int)pref_int(PREF_pref_win_volume));
    muted = pref_bool(PREF_pref_win_muted) ? 1 : 0;
}

int vol_ui(void)
{
#ifdef SHRUG_DESKTOP
    return keys_profile() == KP_KEYBOARD;
#else
    return 0;
#endif
}

int vol_level(void) { load(); return level; }
int vol_muted(void) { load(); return muted; }
int vol_silent(void) { load(); return muted || level == 0; }
int vol_logical(void) { return logical; }

int vol_scale(int pct)
{
    pct = clamp(pct);
#ifdef SHRUG_DESKTOP
    load();
    if (muted) return 0;
    return (pct * level + 50) / 100;
#else
    return pct;
#endif
}

void vol_main(int pct)
{
    logical = clamp(pct);
    media_set_volume(vol_scale(logical));
}

static void apply(void)
{
    media_set_volume(vol_scale(logical));
    ps_second_volume_apply();
    app_dirty();
}

static void save(void)
{
    if (pref_int(PREF_pref_win_volume) != level) pref_set_int(PREF_pref_win_volume, level);
    if (pref_bool(PREF_pref_win_muted) != muted) pref_set_bool(PREF_pref_win_muted, muted);
}

void vol_set_level(int pct)
{
    load();
    level = clamp(pct);
    if (level > 0) muted = 0;
    save();
    apply();
}

void vol_step(int dir)
{
    load();
    if (dir > 0) level = clamp((level / VOL_STEP + 1) * VOL_STEP);
    else if (dir < 0) level = clamp(((level + VOL_STEP - 1) / VOL_STEP - 1) * VOL_STEP);
    muted = 0;
    save();
    apply();
}

void vol_toggle_mute(void)
{
    load();
    if (muted || level == 0) {
        muted = 0;
        if (level == 0) level = 4 * VOL_STEP;
    } else {
        muted = 1;
    }
    save();
    apply();
}

void vol_reload(void)
{
    loaded = 0;
    load();
    apply();
}

/* at start: the saved level for the first stream (media_windows.c keeps it until its player exists) */
REGISTER_INIT(volume_init, INIT_SERVICES + 66);
int volume_init(void)
{
    loaded = 0;
    load();
    if (level != 100 || muted) fprintf(stderr, "volume: %d%s\n", level, muted ? " (muted)" : "");
    vol_main(logical);
    return 0;
}
