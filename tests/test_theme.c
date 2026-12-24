/* LINK: skins.c */
/*
 * Unit test of src/ui/theme.c (P08): the skin tables of theme.md 1.3 against Compose (lerp_oklab within 1 per channel,
 * on_color exact; tests/fixtures/P08/compose_lerp.txt), the resolver (ThemeSettings.resolve, override order of
 * theme.md 1.5), Kotlin parsing rules, migration, video theme, generations and the live update; ShrugThemeTest.kt
 * ported. Prefs, kernel and JSON writer are faked (tests/fixtures/P08/fakes.h).
 */
#define FAKE_PREFS
#define FAKE_JW
#include "fixtures/P08/fakes.h"
#include "theme.h"
#include "events.h"

#include <math.h>

/* not in theme.h v1 (cr_P08.md 1) */
void theme_pick_skin(const char *id);
const char *theme_migrated_accent(const char *old_index, int has_new_value);
int theme_kt_float(const char *s, float *out);

static Theme resolve_kv(const char *skin, const char *const *kv, int n)
{
    Theme t;
    theme_resolve(skin, kv, n, &t);
    return t;
}

static int same_colors(const ThemeColors *a, const ThemeColors *b) { return !memcmp(a, b, sizeof *a); }

static int same_style(const ThemeStyle *a, const ThemeStyle *b)
{
    return a->cornerScale == b->cornerScale && a->focusScale == b->focusScale && a->borderWidth == b->borderWidth &&
           a->glass == b->glass && a->heroDim == b->heroDim && a->textScale == b->textScale &&
           a->focusStyle == b->focusStyle && a->background == b->background && a->font == b->font &&
           a->animations == b->animations && a->still == b->still;
}

static double s2l(double c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
static double lum(Argb c)
{
    return 0.2126 * s2l(ARGB_R(c) / 255.0) + 0.7152 * s2l(ARGB_G(c) / 255.0) + 0.0722 * s2l(ARGB_B(c) / 255.0);
}
static double contrast(Argb a, Argb b)
{
    double x = lum(a) + 0.05, y = lum(b) + 0.05;
    return x > y ? x / y : y / x;
}

/* theme.md 1.3: the table of the spec (computed there with Ottosson's matrices, so +-1 against Compose) */
static const struct { const char *id; Argb c[15]; } SPEC[10] = {
    { "shrugtv", { 0xFF0B0B0E, 0xFF17171C, 0xFF1F1F25, 0xFFEFEFF1, 0xFFADADB8, 0xFFDEDEE3, 0xFF9147FF, 0xFFBF94FF,
                   0xFF9F7AEA, 0xFFFFFFFF, 0xFFE91916, 0xFFFFFFFF, 0xFF26262E, 0xFF0E0E10, 0xFFFFFFFF } },
    { "oled", { 0xFF000000, 0xFF0E0E0E, 0xFF151515, 0xFFF2F2F2, 0xFFA6A6A6, 0xFFD3D3D3, 0xFF9147FF, 0xFFB495FF,
                0xFF956DE7, 0xFFFFFFFF, 0xFFE91916, 0xFFFFFFFF, 0xFF1A1A1A, 0xFF000000, 0xFFFFFFFF } },
    { "twitch", { 0xFF0E0E10, 0xFF18181B, 0xFF1F1F22, 0xFFEFEFF1, 0xFFADADB8, 0xFFD4D4DA, 0xFF9147FF, 0xFFB393FE,
                  0xFF976FEC, 0xFFFFFFFF, 0xFFEB0400, 0xFFFFFFFF, 0xFF242427, 0xFF101013, 0xFFFFFFFF } },
    { "nord", { 0xFF2E3440, 0xFF3B4252, 0xFF414858, 0xFFECEFF4, 0xFFB8C0CE, 0xFFD7DCE5, 0xFF88C0D0, 0xFFB1D3DE,
                0xFF97C0CF, 0xFF111111, 0xFFBF616A, 0xFFECEFF4, 0xFF464D5C, 0xFF313744, 0xFFFFFFFF } },
    { "dracula", { 0xFF21222C, 0xFF282A36, 0xFF2F313D, 0xFFF8F8F2, 0xFFB4B8D4, 0xFFDCDEE6, 0xFFFF79C6, 0xFFFFAFD8,
                   0xFFEC8FCA, 0xFF111111, 0xFFFF5555, 0xFF50FA7B, 0xFF343642, 0xFF23242E, 0xFFFFFFFF } },
    { "sunset", { 0xFF1A0F0C, 0xFF2A1712, 0xFF311E19, 0xFFFFF1E6, 0xFFD1B2A2, 0xFFEDD7CA, 0xFFFF7A45, 0xFFFFAC89,
                  0xFFF38D65, 0xFF111111, 0xFFFF3B30, 0xFFFFD1B3, 0xFF37241E, 0xFF1E110D, 0xFFFFFFFF } },
    { "ocean", { 0xFF08161C, 0xFF0F2630, 0xFF172D37, 0xFFE6F7FA, 0xFF9CC0C8, 0xFFC8E1E6, 0xFF1FC8B8, 0xFF87DBD2,
                 0xFF5AC6BD, 0xFF111111, 0xFFFF5A5F, 0xFF7FF0E6, 0xFF1C323C, 0xFF0A1A21, 0xFFFFFFFF } },
    { "retro", { 0xFF000000, 0xFF0A140A, 0xFF0D1B0D, 0xFF33FF66, 0xFF2BC452, 0xFF30E75E, 0xFF33FF66, 0xFF33FF66,
                 0xFF31ED60, 0xFF111111, 0xFFFF3333, 0xFF33FF66, 0xFF0F2110, 0xFF000000, 0xFF33FF66 } },
    { "light", { 0xFFF2F2F5, 0xFFFFFFFF, 0xFFF4F4F4, 0xFF141418, 0xFF55555F, 0xFF2C2C33, 0xFF7B3FE4, 0xFF4E318B,
                 0xFF6E4DBC, 0xFFFFFFFF, 0xFFD3120F, 0xFF141418, 0xFFECECED, 0xFFF5F5F7, 0xFF141418 } },
    { "contrast", { 0xFF000000, 0xFF101010, 0xFF171717, 0xFFFFFFFF, 0xFFE0E0E0, 0xFFF3F3F3, 0xFFFFD400, 0xFFFFE791,
                    0xFFF6D973, 0xFF111111, 0xFFFF4040, 0xFFFFD400, 0xFF1D1D1D, 0xFF000000, 0xFFFFFFFF } },
};

static void test_skins_and_compose(void)
{
    /* order, ids, colours (+-1 against the spec, which used Ottosson's matrices), styles of theme.md 1.3 */
    CHECK(theme_skin_count() == 10);
    for (int i = 0; i < 10; i++) {
        const Theme *t = theme_skin(i);
        CHECK(t && !strcmp(t->id, SPEC[i].id));
        const Argb *c = &t->c.background;
        for (int k = 0; k < 15; k++)
            if (!near_u8(c[k], SPEC[i].c[k], 1)) { printf("  %s token %d %08X vs %08X\n", t->id, k, c[k], SPEC[i].c[k]); CHECK(0); }
        for (int j = 0; j < i; j++) CHECK(strcmp(theme_skin(j)->id, t->id));
        CHECK(t->light == !strcmp(t->id, "light"));
    }
    CHECK(theme_skin(10) == NULL && theme_skin(-1) == NULL);
    const Theme *s;
    s = theme_skin(2); CHECK(s->s.cornerScale == 0.4f && s->s.focusScale == 1.04f);
    s = theme_skin(3); CHECK(s->s.cornerScale == 1.6f && s->s.font == FONT_SANS && s->s.background == BG_GRADIENT);
    s = theme_skin(4); CHECK(s->s.focusStyle == FOCUS_GLOW);
    s = theme_skin(5); CHECK(s->s.cornerScale == 1.6f && s->s.background == BG_TINT);
    s = theme_skin(6); CHECK(s->s.focusStyle == FOCUS_GLOW && s->s.background == BG_GRADIENT);
    s = theme_skin(7); CHECK(s->s.cornerScale == 0.0f && s->s.font == FONT_MONO && s->s.glass == 0.6f && s->s.focusScale == 1.03f);
    s = theme_skin(8); CHECK(s->s.glass == 0.7f && s->s.heroDim == 1.0f);
    s = theme_skin(9); CHECK(s->s.borderWidth == 4.0f && s->s.focusScale == 1.1f && s->s.glass == 0.6f && s->s.textScale == 1.1f);
    s = theme_skin(1); CHECK(s->s.glass == 0.5f && s->s.heroDim == 1.1f);
    for (int i = 0; i < 10; i++) CHECK(theme_skin(i)->s.animations == 1);

    /* the LIVE badge's text: at least 4.5 : 1 on every skin's red, white wherever that is enough */
    for (int i = 0; i < 10; i++) {
        Theme t = resolve_kv(theme_skin(i)->id, NULL, 0);
        int white = contrast(0xFFFFFFFF, t.c.live) >= 4.5;
        CHECK(contrast(t.on_live, t.c.live) >= 4.5 && t.on_live == (white ? 0xFFFFFFFF : 0xFF111111));
        if (i < 3) CHECK(white);
    }

    /* Compose ground truth: the stored skins exactly, lerp_oklab within 1 per channel, on_color exactly */
    FILE *f = fopen("tests/fixtures/P08/compose_lerp.txt", "r");
    CHECK(f != NULL);
    if (!f) return;
    char line[160];
    int lerps = 0, off = 0, worst = 0, ons = 0, row = 0;
    Argb skin_vals[63];
    while (fgets(line, sizeof line, f)) {
        unsigned a, b, r;
        float fr;
        if (line[0] == '#') continue;
        if (sscanf(line, "on %x %x", &a, &r) == 2) {
            CHECK(on_color(a) == r);
            ons++;
            if (row < 63) skin_vals[row++] = r;
        } else if (sscanf(line, "%x %x %f %x", &a, &b, &fr, &r) == 4) {
            Argb m = lerp_oklab(a, b, fr);
            if (m != r) off++;
            for (int t = 0; t < 1; t++)
                for (int sh = 0; sh < 24; sh += 8) {
                    int d = abs((int)((m >> sh) & 255) - (int)((r >> sh) & 255));
                    if (d > worst) worst = d;
                }
            lerps++;
            if (row < 63) skin_vals[row++] = r;
        }
    }
    fclose(f);
    printf("  lerp_oklab vs Compose: %d samples, %d differ, max %d per channel; on_color %d samples\n", lerps, off,
           worst, ons);
    CHECK(lerps >= 1000 && worst <= 1 && ons >= 300);
    /* each skin i (1..9): surfaceHigh, textMedium, accentLight, accentSoft, placeholder, chatSide, onAccent */
    for (int i = 1; i < 10 && row == 63; i++) {
        const ThemeColors *c = &theme_skin(i)->c;
        const Argb *v = &skin_vals[(i - 1) * 7];
        CHECK(c->surfaceHigh == v[0] && c->textMedium == v[1] && c->accentLight == v[2] && c->accentSoft == v[3] &&
              c->placeholder == v[4] && c->chatSide == v[5] && c->onAccent == v[6]);
    }
}

/* ShrugThemeTest.kt */
static void test_shrugtheme_kt(void)
{
    Theme t;
    const Theme *def = theme_skin(0);
    t = resolve_kv(NULL, NULL, 0);
    CHECK(!strcmp(t.id, "shrugtv") && same_colors(&t.c, &def->c) && same_style(&t.s, &def->s));

    const char *acc[] = { "pref_theme_accent", "#005FDB" };
    t = resolve_kv(NULL, acc, 1);
    CHECK(t.c.accent == 0xFF005FDB && t.c.onAccent == 0xFFFFFFFF && t.c.background == def->c.background);
    CHECK(t.c.accentLight == lerp_oklab(0xFF005FDB, def->c.text, 0.4f));

    CHECK(on_color(0xFFFECF01) == 0xFF111111);   /* lightAccentGetsDarkText */

    const char *skin[] = { "pref_theme_accent", "skin" }, *bad[] = { "pref_theme_accent", "#12" };
    t = resolve_kv(NULL, skin, 1); CHECK(same_colors(&t.c, &def->c));
    t = resolve_kv(NULL, bad, 1); CHECK(same_colors(&t.c, &def->c));
    t = resolve_kv("unknown", NULL, 0); CHECK(!strcmp(t.id, "shrugtv") && same_colors(&t.c, &def->c));

    Argb c;
    char hex[10];
    CHECK(parse_hex("#9147ff", &c) == 0);
    to_hex(c, hex);
    CHECK(!strcmp(hex, "#9147FF"));

    CHECK(!strcmp(theme_migrated_accent("1", 0), "#005FDB"));
    CHECK(theme_migrated_accent("2", 0) == NULL);
    CHECK(theme_migrated_accent("1", 1) == NULL);
    CHECK(theme_migrated_accent(NULL, 0) == NULL);
    CHECK(!strcmp(theme_migrated_accent("6", 0), "#FECF01") && theme_migrated_accent("7", 0) == NULL);
    CHECK(theme_migrated_accent("x", 0) == NULL && !strcmp(theme_migrated_accent("+0", 0), "#DB002C"));

    for (int i = 0; i < 10; i++) {   /* everySkinIsReadable */
        const ThemeColors *k = &theme_skin(i)->c;
        CHECK(contrast(k->text, k->background) >= 4.5);
        CHECK(contrast(k->text, k->surface) >= 4.5);
        CHECK(contrast(k->textMuted, k->surface) >= 4.5);
        CHECK(contrast(k->focus, k->surface) >= 3.0);
        CHECK(contrast(k->onAccent, k->accent) >= 4.5);
    }

    const char *st[] = { "pref_theme_corners", "0", "pref_theme_focus_style", "glow", "pref_theme_font", "mono",
                         "pref_theme_text_scale", "1.2", "pref_theme_animations", "off",
                         "pref_theme_background", "#101010" };
    const Theme *nord = theme_skin(3);
    t = resolve_kv("nord", st, 6);
    CHECK(!strcmp(t.id, "nord") && t.s.cornerScale == 0.0f && t.s.focusStyle == FOCUS_GLOW && t.s.font == FONT_MONO);
    CHECK(t.s.textScale == 1.2f && t.s.animations == 0 && t.c.background == 0xFF101010);
    CHECK(t.c.accent == nord->c.accent && t.s.background == nord->s.background);
    CHECK(t.c.chatSide == lerp_oklab(0xFF101010, nord->c.surface, 0.25f));

    const char *range[] = { "pref_theme_text_scale", "9", "pref_theme_focus_style", "wobble" };
    t = resolve_kv(NULL, range, 2);
    CHECK(same_style(&t.s, &def->s));
}

/* theme.md 1.5: the order is binding */
static void test_override_order(void)
{
    const Theme *def = theme_skin(0);
    Theme t;
    const char *kv[] = { "pref_theme_text", "#FF0000", "pref_theme_surface", "#203040", "pref_theme_accent", "#00FF00",
                         "pref_theme_text_muted", "#808080" };
    t = resolve_kv(NULL, kv, 4);
    /* surface override uses the skin's text (applied before the text override) */
    CHECK(t.c.surfaceHigh == lerp_oklab(0xFF203040, def->c.text, 0.04f));
    CHECK(t.c.placeholder == lerp_oklab(0xFF203040, def->c.text, 0.07f));
    /* text then muted: textMedium of the muted override with the new text */
    CHECK(t.c.textMedium == lerp_oklab(0xFF808080, 0xFFFF0000, 0.6f));
    /* accent uses the overridden text and muted */
    CHECK(t.c.accentLight == lerp_oklab(0xFF00FF00, 0xFFFF0000, 0.4f));
    CHECK(t.c.accentSoft == lerp_oklab(0xFF00FF00, 0xFF808080, 0.3f));
    CHECK(t.c.onAccent == on_color(0xFF00FF00) && t.c.ink == def->c.ink);
    /* ranges inclusive, out of range ignored, Kotlin float forms */
    const char *r1[] = { "pref_theme_corners", "3", "pref_theme_focus_scale", "1.2", "pref_theme_border", "6",
                         "pref_theme_glass", "0", "pref_theme_hero_dim", "0.4", "pref_theme_text_scale", "1.4" };
    t = resolve_kv(NULL, r1, 6);
    CHECK(t.s.cornerScale == 3.0f && t.s.focusScale == 1.2f && t.s.borderWidth == 6.0f && t.s.glass == 0.0f &&
          t.s.heroDim == 0.4f && t.s.textScale == 1.4f);
    const char *r2[] = { "pref_theme_corners", "3.01", "pref_theme_focus_scale", "0.99", "pref_theme_border", "1,1",
                         "pref_theme_glass", "NaN", "pref_theme_hero_dim", "inf", "pref_theme_text_scale", " " };
    t = resolve_kv(NULL, r2, 6);
    CHECK(same_style(&t.s, &def->s));
    const char *r3[] = { "pref_theme_corners", " 2.4f ", "pref_theme_glass", "0x1p0", "pref_theme_focus_style", "Scale",
                         "pref_theme_background_style", "TINT", "pref_theme_font", "Serif", "pref_theme_animations", "On" };
    t = resolve_kv(NULL, r3, 6);
    CHECK(t.s.cornerScale == 2.4f && t.s.glass == 1.0f && t.s.focusStyle == FOCUS_SCALE && t.s.background == BG_TINT &&
          t.s.font == FONT_SERIF && t.s.animations == 1 && !t.s.still);   /* "On" is not "on": the skin's value stays */
    /* the three steps of "Animations": on, off = "Reduced", none = "Off", which is both */
    const char *an[] = { "pref_theme_animations", "off" };
    t = resolve_kv(NULL, an, 1);
    CHECK(!t.s.animations && !t.s.still);
    an[1] = "none";
    t = resolve_kv(NULL, an, 1);
    CHECK(!t.s.animations && t.s.still && !same_style(&t.s, &def->s));
    /* the system asks for no motion: "From the skin" follows it, an own choice stays */
    theme_system_still(1);
    t = resolve_kv(NULL, NULL, 0);
    CHECK(!t.s.animations && t.s.still);
    an[1] = "on";
    t = resolve_kv(NULL, an, 1);
    CHECK(t.s.animations && !t.s.still);
    an[1] = "off";
    t = resolve_kv(NULL, an, 1);
    CHECK(!t.s.animations && !t.s.still);
    theme_system_still(0);
    t = resolve_kv(NULL, NULL, 0);
    CHECK(t.s.animations && !t.s.still);
    /* the last pair wins for a key given twice (a later override) */
    const char *dup[] = { "pref_theme_live", "#010203", "pref_theme_live", "#040506" };
    t = resolve_kv(NULL, dup, 2);
    CHECK(t.c.live == 0xFF040506);
}

static void test_kotlin_rules(void)
{
    Argb c = 0;
    float f;
    CHECK(parse_hex("  #9147ff\t", &c) == 0 && c == 0xFF9147FF);
    CHECK(parse_hex("80112233", &c) == 0 && c == 0x80112233);
    CHECK(parse_hex("#+12345", &c) == 0 && c == 0xFF012345);   /* Long.toLongOrNull(16) takes a sign */
    CHECK(parse_hex("#-12345", &c) == 0 && c == 0xFFFEDCBB);   /* low 32 bits like Color(Long) */
    CHECK(parse_hex("#12", &c) != 0 && parse_hex("#GGGGGG", &c) != 0 && parse_hex("##123456", &c) != 0);
    CHECK(parse_hex("#1234567", &c) != 0 && parse_hex("", &c) != 0 && parse_hex(NULL, &c) != 0);
    CHECK(parse_hex("\xc2\xa0#ABCDEF\xe3\x80\x80", &c) == 0 && c == 0xFFABCDEF);   /* Unicode spaces trimmed */
    CHECK(theme_kt_float("1.08", &f) && f == 1.08f);
    CHECK(theme_kt_float(" 1 ", &f) && f == 1.0f);
    CHECK(theme_kt_float("1e0", &f) && f == 1.0f && theme_kt_float(".5", &f) && f == 0.5f);
    CHECK(theme_kt_float("2.", &f) && f == 2.0f && theme_kt_float("1d", &f) && f == 1.0f);
    CHECK(theme_kt_float("-0", &f) && f == 0.0f);
    CHECK(!theme_kt_float("1,1", &f) && !theme_kt_float("inf", &f) && !theme_kt_float("nan", &f));
    CHECK(!theme_kt_float("", &f) && !theme_kt_float(".", &f) && !theme_kt_float("1e", &f) && !theme_kt_float("0x1", &f));
    CHECK(theme_kt_float("NaN", &f) && f != f);
    char hex[10];
    to_hex(0x80ABCDEF, hex);
    CHECK(!strcmp(hex, "#ABCDEF"));
}

static void test_units_and_glass(void)
{
    theme_init();
    CHECK(glass_a(0.12f) == 0x1F && glass_a(0.15f) == 0x26 && glass_a(0.2f) == 0x33 && glass_a(0.6f) == 0x99);
    CHECK(glass_a(0.75f) == 0xBF && glass_a(0.8f) == 0xCC && glass_a(2.0f) == 0xFF && glass_a(-1) == 0);
    CHECK(glass(0.25f) == 0x40FFFFFF);
    CHECK(dp(12) == 24.0f && rad(10) == 20.0f && sp_px(10) == 20 && sp_px(8) == 16);
    prefs_raw_set_str("pref_skin", "contrast");
    CHECK(sp_px(10) == 22 && glass_a(0.15f) == (Uint8)(0.15f * 0.6f * 255 + 0.5f));
    prefs_raw_set_str("pref_skin", "retro");
    CHECK(rad(10) == 0.0f && glass(1.0f) == ARGB(0x99, 0x33FF66));
    fp_clear();
    theme_reload();
}

static void test_live_update(void)
{
    fp_clear();
    theme_init();
    unsigned g = theme_gen(), sg = theme_shape_gen(), fg = theme_font_gen();
    int emits = fake_emits;
    CHECK(!strcmp(T.id, "shrugtv"));

    theme_reload();   /* nothing changed: no new generation, no event */
    CHECK(theme_gen() == g && fake_emits == emits);

    prefs_raw_set_str("pref_theme_accent", "#00B8A9");   /* listener -> reload */
    CHECK(T.c.accent == 0xFF00B8A9 && theme_gen() == g + 1 && fake_last_ev == EV_THEME && fake_emits == emits + 1);
    CHECK(theme_shape_gen() == sg && theme_font_gen() == fg);

    prefs_raw_set_str("pref_theme_corners", "2.4");
    CHECK(T.s.cornerScale == 2.4f && theme_shape_gen() == sg + 1 && theme_font_gen() == fg);
    prefs_raw_set_str("pref_theme_text_scale", "1.2");
    CHECK(T.s.textScale == 1.2f && theme_font_gen() == fg + 1);
    prefs_raw_set_str("pref_other", "x");                 /* other keys do not reload */
    CHECK(theme_override_count() == 3);
    prefs_raw_set_str("pref_theme_glass", "skin");
    prefs_raw_set_str("pref_theme_hero_dim", " ");
    CHECK(theme_override_count() == 3);

    /* video theme: dark skin -> T itself; light skin -> shrugtv colours with the accent, id and style of T */
    CHECK(same_colors(&TV.c, &T.c));
    theme_pick_skin("light");
    CHECK(!strcmp(fp_get("pref_skin"), "light") && theme_override_count() == 0 && fp_get("pref_other"));
    CHECK(T.light == 1 && TV.light == 0 && !strcmp(TV.id, "light"));
    CHECK(TV.c.background == 0xFF0B0B0E && TV.c.accent == 0xFF7B3FE4 && same_style(&TV.s, &T.s));
    CHECK(TV.c.accentLight == lerp_oklab(0xFF7B3FE4, 0xFFEFEFF1, 0.4f) && TV.c.onAccent == on_color(0xFF7B3FE4));
    CHECK(TV.c.surfaceHigh == 0xFF1F1F25);   /* the hand-tuned shrugtv values, not derived */
    /* glass over video is white there, not the light skin's ink */
    CHECK(glass(0.2f) == ARGB(glass_a(0.2f), 0xFF141418) && glass_tv(0.2f) == ARGB(glass_a(0.2f), 0xFFFFFFFF));

    prefs_raw_set_str("pref_theme_text", "#00FF00");
    theme_reset_overrides();
    CHECK(theme_override_count() == 0 && !strcmp(fp_get("pref_skin"), "light") && T.c.text == 0xFF141418);
    theme_pick_skin("nowhere");
    CHECK(!strcmp(fp_get("pref_skin"), "shrugtv"));
    theme_pick_skin("custom_abc");                           /* own ids are kept even if unknown */
    CHECK(!strcmp(fp_get("pref_skin"), "custom_abc") && !strcmp(T.id, "shrugtv"));
    fp_clear();
    theme_reload();
}

static void test_migration(void)
{
    fp_clear();
    prefs_raw_set_str("prefs_accent_color", "1");
    prefs_raw_set_str("prefs_theme_color", "3");
    theme_init();
    CHECK(fp_get("pref_theme_accent") && !strcmp(fp_get("pref_theme_accent"), "#005FDB"));
    CHECK(!fp_get("prefs_accent_color") && !fp_get("prefs_theme_color") && T.c.accent == 0xFF005FDB);

    fp_clear();   /* a set new value wins, even "skin" */
    prefs_raw_set_str("prefs_accent_color", "4");
    prefs_raw_set_str("pref_theme_accent", "skin");
    theme_init();
    CHECK(!strcmp(fp_get("pref_theme_accent"), "skin") && !fp_get("prefs_accent_color"));

    fp_clear();   /* only the theme key: removed, nothing written */
    prefs_raw_set_str("prefs_theme_color", "0");
    theme_init();
    CHECK(!fp_get("prefs_theme_color") && !fp_get("pref_theme_accent"));

    fp_clear();   /* the default purple index */
    prefs_raw_set_str("prefs_accent_color", "2");
    theme_init();
    CHECK(!fp_get("prefs_accent_color") && !fp_get("pref_theme_accent"));
    fp_clear();
    theme_reload();
}

int main(void)
{
    test_skins_and_compose();
    test_shrugtheme_kt();
    test_override_order();
    test_kotlin_rules();
    test_units_and_glass();
    test_live_update();
    test_migration();
    if (failures) printf("test_theme: %d failure(s)\n", failures);
    else printf("test_theme: ok\n");
    return failures != 0;
}
