/* The empty and error state of a page (H8): centred in the page's free area a symbol (96 px,
 * textMuted), a heading (20 sp SemiBold, text), one line (13 sp, textMuted, wrapped to two lines at most) and one main
 * button (the shared w_button, BTN_PRIMARY). Replaces the start-aligned one-sentence StatusNote on the clips,
 * categories and statistics pages; loading stays a single muted line in the same place.
 * Texts: the page's existing sentence is split after its first sentence ("No clips found." / "Try a longer
 * period ..."), so no language needs new strings; a single sentence becomes the heading alone. */
#ifndef SHRUG_EMPTYSTATE_H
#define SHRUG_EMPTYSTATE_H

#include "types.h"
#include "focus.h"
#include "icons.h"
#include "widgets.h"

typedef struct {
    NoteKind kind;
    IconId icon;                  /* the page's symbol for empty (IC_NONE = none); an error shows the reload symbol */
    const char *empty_text;       /* NOTE_EMPTY: the page's sentence(s) */
    const char *error_text;       /* NOTE_ERROR: NULL = status_error */
    const char *button;           /* NOTE_EMPTY: a main button's label, NULL = none; NOTE_ERROR always has "Try again"
                                     unless no_retry is set */
    int no_retry;
} EmptyState;

/* Height the state takes in a column of width w (for a page that lays out below it). */
float w_empty_state_height(const EmptyState *e, float w);
/* Draws it centred in area (area.h <= its height: from area.y down). Returns the button's top y (0 = no button) in
 * *btn_y when given, and the height used. */
float w_empty_state(FocusId btn_id, const EmptyState *e, Rectf area, int focused, int pressed, float *btn_y);

#endif
