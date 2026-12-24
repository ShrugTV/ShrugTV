/*
 * The tour at the first start and the "What's new" card after an update (P29).
 *
 * When: once home is ready (EV_HOME_READY) the start rule (tour_rules.c) reads priv/tour.json
 * ({"tour":"<version>","seen":"<version>"}) and decides: no marker -> the tour; a new minor or major version -> the
 * "What's new" card, if the changelog has "New" bullets newer than the seen version; a patch -> nothing, the marker
 * follows. Either is shown only when home is the top screen (the splash gone, not in the player or on the sign-in
 * page): checked again every second until then, at most for this run. The marker is written when the tour or the
 * card opens, so a skipped tour does not come back. Signed in or not makes no difference: the tour explains the
 * remote, not the account, and its last card points to "Sign in" on Home. Drive scripts (testdrive) never see it by
 * itself: they start with a fresh data dir, so without this rule every script would meet the tour; the words of
 * dev_tour.c run the same rule on demand (SHRUG_TOUR=1 lets it run by itself under a script too).
 *
 * The tour: seven full-screen cards over the dimmed home, each a drawn illustration on the left (a remote with the keys
 * of the card lit, a player with chat and switcher, a demo home with the mini player, a phone with a pad and a
 * keyboard) and on the right "n of N", the title, an intro and the key lines. The key lines come from one table
 * (LINES): a key glyph and a text, so the cards and the glyphs stay consistent. OK or Right: next, Left: back, Back:
 * skip. Settings -> App -> About -> "Tour" opens it again (infopages.c, settings_screen.c).
 * The input profile (keys.h) picks the platform's version: Android TV / Fire TV drop the colour
 * card and the colour-key lines; the Windows app (KP_KEYBOARD) draws a keyboard and a mouse instead of the remote, key
 * caps (Enter, Esc, F1, F2-F5, the space bar) instead of the remote's keys, turns the colour card into "Shortcut keys"
 * (F2-F5, Space and F) and takes the PC texts of PC_TEXT where a remote text would name keys it does not have.
 * Everything is drawn with the app's primitives and the settings preview's sample picture (sp_sample_frame): no
 * picture file, no network. The illustration goes into one cached layer, drawn again only when the card, the theme or
 * the language changes; a steady card costs a texture copy plus its texts, and nothing is drawn while it stands still
 * (idle = 0 frames).
 * The second card asks for the text size (tour_size.c): Up/Down go through its three steps, the
 * illustration shows the focused one, OK takes it and goes on.
 *
 * "What's new": one card "New in version <v>" with the first sentence of at most 6 "New" bullets of every version
 * after the seen one up to the running one (newest first), from the changelog the Changes page shows
 * (assets/changelog.md, parsed by infopages.c). OK on "Close" or Back closes; "All changes" opens the Changes page.
 */
#include "settings_int.h"
#include "tour_int.h"

#include "account.h"
#include "anim.h"
#include "app.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "keys.h"
#include "picklist.h"
#include "reg.h"
#include "scr.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the running version; drive scripts may set another one (dev_tour.c "tour_version") */
#ifdef SHRUG_DESKTOP
static char td_version[32];
void tour_set_version(const char *v)
{
    if (v && !strcmp(v, "newest")) v = ip_cl_count() ? ip_cl_version(0) : "";
    snprintf(td_version, sizeof td_version, "%s", v && strcmp(v, "off") ? v : "");
}
#endif
const char *tour_version(void)
{
#ifdef SHRUG_DESKTOP
    if (td_version[0]) return td_version;
#endif
    return app_version();
}

/* ---------------------------------------------------------------- the cards and their key lines */

typedef enum {
    G_ARROWS, G_LEFTRIGHT, G_UP, G_DOWN, G_OK, G_OK_HOLD, G_BACK, G_PLAY, G_RED, G_GREEN, G_YELLOW, G_BLUE,
    G_VOLUME, G_LAST, G_FULL, G_STEP1, G_STEP2, G_STEP3, G_STEP4, G_DOT
} Glyph;

typedef enum { ILL_REMOTE_NAV, ILL_PLAYER, ILL_REMOTE_COLOURS, ILL_MINI, ILL_PHONE, ILL_DONE, ILL_SIZE } Illus;

typedef struct { StrId title, intro; Illus ill; } Card;
typedef struct { int card; Glyph g; StrId text; StrId a1, a2; int signed_out, pc_only; } Line;   /* a1/a2: string
                                arguments, -1 = none; signed_out: only then; pc_only: only with the keyboard profile */

static const Card CARDS[] = {
    { S_webos_tour_remote_title, S_webos_tour_remote_intro, ILL_REMOTE_NAV },
    { S_webos_tour_player_title, S_webos_tour_player_intro, ILL_PLAYER },
    { S_webos_tour_colours_title, S_webos_tour_colours_intro, ILL_REMOTE_COLOURS },
    { S_webos_tour_mini_title, S_webos_tour_mini_intro, ILL_MINI },
    { S_webos_tour_phone_title, S_webos_tour_phone_intro, ILL_PHONE },
    { S_webos_tour_done_title, S_webos_tour_done_intro, ILL_DONE },
    { S_theme_text_scale, S_webos_tour_size_intro, ILL_SIZE },
};
#define N_ALL COUNT_OF(CARDS)
#define CARD_COLOURS 2
#define CARD_SIZE 6
static const int ORDER[] = { 0, CARD_SIZE, 1, CARD_COLOURS, 3, 4, 5 };
/* Android TV / Fire TV: no colour card and no colour-key lines until a colour key has arrived on that device
 * (keys_has_colour_keys(), priv/input.json) */
#define HAS_COLOUR_KEYS keys_has_colour_keys()
static int keyboard(void) { return keys_profile() == KP_KEYBOARD; }
static int shown[N_ALL], n_shown;                /* the cards of this platform, in order */
#define N_CARDS n_shown
#define CARD(i) CARDS[shown[i]]

static const Line LINES[] = {
    { 0, G_ARROWS, S_webos_tour_key_arrows, -1, -1 },
    { 0, G_OK, S_webos_tour_key_ok, -1, -1 },
    { 0, G_OK_HOLD, S_webos_tour_key_ok_hold, -1, -1 },
    { 0, G_BACK, S_webos_tour_key_back, -1, -1 },
    { 1, G_LEFTRIGHT, S_webos_tour_key_zap, -1, -1 },
    { 1, G_UP, S_webos_tour_key_switcher, -1, -1 },
    { 1, G_LAST, S_webos_tour_key_last, -1, -1 },                  /* the channel before */
    { 1, G_DOWN, S_webos_tour_key_bar, -1, -1 },
    { 1, G_BLUE, S_webos_tour_key_chat, -1, -1 },
    { 1, G_VOLUME, S_webos_tour_key_volume_keys_pc, -1, -1, 0, 1 },   /* the Windows app's volume */
    { 2, G_RED, S_webos_tour_key_red, -1, -1 },
    { 2, G_YELLOW, S_webos_tour_key_yellow, -1, -1 },
    { 2, G_BLUE, S_webos_tour_key_blue, -1, -1 },
    { 2, G_GREEN, S_webos_tour_key_green, -1, -1 },
    { 2, G_PLAY, S_webos_tour_key_pause_pc, -1, -1, 0, 1 },
    { 2, G_FULL, S_webos_tour_key_full_pc, -1, -1, 0, 1 },         /* F, K, M, C: player.c pc_letter (#669) */
    { 3, G_BACK, S_webos_tour_key_mini_back, -1, -1 },
    { 3, G_PLAY, S_webos_tour_key_mini_play, -1, -1 },
    { 3, G_RED, S_webos_tour_key_mini_close, -1, -1 },
    { 4, G_STEP1, S_webos_tour_phone_step1, S_settings_companion_category, S_settings_companion_enabled },
    { 4, G_STEP2, S_webos_tour_phone_step1b, S_settings_companion_pair, -1 },
    { 4, G_STEP3, S_webos_tour_phone_step2, -1, -1 },
    { 4, G_STEP4, S_webos_tour_phone_step3, -1, -1 },
    { 5, G_DOT, S_webos_tour_done_sign_in, S_home_sign_in, -1, 1 },
    { 5, G_DOT, S_webos_tour_done_again, S_info_title_about, S_webos_tour_again_title },
    { CARD_SIZE, G_DOT, S_webos_tour_size_later, S_pref_title_appearance, S_theme_text_scale },
};

static int colour_glyph(Glyph g) { return g == G_RED || g == G_GREEN || g == G_YELLOW || g == G_BLUE; }

/* the keyboard's texts where the remote's name keys a PC does not have (KP_KEYBOARD) */
static const struct { StrId tv, pc; } PC_TEXT[] = {
    { S_webos_tour_skip_hint, S_webos_tour_skip_hint_pc },
    { S_webos_tour_remote_intro, S_webos_tour_remote_intro_pc },
    { S_webos_tour_key_arrows, S_webos_tour_key_arrows_pc },
    { S_webos_tour_key_ok, S_webos_tour_key_ok_pc },
    { S_webos_tour_key_ok_hold, S_webos_tour_key_ok_hold_pc },
    { S_webos_tour_key_back, S_webos_tour_key_back_pc },
    { S_webos_tour_key_last, S_webos_tour_key_last_pc },
    { S_webos_tour_key_bar, S_webos_tour_key_bar_pc },
    { S_webos_tour_key_chat, S_webos_tour_key_chat_keys_pc },
    { S_webos_tour_colours_title, S_webos_tour_colours_title_pc },
    { S_webos_tour_colours_intro, S_webos_tour_colours_intro_pc },
    { S_webos_tour_key_mini_back, S_webos_tour_key_mini_back_pc },
    { S_webos_tour_key_mini_play, S_webos_tour_key_mini_play_pc },
    { S_webos_tour_key_mini_close, S_webos_tour_key_mini_close_pc },
    { S_webos_tour_phone_intro, S_webos_tour_phone_intro_pc },
    { S_webos_tour_phone_step3, S_webos_tour_phone_step3_pc },
};

static const char *pc_tr(StrId id)
{
    if (keyboard())
        for (int i = 0; i < COUNT_OF(PC_TEXT); i++)
            if (PC_TEXT[i].tv == id) return tr(PC_TEXT[i].pc);
    if (id == S_webos_tour_key_last && !HAS_COLOUR_KEYS) return tr(S_webos_tour_key_last_pad);   /* nor digits */
    return tr(id);
}

static void cards_init(void)
{
    n_shown = 0;
    for (int i = 0; i < COUNT_OF(ORDER); i++)
        if (HAS_COLOUR_KEYS || ORDER[i] != CARD_COLOURS) shown[n_shown++] = ORDER[i];
}

static const char *line_text(const Line *l, char *buf, size_t n)
{
    if (l->a1 < 0) return pc_tr(l->text);
    TrArg a[2] = { TA_S(tr(l->a1)), TA_S(l->a2 >= 0 ? tr(l->a2) : "") };
    tr_format(buf, n, pc_tr(l->text), a, l->a2 >= 0 ? 2 : 1);
    return buf;
}

/* the remote's colour keys */
#define C_RED 0xFFE53935u
#define C_GREEN 0xFF43A047u
#define C_YELLOW 0xFFFDD835u
#define C_BLUE 0xFF1E88E5u
/* the drawn remote (fixed, like a real one: it is an object, not part of the skin) */
#define C_BODY 0xFF202027u
#define C_EDGE 0xFF3A3A45u
#define C_PAD 0xFF33333Du
#define C_KEY 0xFF464652u
#define C_MARK 0xFFD6D6DEu

/* ---------------------------------------------------------------- small drawing helpers */

static void tri(float cx, float cy, float r, int dir, Argb c)   /* dir 0 up, 1 right, 2 down, 3 left */
{
    static const float A[4] = { -1.5707963f, 0.0f, 1.5707963f, 3.1415927f };
    SDL_FPoint p[3];
    for (int i = 0; i < 3; i++) {
        float a = A[dir] + i * 2.0943951f;
        p[i].x = cx + cosf(a) * r;
        p[i].y = cy + sinf(a) * r;
    }
    gfx_poly(p, 3, c);
}

static void back_arrow(float cx, float cy, float s, Argb c)   /* a curved "back" arrow drawn from lines */
{
    float w = s * 0.11f;
    gfx_line(cx - s * 0.32f, cy - s * 0.12f, cx + s * 0.18f, cy - s * 0.12f, w, 1, c);
    gfx_line(cx + s * 0.18f, cy - s * 0.12f, cx + s * 0.3f, cy + s * 0.02f, w, 1, c);
    gfx_line(cx + s * 0.3f, cy + s * 0.02f, cx + s * 0.18f, cy + s * 0.18f, w, 1, c);
    gfx_line(cx + s * 0.18f, cy + s * 0.18f, cx - s * 0.05f, cy + s * 0.18f, w, 1, c);
    gfx_line(cx - s * 0.32f, cy - s * 0.12f, cx - s * 0.16f, cy - s * 0.28f, w, 1, c);
    gfx_line(cx - s * 0.32f, cy - s * 0.12f, cx - s * 0.16f, cy + s * 0.04f, w, 1, c);
}

static void ok_label(float cx, float cy, float sp, Argb c)
{
    TextStyle s = st_font(sp, FW_BOLD, 0.5f);
    const char *t = tr(S_webos_tour_key_ok_label);
    TextMetrics m = text_measure(t, &s, NULL);
    text_draw(t, &s, NULL, cx - m.w / 2, cy - m.h / 2, c);
}

static void lit_ring(float cx, float cy, float r)
{
    gfx_radial(cx, cy, r * 1.5f, argb_fade(T.c.focus, 0.35f), T.c.focus & 0x00FFFFFFu);
    gfx_circle_stroke(cx, cy, r + dp(3), dp(2.5f), T.c.focus);
}

/* a keyboard key cap w wide centred on (cx, cy): its label (NULL = none) and, for a stand-in of a colour key, the colour
 * as a bar under the label (0 = none) */
static void keycap(float cx, float cy, float w, float h, const char *label, Argb bar)
{
    Rectf r = rectf(cx - w / 2, cy - h / 2, w, h);
    gfx_rrect(r, dp(5), C_KEY);
    gfx_rrect_stroke(r, dp(5), dp(1.5f), C_EDGE);
    if (label) {
        TextStyle s = st_font(9, FW_BOLD, 0);
        TextMetrics m = text_measure(label, &s, NULL);
        text_draw(label, &s, NULL, cx - m.w / 2, cy - m.h / 2 - (bar ? dp(2) : 0), C_MARK);
    }
    if (bar) gfx_rrect(rectf(r.x + dp(6), r.y + h - dp(6), w - dp(12), dp(3)), dp(1.5f), bar);
}

static float cap_w(const char *label, float min)
{
    TextStyle s = st_font(9, FW_BOLD, 0);
    float w = text_measure(label, &s, NULL).w + dp(14);
    return w > min ? w : min;
}

/* the keyboard's glyph of a line (KP_KEYBOARD) */
static void kb_glyph(Glyph g, float cx, float cy)
{
    float k = dp(17), h = dp(24);
    switch (g) {
    case G_ARROWS:
        keycap(cx, cy - dp(9), k, k, NULL, 0);
        tri(cx, cy - dp(9), dp(3.5f), 0, C_MARK);
        for (int i = -1; i <= 1; i++) {
            keycap(cx + i * (k + dp(2)), cy + dp(10), k, k, NULL, 0);
            tri(cx + i * (k + dp(2)), cy + dp(10), dp(3.5f), i < 0 ? 3 : i > 0 ? 1 : 2, C_MARK);
        }
        break;
    case G_LEFTRIGHT:
        for (int i = 0; i < 2; i++) {
            float x = cx + (i ? 1 : -1) * dp(12);
            keycap(x, cy, dp(22), dp(22), NULL, 0);
            tri(x, cy, dp(4.5f), i ? 1 : 3, C_MARK);
        }
        break;
    case G_UP: case G_DOWN:
        keycap(cx, cy, dp(24), dp(24), NULL, 0);
        tri(cx, cy + (g == G_UP ? dp(1) : -dp(1)), dp(5), g == G_UP ? 0 : 2, C_MARK);
        break;
    case G_OK: {
        const char *t = tr(S_webos_keyhint_enter);
        keycap(cx, cy, cap_w(t, dp(40)), h, t, 0);
        break;
    }
    case G_OK_HOLD: keycap(cx, cy, dp(30), h, "F1", 0); break;
    case G_BACK: keycap(cx, cy, dp(32), h, "Esc", 0); break;
    case G_PLAY: {
        /* the space bar: a wide cap with the bracket mark of its symbol */
        keycap(cx, cy, dp(50), h, NULL, 0);
        float w = dp(9), y = cy + dp(2), sw = dp(1.6f);
        gfx_line(cx - w, cy - dp(3), cx - w, y, sw, 1, C_MARK);
        gfx_line(cx - w, y, cx + w, y, sw, 1, C_MARK);
        gfx_line(cx + w, y, cx + w, cy - dp(3), sw, 1, C_MARK);
        break;
    }
    case G_RED: case G_GREEN: case G_YELLOW: case G_BLUE: {
        KeyCode kc = g == G_RED ? K_RED : g == G_GREEN ? K_GREEN : g == G_YELLOW ? K_YELLOW : K_BLUE;
        Argb c = g == G_RED ? C_RED : g == G_GREEN ? C_GREEN : g == G_YELLOW ? C_YELLOW : C_BLUE;
        keycap(cx, cy, dp(32), dp(28), keys_colour_cap(kc), c);
        break;
    }
    case G_VOLUME:     /* + and - side by side */
        keycap(cx - dp(12), cy, dp(22), dp(22), "+", 0);
        keycap(cx + dp(12), cy, dp(22), dp(22), "\xE2\x88\x92", 0);
        break;
    case G_LAST: keycap(cx, cy, dp(34), h, "Tab", 0); break;
    case G_FULL: keycap(cx, cy, dp(30), h, "F", 0); break;
    default: break;
    }
}

/* the key glyph of a line in a box w x h with its centre at (cx, cy) */
static void glyph(Glyph g, float cx, float cy)
{
    float r = dp(13);
    if (keyboard() && g < G_STEP1) { kb_glyph(g, cx, cy); return; }
    switch (g) {
    case G_ARROWS:
        gfx_circle(cx, cy, r + dp(2), C_PAD);
        for (int d = 0; d < 4; d++) {
            static const float DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
            tri(cx + DX[d] * r * 0.62f, cy + DY[d] * r * 0.62f, dp(3.5f), d, C_MARK);
        }
        gfx_circle(cx, cy, dp(4), C_KEY);
        break;
    case G_LEFTRIGHT:
        gfx_rrect(rectf(cx - dp(24), cy - dp(11), dp(48), dp(22)), dp(11), C_PAD);
        tri(cx - dp(13), cy, dp(5), 3, C_MARK);
        tri(cx + dp(13), cy, dp(5), 1, C_MARK);
        break;
    case G_UP: case G_DOWN:
        gfx_circle(cx, cy, r, C_PAD);
        tri(cx, cy + (g == G_UP ? dp(1) : -dp(1)), dp(6), g == G_UP ? 0 : 2, C_MARK);
        break;
    case G_OK: case G_OK_HOLD:
        if (g == G_OK_HOLD) {
            gfx_circle_stroke(cx, cy, r + dp(4), dp(2), T.c.accentLight);
            /* three ticks of a clock: "keep it pressed" */
            for (int i = 0; i < 3; i++) {
                float a = -1.5707963f + i * 0.5f;
                gfx_circle(cx + cosf(a) * (r + dp(4)), cy + sinf(a) * (r + dp(4)), dp(2.2f), T.c.accentLight);
            }
        }
        gfx_circle(cx, cy, r, C_KEY);
        ok_label(cx, cy, 8, C_MARK);
        break;
    case G_BACK:
        gfx_circle(cx, cy, r, C_PAD);
        back_arrow(cx, cy, dp(22), C_MARK);
        break;
    case G_PLAY:
        gfx_circle(cx, cy, r, C_PAD);
        tri(cx + dp(1.5f), cy, dp(6), 1, C_MARK);
        break;
    case G_LAST:
        if (HAS_COLOUR_KEYS) {
            TextStyle s = st_font(12, FW_BOLD, 0);
            TextMetrics m = text_measure("0", &s, NULL);
            gfx_circle(cx, cy, r, C_KEY);
            text_draw("0", &s, NULL, cx - m.w / 2, cy - m.h / 2, C_MARK);
            break;
        }
        for (int i = 0; i < 2; i++) {     /* Up, then Left */
            float x = cx + (i ? dp(12) : -dp(12));
            gfx_circle(x, cy, dp(11), C_PAD);
            tri(x, cy, dp(5), i ? 3 : 0, C_MARK);
        }
        break;
    case G_RED: case G_GREEN: case G_YELLOW: case G_BLUE: {
        Argb c = g == G_RED ? C_RED : g == G_GREEN ? C_GREEN : g == G_YELLOW ? C_YELLOW : C_BLUE;
        gfx_rrect(rectf(cx - dp(20), cy - dp(8), dp(40), dp(16)), dp(8), c);
        break;
    }
    case G_STEP1: case G_STEP2: case G_STEP3: case G_STEP4: {
        gfx_circle(cx, cy, r, T.c.accent);
        char d[4];
        snprintf(d, sizeof d, "%d", (int)(g - G_STEP1) + 1);
        TextStyle s = st_font(12, FW_EXTRABOLD, 0);
        TextMetrics m = text_measure(d, &s, NULL);
        text_draw(d, &s, NULL, cx - m.w / 2, cy - m.h / 2, T.c.onAccent);
        break;
    }
    default:
        gfx_circle(cx, cy, dp(5), T.c.accent);
        break;
    }
}

/* ---------------------------------------------------------------- illustrations */

/* a remote control: the D-pad with OK, Back and Home, the four colour keys, a number block; lit = 1 the
 * navigation keys, 2 the colour keys */
static void ill_remote(Rectf a, int lit)
{
    float bh = a.h * 0.9f, bw = bh * 0.36f;
    float bx = a.x + (a.w - bw) / 2, by = a.y + (a.h - bh) / 2;
    gfx_rrect(rectf(bx - dp(2), by - dp(2), bw + dp(4), bh + dp(4)), bw * 0.32f, C_EDGE);
    gfx_rrect(rectf(bx, by, bw, bh), bw * 0.3f, C_BODY);
    float cx = bx + bw / 2;
    /* power and the small top keys */
    gfx_circle(cx - bw * 0.26f, by + bh * 0.07f, bw * 0.06f, 0xFFB23B3Bu);
    for (int i = 0; i < 2; i++) gfx_rrect(rectf(cx + bw * (0.06f + i * 0.16f), by + bh * 0.06f, bw * 0.12f, bw * 0.05f),
                                          bw * 0.025f, C_KEY);
    float R = bw * 0.36f, dcy = by + bh * 0.28f;
    if (lit == 2) gfx_push_alpha(0.45f);
    if (lit == 1) lit_ring(cx, dcy, R);
    gfx_circle(cx, dcy, R, C_PAD);
    for (int d = 0; d < 4; d++) {
        static const float DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
        tri(cx + DX[d] * R * 0.74f, dcy + DY[d] * R * 0.74f, R * 0.12f, d, C_MARK);
    }
    gfx_circle(cx, dcy, R * 0.46f, C_KEY);
    ok_label(cx, dcy, 9, C_MARK);
    float sy = dcy + R * 1.5f, sr = bw * 0.1f;
    if (lit == 1) lit_ring(cx - bw * 0.26f, sy, sr);
    gfx_circle(cx - bw * 0.26f, sy, sr, C_KEY);
    back_arrow(cx - bw * 0.26f, sy, sr * 1.7f, C_MARK);
    gfx_circle(cx + bw * 0.26f, sy, sr, C_KEY);
    /* home: a small house */
    gfx_fill(rectf(cx + bw * 0.26f - sr * 0.35f, sy - sr * 0.05f, sr * 0.7f, sr * 0.45f), C_MARK);
    tri(cx + bw * 0.26f, sy - sr * 0.22f, sr * 0.55f, 0, C_MARK);
    /* volume and channel rockers */
    gfx_rrect(rectf(cx - bw * 0.36f, sy + sr * 1.8f, bw * 0.18f, bh * 0.13f), bw * 0.09f, C_KEY);
    gfx_rrect(rectf(cx + bw * 0.18f, sy + sr * 1.8f, bw * 0.18f, bh * 0.13f), bw * 0.09f, C_KEY);
    if (lit == 2) gfx_pop_alpha();
    /* colour keys */
    float ky = by + bh * 0.67f, kw = bw * 0.17f, kh = bw * 0.075f, gap = (bw * 0.8f - 4 * kw) / 3;
    static const Argb KC[4] = { C_RED, C_GREEN, C_YELLOW, C_BLUE };
    if (lit == 2) {
        Rectf row = rectf(cx - bw * 0.4f - dp(6), ky - dp(6), bw * 0.8f + dp(12), kh + dp(12));
        gfx_glow(row, row.h / 2, dp(14), argb_fade(T.c.focus, 0.5f));
        gfx_rrect_stroke(row, row.h / 2, dp(2.5f), T.c.focus);
    }
    for (int i = 0; i < 4; i++) gfx_rrect(rectf(cx - bw * 0.4f + i * (kw + gap), ky, kw, kh), kh / 2, KC[i]);
    /* number block */
    if (lit == 2) gfx_push_alpha(0.45f);
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            gfx_circle(cx + (c - 1) * bw * 0.25f, by + bh * (0.77f + r * 0.065f), bw * 0.065f, C_KEY);
    if (lit == 2) gfx_pop_alpha();
}

/* a PC keyboard and a mouse (KP_KEYBOARD) in place of the remote: lit = 1 the keys of the first card (arrows, Enter,
 * Esc, Backspace, F1, the right mouse button), 2 the shortcut keys (F2-F5 in their colours, the space bar) */
static void kb_key(float x, float y, float w, float h, int on, int dim, const char *label, Argb bar)
{
    float in = h * 0.08f;
    Rectf r = rectf(x + in, y + in, w - 2 * in, h - 2 * in);
    if (on) {
        gfx_glow(r, h * 0.2f, dp(8), argb_fade(T.c.focus, 0.55f));
        gfx_rrect(r, h * 0.16f, C_KEY);
        gfx_rrect_stroke(r, h * 0.16f, dp(1.5f), T.c.focus);
    } else {
        gfx_rrect(r, h * 0.16f, dim ? argb_fade(C_KEY, 0.5f) : C_KEY);
    }
    if (label) {
        TextStyle s = st_font(7, FW_BOLD, 0);
        TextMetrics m = text_measure(label, &s, NULL);
        text_draw(label, &s, NULL, r.x + (r.w - m.w) / 2, r.y + (r.h - m.h) / 2 - (bar ? h * 0.08f : 0),
                  on ? C_MARK : argb_fade(C_MARK, 0.6f));
    }
    if (bar) gfx_rrect(rectf(r.x + r.w * 0.2f, r.y + r.h * 0.74f, r.w * 0.6f, r.h * 0.1f), r.h * 0.05f, bar);
}

static void ill_keyboard(Rectf a, int lit)
{
    /* 19 units wide: the main block of 15, a gap of 0.5, the arrows' 3 (and 0.5 of edge) */
    float kw = a.w, u = kw / 19.0f, kh = u * 6.6f;
    float mw = u * 3.4f, mh = u * 5.0f, group = kh + u + mh;     /* keyboard, gap, mouse: centred */
    float x0 = a.x, y0 = a.y + (a.h > group ? (a.h - group) / 2 : 0);
    gfx_rrect(rectf(x0, y0, kw, kh), u * 0.5f, C_EDGE);
    gfx_rrect(rectf(x0 + u * 0.12f, y0 + u * 0.12f, kw - u * 0.24f, kh - u * 0.24f), u * 0.42f, C_BODY);
    float bx = x0 + u * 0.4f, by = y0 + u * 0.35f;
    int d1 = lit == 2, d2 = lit == 1;     /* what the card does not light is dimmed */
    /* function row: Esc, F1-F12 in groups of four */
    kb_key(bx, by, u, u, lit == 1, d1, "Esc", 0);
    static const Argb FC[4] = { C_RED, C_GREEN, C_YELLOW, C_BLUE };
    for (int i = 0; i < 12; i++) {
        float fx = bx + u * (1.5f + i + (i / 4) * 0.25f);
        char lb[4];
        snprintf(lb, sizeof lb, "F%d", i + 1);
        int on = (lit == 1 && i == 0) || (lit == 2 && i >= 1 && i <= 4);
        int lab = i <= 4;
        kb_key(fx, by, u, u, on, lit == 2 ? !on : d2 && !on, lab ? lb : NULL, i >= 1 && i <= 4 ? FC[i - 1] : 0);
    }
    /* the main block: four rows with their wide keys, then the bottom row with the space bar */
    static const float ROW[4][3] = {     /* first key, keys of 1 u, last key */
        { 1.0f, 12, 2.0f },              /* ... Backspace */
        { 1.5f, 12, 1.5f },
        { 1.75f, 11, 2.25f },            /* ... Enter */
        { 2.25f, 10, 2.75f },
    };
    for (int r = 0; r < 4; r++) {
        float ry = by + u * (1.25f + r), x = bx;
        kb_key(x, ry, u * ROW[r][0], u, 0, 1, NULL, 0);
        x += u * ROW[r][0];
        for (int i = 0; i < (int)ROW[r][1]; i++, x += u) kb_key(x, ry, u, u, 0, 1, NULL, 0);
        int on = lit == 1 && (r == 0 || r == 2);           /* Backspace, Enter */
        kb_key(x, ry, u * ROW[r][2], u, on, !on, NULL, 0);
    }
    float ry = by + u * 5.25f, x = bx;
    for (int i = 0; i < 3; i++, x += u * 1.25f) kb_key(x, ry, u * 1.25f, u, 0, 1, NULL, 0);
    kb_key(x, ry, u * 6.25f, u, lit == 2, lit != 2, NULL, 0);
    x += u * 6.25f;
    for (int i = 0; i < 4; i++, x += u * 1.25f) kb_key(x, ry, u * 1.25f, u, 0, 1, NULL, 0);
    /* the arrows */
    float ax = bx + u * 15.5f;
    kb_key(ax + u, by + u * 4.25f, u, u, lit == 1, lit != 1, NULL, 0);
    for (int i = 0; i < 3; i++) kb_key(ax + u * i, ry, u, u, lit == 1, lit != 1, NULL, 0);
    Argb am = lit == 1 ? C_MARK : argb_fade(C_MARK, 0.5f);
    tri(ax + u * 1.5f, by + u * 4.75f, u * 0.16f, 0, am);
    tri(ax + u * 0.5f, ry + u * 0.5f, u * 0.16f, 3, am);
    tri(ax + u * 1.5f, ry + u * 0.5f, u * 0.16f, 2, am);
    tri(ax + u * 2.5f, ry + u * 0.5f, u * 0.16f, 1, am);
    /* the mouse below on the right: two buttons and the wheel; the right button is Back */
    float mx = a.x + a.w - mw - u * 1.2f, my = y0 + kh + u * 1.0f;
    if (my + mh > a.y + a.h) my = a.y + a.h - mh;
    gfx_rrect(rectf(mx - dp(2), my - dp(2), mw + dp(4), mh + dp(4)), mw * 0.5f, C_EDGE);
    gfx_rrect(rectf(mx, my, mw, mh), mw * 0.48f, C_BODY);
    gfx_line(mx + mw / 2, my + u * 0.3f, mx + mw / 2, my + mh * 0.42f, dp(1.5f), 0, C_EDGE);
    gfx_line(mx + u * 0.2f, my + mh * 0.42f, mx + mw - u * 0.2f, my + mh * 0.42f, dp(1.5f), 0, C_EDGE);
    if (lit == 1) {
        Rectf rb = rectf(mx + mw / 2 + u * 0.32f, my + mh * 0.06f, mw / 2 - u * 0.62f, mh * 0.32f);
        gfx_rrect(rb, dp(6), argb_fade(T.c.focus, 0.45f));
        gfx_rrect_stroke(rb, dp(6), dp(1.5f), T.c.focus);
    }
    gfx_rrect(rectf(mx + mw / 2 - u * 0.18f, my + mh * 0.12f, u * 0.36f, mh * 0.2f), u * 0.18f, C_MARK);
}

/* gradient tiles standing in for stream pictures (cheaper than the full sample picture) */
static void tile(Rectf r, int v, float radius)
{
    static const Uint32 TOP[5] = { 0x2B1B5A, 0x0B3A5B, 0x3B1F3B, 0x1B3B2B, 0x3A2A10 };
    static const Uint32 BOT[5] = { 0xFF8A5B, 0x5BD0C0, 0xE8618C, 0xD9E36B, 0xF2B544 };
    v = ((v % 5) + 5) % 5;
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = 0xFF000000u | TOP[v];
    sh.s[1].pos = 1; sh.s[1].c = 0xFF000000u | BOT[v];
    gfx_shade(r, &sh);
    gfx_circle(r.x + r.w * 0.7f, r.y + r.h * 0.42f, r.h * 0.14f, 0xFFFFE9A8u);
    gfx_fill(rectf(r.x, r.y + r.h * 0.72f, r.w, r.h * 0.28f), 0xFF14121Cu);
    if (radius > 0) st_round_corners(r, radius, T.c.background);
}

static void live_pill(float x, float y)
{
    TextStyle s = st_font(7, FW_BOLD, 0.5f);
    const char *t = tr(S_home_live_badge);
    float w = ceilf(text_measure(t, &s, NULL).w) + 2 * dp(4), h = text_line_height(&s) + 2 * dp(1);
    gfx_rrect(rectf(x, y, w, h), rad(3), T.c.live);
    text_draw(t, &s, NULL, x + dp(4), y + dp(1), T.on_live);
}

static void bar(float x, float y, float w, float h, Argb c) { gfx_rrect(rectf(x, y, w, h), h / 2, c); }

/* the dim over home around a panel with corner radius r: four bands and the four corner squares, so the panel's own
 * pixels are not blended twice (a full-screen scrim under the panel cost about 4 ms a frame on the PC's software
 * renderer). While it comes in (rise.h) the panel is still see-through and would show those squares: one full dim */
static void scrim_around(const Screen *s, Rectf p, float r, Argb c)
{
    if (anim_rise(s->entered_at) < 1) { gfx_scrim(c); return; }
    gfx_fill(rectf(0, 0, SCREEN_W, p.y), c);
    gfx_fill(rectf(0, p.y + p.h, SCREEN_W, SCREEN_H - p.y - p.h), c);
    gfx_fill(rectf(0, p.y, p.x, p.h), c);
    gfx_fill(rectf(p.x + p.w, p.y, SCREEN_W - p.x - p.w, p.h), c);
    float k = ceilf(r);
    gfx_fill(rectf(p.x, p.y, k, k), c);
    gfx_fill(rectf(p.x + p.w - k, p.y, k, k), c);
    gfx_fill(rectf(p.x, p.y + p.h - k, k, k), c);
    gfx_fill(rectf(p.x + p.w - k, p.y + p.h - k, k, k), c);
}

/* a demo home: icon bar, hero with the sample picture, two rows of invented channels; mini = 1 adds the mini player */
static void ill_home(Rectf a, int mini)
{
    gfx_push_clip(a);
    float x = a.x, y = a.y, w = a.w, h = a.h;
    /* icon bar */
    for (int i = 0; i < 6; i++)
        gfx_circle(x + dp(22), y + dp(40) + i * dp(26), dp(4), i == 0 ? T.c.accent : argb_fade(T.c.textMuted, 0.6f));
    float cx = x + dp(44), cw = w - dp(44);
    Rectf hero = rectf(cx, y, cw, h * 0.44f);
    sp_sample_frame(hero, 0);
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 1; sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = argb_fade(T.c.background | 0xFF000000u, 0.9f);
    sh.s[1].pos = 1; sh.s[1].c = T.c.background & 0x00FFFFFFu;
    gfx_shade(hero, &sh);
    Shade dn;
    memset(&dn, 0, sizeof dn);
    dn.from = 0.6f; dn.to = 1; dn.n = 2;
    dn.s[0].pos = 0; dn.s[0].c = T.c.background & 0x00FFFFFFu;
    dn.s[1].pos = 1; dn.s[1].c = T.c.background | 0xFF000000u;
    gfx_shade(hero, &dn);
    live_pill(cx + dp(14), y + dp(36));
    bar(cx + dp(14), y + dp(58), cw * 0.34f, dp(12), T.c.text);
    bar(cx + dp(14), y + dp(78), cw * 0.46f, dp(7), T.c.textMuted);
    bar(cx + dp(14), y + dp(90), cw * 0.3f, dp(7), T.c.textMuted);
    /* rows */
    float ry = y + h * 0.44f + dp(6), tw = (cw - dp(14) - 3 * dp(8)) / 4, th = tw * 9 / 16;
    for (int row = 0; row < 2; row++) {
        bar(cx + dp(14), ry, cw * 0.22f, dp(8), T.c.text);
        ry += dp(16);
        for (int i = 0; i < 4; i++) {
            Rectf t = rectf(cx + dp(14) + i * (tw + dp(8)), ry, tw, th);
            int focused = row == 0 && i == 0 && !mini;
            if (focused) {
                gfx_push_scale(t.x + t.w / 2, t.y + t.h / 2, 1.08f);
                tile(t, i + row * 2, rad(6));
                gfx_rrect_stroke(t, rad(6), dp(2), T.c.focus);
                gfx_pop_scale();
            } else {
                tile(t, i + row * 2 + 1, rad(6));
            }
            bar(t.x, t.y + th + dp(5), tw * (0.5f + 0.1f * ((i + row) % 3)), dp(6), focused ? T.c.text : T.c.textMuted);
        }
        ry += th + dp(20);
    }
    if (mini) {
        /* the mini player at the top right, as pl_mini.c places it */
        float mw = w * 0.4f, mh = mw * 9 / 16;
        Rectf m = rectf(x + w - mw - dp(10), y + dp(10), mw, mh);
        gfx_glow(m, rad(6), dp(18), 0xA0000000u);
        sp_sample_frame(m, 2);
        st_round_corners(m, rad(6), T.c.background);
        gfx_rrect_stroke(m, rad(6), dp(2), T.c.focus);
        live_pill(m.x + dp(6), m.y + dp(6));
    }
    gfx_pop_clip();
}

/* the player: a TV with the sample picture, the chat beside it, the switcher strip, the zap arrows */
static void ill_player(Rectf a)
{
    float tw = a.w - dp(28), th = tw * 9 / 16;
    Rectf tv = rectf(a.x + dp(14), a.y + (a.h - th - dp(30)) / 2, tw, th);
    gfx_rrect(rectf(tv.x - dp(6), tv.y - dp(6), tv.w + dp(12), tv.h + dp(12)), dp(10), 0xFF2C2C36u);
    /* the stand */
    gfx_fill(rectf(tv.x + tv.w / 2 - dp(4), tv.y + tv.h + dp(6), dp(8), dp(16)), 0xFF2A2A33u);
    gfx_rrect(rectf(tv.x + tv.w / 2 - dp(50), tv.y + tv.h + dp(20), dp(100), dp(6)), dp(3), 0xFF2A2A33u);
    float pw = tv.w * 0.72f;
    Rectf pic = rectf(tv.x, tv.y + (tv.h - pw * 9 / 16) / 2, pw, pw * 9 / 16);
    gfx_fill(tv, 0xFF000000u);
    sp_sample_frame(pic, 1);
    /* chat */
    Rectf chat = rectf(tv.x + pw, tv.y, tv.w - pw, tv.h);
    gfx_fill(chat, 0xFF141419u);
    static const Argb NAME[5] = { 0xFFFF7A59u, 0xFF5BD0C0u, 0xFFB98BFFu, 0xFFFFD166u, 0xFF7CC4FFu };
    float ly = chat.y + dp(10);
    for (int i = 0; i < 9 && ly < chat.y + chat.h - dp(14); i++) {
        float nw = chat.w * (0.22f + 0.06f * (i % 3));
        bar(chat.x + dp(6), ly, nw, dp(5), NAME[i % 5]);
        bar(chat.x + dp(10) + nw, ly, chat.w - nw - dp(16) - dp(4) * (i % 4), dp(5), 0xFF8A8A96u);
        ly += dp(13);
    }
    /* the switcher strip at the top of the picture (Up) */
    float sw = (pw - dp(12) - 3 * dp(6)) / 4, sh = sw * 9 / 16;
    gfx_fill(rectf(tv.x, tv.y, pw, dp(12) + sh), 0xA0000000u);
    for (int i = 0; i < 4; i++) {
        Rectf t = rectf(tv.x + dp(6) + i * (sw + dp(6)), tv.y + dp(6), sw, sh);
        tile(t, i + 1, 0);
        if (i == 1) gfx_rrect_stroke(t, dp(2), dp(2), T.c.focus);
    }
    /* zap arrows (Left/Right) */
    float my = pic.y + pic.h * 0.6f;
    gfx_circle(pic.x + dp(20), my, dp(13), 0x99000000u);
    tri(pic.x + dp(18), my, dp(6), 3, 0xFFFFFFFFu);
    gfx_circle(pic.x + pic.w - dp(20), my, dp(13), 0x99000000u);
    tri(pic.x + pic.w - dp(18), my, dp(6), 1, 0xFFFFFFFFu);
    live_pill(pic.x + dp(10), pic.y + pic.h - dp(20));
    /* blue = chat: a blue key at the chat's edge (the keyboard: F5, its stand-in) */
    if (keyboard()) keycap(chat.x + chat.w / 2, chat.y + chat.h - dp(18), dp(30), dp(24), keys_colour_cap(K_BLUE), C_BLUE);
    else gfx_rrect(rectf(chat.x + chat.w / 2 - dp(14), chat.y + chat.h - dp(14), dp(28), dp(8)), dp(4), C_BLUE);
}

/* the phone as remote and keyboard beside the TV */
static void ill_phone(Rectf a)
{
    float ph = a.h * 0.86f, pw = ph * 0.46f;
    float px = a.x + a.w * 0.06f, py = a.y + (a.h - ph) / 2;
    gfx_rrect(rectf(px, py, pw, ph), dp(26), 0xFF16161Bu);
    Rectf scr = rectf(px + dp(7), py + dp(7), pw - dp(14), ph - dp(14));
    gfx_rrect(scr, dp(20), 0xFF24242Cu);
    gfx_rrect(rectf(px + pw / 2 - dp(18), py + dp(12), dp(36), dp(8)), dp(4), 0xFF0E0E12u);
    /* what plays */
    Rectf now = rectf(scr.x + dp(12), scr.y + dp(30), scr.w - dp(24), (scr.w - dp(24)) * 9 / 16);
    tile(now, 0, dp(8));
    st_round_corners(now, dp(8), 0xFF24242Cu);
    bar(scr.x + dp(12), now.y + now.h + dp(8), scr.w * 0.5f, dp(7), 0xFFE6E6EEu);
    /* the pad */
    float cx = scr.x + scr.w / 2, cy = now.y + now.h + dp(30) + scr.w * 0.3f, R = scr.w * 0.3f;
    gfx_circle(cx, cy, R, C_PAD);
    for (int d = 0; d < 4; d++) {
        static const float DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
        tri(cx + DX[d] * R * 0.72f, cy + DY[d] * R * 0.72f, R * 0.13f, d, C_MARK);
    }
    gfx_circle(cx, cy, R * 0.42f, T.c.accent);
    /* the keyboard */
    float ky = cy + R + dp(14), kw = (scr.w - dp(24) - 6 * dp(3)) / 7, kh = dp(12);
    for (int r = 0; r < 3 && ky + kh < scr.y + scr.h - dp(8); r++) {
        int n = r == 2 ? 5 : 7;
        float ox = scr.x + dp(12) + (7 - n) * (kw + dp(3)) / 2;
        for (int i = 0; i < n; i++) gfx_rrect(rectf(ox + i * (kw + dp(3)), ky, kw, kh), dp(3), 0xFF3C3C47u);
        ky += kh + dp(4);
    }
    /* the TV, and the Wi-Fi between them */
    float tw = a.w * 0.36f, th = tw * 9 / 16;
    Rectf tv = rectf(a.x + a.w - tw - dp(14), a.y + a.h * 0.34f, tw, th);
    gfx_rrect(rectf(tv.x - dp(5), tv.y - dp(5), tv.w + dp(10), tv.h + dp(10)), dp(8), 0xFF2C2C36u);
    sp_sample_frame(tv, 3);
    gfx_fill(rectf(tv.x + tv.w / 2 - dp(3), tv.y + tv.h + dp(5), dp(6), dp(12)), 0xFF2A2A33u);
    float x0 = px + pw + dp(16), x1 = tv.x - dp(16), yy = tv.y + tv.h / 2;
    for (float x = x0; x <= x1; x += dp(12)) gfx_circle(x, yy, dp(2.5f), T.c.accentLight);
    /* Wi-Fi: three arcs above the dots, drawn as rings cut by a clip */
    float wx = (x0 + x1) / 2, wy = yy - dp(14);
    gfx_push_clip(rectf(wx - dp(40), wy - dp(40), dp(80), dp(40)));
    for (int i = 1; i <= 3; i++) gfx_circle_stroke(wx, wy, dp(8) * i, dp(3), T.c.accentLight);
    gfx_pop_clip();
    gfx_circle(wx, wy, dp(3), T.c.accentLight);
}

static void ill_done(Rectf a)
{
    ill_home(a, 0);
    gfx_fill(a, argb_fade(T.c.background | 0xFF000000u, 0.55f));
    float cx = a.x + a.w / 2, cy = a.y + a.h / 2, r = dp(56);
    gfx_radial(cx, cy, r * 2, argb_fade(T.c.accent, 0.35f), T.c.accent & 0x00FFFFFFu);
    gfx_circle(cx, cy, r, T.c.accent);
    gfx_line(cx - r * 0.42f, cy + r * 0.02f, cx - r * 0.12f, cy + r * 0.32f, dp(9), 1, T.c.onAccent);
    gfx_line(cx - r * 0.12f, cy + r * 0.32f, cx + r * 0.44f, cy - r * 0.3f, dp(9), 1, T.c.onAccent);
}

static int ill_size;             /* the step the text size card shows, -1 = as the settings are */

static void ill_paint(Illus ill, Rectf a)
{
    gfx_rrect(a, rad(16), T.c.background);
    Rectf in = rectf(a.x + dp(12), a.y + dp(12), a.w - dp(24), a.h - dp(24));
    switch (ill) {
    case ILL_REMOTE_NAV: if (keyboard()) ill_keyboard(in, 1); else ill_remote(in, 1); break;
    case ILL_REMOTE_COLOURS: if (keyboard()) ill_keyboard(in, 2); else ill_remote(in, 2); break;
    case ILL_PLAYER: ill_player(in); break;
    case ILL_MINI: ill_home(in, 1); break;
    case ILL_PHONE: ill_phone(in); break;
    case ILL_SIZE: tour_size_preview(ill_size, in); break;
    default: ill_done(in); break;
    }
}

/* the illustration from one cached layer each (gfx_cached_*): drawn once per theme and language, then one texture copy
 * per frame; without it a card frame took 32-45 ms on the PC's software renderer (stretched gradients and hills) */
static void ill_draw(Illus ill, Rectf a)
{
    Layer *l = gfx_cached_layer(0x546F757200000000ULL + (uint64_t)ill, (int)a.w, (int)a.h);
    if (!l) { ill_paint(ill, a); return; }
    unsigned gen = theme_gen() * 40503u ^ theme_font_gen() * 7919u ^ (unsigned)tr_lang() * 131u ^
                   (unsigned)keys_profile() * 977u ^ (ill == ILL_SIZE ? tour_size_key(ill_size) : 0);
    if (gfx_cached_panel(l, gen)) {
        ill_paint(ill, rectf(0, 0, a.w, a.h));
        gfx_cached_end();
    }
    gfx_cached_draw(l, a, 1.0f);
}

/* ---------------------------------------------------------------- the tour screen */

#define PANEL_W dp(840)
#define PANEL_H dp(470)
#define PAD dp(36)
#define ILL_W dp(380)
#define FOOT_H dp(44)

typedef struct {
    int card, dir;
    int fit_card, fit;            /* the column's Fit, measured once per card (fit_card = card + 1, 0 = not yet) */
    int row;                      /* the text size card: the step with the focus, TOUR_SIZES = "Next" */
    Tween in;
} Tour;

extern const ScreenDef tour_def;
extern const ScreenDef whatsnew_def;

/* no focus under this overlay (like dialog.c since): while it is on top the
 * page beneath draws no focus and no hover. focus.c keeps one probe; a dialog above replaces it, so tick (runs before
 * every draw) names ours again while we are on top: two stores, no draw. */
static int tour_covers(void)
{
    Screen *t = nav_top();
    return t && (t->def == &tour_def || t->def == &whatsnew_def);
}

static void t_enter(Screen *s, const void *arg)
{
    Tour *t = s->st;
    focus_cover(tour_covers);
    (void)arg;
    cards_init();
    t->card = 0;
    tween_set(&t->in, 1);
    fprintf(stderr, "tour: open\n");
}

static int on_size(const Tour *t) { return CARD(t->card).ill == ILL_SIZE; }
static int on_step(const Tour *t) { return on_size(t) && t->row < TOUR_SIZES; }

static void go(Tour *t, int to)
{
    if (to < 0 || to >= N_CARDS || to == t->card) return;
    t->dir = to > t->card ? 1 : -1;
    t->card = to;
    t->row = tour_size_now();                       /* the step in effect; with own sizes "Next", so OK changes nothing */
    if (t->row < 0) t->row = TOUR_SIZES;
    tween_set(&t->in, 0);
    tween_to(&t->in, 1, ANIM_FAST, EASE_COME);
    app_dirty();
}

static void t_close(Tour *t, const char *how)
{
    fprintf(stderr, "tour: closed at card %d of %d (%s)\n", t->card + 1, N_CARDS, how);
    nav_pop();
}

static int t_key(Screen *s, const KeyEv *k)
{
    Tour *t = s->st;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) t_close(t, "skipped"); return 1; }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        if (on_step(t)) tour_size_set(t->row);
        if (t->card == N_CARDS - 1) t_close(t, "done");
        else go(t, t->card + 1);
        return 1;
    }
    if (k->act != KA_DOWN) return 1;
    if (k->code == K_RIGHT) go(t, t->card + 1);
    else if (k->code == K_LEFT) go(t, t->card - 1);
    else if (on_size(t) && (k->code == K_UP || k->code == K_DOWN)) {
        int r = t->row + (k->code == K_DOWN ? 1 : -1);
        if (r >= 0 && r <= TOUR_SIZES) { t->row = r; app_dirty(); }
    }
    return 1;
}

static int t_tick(Screen *s, Uint32 now)
{
    Tour *t = s->st;
    (void)now;
    if (s == nav_top()) focus_cover(tour_covers);       /* a dialog above took the probe */
    return !tween_done(&t->in);
}

/* how tightly the column is set: the loosest that fits above the footer wins (a long language or the four phone
 * steps must never run under Back/Next); measuring is text_measure only, no raster. The last one
 * is for the larger text sizes (14.3 sp at 130 %). step: a row of the text size card */
typedef struct { float title_sp, line_sp, line_h_sp, intro_gap, line_gap, min_row, step; } Fit;
static const Fit FITS[] = {
    { 26, 14, 20, 22, 14, 30, 48 },
    { 26, 14, 20, 14, 8, 26, 44 },
    { 24, 13, 18, 12, 6, 24, 40 },
    { 22, 12, 16, 10, 4, 22, 36 },
    { 20, 11, 14, 8, 3, 20, 36 },
};

static float column(const Tour *t, float x, float y, float w, const Fit *f, int draw)
{
    char buf[96];
    TextStyle cs = st_font(12, FW_BOLD, 0.5f), ts = st_font(f->title_sp, FW_EXTRABOLD, 0.5f);
    TextStyle is = st_font(f->line_sp, FW_REGULAR, 0.5f);
    if (draw) {
        TRF(buf, sizeof buf, S_webos_tour_counter, TA_D(t->card + 1), TA_D(N_CARDS));
        text_draw(buf, &cs, NULL, x, y, T.c.accentLight);
    }
    y += text_line_height(&cs) + dp(8);
    y += st_block(pc_tr(CARD(t->card).title), &ts, f->title_sp + 6, w, 2, x, y, T.c.text, draw) + dp(10);
    y += st_block(pc_tr(CARD(t->card).intro), &is, f->line_h_sp, w, 3, x, y, T.c.textMedium, draw) + dp(f->intro_gap);
    if (on_size(t)) {
        int now = draw ? tour_size_now() : -1;
        for (int i = 0; i < TOUR_SIZES; i++, y += dp(f->step) + dp(2))
            if (draw) pick_row(fid(t, 3, i), tour_size_name(i), IC_NONE, i == now, 0, rectf(x, y, w, dp(f->step)), i == t->row, 0);
        y += dp(f->line_gap);
    }
    TextStyle ls = st_font(f->line_sp, FW_REGULAR, 0.5f);
    float gw = dp(60), first = text_line_height(&ls);
    for (int i = 0; i < COUNT_OF(LINES); i++) {
        if (LINES[i].card != shown[t->card] || (LINES[i].signed_out && acc_signed_in())) continue;
        if (!HAS_COLOUR_KEYS && colour_glyph(LINES[i].g)) continue;
        if (LINES[i].pc_only && !keyboard()) continue;
        char lb[400];
        const char *txt = line_text(&LINES[i], lb, sizeof lb);
        float lh = st_block(txt, &ls, f->line_h_sp, w - gw, 3, x + gw, y, T.c.text, draw);
        if (draw) {
            /* a glyph is up to 28 dp high: smaller where the lines stand closer */
            float gx = x + gw / 2 - dp(6), gy = y + first / 2, k = (f->min_row + f->line_gap) / 28;
            gfx_push_scale(gx, gy, k < 1 ? k : 1);
            glyph(LINES[i].g, gx, gy);
            gfx_pop_scale();
        }
        y += (lh > dp(f->min_row) ? lh : dp(f->min_row)) + dp(f->line_gap);
    }
    return y;
}

/* the loosest Fit of the card in a column of w x h, the tightest when none is enough; over: px past h (<= 0 fits) */
static int fit_of(const Tour *t, float w, float h, float *over)
{
    for (int i = 0;; i++) {
        float o = column(t, 0, 0, w, &FITS[i], 0) - dp(FITS[i].line_gap) - h;
        if (o > 0 && i < COUNT_OF(FITS) - 1) continue;
        if (over) *over = o;
        return i;
    }
}

static void t_draw(Screen *s)
{
    Tour *t = s->st;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    float in = tween_value(&t->in);
    ill_size = on_step(t) ? t->row : tour_size_now();
    gfx_tag("tour");
    float px = (SCREEN_W - PANEL_W) / 2, py = (SCREEN_H - PANEL_H) / 2;
    scrim_around(s, rectf(px, py, PANEL_W, PANEL_H), rad(24), 0xC0000000u);
    gfx_rrect(rectf(px, py, PANEL_W, PANEL_H), rad(24), T.c.surface);
    /* the card's content slides in from the side it came from */
    float slide = (1 - in) * dp(24) * (float)t->dir;
    gfx_push_alpha(in);
    gfx_push_translate(slide, 0);
    Rectf ill = rectf(px + PAD, py + PAD, ILL_W, PANEL_H - 2 * PAD - FOOT_H - dp(18));
    float cx = ill.x + ill.w + dp(36), cy = py + PAD + dp(4), cw = px + PANEL_W - PAD - cx;
    float limit = py + PANEL_H - PAD - FOOT_H - dp(8);       /* above the Back/Next buttons */
    if (t->fit_card != t->card + 1) {
        t->fit = fit_of(t, cw, limit - cy, NULL);
        t->fit_card = t->card + 1;
    }
    column(t, cx, cy, cw, &FITS[t->fit], 1);
    ill_draw(CARD(t->card).ill, ill);            /* after the texts: its many shapes take several frames (gfx_defer) */
    gfx_pop_translate();
    gfx_pop_alpha();
    /* footer: progress dots and the skip hint left, Back and Next right */
    float fy = py + PANEL_H - PAD - FOOT_H, mid = fy + FOOT_H / 2, dx = px + PAD;
    for (int i = 0; i < N_CARDS; i++) {
        if (i == t->card) { gfx_rrect(rectf(dx, mid - dp(4), dp(22), dp(8)), dp(4), T.c.accent); dx += dp(30); }
        else { gfx_circle(dx + dp(4), mid, dp(4), T.c.textMuted); dx += dp(16); }
    }
    TextStyle hs = st_font(11, FW_REGULAR, 0.5f);
    text_draw(pc_tr(S_webos_tour_skip_hint), &hs, NULL, dx + dp(14), mid - text_line_height(&hs) / 2, T.c.textMuted);
    int last = t->card == N_CARDS - 1;
    ButtonSpec next = { 0 }, back = { 0 };
    next.label = tr(last ? S_webos_tour_done : S_webos_tour_next);
    next.icon = IC_NONE;
    next.kind = BTN_PRIMARY;
    next.bold = 1;
    back.label = tr(S_webos_tour_back);
    back.icon = IC_NONE;
    back.kind = BTN_PLAIN;
    back.disabled = t->card == 0;
    float nw = w_button_width(&next), bw = w_button_width(&back);
    float bh = dp(40), by = mid - bh / 2;
    float nx = px + PANEL_W - PAD - nw;
    w_button(fid(t, 1, 0), &back, nx - dp(12) - bw, by, 0, 0);
    w_button(fid(t, 2, 0), &next, nx, by, !on_step(t), 0);
    if (!last && st_rested()) {                  /* the next card's picture, ready before it is asked for */
        gfx_warm_begin();
        ill_draw(CARD(t->card + 1).ill, ill);
        gfx_warm_end();
    }
    gfx_tag(NULL);
}

const ScreenDef tour_def = {
    "tour", sizeof(Tour), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    t_enter, NULL, NULL, NULL, t_key, NULL, t_tick, t_draw, NULL, NULL
};
REGISTER_SCREEN(tour_def);

void tour_open(void)
{
    if (nav_find(&tour_def)) return;
    nav_push(&tour_def, NULL);
}

/* ---------------------------------------------------------------- "What's new" */

#define NEWS_MAX 6

typedef struct {
    char ver[32];
    char items[NEWS_MAX][400];
    int n, focus;                 /* focus 0 = "Close", 1 = "All changes" */
} News;

/* the first sentences of at most NEWS_MAX "New" bullets of the versions after seen up to cur, newest first */
static int news_collect(const char *seen, const char *cur, char (*out)[400], int max)
{
    int n = 0;
    for (int v = 0; v < ip_cl_count() && n < max; v++) {
        const char *num = ip_cl_version(v);
        if (tour_vercmp(num, cur) > 0 || tour_vercmp(num, seen) <= 0) continue;
        const char *b[16];
        int m = ip_cl_new(v, b, 16);
        for (int i = 0; i < m && n < max; i++) tour_first_sentence(b[i], out[n++], 400);
    }
    return n;
}

static void n_enter(Screen *s, const void *arg)
{
    News *w = s->st;
    focus_cover(tour_covers);
    const char *seen = arg ? (const char *)arg : "";
    snprintf(w->ver, sizeof w->ver, "%s", tour_version());
    w->n = news_collect(seen, w->ver, w->items, NEWS_MAX);
    w->focus = 0;
    fprintf(stderr, "whatsnew: %s after %s, %d point(s)\n", w->ver, seen, w->n);
}

static void all_changes(void *ud)
{
    (void)ud;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.key = "changes";
    a.start_ms = -1;
    nav_go(NAV_INFO_PAGE, &a);
}

static int n_key(Screen *s, const KeyEv *k)
{
    News *w = s->st;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) nav_pop(); return 1; }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        int all = w->focus == 1;
        nav_pop();
        if (all) app_post(all_changes, NULL);
        return 1;
    }
    if (k->act != KA_DOWN) return 1;
    if (k->code == K_LEFT && w->focus == 0) { w->focus = 1; app_dirty(); }
    else if (k->code == K_RIGHT && w->focus == 1) { w->focus = 0; app_dirty(); }
    return 1;
}

static int n_tick(Screen *s, Uint32 now)
{
    (void)now;
    if (s == nav_top()) focus_cover(tour_covers);       /* a dialog above took the probe */
    return 0;
}

static float news_body(const News *w, int n, float x, float y, float cw, int draw)
{
    char up[64], title[96];
    float y0 = y;
    /* the "New" badge of the Changes page */
    TextStyle bs = st_font(9, FW_BOLD, 0.5f);
    snprintf(up, sizeof up, "%s", tr(S_info_badge_new));
    for (char *p = up; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    float bh = text_line_height(&bs) + 2 * dp(3);
    if (draw) {
        float bw = text_measure(up, &bs, NULL).w + 2 * dp(8);
        gfx_rrect(rectf(x, y, bw, bh), rad(6), T.c.accent);
        text_draw(up, &bs, NULL, x + dp(8), y + dp(3), 0xFFFFFFFFu);
    }
    y += bh + dp(10);
    TextStyle ts = st_font(24, FW_EXTRABOLD, 0.5f), dot = st_font(13, FW_REGULAR, 0.5f);
    TRF(title, sizeof title, S_webos_whatsnew_title, TA_S(w->ver));
    y += st_block(title, &ts, 30, cw, 2, x, y, T.c.text, draw) + dp(16);
    float bx = ceilf(text_measure("\xE2\x80\xA2", &dot, NULL).w) + dp(10);
    for (int i = 0; i < n; i++) {
        if (draw) text_draw("\xE2\x80\xA2", &dot, NULL, x, y, T.c.accentLight);
        y += ip_rich(w->items[i], 13, 19, cw - bx, x + bx, y, draw) + dp(8);
    }
    return y - y0;
}

static void n_draw(Screen *s)
{
    News *w = s->st;
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    gfx_tag("whatsnew");
    float pw = dp(760), cw = pw - 2 * PAD;
    /* as many points as fit on the screen with a margin (long first sentences in a big text scale) */
    int n = w->n;
    float body = news_body(w, n, 0, 0, cw, 0), foot = dp(14) + dp(40);
    while (n > 1 && PAD + body + foot + PAD > SCREEN_H - dp(60)) body = news_body(w, --n, 0, 0, cw, 0);
    float ph = PAD + body + foot + PAD;
    float px = floorf((SCREEN_W - pw) / 2), py = floorf((SCREEN_H - ph) / 2);
    scrim_around(s, rectf(px, py, pw, ph), rad(24), 0xC0000000u);
    gfx_rrect(rectf(px, py, pw, ph), rad(24), T.c.surface);
    news_body(w, n, px + PAD, py + PAD, cw, 1);
    ButtonSpec close = { 0 }, all = { 0 };
    close.label = tr(S_webos_whatsnew_close);
    close.icon = IC_NONE;
    close.kind = BTN_PRIMARY;
    close.bold = 1;
    all.label = tr(S_webos_whatsnew_all);
    all.icon = IC_NONE;
    all.kind = BTN_PLAIN;
    float bw = w_button_width(&close), aw = w_button_width(&all), by = py + ph - PAD - dp(40);
    float bx = px + pw - PAD - bw;
    w_button(fid(w, 1, 0), &all, bx - dp(12) - aw, by, w->focus == 1, 0);
    w_button(fid(w, 0, 0), &close, bx, by, w->focus == 0, 0);
    gfx_tag(NULL);
}

const ScreenDef whatsnew_def = {
    "whatsnew", sizeof(News), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    n_enter, NULL, NULL, NULL, n_key, NULL, n_tick, n_draw, NULL, NULL
};
REGISTER_SCREEN(whatsnew_def);

/* ---------------------------------------------------------------- the start rule */

enum { PEND_NONE, PEND_TOUR, PEND_NEWS };
static int pending;
static char pend_seen[32], pend_tour[32];
static AppTimer try_timer;

static void write_marker(const char *tour_ver)
{
    char m[128];
    tour_marker(tour_ver, tour_version(), m, sizeof m);
    priv_write(TOUR_PRIV, m);
}

static int home_on_top(void)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, "home");
}

static void try_show(void *ud)
{
    (void)ud;
    try_timer = 0;
    if (pending == PEND_NONE) return;
    if (!home_on_top()) { try_timer = app_timer(1000, try_show, NULL); return; }
    int what = pending;
    pending = PEND_NONE;
    if (what == PEND_TOUR) {
        write_marker(tour_version());
        tour_open();
    } else {
        write_marker(pend_tour);
        nav_push(&whatsnew_def, pend_seen);   /* the screen copies what it needs in enter */
    }
}

void tour_start_check(void)
{
    char *json = NULL;
    priv_read(TOUR_PRIV, &json);
    const char *cur = tour_version();
    TourDecision d = tour_decide(json, cur, pend_seen, pend_tour, sizeof pend_seen);
    free(json);
    pending = PEND_NONE;
    if (d == TD_TOUR) pending = PEND_TOUR;
    else if (d == TD_NEWS) {
        char probe[1][400];
        if (news_collect(pend_seen, cur, probe, 1) > 0) pending = PEND_NEWS;
        else write_marker(pend_tour);
    } else if (d == TD_QUIET) write_marker(pend_tour);
    fprintf(stderr, "tour: version %s, seen \"%s\", tour \"%s\" -> %s\n", cur, pend_seen, pend_tour,
            pending == PEND_TOUR ? "tour" : pending == PEND_NEWS ? "news" : d == TD_QUIET ? "marker" : "nothing");
    if (try_timer) { app_timer_cancel(try_timer); try_timer = 0; }
    if (pending != PEND_NONE) try_show(NULL);
}

static void on_home_ready(int ev, int a, void *data, void *ud)
{
    (void)ev; (void)a; (void)data; (void)ud;
    static int done;
    if (done) return;
    done = 1;
#ifdef SHRUG_DESKTOP
    /* drive scripts start with a fresh data dir: the tour would cover every one of them (dev_tour.c runs the rule) */
    if (td_active() && !getenv("SHRUG_TOUR")) return;
#endif
    tour_start_check();
}

REGISTER_INIT(tour_init, INIT_SCREENS + 60);
int tour_init(void)
{
    app_listen(EV_HOME_READY, on_home_ready, NULL);
    return 0;
}

#ifdef SHRUG_DESKTOP
/* dev_tour.c "tour_fits": the px the fullest card runs past its room (<= 0: every card fits) in this language, text
 * size and input profile; line_sp = the smallest line size a card needs for it, as it shows on the screen */
float tour_overflow(float *line_sp)
{
    Tour t = { 0 };
    float worst = -1e9f, w = PANEL_W - 2 * PAD - ILL_W - dp(36), h = PANEL_H - 2 * PAD - FOOT_H - dp(12);   /* t_draw's */
    cards_init();
    *line_sp = 99;
    for (t.card = 0; t.card < N_CARDS; t.card++) {
        float over, sp = FITS[fit_of(&t, w, h, &over)].line_sp * T.s.textScale;
        if (over > worst) worst = over;
        if (sp < *line_sp) *line_sp = sp;
    }
    return worst;
}

/* the state for dev_tour.c: "tour <card>", "whatsnew <points> <focus>" or "none" */
int tour_state(char *out, size_t n)
{
    Screen *t = nav_top();
    if (t && t->def == &tour_def) return snprintf(out, n, "tour %d", ((Tour *)t->st)->card + 1);
    if (t && t->def == &whatsnew_def) {
        News *w = t->st;
        return snprintf(out, n, "whatsnew %d %d", w->n, w->focus);
    }
    return snprintf(out, n, "none");
}
#endif
