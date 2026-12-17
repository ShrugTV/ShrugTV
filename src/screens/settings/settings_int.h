/* Package-local header of P29 (settings screen, info pages, debug page, tour): what the files of src/screens/settings,
 * src/screens/infopages, src/screens/debug and src/screens/tour share. Not a contract; nothing outside P29 includes it. */
#ifndef SHRUG_SETTINGS_INT_H
#define SHRUG_SETTINGS_INT_H

#include "prefs_ids.h"
#include "types.h"
#include "scroll.h"
#include "text.h"

struct Screen;

/* ---- text helpers (settings_screen.c): the Compose text block of widgets.c (one line = the natural line box, n lines
 * line_h_sp apart with the outer extra space trimmed) ---- */
TextStyle st_font(float sp, int weight, float tracking_sp);
float     st_block(const char *s, const TextStyle *st, float line_h_sp, float max_w, int max_lines, float x, float y,
                   Argb c, int draw);
/* corners of a picture drawn as a plain rect: paints the four outside corners of a rounded rect in `bg` (clipped
 * to r, so nothing outside r changes) */
void      st_round_corners(Rectf r, float radius, Argb bg);

/* ---- live preview (settings_preview.c, settings.md 7) ---- */
enum { SCENE_BOTH, SCENE_HOME, SCENE_PLAYER, SCENE_CHAT };
int   sp_scene_for(const char *key, int page_scene);       /* SettingsPreview.sceneFor */
int   sp_page_scene(const char *page_key);                 /* the page's own scene */
float sp_height(int scene);
/* draws the preview column (title, scene, caption) 768 px wide with its top-left at (x, y), from a cached layer */
void  sp_draw(int scene, const char *title, float x, float y);
void  sp_sample_frame(Rectf r, int variant);               /* SampleFrame, also the gallery */

/* ---- Appearance (settings_color.c, settings.md 3.5, 3.6, 4.4) ---- */
int         sc_skin_count(void);                           /* built-ins + own skins */
const char *sc_skin_id(int i);
float       sc_skin_row_height(int node, float w);
/* the skin row (title, description, tiles); tile = focused tile or -1; sc = the tiles' horizontal scroller */
void        sc_skin_row_draw(int node, Rectf box, int tile, Scroller *sc);
float       sc_tile_x(int i);                              /* left edge of tile i inside the tiles row (content) */
float       sc_tiles_view(float w);                        /* viewport width of the tiles row for a row of width w */
void        sc_pick_skin(int i);                           /* OK on a tile */
void        sc_color_open(int node, int live);             /* the colour dialog of a ColorPreference row */
int         sc_color_open_now(void);                       /* the colour dialog is on top (testdrive) */
/* colour row helpers */
Argb        sc_token_color(const char *key);               /* DesignSettings.colorOf: the colour in effect */
int         sc_own_hex(const char *key, char *out, size_t n);   /* 1 = an own colour is stored (out = it upper-cased) */

/* ---- actions (settings_actions.c, settings.md 6.5) ---- */
/* OK on an action row; 1 = handled (Android SettingsActions.execute returned true) */
int  sa_run(struct Screen *s, const char *key);

/* ---- info pages (infopages.c, settings.md 9) ---- */
/* both editions have the imprint */
enum { INFO_ABOUT, INFO_CHANGES, INFO_PRIVACY, INFO_LICENCES, INFO_IMPRINT, INFO__N };
const char *ip_title(int page);
const char *ip_id(int page);                               /* "about", "changes", "privacy", "licences" */
int   ip_by_id(const char *id);                            /* -1 unknown */
/* cards of the page for a column w wide: ys/hs filled (content y from 0), returns the count; *focusable_from = the
 * first focusable card (the intro cards of Privacy/Licences and About's text card are not focusable; About's "Tour" card is) */
int   ip_layout(int page, float w, float *ys, float *hs, int max, int *focusable_from, float *content_h);
void  ip_draw(int page, float x, float y, float w, float view_h, float scroll, int focus);
/* the changelog for the "What's new" card (src/screens/tour): versions newest first, a version's "New" bullets
 * (pointers into the parsed changelog, valid until the next parse), the rich text of the bullets */
int   ip_cl_count(void);
const char *ip_cl_version(int v);
int   ip_cl_new(int v, const char **out, int max);
float ip_rich(const char *text, float sp, float line_sp, float max_w, float x, float y, int draw);
/* About's card "Tour" (index 1): OK opens the tour (src/screens/tour/tour.c) */
void  tour_open(void);

/* ---- debug page (debugpage.c) ---- */
void  dbg_open(void);

/* the screen, for testdrive (dev_settings.c) */
extern const struct ScreenDef settings_def;
/* state readers for testdrive */
int   ss_state(char *out, size_t n);                       /* "sel=<i> rail=<i> list=<0|1> page=<key> focus=<key>" */
int   ss_focus_key(const char *key);                       /* PC build: focus the row with that key; 0 = found */

#endif
