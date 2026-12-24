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
/* "Buttons B" (the author's choice), the app's one focus language: unfocused every kind but WHITE
 * is dark glass (w_glass) with text-coloured content; focused (or hovered, focus_lit) a white pill (ink / background)
 * at 1.10 with a soft shadow and no frame. "Selected but not focused" is accent text, never a frame. */
typedef enum {
    BTN_PLAIN,          /* glass pill */
    BTN_SELECTED,       /* selected: accentLight text (category tabs, settings choice, "★ Favorite") */
    BTN_PRIMARY,        /* the page's main action ("Watch", "Sign in"): glass like the others, set bold and an icon;
                           at least 150 dp wide unless min_w_dp says otherwise */
    BTN_GLASS,          /* player bar: dark glass over video (TV theme) */
    BTN_WHITE,          /* ink fill, background-coloured content in every state (Widgets.kt whiteButton) */
    BTN_DIALOG,         /* plain tv-material Buttons of the settings dialogs (library scale 1.1); the confirmations of
                           4.7 are BTN_PLAIN; a dialog's main action is bold */
    BTN_DANGER          /* v1 append: an action that deletes or signs out: glass with a 1.5 dp
                           #E5484D edge, focused #E5484D fill with white content */
} BtnKind;
#define W_DANGER 0xFFE5484Du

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

/* v1 append: the unfocused surface of buttons B for elements outside widgets.c - dark glass
 * (black 45 %; white 60 % on a light skin) with a 1.5 dp edge (white 18 %; black 12 % on a light skin), drawn inside
 * r. video = 1 keeps the dark glass of the video theme on any skin (player). Two draws, both cached shapes. */
void  w_glass(Rectf r, float radius_px, int video);
Argb  w_glass_fill(int video);
Argb  w_glass_edge(int video);
Argb  w_row_dim_fill(void);       /* the fill of a focused disabled list row (ink at 0.3) */
/* v1 append: the delete red as a text on a page or its panel. W_DANGER where it has 4.5 : 1 (the
 * default skin: 4.6), else its hue lighter, on a light skin darker. On the W_DANGER fill the text is plain white. */
Argb  w_danger_text(void);
/* v1 append: `c` as a small text on the opaque `fill`: its hue darker or lighter until it has
 * 4.5 : 1. The default skin draws `c` as it is. */
Argb  w_text_on(Argb c, Argb fill);

/* ---- badges, pills, progress, status ---- */
float w_live_badge(float x, float y, int grey);            /* tr(S_home_live_badge) measured; grey = #5C5C66 when behind
                                                              live (PlayerStreamInfo.kt L133) */
float w_live_badge_h(void);                                /* its height, to centre it on a line */
float w_pill(const char *text, IconId icon, float x, float y);   /* 10 sp SemiBold white on #A6000000, r 4 dp */
void  w_progress(Rectf r, float frac, Argb track, Argb fill);
typedef enum { NOTE_LOADING, NOTE_EMPTY, NOTE_ERROR } NoteKind;
/* StatusNote: loading / empty (empty_text) / error (status_error) with "Try again" (focused when retry_focused).
 * cx is the note's LEFT edge: StatusNote is a start-aligned Column at every Android call site. Height. */
float w_status_note(FocusId retry_id, NoteKind kind, const char *empty_text, float cx, float y, int retry_focused);

/* ---- settings list rows (ListItem look, settings.md 3) ---- */
typedef struct {
    const char *title, *desc, *value;   /* value right-aligned, capped at 340 px */
    IconId icon;                        /* not drawn (one text start per list); keeps 56 dp */
    int chevron;                        /* page rows: "›" */
    int changed_n;                      /* "● n" for every n > 0 (SettingsScreen.kt Text("● $n")), 0 = none */
    int toggle;                         /* -1 = no switch, 0/1 = switch state */
    int disabled;                       /* dependency off: greyed, still focusable */
    int selected;                       /* choice lists: check mark */
    int danger;                         /* deletes something: red title, red focus fill */
    float room;                         /* px the texts leave free before the value or switch: the caller's own buttons */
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
float w_list_row_trail(const ListRow *r, float w);       /* the width of its value, switch, ... with the gap before them */
float w_list_row_height(const ListRow *r, float w, int focused);   /* what w_list_row will use, for list layout */
/* Settings -> Appearance colour row (settings.md 3.5): "● #RRGGBB" in accentLight (own_hex) or "From the skin", then
 * a 22 dp dot in `current`; the focused description shows 6 lines, an unfocused one a line with an ellipsis like w_list_row. */
float w_color_row(FocusId id, const ListRow *r, const char *own_hex, Argb current, Rectf box, int focused);
/* QrCode.generate(text, bitmap_px, margin) shown at size_px (login card: dp(150), 4; w_qr: 512, 1). */
void  w_qr_ex(const char *text, float x, float y, float size_px, int bitmap_px, int margin);

/* v1 append: a page's error state and the network. w_net_mark when a load starts (it notes the
 * network's state); w_net_retry in the page's event handler returns 1 on EV_NET 1 when the page is in front, shows
 * its error (in_error) and that load may have failed on the network (it started offline, or the network went away
 * after it started); then the page loads again as its "Try again" does and marks anew. One retry per return of the
 * network: a load that fails again online waits for the next outage or the user's "Try again". */
typedef struct { unsigned epoch; int offline, set; } NetMark;
void w_net_mark(NetMark *m);
int  w_net_retry(NetMark *m, const void *screen, int ev, int a, int in_error);

#endif
