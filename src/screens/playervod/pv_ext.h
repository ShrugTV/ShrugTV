/*
 * What P27's VOD mode offers the other player extensions (P34;, cr_P34.md 7). Implemented in
 * playervod.c and pv_draw.c.
 *
 * - A debounced seek series for P34's timeline in the recording.
 * - A seek hook: every seek the mode makes by a seek step, +-10 s, a chapter jump or a pick in its chapters overlay
 *   asks it first. P34 sets it: in the recording of a running live stream a forward seek into its last 30 s goes back
 *   to live at once, like Android's SeekController.seekStep -> LiveRewindController.rewindBy -> planInArchive.
 * - The chapters overlay outside the mode: Android's live bar has "Chapters" (button 4) when the recording of the
 *   stream has chapters. The caller keeps the list alive while the overlay is shown and forwards its PlayerExt's key,
 *   tick and draw; the pick goes back to it (selectChapter -> seekToTimeline).
 */
#ifndef SHRUG_PV_EXT_H
#define SHRUG_PV_EXT_H

#include "keys.h"
#include "types.h"
#include "vodnav.h"

typedef enum { PV_SEEK_STEP, PV_SEEK_RELATIVE, PV_SEEK_CHAPTER } PvSeekKind;

/* from_ms: where the seek starts; target_ms: where it goes (clamped to 0..dur); dur_ms: the pipeline's duration (<= 0
 * unknown). 1 = taken, the mode does not seek. One hook; NULL removes it. */
typedef int (*PvSeekHook)(PvSeekKind kind, long from_ms, long target_ms, long dur_ms);
void pv_set_seek_hook(PvSeekHook hook);

/* A seek series of another extension in the recording the mode plays (P34's timeline row in the archive of a live
 * stream): the same way as the mode's own steps. A remuxed recording sends only the series' last
 * target, PV_SEEK_DEBOUNCE_MS after it or when a held key is released, and tells the bridge first that a newer seek
 * follows; the mode's timeline and position show the target at once. The hook is not asked (the caller planned the
 * seek) and the HUD stays the caller's. Outside the mode a plain media_seek.
 * pv_seek_series_key: the key events of the keys the caller seeks with (repeat marks the series held, the release of a
 * held key sends it); call it for every act of those keys, also those it does not take.
 * pv_seek_pending_ms: the series' target not sent yet, -1 = none (the caller's timeline shows it). */
void pv_seek_series(long target_ms);
void pv_seek_series_key(const KeyEv *k);
long pv_seek_pending_ms(void);

/* opens the chapters overlay for ch[0..n) with the chapter at pos_ms focused and marked; only while the mode does not
 * play (it has its own). The bar closes; Back closes the overlay and shows the bar again; OK closes it and calls
 * pick(index). */
void pv_chapters_show(const VodChapter *ch, int n, long pos_ms, void (*pick)(int idx));
void pv_chapters_hide(void);              /* at once, without the fade (item change, player closed) */
int  pv_chapters_shown(void);             /* 1 = open (not while it fades out) */
int  pv_chapters_key(const KeyEv *k);     /* 1 = taken */
int  pv_chapters_tick(Uint32 now);        /* 1 = redraw */
void pv_chapters_draw(void);

#endif
