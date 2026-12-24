/* The muted preview on the pages (Android HeroPreview.kt, ClipPreview.kt): the stream of the home
 * hero, the focused clip of the clips page. The page says each tick what it would show and where; after 800 ms of rest
 * it plays in the one player under a hole in the page, and the still picture fades out over it. Main thread only. */
#ifndef SHRUG_PREVIEW_H
#define SHRUG_PREVIEW_H

#include "types.h"
#include "model.h"

/* it: a live stream or clip, NULL = nothing. owner: the page (Screen.gen), so a page that goes does not end the next
 * one's. window: the whole 16:9 picture in frame px (parts outside the hole are covered by the page). loop: a clip
 * repeats; else preview_ended() tells its end. Cheap when nothing changed. The settings are read here. */
void  preview_want(unsigned owner, const Item *it, Rectf window, int loop);
/* 0 = draw the picture only .. 1 = only the video: the page punches its hole (gfx_punch) when > 0 and draws the picture
 * with 1 - this over it. */
float preview_shown(unsigned owner);
/* v1 append: 1 = the preview the page wants plays, or its start is due or under way; 0 = the still
 * picture stays (switched off, failed, nobody there, the player is busy). Up to date after the tick's preview_want. */
int   preview_coming(unsigned owner);
int   preview_ended(unsigned owner);           /* 1 once per end of a clip that does not loop */
int   preview_tick(Uint32 now);                /* app.c, after ps_tick; 1 = redraw */
void  preview_user_key(void);                  /* keys.c: somebody is there (an unwatched preview ends) */

#endif
