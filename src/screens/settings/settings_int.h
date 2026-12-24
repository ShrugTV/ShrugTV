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
/* the same on a page's background, which may be a gradient: each corner in the colour the page has there */
void      st_round_corners_page(Rectf r, float radius, Rectf page);
/* 1 = the keys have rested for a moment, so a warm pass may get ready what comes next; else asks for the frame then */
int       st_rested(void);

/* ---- live preview (settings_preview.c, settings.md 7) ---- */
enum { SCENE_BOTH, SCENE_HOME, SCENE_PLAYER, SCENE_CHAT };
int   sp_scene_for(const char *key, int page_scene);       /* SettingsPreview.sceneFor */
int   sp_page_scene(const char *page_key);                 /* the page's own scene */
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
/* colour row helpers */
Argb        sc_token_color(const char *key);               /* DesignSettings.colorOf: the colour in effect */
int         sc_own_hex(const char *key, char *out, size_t n);   /* 1 = an own colour is stored (out = it upper-cased) */

/* ---- the search ---- */
/* settings_find.c: the entries (every row the settings can show, "advanced" ones too) and the hits of a query */
int         sf_build(void);                                /* (re)reads the tree in the UI language; the number of entries */
void        sf_free(void);
int         sf_find(const char *query, short *out, int max);   /* tree nodes, the best first */
int         sf_advanced(int node);                         /* 1 = hidden unless "Show advanced settings" is on */
const char *sf_title(int node);                            /* a group of the "Rows" page: its own name */
void        sf_path(int node, char *out, size_t n);        /* "Page > Heading" */
char       *sf_fold(const char *in);                       /* malloc: lower case, no accents, single spaces */
/* settings_search.c: the page over the settings; text = typed already ("" = none), again = with the last query and hit */
void        ssr_open(const char *text, int again);
void        ssr_forget(void);                              /* the settings close: the next search starts empty */
/* settings_screen.c: the search's OK: the row's page with the focus on the row; Back there goes back to the search */
void        ss_open_row(int node);

/* ---- actions (settings_actions.c, settings.md 6.5) ---- */
/* OK on an action row; 1 = handled (Android SettingsActions.execute returned true) */
int  sa_run(struct Screen *s, const char *key);

/* ---- info pages (infopages.c, settings.md 9) ---- */
/* both editions have the imprint */
enum { INFO_ABOUT, INFO_CHANGES, INFO_PRIVACY, INFO_LICENCES, INFO_IMPRINT, INFO__N };
int   ip_by_id(const char *id);                            /* "about", "changes", "privacy", "licences", "imprint"; -1 */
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

/* the screen, for testdrive (dev_settings.c), and its search page */
extern const struct ScreenDef settings_def, settings_search_def;
/* state readers for testdrive */
int   ss_state(char *out, size_t n);                       /* "sel=<i> rail=<i> list=<0|1> page=<key> focus=<key>" */
int   ssr_state(char *out, size_t n);                      /* the search: "hits=<n> sel=<key> in=<0|1> text=<query>" */
int   ss_focus_key(const char *key);                       /* PC build: focus the row with that key; 0 = found */
int   ss_rows_short(char *out, size_t n);                  /* PC build: rows lower than their text, the first in out */

#endif
