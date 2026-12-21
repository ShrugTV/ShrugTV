/* The listener's volume of the Windows app: a level 0..100 and a mute switch, saved in the
 * preferences (pref_win_volume, pref_win_muted: code-only, never exported) and applied at start.
 * The app sets the player's volume itself as well - 0 while it leaves, the heard stream of multiview at 100, the
 * other at 0, the companion's "volume" - so the listener's level is a factor on top: those calls go through vol_main()
 * (and playstart.c's second video through vol_scale()), and media_set_volume() gets vol_scale() of what the app asked
 * for. mpv's volume is already a cubic curve, so a straight factor sounds even. Muting is volume 0, not the player's
 * mute (the page preview uses that one and lifts it when the player takes the stream over).
 * Only the desktop builds scale; on the TV and Android vol_scale() returns its argument and the UI is never shown.
 * Main thread only. */
#ifndef SHRUG_VOLUME_H
#define SHRUG_VOLUME_H

#define VOL_STEP 5

int  vol_ui(void);              /* 1 = the controls exist: a desktop build with the keyboard profile (the Windows app) */
int  vol_level(void);           /* 0..100 */
int  vol_muted(void);           /* the switch only */
int  vol_silent(void);          /* muted or level 0: what the icon shows */
int  vol_scale(int pct);        /* what the player plays at when the app asks for pct (0..100) */
void vol_main(int pct);         /* the app's volume for the main video: media_set_volume(vol_scale(pct)) */
int  vol_logical(void);         /* the last vol_main() value (the companion's "volume") */
void vol_set_level(int pct);    /* the slider: clamps, lifts the mute above 0, saves and applies */
void vol_step(int dir);         /* +1 / -1: to the next multiple of VOL_STEP, lifts the mute, saves and applies */
void vol_toggle_mute(void);     /* unmuting at level 0 comes back at 4 * VOL_STEP */
void vol_reload(void);          /* read the preferences again and apply (testdrive, a settings import) */

#endif
