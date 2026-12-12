/* CONTRACT v1 - owner: P00b, implemented by P10. Destination: src/ui/widgets.h.
 * Basic widgets with the Android geometry of theme.md 5, settings.md 3/4, browse.md 0.4, player_live.md 3.
 * Every function draws immediately from caches and returns the width (or height) it used; nothing is retained
 * except the focus animation keyed by FocusId. Texts are passed in already translated (tr()). */
#ifndef SHRUG_WIDGETS_H
#define SHRUG_WIDGETS_H

#include "types.h"
#include "focus.h"
#include "icons.h"

/* ---- ShrugButton / ShrugChip and the player's round buttons ---- */
typedef enum {
    BTN_PLAIN,          /* surfaceHigh glass pill */
    BTN_SELECTED,       /* selected frame (category tabs, settings choice) */
    BTN_PRIMARY,        /* accent fill, onAccent text ("Watch", "Sign in") */
    BTN_GLASS,          /* player bar: glass over video (TV theme) */
    BTN_WHITE,          /* ink fill, background-coloured content in every state (Widgets.kt whiteButton) */
    BTN_DIALOG          /* plain tv-material Buttons of the settings dialogs (settings.md 4: glass 0.14 / text,
                           focused ink / background, scale 1.1, no frame); the confirmations of 4.7 are BTN_PLAIN */
} BtnKind;

typedef struct {
    const char *label;            /* NULL = icon only */
    IconId icon;                  /* IC_NONE = text only */
    BtnKind kind;
    float sp;                     /* 0 = kind default */
    float pad_h_dp, pad_v_dp;     /* 0 = kind default */
    float min_w_dp, min_h_dp;     /* 0 = kind default */
    int bold;
    int disabled;                 /* drawn at 0.4, still focusable where Android allows it */
    int start;                    /* content at the start instead of centred: the full-width chips of a choice list
                                     (ChoiceMenu, ref 39; appended 2026-12-08) */
} ButtonSpec;

float w_button_width(const ButtonSpec *b);
float w_button(FocusId id, const ButtonSpec *b, float x, float y, int focused, int pressed);   /* returns width */
float w_chip(FocusId id, const char *label, int selected, float x, float y, int focused);
/* Player bar round button (compact 40 px / full 44 px icons, player_live.md 3.5). No scale and no glow; disabled at
 * alpha 0.35 (PlayerControlsOverlay.kt L577); active has no look on Android. */
float w_round_button(FocusId id, IconId icon, float x, float y, float diameter_px, int focused, int active,
                     int disabled);

/* ---- badges, pills, progress, status ---- */
float w_live_badge(float x, float y, int grey);            /* tr(S_home_live_badge) measured; grey = #5C5C66 when behind
                                                              live (PlayerStreamInfo.kt L133) */
float w_pill(const char *text, IconId icon, float x, float y);   /* 8 sp SemiBold white on #A6000000, r 3 dp */
void  w_progress(Rectf r, float frac, Argb track, Argb fill);
typedef enum { NOTE_LOADING, NOTE_EMPTY, NOTE_ERROR } NoteKind;
/* StatusNote: loading / empty (empty_text) / error (status_error) with "Try again" (focused when retry_focused).
 * cx is the note's LEFT edge: StatusNote is a start-aligned Column at every Android call site. Height. */
float w_status_note(FocusId retry_id, NoteKind kind, const char *empty_text, float cx, float y, int retry_focused);

/* ---- settings list rows (ListItem look, settings.md 3) ---- */
typedef struct {
    const char *title, *desc, *value;   /* value right-aligned, capped at 340 px */
    IconId icon;
    int chevron;                        /* page rows: "›" */
    int changed_n;                      /* "● n" for every n > 0 (SettingsScreen.kt Text("● $n")), 0 = none */
    int toggle;                         /* -1 = no switch, 0/1 = switch state */
    int disabled;                       /* dependency off: greyed, still focusable */
    int selected;                       /* choice lists: check mark */
} ListRow;
float w_list_row(FocusId id, const ListRow *r, Rectf box, int focused);   /* returns height used */
void  w_switch(float x, float y, int on, int focused, int disabled);
void  w_color_dot(float cx, float cy, float r, Argb c);
/* colour picker cell: size_px is the WIDTH of the 62 x 38 dp rounded cell (DesignSettings.kt L177), not a circle */
float w_swatch(FocusId id, Argb c, float x, float y, float size_px, int selected, int focused);

/* ---- QR code (cached texture per text; black on white with a quiet zone) ---- */
void  w_qr(const char *text, float x, float y, float size_px);

/* v1 append (P10, cr_P10.md 2) */
/* StatusNote with Android's errorText (NULL = status_error), an optional retry and a wrap width (box.w, 0 = one
 * line); box.x/y is the top-left. Returns the height. */
float w_status_note_ex(FocusId retry_id, NoteKind kind, const char *empty_text, const char *error_text, int has_retry,
                       Rectf box, int retry_focused, int retry_pressed);
float w_list_row_height(const ListRow *r, float w, int focused);   /* what w_list_row will use, for list layout */
/* Settings -> Appearance colour row (settings.md 3.5): "● #RRGGBB" in accentLight (own_hex) or "From the skin", then
 * a 22 dp dot in `current`; the focused description shows 6 lines, an unfocused one its first line unellipsized. */
float w_color_row(FocusId id, const ListRow *r, const char *own_hex, Argb current, Rectf box, int focused);
/* An entry of a choice dialog (SettingsScreen.kt ChoiceDialog): selected accent + check, focused ink. Height. */
float w_choice_row(FocusId id, const char *label, int selected, Rectf box, int focused);
/* QrCode.generate(text, bitmap_px, margin) shown at size_px (login card: dp(150), 4; w_qr: 512, 1). */
void  w_qr_ex(const char *text, float x, float y, float size_px, int bitmap_px, int margin);

#endif
