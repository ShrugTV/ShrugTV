/* LINK: prefs_schema_gen.c chatcolor.c utf.c unicode_tables.c */
/* NEEDS-CONTRACT: prefs.h */
/*
 * Unit test of src/chat/chatcfg.c (P17, chat-3): ChatPrefs.from, ChatAppearance and the enums against the expectations of
 * the Android tests ChatPrefsTest, ChatAppearanceTest and ChatAnimationTest, and the defaults of the generated schema
 * (Prefs.kt). The prefs store is faked here over the schema: stored text per key, booleans as "true"/"false".
 */
#include "chatcfg.h"
#include "chatcolor.h"
#include "prefs.h"
#include "prefs_schema.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define CHECKS(a, b) do { checks++; if (strcmp((a), (b))) { printf("FAIL line %d: '%s' != '%s'\n", __LINE__, (a), (b)); failures++; } } while (0)

static int still;
int anim_still(void) { return still; }          /* anim.c: "Animations: Off" */

/* ---- fake prefs over the generated schema ---- */
static char *stored[PREF__N];
static int stored_is_bool[PREF__N];
static int batches;

const PrefDef *pref_def(PrefId id) { return id >= 0 && id < PREF__N ? &gen_prefs[id] : NULL; }
PrefId pref_id(const char *key)
{
    for (int i = 0; i < PREF__N; i++)
        if (!strcmp(gen_prefs[i].key, key)) return i;
    return PREF_NONE;
}
const char *pref_str(PrefId id) { return stored[id] ? stored[id] : gen_prefs[id].def; }
int pref_bool(PrefId id) { return !strcmp(pref_str(id), "true"); }
int pref_is_set(PrefId id) { return stored[id] != NULL; }
static void put(PrefId id, const char *v, int is_bool)
{
    free(stored[id]);
    stored[id] = NULL;
    if (v) {
        stored[id] = malloc(strlen(v) + 1);
        strcpy(stored[id], v);
    }
    stored_is_bool[id] = is_bool;
}
void pref_set_str(PrefId id, const char *v) { put(id, v, 0); }
void pref_set_bool(PrefId id, int v) { put(id, v ? "true" : "false", 1); }
void pref_set_int(PrefId id, long long v)
{
    char b[32];
    snprintf(b, sizeof b, "%lld", v);
    put(id, b, 0);
}
void pref_remove(PrefId id) { put(id, NULL, 0); }
int prefs_raw_get(const char *key, int *is_bool, int *b, const char **s)
{
    PrefId id = pref_id(key);
    if (id < 0 || !stored[id]) return 0;
    *is_bool = stored_is_bool[id];
    *b = !strcmp(stored[id], "true");
    *s = stored[id];
    return 1;
}
void prefs_batch_begin(void) { batches++; }
void prefs_batch_end(void) {}

static void reset(void)
{
    for (int i = 0; i < PREF__N; i++) put(i, NULL, 0);
}

static void set(const char *key, const char *v) { pref_set_str(pref_id(key), v); }

int main(void)
{
    /* ChatPrefsTest */
    CHECK(chat_text_sp("2") == 14.0f);
    CHECK(chat_text_sp("6") == 10.0f);
    CHECK(chat_text_sp("0") == 16.0f);
    CHECK(chat_text_sp("7") == 17.0f);
    CHECK(chat_text_sp("12") == 22.0f);
    CHECK(chat_text_sp("13") == 14.0f);
    CHECK(chat_text_sp(NULL) == 14.0f);
    CHECK(chat_text_sp("x") == 14.0f);
    CHECK(chat_text_sp(" 2") == 14.0f);               /* toIntOrNull does not trim: garbage -> 14 */
    CHECK(chat_reply_chars(NULL) == 78);
    CHECK(chat_reply_chars("abc") == 78);
    CHECK(chat_reply_chars(" 120 ") == 120);
    CHECK(chat_reply_chars("3") == 20);
    CHECK(chat_reply_chars("9999") == 300);
    CHECK(chat_emote_px("1", 28.0f, 2.0f) == 50);
    CHECK(chat_emote_px("0", 28.0f, 2.0f) == 39);
    CHECK(chat_emote_px("40", 28.0f, 2.0f) == 40);
    CHECK(chat_emote_px("40", 28.0f, 3.0f) == 60);
    CHECK(chat_emote_px(NULL, 0.0f, 0.0f) > 0);
    CHECK(chat_emote_px("2", 28.0f, 2.0f) == 8);        /* 2 * 2 / 2 = 2 -> at least 8 */
    CHECK(chat_width_dp("0", 14.0f) == 224.0f);
    CHECK(chat_width_dp("0", 16.0f) == 256.0f);
    CHECK(chat_width_dp("300", 14.0f) == 300.0f);
    CHECK(chat_width_dp("20", 14.0f) == 100.0f);
    CHECK(chat_width_dp("900", 14.0f) == 600.0f);
    CHECK(chat_width_dp("x", 14.0f) == 224.0f);
    CHECK(chat_layout_of(NULL) == CHAT_LAYOUT_SIDE_BY_SIDE);
    CHECK(chat_layout_of("unknown") == CHAT_LAYOUT_SIDE_BY_SIDE);
    CHECK(chat_layout_of("overlay") == CHAT_LAYOUT_OVERLAY);
    CHECK(chat_layout_of("transparent") == CHAT_LAYOUT_TRANSPARENT);
    CHECK(chat_deleted_style_of("hide") == CHAT_DELETED_HIDE && chat_deleted_style_of("x") == CHAT_DELETED_STRIKE);
    CHECK(chat_vertical_of("top") == CHAT_VERTICAL_TOP && chat_vertical_of(NULL) == CHAT_VERTICAL_BOTTOM);
    CHECK(chat_shadow_of("on") == CHAT_SHADOW_ON && chat_shadow_of("off") == CHAT_SHADOW_OFF &&
          chat_shadow_of("x") == CHAT_SHADOW_AUTO);
    CHECK(chat_highlight_color("green") == 0x3DDC84 && chat_highlight_color("nonsense") == 0x9F7AEA);

    /* ChatAnimationTest: add and move times */
    int move = -1;
    CHECK(chat_animation_ms(chat_animation_of("off"), &move) == 0 && move == 0);
    CHECK(chat_animation_ms(chat_animation_of("fade"), &move) == 220 && move == 0);
    CHECK(chat_animation_ms(chat_animation_of("slide"), &move) == 180 && move == 180);
    CHECK(chat_animation_ms(chat_animation_of("slow"), &move) == 320 && move == 320);
    CHECK(chat_animation_of("bogus") == CHAT_ANIM_SLIDE);

    int v;
    CHECK(chat_toint("-12", &v) && v == -12);
    CHECK(chat_toint("+7", &v) && v == 7);
    CHECK(!chat_toint("", &v) && !chat_toint("1 ", &v) && !chat_toint("99999999999", &v) && !chat_toint("-", &v));

    /* Defaults: everything from the schema (Prefs.kt) */
    reset();
    ChatCfg c;
    chatcfg_load(&c);
    CHECK(c.join_chat && c.show_chat && c.vod_chat);
    /* the chat defaults are the author's TV setup since 2026-12-15: font 5, width 200, opacity 5, compact ... */
    CHECK(c.text_sp == 11.0f && c.text_px == 22.0f && c.emote_px > 0 && c.badge_px == 25);
    CHECK(c.animated);
    CHECK(c.delay_auto && c.delay_ms == 0);                 /* migrateDelay: unset counts as "0" -> auto */
    CHECKS(pref_str(pref_id("prefs_chat_delay")), "auto");
    CHECK(pref_bool(pref_id("prefs_chat_delay_auto_migrated")));
    CHECK(!c.show_prime);
    CHECK(c.look.layout == CHAT_LAYOUT_SIDE_BY_SIDE && c.look.width_value == 200 && c.look.opacity_index == 5 &&
          !c.look.on_left && c.look.font_value == 5 && !strcmp(c.look.emote_value, "1") &&
          c.look.height_percent == 100 && c.look.vertical == CHAT_VERTICAL_BOTTOM);
    CHECK(c.width_dp == 200.0f && fabsf(c.bg_alpha - 0.5f) < 1e-6f);
    CHECK(c.providers == EMOTES_ALL);
    CHECK(c.zero_width && c.show_badges && c.paints_7tv && c.badges_7tv && c.personal_7tv && c.recent_messages);
    CHECK(c.reply_chars == 98);
    CHECK(c.alternate && c.separators && c.compact && !c.timestamps);
    CHECK(c.deleted_style == CHAT_DELETED_STRIKE && c.animation == CHAT_ANIM_OFF && c.text_shadow == CHAT_SHADOW_AUTO);
    CHECK(c.name_colors == CHAT_NAMES_READABLE);
    CHECK(c.merge_window_ms == 5000);
    CHECK(!c.show_subs && !c.show_gifts && !c.filter_bots && !c.filter_commands);   /* sub notices hidden by default */
    CHECK(!c.hl_broadcaster && !c.hl_mods && !c.hl_vips && c.hl_color == 0x9F7AEA);
    /* "Animations: Off" stops the chat's own motion, the stored choices stay */
    set("pref_chat_animation", "slide");
    chatcfg_load(&c);
    CHECK(c.animated && c.animation == CHAT_ANIM_SLIDE);
    still = 1;
    chatcfg_load(&c);
    CHECK(!c.animated && c.animation == CHAT_ANIM_OFF && !strcmp(pref_str(pref_id("pref_chat_animation")), "slide"));
    still = 0;
    set("pref_chat_animation", "off");

    /* the migration runs once: a later "0" (switched off) stays */
    set("prefs_chat_delay", "0");
    chatcfg_load(&c);
    CHECK(!c.delay_auto && c.delay_ms == 0);
    CHECKS(pref_str(pref_id("prefs_chat_delay")), "0");
    /* an old stored "0" before the migration becomes auto; a fixed value stays */
    reset();
    set("prefs_chat_delay", "0");
    chatcfg_load(&c);
    CHECK(c.delay_auto);
    reset();
    set("prefs_chat_delay", "2500");
    chatcfg_load(&c);
    CHECK(!c.delay_auto && c.delay_ms == 2500);
    set("prefs_chat_delay", "-5");
    chatcfg_load(&c);
    CHECK(c.delay_ms == 0);

    /* odd stored values */
    reset();
    set("prefs_chat_font_size", "8");
    set("pref_chat_emote_size", "0");
    set("pref_chat_width", "350");
    set("pref_chat_background_opacity", "10");
    set("pref_chat_position", "5");
    set("pref_chat_height", "40");
    set("pref_chat_layout", "transparent");
    set("pref_chat_merge_repeats", "90");
    set("pref_chat_reply_chars", "200");
    set("pref_chat_emotes_bttv", "false");
    set("pref_chat_highlight_color", "blue");
    set("pref_chat_name_colors", "accent");
    chatcfg_load(&c);
    CHECK(c.text_sp == 18.0f && c.text_px == 36.0f);
    CHECK(c.emote_px == 50);                  /* 36 * 1.4 = 50.4 -> 50 */
    CHECK(c.badge_px == 41);                  /* (int)(36 * 1.15) */
    CHECK(c.width_dp == 350.0f);
    CHECK(c.look.opacity_index == 9 && fabsf(c.bg_alpha - 0.9f) < 1e-6f);
    CHECK(c.look.on_left);
    CHECK(c.look.height_percent == 100);       /* not one of 33/50/66/75/100 */
    CHECK(c.look.layout == CHAT_LAYOUT_TRANSPARENT);
    CHECK(c.merge_window_ms == 60000);
    CHECK(c.reply_chars == 200);
    CHECK(c.providers == (EMOTES_MASK(EMOTES_7TV) | EMOTES_MASK(EMOTES_FFZ)));
    CHECK(c.hl_color == 0x4FA3FF && c.name_colors == CHAT_NAMES_ACCENT);
    set("prefs_chat_font_size", "x");
    chat_appearance_load(&c.look);
    CHECK(c.look.font_value == 2);
    set("prefs_chat_font_size", "13");
    chatcfg_load(&c);
    CHECK(c.look.font_value == 2 && c.text_sp == 14.0f);

    /* ChatAppearanceTest: steps */
    ChatAppearance a;
    memset(&a, 0, sizeof a);
    a.layout = CHAT_LAYOUT_SIDE_BY_SIDE;
    a.font_value = 2;
    a.opacity_index = 6;
    a.height_percent = 100;
    a.vertical = CHAT_VERTICAL_BOTTOM;
    strcpy(a.emote_value, "1");
    chat_step_layout(&a, 1);
    CHECK(a.layout == CHAT_LAYOUT_OVERLAY);
    chat_step_layout(&a, -2);
    CHECK(a.layout == CHAT_LAYOUT_TRANSPARENT);    /* floorMod: wraps */
    /* width: auto = 224 dp at 14 sp; right -> 225, left from auto stays auto */
    chat_step_width(&a, 1);
    CHECK(a.width_value == 225);
    chat_step_width(&a, 1);
    CHECK(a.width_value == 250);
    chat_step_width(&a, -1);
    CHECK(a.width_value == 225);
    a.width_value = 100;
    chat_step_width(&a, -1);
    CHECK(a.width_value == 0);
    chat_step_width(&a, -1);
    CHECK(a.width_value == 0);
    a.width_value = 300;
    chat_step_width(&a, 1);
    CHECK(a.width_value == 300);
    a.width_value = 350;                          /* a value of the settings list beyond the editor's steps */
    chat_step_width(&a, -1);
    CHECK(a.width_value == 300);
    a.width_value = 0;
    a.font_value = 12;                            /* 22 sp -> auto 352 dp: right goes to the last fixed width */
    chat_step_width(&a, 1);
    CHECK(a.width_value == 300);
    a.font_value = 2;
    chat_step_opacity(&a, 5);
    CHECK(a.opacity_index == 9);
    chat_step_opacity(&a, -20);
    CHECK(a.opacity_index == 0);
    chat_toggle_position(&a);
    CHECK(a.on_left);
    chat_step_font(&a, 1);
    CHECK(a.font_value == 1);
    chat_step_font(&a, 2);
    CHECK(a.font_value == 7);
    a.font_value = 12;
    chat_step_font(&a, 1);
    CHECK(a.font_value == 12);
    a.font_value = 99;                             /* unknown -> from "2" */
    chat_step_font(&a, -1);
    CHECK(a.font_value == 3);
    chat_step_emote(&a, -1);
    CHECKS(a.emote_value, "0");
    chat_step_emote(&a, 1);
    CHECKS(a.emote_value, "1");
    chat_step_height(&a, -1);
    CHECK(a.height_percent == 75);
    chat_step_height(&a, -10);
    CHECK(a.height_percent == 33);
    a.height_percent = 40;                         /* first >= 40 is 50 */
    chat_step_height(&a, 1);
    CHECK(a.height_percent == 66);
    chat_step_vertical(&a, -1);
    CHECK(a.vertical == CHAT_VERTICAL_MIDDLE);
    chat_step_vertical(&a, -5);
    CHECK(a.vertical == CHAT_VERTICAL_TOP);
    ChatAppearance b = a;
    CHECK(!chat_appearance_sizes_differ(&a, &b));
    strcpy(b.emote_value, "40");
    CHECK(chat_appearance_sizes_differ(&a, &b));

    /* save writes the entry values, position 5/2, the emote text unchanged, in one batch */
    reset();
    a.layout = CHAT_LAYOUT_OVERLAY;
    a.on_left = 1;
    strcpy(a.emote_value, "40");
    int before = batches;
    chat_appearance_save(&a);
    CHECK(batches == before + 1);
    CHECKS(pref_str(pref_id("pref_chat_layout")), "overlay");
    CHECKS(pref_str(pref_id("pref_chat_position")), "5");
    CHECKS(pref_str(pref_id("pref_chat_emote_size")), "40");
    CHECKS(pref_str(pref_id("pref_chat_vertical")), "top");
    CHECKS(pref_str(pref_id("pref_chat_height")), "66");
    ChatAppearance back;
    chat_appearance_load(&back);
    CHECK(back.layout == a.layout && back.on_left && back.height_percent == 66 && !strcmp(back.emote_value, "40"));

    EmotesConfig ec;
    chatcfg_load(&c);
    chatcfg_emotes(&c, &ec);
    /* font value 3 = 13 sp = 26 px: badge (int)(26 * 1.15) = 29; emote "40" is fixed */
    CHECK(c.text_sp == 13.0f && ec.emote_px == 40 && ec.badge_px == 29&& ec.providers == EMOTES_ALL && ec.cosmetics && ec.animated);

    printf("test_chatcfg: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
