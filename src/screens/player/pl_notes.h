/* Package-local header of the player's notes and cards, beside player_int.h: what pl_cards.c
 * adds for the note stack (notestack.h), the raid card's buttons and the status card's pills. */
#ifndef SHRUG_PL_NOTES_H
#define SHRUG_PL_NOTES_H

#include "keys.h"
#include "types.h"

/* drawn after the control bar (P1: its gradient greyed the cards), or under the switcher while it
 * is open: the centre column (seek HUD, status card, loading ring) and the note stack top right */
void pl_cards_draw_top(Rectf va);
/* opens this frame's note stack before the extensions draw, so the live card (livecard.c, a PlayerExt) takes a slot
 * like the raid card; nothing with the rest screen up */
void pl_cards_stack_open(void);
/* Left/Right in the picture between the raid card's buttons or the status card's pills; 1 = used. At the first or
 * last one the key is not used, so Left/Right still zap from the default focus. */
int  pl_cards_key(const KeyEv *k);
void pl_raid_ok(void);                     /* OK on the raid card: the focused button (Join by default) */

/* player.c: the HUD text is a note for the stack (a zap note, a quality note), not a seek target or the channel name in
 * the centre */
int pl_hud_is_note(void);

#endif
