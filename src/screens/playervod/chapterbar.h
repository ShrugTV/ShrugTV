/* The time bar with chapters, one for recordings (pv_draw.c) and for live rewind (rw_draw.c); two copies until
 * 2026-12-24. Colours over the video, x and w in canvas px, cy = the bar's middle. */
#ifndef SHRUG_CHAPTERBAR_H
#define SHRUG_CHAPTERBAR_H

#include "types.h"
#include "vodnav.h"

/* the track: 6 px, 10 px with focus, round outer ends; what has played in accent, or each
 * chapter in its colour. Returns the played width. */
float chapterbar_track(float x, float w, float cy, int focused, long pos, long dur, const VodChapter *ch, int nch,
                       Argb accent);
float chapterbar_height(int focused);
/* a piece from x0 to x1, y = its top; l, r: round at that end */
void  chapterbar_piece(float x0, float x1, float y, float th, int l, int r, Argb c);
/* the playhead: white, larger with focus, a soft shadow instead of a ring (the app's focus look). Returns its middle
 * from x: played, kept inside the bar. */
float chapterbar_playhead(float x, float w, float cy, int focused, float played);

#endif
