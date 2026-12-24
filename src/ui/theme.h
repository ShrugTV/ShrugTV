/* CONTRACT v1 - owner: P00b, implemented by P08. Destination: src/ui/theme.h.
 * Theme tokens (theme.md 1): 15 colours + 10 style values, 10 built-in skins, own skins (pref_custom_skins),
 * 17 pref_theme_* overrides, Oklab-derived colours, the video theme (light skin -> dark player), migration of
 * prefs_accent_color. Screens read T (and TV over video) and never hard-code colours. */
#ifndef SHRUG_THEME_H
#define SHRUG_THEME_H

#include "types.h"

typedef struct {
    Argb background, surface, surfaceHigh, text, textMuted, textMedium, accent, accentLight,
         accentSoft, onAccent, live, focus, placeholder, chatSide, ink;
} ThemeColors;

typedef enum { FOCUS_BORDER, FOCUS_GLOW, FOCUS_SCALE } FocusStyle;
typedef enum { BG_SOLID, BG_GRADIENT, BG_TINT } BackgroundStyle;
typedef enum { FONT_INTER, FONT_SANS, FONT_SERIF, FONT_MONO, FONT__N } FontChoice;

typedef struct {
    float cornerScale, focusScale, borderWidth /* dp */, glass, heroDim, textScale;
    FocusStyle focusStyle;
    BackgroundStyle background;
    FontChoice font;
    int animations;               /* cross-fades and splash animation on/off */
    int still;                    /* nothing moves at all ("Animations" Off; then animations is 0 too, anim.h) */
} ThemeStyle;

typedef struct Theme {
    char id[48];                  /* "shrugtv", "nord", ..., "custom_<id>" */
    char name[48];
    ThemeColors c;
    ThemeStyle s;
    int light;                    /* derived: background luminance > 0.5 */
    Argb page_top;                /* v1 append: where the BG_GRADIENT page starts: c.surface without
                                     the stream's tint, so its gradients are baked once per skin; 0 = c.surface */
    Argb on_live;                 /* v1 append: text on c.live (LIVE badge), on_color of it: white,
                                     dark on the skins with a light red (white had 3.1 to 4.1 : 1 there) */
} Theme;

extern Theme T;                   /* the theme in effect; read-only outside theme.c */
extern Theme TV;                  /* the video theme (theme.md 1.8): T for dark skins, a dark variant for light ones */

int      theme_init(void);        /* REGISTER_INIT after prefs: migrates once, resolves, listens to pref_skin etc. */
void     theme_reload(void);      /* re-resolve from prefs; emits EV_THEME when anything changed */
unsigned theme_gen(void);         /* bumps on every change of colours or style */
unsigned theme_shape_gen(void);   /* bumps only when cornerScale/borderWidth change (shape caches key on it) */
unsigned theme_font_gen(void);    /* bumps only when font/textScale change (text cache keys on it, not colours) */

int          theme_skin_count(void);               /* the 10 built-ins, in Android's order */
const Theme *theme_skin(int i);
int          theme_custom_count(void);             /* own skins from pref_custom_skins */
const Theme *theme_custom(int i);
/* Resolve a skin id + overrides (key/value pairs of pref_theme_*) into out (theme.md 1.5). 0 = ok. */
int  theme_resolve(const char *skin_id, const char *const *override_kv, int n_pairs, Theme *out);
int  theme_override_count(void);                   /* overrides currently set (Appearance page counter) */
void theme_reset_overrides(void);
/* Own skins (CustomSkins.kt 1:1): validation of the pref_custom_skins JSON and of one design file. */
int  custom_skins_valid(const char *json, char *err, size_t n);   /* 1 = valid */
int  custom_skin_save(const char *base_id, const char *name, char *new_id, size_t n);   /* current overrides -> skin */
int  custom_skin_delete(const char *id);

/* colour maths */
Argb  lerp_oklab(Argb a, Argb b, float f);
float theme_contrast(Argb a, Argb b);              /* WCAG, 1 .. 21 */
Argb  on_color(Argb fill);                         /* WCAG contrast pick: #FFFFFF or #111111 */
int   parse_hex(const char *s, Argb *out);         /* "#RRGGBB" / "#AARRGGBB" like ShrugTheme.parseHex; 0 = ok */
void  to_hex(Argb c, char out[10]);                /* "#RRGGBB" upper case (alpha dropped like the companion) */
Uint8 glass_a(float a);                            /* a * T.s.glass, clamped, * 255 */
Argb  glass(float a);                              /* T.c.ink with glass_a(a) */

/* units: Android dp/sp at the call site (spec values are copied 1:1) */
static inline float dp(float v) { return v * 2.0f; }
float rad(float radius_dp);                        /* radius_dp * 2 * T.s.cornerScale */
int   sp_px(float sp);                             /* lroundf(sp * 2 * T.s.textScale) */

/* v1 append (P08, cr_P08.md 1) */
void theme_pick_skin(const char *id);              /* ThemeSettings.pickSkin: clears the 17 overrides, unknown -> shrugtv */
const char *theme_custom_name(int i);              /* the whole name of own skin i (Theme.name is cut to 47 bytes) */
char *custom_skin_export(const char *name);        /* CustomSkins.export of the design in effect; caller frees */
int  custom_skin_import(const char *text, char *name_out, size_t n);   /* 0 ok, -1 no design file, -2 list full */
int  custom_value_valid(const char *key, const char *value);           /* CustomSkins.valid */
/* custom_skin_save(base_id, ...): base_id NULL or "" = the base of the design in effect (as Android). */

/* v1 append: with pref_tint_neutrals the greys lean 4 % (Oklab a/b, same lightness) towards the
 * accent's hue when the theme loads. theme_stream_tint(c) lets surfaces and muted text follow a stream accent instead
 * (0 = back to the skin's); it bumps theme_gen once per change, without EV_THEME. */
void theme_stream_tint(Argb c);
Argb theme_tint_one(Argb grey, Argb toward);
/* v1 append: the system asks for no motion (Windows' "Animation effects" off, winapp.c): what
 * "Animations: From the skin" means then */
void theme_system_still(int on);

/* v1 append: glass() over video: the ink of TV. On a light skin T's is dark and vanished on the
 * player's scrims. */
static inline Argb glass_tv(float a) { return ARGB(glass_a(a), TV.c.ink); }
/* v1 append: the empty part of a time line or level over video, white in every skin: Retro's green
 * ink and thin glass left 1.2 : 1 against black */
#define TV_TRACK 0x33FFFFFFu

#endif
