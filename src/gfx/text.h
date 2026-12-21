/* CONTRACT v1 - owner: P00b, implemented by P04. Destination: src/gfx/text.h.
 * Text layout and drawing (theme.md 0.1, 2; uncovered U1.5; theme-4, theme-v1).
 *  - Fonts: Inter 400/600/700/800 (Medium (500) maps to Regular with Inter - Compose FontMatcher: for 400..500 the
 *    closest weight <= 500 at or above, else below - and to the real 500 with SANS), theme families SANS/SERIF/MONO,
 *    then the fallback chain per glyph: sans-serif (Roboto) -> bundled Noto Sans CJK subsets (Regular; bold
 *    synthesised; opened at the first CJK code point) in UI-language order -> Noto Color Emoji PNG atlas (inline,
 *    1.15 em, not tinted) -> system fonts of the device for scripts the app does not bundle. No glyph is ever
 *    dropped silently.
 *  - Layout per code point: advances + kerning + tracking (TRACK_DEFAULT = 0.5 sp), breaks at spaces, over-long
 *    words broken, ellipsis U+2026 without a space, alignment per line.
 *  - One WHITE texture per (string, style, box, theme_font_gen()); colour and alpha are applied at draw time, so a
 *    skin change re-renders nothing. LRU by bytes within BUDGET_TEXT; glyph bitmaps cached per (face, code point).
 *  - text_draw on a cache hit costs one texture copy. PerfStats.text_renders must stay 0 in a steady screen.
 *  - Windows app: the texture is rasterised at gfx_px_scale() (window px per frame px, glyphs at
 *    px * scale) and drawn at the layout size on whole window pixels (gfx_tex_px), so text stays sharp when SDL scales
 *    the 1920x1080 frame to the window. Layout and metrics stay in frame px; a new scale composes again on the next
 *    draw. Scale 1 everywhere else (TV, Android), where nothing changes.
 *  - Emoji are never baked into the white texture (the tint would colour them): a cache entry keeps the emoji
 *    positions and text_draw adds them as untinted atlas quads (alpha only), so the key stays colour-free.
 * Main thread only. */
#ifndef SHRUG_TEXT_H
#define SHRUG_TEXT_H

#include "types.h"

enum { FW_REGULAR = 400, FW_MEDIUM = 500, FW_SEMIBOLD = 600, FW_BOLD = 700, FW_EXTRABOLD = 800 };
#define TRACK_DEFAULT (-1.0f)
#define FAMILY_THEME (-1)

typedef struct {
    float sp;                     /* Android size; px = lroundf(sp * 2 * textScale) */
    int   px;                     /* explicit px instead (0 = use sp; not scaled by textScale) */
    int   weight;                 /* FW_*: 400 regular, 500 medium (Inter: regular), 600 semibold, 700, 800 */
    int   family;                 /* FAMILY_THEME or a FontChoice (theme.h) */
    float tracking;               /* extra px per glyph, applied like Android's letter spacing (half before,
                                     half after each glyph); TRACK_DEFAULT = 0.5 sp */
    float line_h;                 /* 0 = natural line height, else the line box in px */
    unsigned char italic, underline, strike;
    float stroke_px;              /* v1 append (cr_P11.md 2): > 0 draws only the outline with this stroke width,
                                     centred on the glyph edges (Compose drawStyle = Stroke(width)); 0 = fill.
                                     Honoured by text.c from P04's follow-up (#409); drawn filled until then */
} TextStyle;

static inline TextStyle text_style(float sp, int weight)
{
    TextStyle s = { 0 };
    s.sp = sp; s.weight = weight; s.family = FAMILY_THEME; s.tracking = TRACK_DEFAULT;
    return s;
}

typedef enum { TXT_LEFT, TXT_CENTER, TXT_RIGHT } TextAlign;
typedef struct {
    float max_w;                  /* 0 = unlimited (single line) */
    int   max_lines;              /* 0 = any; with max_w: wrap, the last line ends with U+2026 */
    TextAlign align;
} TextBox;

typedef struct { float w, h; int lines, truncated; float ascent, baseline; } TextMetrics;

int         text_init(void);                        /* REGISTER_INIT(text_init, INIT_TEXT): fonts from app_asset_dir(),
                                                       opened lazily */
/* Measuring needs no texture (cached metrics). box may be NULL (single line, no limit). */
TextMetrics text_measure(const char *utf8, const TextStyle *st, const TextBox *box);
/* Draws with the top-left of the line box at (x, y); returns the metrics. colour alpha and the gfx alpha stack apply. */
TextMetrics text_draw(const char *utf8, const TextStyle *st, const TextBox *box, float x, float y, Argb color);
float       text_line_height(const TextStyle *st);
int         text_px(const TextStyle *st);           /* resolved pixel size */
int         text_has_glyph(uint32_t cp);            /* any font in the chain (settings font preview, tests) */
int         text_family_available(int family);      /* SANS/SERIF/MONO present on this device (settings-19) */
void        text_trim(void);                         /* app.c, end of frame: LRU to BUDGET_TEXT */
void        text_cache_clear(void);                  /* language change */
void        text_cache_stats(int *entries, size_t *bytes);

/* ---- rich text for the chat layout: runs with font fallback and inline emoji, measured without composing ---- */
typedef struct {
    const char *s; int len;       /* bytes of the source string */
    int font_slot;                /* index in the fallback chain, -1 = emoji */
    float w;                      /* advance in px including tracking */
} TextRun;
int   text_runs(const char *utf8, int len, const TextStyle *st, TextRun *out, int max);   /* run count */
/* Bytes of utf8[0..len) that fit into max_w; break_at_space: prefer the last space (word wrap). */
int   text_fit(const char *utf8, int len, const TextStyle *st, float max_w, int break_at_space);
/* Draws one run; cached by (run text, style) like text_draw. */
void  text_draw_run(const TextRun *r, const TextStyle *st, float x, float y, Argb color);
float text_space_width(const TextStyle *st);         /* real space advance (chat-v3) */

#endif
