/*
 * Unit test of the Windows app's volume (src/play/volume.c): the saved level and mute come back
 * from the preferences, the app's own volume (multiview, leaving) is scaled by the listener's level, steps land on
 * multiples of 5 and lift the mute, unmuting at 0 comes back at 20, the slider clamps, and every change reaches the
 * player (main and second video) and the preferences. The player, the preferences and the key profile are faked.
 */
#define SDL_MAIN_HANDLED   /* a plain main(), not SDL_main */
#include "volume.h"
#include "app.h"
#include "keys.h"
#include "media.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"

#include <stdio.h>
#include <string.h>

/* ---- fakes ---- */
static long long st_volume = 100, st_volume_writes;
static int st_muted, st_muted_writes, media_vol = -1, second_applies;

long long pref_int(PrefId id) { return id == PREF_pref_win_volume ? st_volume : 0; }
int pref_bool(PrefId id) { return id == PREF_pref_win_muted ? st_muted : 0; }
void pref_set_int(PrefId id, long long v) { if (id == PREF_pref_win_volume) { st_volume = v; st_volume_writes++; } }
void pref_set_bool(PrefId id, int v) { if (id == PREF_pref_win_muted) { st_muted = v; st_muted_writes++; } }
void media_set_volume(int pct) { media_vol = pct; }
void ps_second_volume_apply(void) { second_applies++; }
KeyProfile keys_profile(void) { return KP_KEYBOARD; }
void app_dirty(void) {}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int volume_init(void);

int main(void)
{
    /* the saved state comes back at start and goes to the player at once */
    st_volume = 40;
    st_muted = 0;
    volume_init();
    CHECK(vol_level() == 40 && !vol_muted() && media_vol == 40);
    CHECK(vol_ui());

    /* the app's own volume is a factor under the listener's: leaving 0, multiview's heard stream 100 */
    vol_main(0);
    CHECK(media_vol == 0 && vol_logical() == 0);
    vol_main(100);
    CHECK(media_vol == 40 && vol_logical() == 100);
    CHECK(vol_scale(50) == 20 && vol_scale(0) == 0 && vol_scale(150) == 40 && vol_scale(-3) == 0);

    /* steps land on multiples of 5, saved and applied to both videos */
    second_applies = 0;
    vol_step(1);
    CHECK(vol_level() == 45 && st_volume == 45 && media_vol == 45 && second_applies == 1);
    vol_set_level(47);
    vol_step(1);
    CHECK(vol_level() == 50);
    vol_set_level(47);
    vol_step(-1);
    CHECK(vol_level() == 45);
    vol_step(-1);
    CHECK(vol_level() == 40);

    /* the top and the bottom hold */
    vol_set_level(98);
    vol_step(1);
    CHECK(vol_level() == 100);
    vol_step(1);
    CHECK(vol_level() == 100 && media_vol == 100);
    vol_set_level(3);
    vol_step(-1);
    CHECK(vol_level() == 0 && media_vol == 0 && vol_silent() && !vol_muted());
    vol_step(-1);
    CHECK(vol_level() == 0);

    /* mute: the player gets 0, the level stays; a step lifts it; nothing is written when nothing changed */
    vol_set_level(60);
    vol_toggle_mute();
    CHECK(vol_muted() && vol_silent() && vol_level() == 60 && media_vol == 0 && st_muted == 1);
    CHECK(vol_scale(100) == 0);
    vol_main(100);
    CHECK(media_vol == 0);
    vol_toggle_mute();
    CHECK(!vol_muted() && media_vol == 60 && st_muted == 0);
    vol_toggle_mute();
    vol_step(-1);
    CHECK(!vol_muted() && vol_level() == 55 && media_vol == 55);
    long long w = st_volume_writes;
    int mw = st_muted_writes;
    vol_set_level(55);
    CHECK(st_volume_writes == w && st_muted_writes == mw);

    /* unmuting at level 0 comes back at 20; the slider above 0 lifts the mute, at 0 it keeps it */
    vol_set_level(0);
    vol_toggle_mute();
    CHECK(!vol_muted() && vol_level() == 20 && media_vol == 20);
    vol_toggle_mute();
    vol_set_level(0);
    CHECK(vol_muted());
    vol_set_level(30);
    CHECK(!vol_muted() && vol_level() == 30 && media_vol == 30);
    vol_set_level(250);
    CHECK(vol_level() == 100);
    vol_set_level(-5);
    CHECK(vol_level() == 0);

    /* garbage in the preferences is clamped; vol_reload reads them again */
    st_volume = 900;
    st_muted = 1;
    vol_reload();
    CHECK(vol_level() == 100 && vol_muted() && media_vol == 0);
    st_volume = -20;
    st_muted = 0;
    vol_reload();
    CHECK(vol_level() == 0 && !vol_muted());

    if (fails) { printf("test_volume: %d FAILED\n", fails); return 1; }
    printf("test_volume: all passed\n");
    return 0;
}
