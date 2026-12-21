/*
 * The live preview beside the settings (P29; settings.md 7; Android ui/tv/settings/SettingsPreview.kt).
 *
 * A sample stream picture drawn in code (sky gradient, sun, two hills, a figure), a mini home screen and a player with
 * a chat mock, all in the theme in effect and reading the home, player and chat preferences, so every change shows at
 * once. The scene follows the focused row's key (sceneFor). Each panel is drawn into its own cached layer
 * (gfx_cached_*), keyed by the theme, the preferences and the language: moving the focus, changing the scene or
 * sliding the block left redraws nothing but texture copies.
 * Rounded pictures: the picture is drawn as a plain rect and its four outside corners are painted in the colour
 * behind it (st_round_corners), since the drawing layer has no shape clip.
 */
#include "settings_int.h"

#include "gfx.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COL_W dp(384)

int sp_scene_for(const char *key, int page)
{
    static const char *const CHAT_KEYS[] = { "pref_show_chat", "pref_show_sub_messages", "pref_show_prime",
                                             "pref_show_giftedsubs", "pref_show_timestamp", "pref_join_chat" };
    if (!key || !*key) return page;
    if (!strncmp(key, "pref_chat", 9) || !strncmp(key, "prefs_chat", 10) || !strncmp(key, "pref_filter", 11))
        return SCENE_CHAT;
    for (int i = 0; i < COUNT_OF(CHAT_KEYS); i++) if (!strcmp(key, CHAT_KEYS[i])) return SCENE_CHAT;
    if (!strncmp(key, "pref_player_", 12) || !strncmp(key, "pref_clock_", 11) || !strcmp(key, "pref_low_latency"))
        return SCENE_PLAYER;
    if (!strcmp(key, "prefs_video_card_size") || !strncmp(key, "pref_splash", 11)) return SCENE_HOME;
    return page;
}

int sp_page_scene(const char *page_key)
{
    if (!page_key) return SCENE_BOTH;
    if (!strcmp(page_key, "pref_chat_screen")) return SCENE_CHAT;
    if (!strcmp(page_key, "pref_stream_settings")) return SCENE_PLAYER;
    if (!strcmp(page_key, "pref_general_settings")) return SCENE_HOME;
    return SCENE_BOTH;
}

static float scene_h(int scene)
{
    switch (scene) {
    case SCENE_HOME: case SCENE_PLAYER: return dp(300);
    case SCENE_CHAT: return dp(380);
    default: return dp(196) + dp(6) + dp(196);
    }
}

static TextStyle ts_title(void) { return st_font(11, FW_BOLD, 0.5f); }
static TextStyle ts_caption(void) { return st_font(9, FW_REGULAR, 0.5f); }

static float caption_h(void)
{
    TextStyle c = ts_caption();
    return st_block(tr(S_theme_preview_line), &c, 12, COL_W - dp(4), 0, 0, 0, 0, 0);
}

float sp_height(int scene)
{
    TextStyle t = ts_title();
    return text_line_height(&t) + dp(6) + scene_h(scene) + dp(6) + caption_h();
}

/* ---------------------------------------------------------------- the sample picture */

static Argb opaque(Uint32 rgb) { return 0xFF000000u | rgb; }

/* the app's compositeOver: RGB blended towards bg by amount, alpha forced to 1 */
static Argb composite(Argb c, Argb bg, float amount)
{
    int r = (int)lroundf(ARGB_R(c) * (1 - amount) + ARGB_R(bg) * amount);
    int g = (int)lroundf(ARGB_G(c) * (1 - amount) + ARGB_G(bg) * amount);
    int b = (int)lroundf(ARGB_B(c) * (1 - amount) + ARGB_B(bg) * amount);
    return 0xFF000000u | ((Uint32)r << 16) | ((Uint32)g << 8) | (Uint32)b;
}

/* a hill: the polygon (top points..., (w, h), (0, h)) drawn as 1 px columns with a partly covered top cell. Big
 * polygons go through gfx_poly's CPU raster when the renderer has no SDL_RenderGeometry (the PC's software renderer,
 * maybe the TV): 70 ms for one 768 x 600 picture, measured 2026-12-01. The columns go out in one gfx_fill_rects call,
 * the top cells in one per coverage step (HILL_STEPS): one fill per column and cell were 7000 draw calls and 62-76 ms
 * when the settings opened on the TV. Only into the cached layer. */
enum { HILL_STEPS = 16 };

static void hill(Rectf r, const float *px, const float *py, int n, Argb c)
{
    int x0 = (int)floorf(r.x), x1 = (int)ceilf(r.x + r.w), w = x1 - x0;
    if (w <= 0) return;
    Rectf *cols = malloc(sizeof *cols * (size_t)w * 2);
    unsigned char *step = malloc((size_t)w);
    if (!cols || !step) { free(cols); free(step); return; }
    Rectf *cells = cols + w;
    float bottom = r.y + r.h;
    int seg = 0, nc = 0;
    for (int x = x0; x < x1; x++) {
        float fx = ((float)x + 0.5f - r.x) / r.w;
        while (seg + 2 < n && fx > px[seg + 1]) seg++;
        float t = px[seg + 1] > px[seg] ? (fx - px[seg]) / (px[seg + 1] - px[seg]) : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float y = r.y + (py[seg] + (py[seg + 1] - py[seg]) * t) * r.h;
        float full = ceilf(y);
        if (full < bottom) cols[nc++] = rectf((float)x, full, 1, bottom - full);
        float cover = full - y;
        int k = x - x0;
        step[k] = 0;
        cells[k] = rectf((float)x, full - 1, 1, 1);
        if (cover > 0.02f && full - 1 >= r.y) {
            int s = (int)lroundf(cover * HILL_STEPS);
            step[k] = (unsigned char)(s < 1 ? 1 : s > HILL_STEPS ? HILL_STEPS : s);
        }
    }
    gfx_fill_rects(cols, nc, c);
    for (int s = 1; s <= HILL_STEPS; s++) {
        int m = 0;
        for (int k = 0; k < w; k++)
            if (step[k] == s) cols[m++] = cells[k];
        if (m) gfx_fill_rects(cols, m, argb_fade(c, (float)s / HILL_STEPS));
    }
    free(cols);
    free(step);
}

void sp_sample_frame(Rectf r, int variant)
{
    static const Uint32 SKY[4][2] = {
        { 0x2B1B5A, 0xFF8A5B }, { 0x0B3A5B, 0x5BD0C0 }, { 0x3B1F3B, 0xE8618C }, { 0x1B3B2B, 0xD9E36B },
    };
    int v = ((variant % 4) + 4) % 4;
    float w = r.w, h = r.h;
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 0; sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = opaque(SKY[v][0]);
    sh.s[1].pos = 1; sh.s[1].c = opaque(SKY[v][1]);
    gfx_shade(r, &sh);
    gfx_circle(r.x + w * 0.72f, r.y + h * 0.38f, h * 0.13f, opaque(0xFFE9A8));
    static const float FX[] = { 0, 0.22f, 0.45f, 0.66f, 1 }, FY[] = { 0.72f, 0.5f, 0.68f, 0.46f, 0.7f };
    hill(r, FX, FY, 5, composite(opaque(SKY[v][0]), 0xFF000000u, 0.35f));
    static const float NX[] = { 0, 0.3f, 0.62f, 1 }, NY[] = { 0.84f, 0.7f, 0.86f, 0.74f };
    hill(r, NX, NY, 4, opaque(0x14121C));
    float cx = r.x + w * 0.3f;
    gfx_circle(cx, r.y + h * 0.6f, h * 0.045f, opaque(0xFFD9B0));
    gfx_fill(rectf(cx - h * 0.04f, r.y + h * 0.645f, h * 0.08f, h * 0.11f), opaque(0x7C5CFF));
}

/* ---------------------------------------------------------------- small parts */

static float live_badge(float x, float y)
{
    TextStyle s = st_font(6, FW_BOLD, 0.5f);
    const char *t = tr(S_home_live_badge);
    float w = ceilf(text_measure(t, &s, NULL).w) + 2 * dp(3), h = text_line_height(&s) + 2 * dp(1);
    gfx_rrect(rectf(x, y, w, h), rad(3), T.c.live);
    text_draw(t, &s, NULL, x + dp(3), y + dp(1), 0xFFFFFFFFu);
    return h;
}

static float badge_h(void) { TextStyle s = st_font(6, FW_BOLD, 0.5f); return text_line_height(&s) + 2 * dp(1); }

/* ---------------------------------------------------------------- home panel (:135-197) */

static void preview_card(float x, float y, float w, float h, int variant, int focused)
{
    Rectf r = rectf(x, y, w, h);
    float scale = focused ? T.s.focusScale : 1.0f;
    gfx_push_scale(x + w / 2, y + h / 2, scale);
    if (focused && T.s.focusStyle == FOCUS_GLOW) {
        /* radialGradient(focus 0.45 -> transparent) behind the card, with 2 dp padding around it */
        Rectf g = rectf(x - dp(2), y - dp(2), w + dp(4), h + dp(4));
        gfx_push_clip(g);
        gfx_radial(g.x + g.w / 2, g.y + g.h / 2, fmaxf(g.w, g.h) / 2, argb_fade(T.c.focus, 0.45f), T.c.focus & 0x00FFFFFFu);
        gfx_pop_clip();
    }
    gfx_rrect(r, rad(8), T.c.placeholder);
    sp_sample_frame(r, variant + 1);
    live_badge(x + dp(3), y + dp(3));
    char v[16];
    snprintf(v, sizeof v, "%d", (variant + 1) * 1130);
    TextStyle s = st_font(6, FW_REGULAR, 0.5f);
    float tw = ceilf(text_measure(v, &s, NULL).w), th = text_line_height(&s);
    Rectf pill = rectf(x + w - dp(3) - tw - 2 * dp(3), y + h - dp(3) - th, tw + 2 * dp(3), th);
    gfx_rrect(pill, rad(3), 0x99000000u);
    text_draw(v, &s, NULL, pill.x + dp(3), pill.y, 0xFFFFFFFFu);
    st_round_corners(r, rad(8), T.c.background);
    if (focused && T.s.focusStyle != FOCUS_SCALE && T.s.borderWidth > 0)
        gfx_rrect_stroke(r, rad(8), dp(T.s.borderWidth), T.c.focus);
    gfx_pop_scale();
}

static void home_panel(Rectf r, int rows)
{
    int small = !strcmp(pref_str(PREF_prefs_video_card_size), "small");
    float cw = small ? dp(62) : dp(78), ch = small ? dp(35) : dp(44);
    if (T.s.background == BG_SOLID) gfx_rrect(r, rad(10), T.c.background);
    else {
        gfx_push_clip(r);
        gfx_page_background(r);
        gfx_pop_clip();
        st_round_corners(r, rad(10), T.c.background);
    }
    float x = r.x + dp(10), y = r.y + dp(10), w = r.w - dp(20);
    /* hero */
    Rectf hero = rectf(x, y, w, dp(70));
    sp_sample_frame(hero, 0);
    float dim = 0.92f * T.s.heroDim;
    dim = dim < 0 ? 0 : dim > 1 ? 1 : dim;
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 1; sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = argb_fade(T.c.background | 0xFF000000u, dim);
    sh.s[1].pos = 1; sh.s[1].c = T.c.background & 0x00FFFFFFu;
    gfx_shade(hero, &sh);
    st_round_corners(hero, rad(8), T.c.background);
    TextStyle cs = st_font(12, FW_EXTRABOLD, 0.5f), ts = st_font(8, FW_REGULAR, 0.5f);
    float colh = badge_h() + dp(2) + text_line_height(&cs) + dp(2) + text_line_height(&ts);
    float cy = y + (dp(70) - colh) / 2, cx = x + dp(8);
    live_badge(cx, cy);
    cy += badge_h() + dp(2);
    text_draw(tr(S_preview_channel), &cs, NULL, cx, cy, T.c.text);
    cy += text_line_height(&cs) + dp(2);
    TextBox tb = { w - dp(16), 1, TXT_LEFT };
    text_draw(tr(S_preview_title), &ts, &tb, cx, cy, T.c.textMedium);
    y += dp(70) + dp(6);
    /* rows */
    static const char *const NAMES[] = { "luna", "mrfox", "pixelpete", "quietone" };
    TextStyle rs = st_font(9, FW_BOLD, 0.5f), ns = st_font(7, FW_REGULAR, 0.5f);
    for (int row = 0; row < rows; row++) {
        text_draw(tr(S_preview_row), &rs, NULL, x, y, T.c.text);
        y += text_line_height(&rs) + dp(6);
        /* the focused card last, so its scale draws over the neighbours */
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < 4; i++) {
                int focused = row == 0 && i == 1;
                if ((pass == 1) != focused) continue;
                float px = x + i * (cw + dp(8));
                preview_card(px, y, cw, ch, i + row * 2, focused);
                TextBox nb = { cw, 1, TXT_LEFT };
                text_draw(NAMES[(i + row * 2) % 4], &ns, &nb, px, y + ch + dp(2), focused ? T.c.text : T.c.textMuted);
            }
        y += ch + dp(2) + text_line_height(&ns) + dp(6);
    }
}

/* ---------------------------------------------------------------- chat mock (:263-332) */

static float lin(float c) { c /= 255.0f; return c <= 0.03928f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static float lum(Argb c) { return 0.2126f * lin(ARGB_R(c)) + 0.7152f * lin(ARGB_G(c)) + 0.0722f * lin(ARGB_B(c)); }
static float contrast(Argb a, Argb b)
{
    float la = lum(a), lb = lum(b), hi = la > lb ? la : lb, lo = la > lb ? lb : la;
    return (hi + 0.05f) / (lo + 0.05f);
}

static void to_hsl(Argb c, float *h, float *s, float *l)
{
    float r = ARGB_R(c) / 255.0f, g = ARGB_G(c) / 255.0f, b = ARGB_B(c) / 255.0f;
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    *l = (mx + mn) / 2;
    if (d <= 0) { *h = 0; *s = 0; return; }
    *s = *l > 0.5f ? d / (2 - mx - mn) : d / (mx + mn);
    float hh = mx == r ? (g - b) / d + (g < b ? 6 : 0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    *h = hh * 60;
}

static float hue2(float p, float q, float t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

static Argb hsl(float h, float s, float l)
{
    float r, g, b;
    if (s <= 0) r = g = b = l;
    else {
        float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q, hh = h / 360.0f;
        r = hue2(p, q, hh + 1.0f / 3); g = hue2(p, q, hh); b = hue2(p, q, hh - 1.0f / 3);
    }
    return 0xFF000000u | ((Uint32)lroundf(r * 255) << 16) | ((Uint32)lroundf(g * 255) << 8) | (Uint32)lroundf(b * 255);
}

/* ChatColors.readableOn(color, background): lightness moved as little as needed until the contrast reaches 4.5 */
static Argb readable_on(Argb c, Argb bg)
{
    if (contrast(c, bg) >= 4.5f) return c;
    float h, s, l;
    to_hsl(c, &h, &s, &l);
    float good = lum(bg) < 0.5f ? 1.0f : 0.0f, bad = l;
    for (int i = 0; i < 14; i++) {
        float mid = (good + bad) / 2;
        if (contrast(hsl(h, s, mid), bg) >= 4.5f) good = mid; else bad = mid;
    }
    return hsl(h, s, good);
}

static float chat_text_sp(const char *v)
{
    char *end;
    long n = strtol(v ? v : "", &end, 10);
    if (!v || !*v || *end) return 14;
    if (n >= 0 && n <= 6) return (float)(16 - n);
    if (n >= 7 && n <= 12) return (float)(10 + n);
    return 14;
}

static Argb highlight_color(const char *v)
{
    static const struct { const char *k; Uint32 c; } H[] = {
        { "purple", 0x9F7AEA }, { "red", 0xF0526C }, { "orange", 0xFF9F43 }, { "yellow", 0xF5D547 },
        { "green", 0x3DDC84 }, { "blue", 0x4FA3FF },
    };
    for (int i = 0; v && i < COUNT_OF(H); i++) if (!strcmp(v, H[i].k)) return opaque(H[i].c);
    return opaque(0x9F7AEA);
}

typedef struct { const char *user; Uint32 color; int role; StrId text; int emote; } Msg;

static void chat_mock(Rectf r, int overlay)
{
    static const Msg MSGS[6] = {
        { "luna", 0x1E90FF, 4, S_preview_msg_1, 0 }, { "mrfox", 0xFF7A45, 0, S_preview_msg_2, 1 },
        { "shrugmod", 0x2E8B57, 1, S_preview_msg_3, 0 }, { "pixelpete", 0x00007F, 0, S_preview_msg_4, 0 },
        { "quietone", 0xB3005F, 2, S_preview_msg_5, 1 }, { "streamer", 0xFF4040, 3, S_preview_msg_6, 0 },
    };
    float fsp = chat_text_sp(pref_str(PREF_prefs_chat_font_size)) * 0.5f;
    long op = pref_int(PREF_pref_chat_background_opacity);
    if (op < 0) op = 0;
    if (op > 9) op = 9;
    int alternate = pref_bool(PREF_pref_chat_alternate), separators = pref_bool(PREF_pref_chat_separators);
    int compact = pref_bool(PREF_pref_chat_compact), badges = pref_bool(PREF_pref_chat_show_badges);
    int stamps = pref_bool(PREF_pref_show_timestamp);
    const char *names = pref_str(PREF_pref_chat_name_colors), *deleted = pref_str(PREF_pref_chat_deleted_style);
    float emote = dp(fsp) * (!strcmp(pref_str(PREF_pref_chat_emote_size), "0") ? 1.1f : 1.6f);
    Argb hl = highlight_color(pref_str(PREF_pref_chat_highlight_color));
    Argb panel = overlay ? argb_fade(T.c.chatSide, op / 10.0f) : T.c.chatSide;
    gfx_rrect(r, rad(6), panel);
    TextStyle name_s = st_font(fsp, FW_BOLD, 0.5f), text_s = st_font(fsp, FW_REGULAR, 0.5f);
    TextStyle stamp_s = st_font(fsp * 0.85f, FW_REGULAR, 0.5f);
    float lh = fsp * 1.25f;                             /* line height in sp */
    float inner_w = r.w - 2 * dp(4);
    /* heights first: the column is bottom-aligned */
    float hs[6], total = 0;
    int shown[6];
    for (int i = 0; i < 6; i++) {
        shown[i] = !(i == 3 && !strcmp(deleted, "hide"));
        if (!shown[i]) { hs[i] = 0; continue; }
        float first = text_line_height(&name_s);
        if (MSGS[i].emote && emote > first) first = emote;
        float body = st_block(tr(MSGS[i].text), &text_s, lh, inner_w, 2, 0, 0, 0, 0);
        hs[i] = (compact ? dp(1) : dp(3)) * 2 + first + body;
        total += hs[i] + (separators && i < 5 ? dp(0.5f) : 0);
    }
    float y = r.y + r.h - dp(3) - total;
    gfx_push_clip(rectf(r.x, r.y + dp(3), r.w, r.h - 2 * dp(3)));
    for (int i = 0; i < 6; i++) {
        if (!shown[i]) continue;
        const Msg *m = &MSGS[i];
        int highlighted = (m->role == 1 && pref_bool(PREF_pref_chat_highlight_mods)) ||
                          (m->role == 2 && pref_bool(PREF_pref_chat_highlight_vips)) ||
                          (m->role == 3 && pref_bool(PREF_pref_chat_highlight_broadcaster));
        Rectf row = rectf(r.x, y, r.w, hs[i]);
        if (highlighted) gfx_fill(row, argb_fade(hl, 0.28f));
        else if (alternate && i % 2 == 1) gfx_fill(row, glass(0.07f));
        float x = r.x + dp(4), ty = y + (compact ? dp(1) : dp(3));
        float first = text_line_height(&name_s);
        if (m->emote && emote > first) first = emote;
        float cy = ty + first / 2;
        if (stamps) {
            char st[8];
            snprintf(st, sizeof st, "20:1%d", i);
            text_draw(st, &stamp_s, NULL, x, cy - text_line_height(&stamp_s) / 2, T.c.textMuted);
            x += ceilf(text_measure(st, &stamp_s, NULL).w) + dp(2);
        }
        if (badges && m->role != 0) {
            static const Uint32 BADGE[] = { 0, 0x00AD03, 0xE005B9, 0xE91916 };
            float b = dp(fsp * 0.9f);
            gfx_rrect(rectf(x, cy - b / 2, b, b), rad(2), m->role == 4 ? T.c.accent : opaque(BADGE[m->role]));
            x += b + dp(2);
        }
        Argb nc = opaque(m->color);
        if (!strcmp(names, "accent")) nc = T.c.accent;
        else if (!strcmp(names, "readable")) nc = readable_on(nc, T.c.chatSide | 0xFF000000u);
        char nm[32];
        snprintf(nm, sizeof nm, "%s:", m->user);
        text_draw(nm, &name_s, NULL, x, cy - text_line_height(&name_s) / 2, nc);
        x += ceilf(text_measure(nm, &name_s, NULL).w) + dp(2);
        if (m->emote) gfx_rrect(rectf(x, cy - emote / 2, emote, emote), rad(3), argb_fade(T.c.accent, 0.8f));
        TextStyle body = text_s;
        Argb tc = T.c.text;
        if (i == 3 && !strcmp(deleted, "grey")) tc = T.c.textMuted;
        if (i == 3 && !strcmp(deleted, "strike")) body.strike = 1;
        st_block(tr(m->text), &body, lh, inner_w, 2, r.x + dp(4), ty + first, tc, 1);
        y += hs[i];
        if (separators && i < 5) { gfx_fill(rectf(r.x, y, r.w, dp(0.5f)), glass(0.18f)); y += dp(0.5f); }
    }
    gfx_pop_clip();
}

/* ---------------------------------------------------------------- player panel (:201-259) */

static void player_panel(Rectf r, int with_chat)
{
    const char *layout = pref_str(PREF_pref_chat_layout);
    int chat_on = with_chat && pref_bool(PREF_pref_join_chat) && pref_bool(PREF_pref_show_chat);
    int side = !strcmp(layout, "side_by_side");
    gfx_rrect(r, rad(10), 0xFF000000u);
    Rectf video = r;
    if (chat_on && side) video.w -= dp(130);
    sp_sample_frame(video, 0);
    /* info corner. Everything over the picture takes the video theme TV (white on dark on every skin, theme.md 1.8):
     * a light skin drew its dark text on the black bar */
    if (pref_bool(PREF_pref_player_info_corner)) {
        TextStyle a = st_font(8, FW_BOLD, 0.5f), b = st_font(6, FW_REGULAR, 0.5f);
        float colh = text_line_height(&a) + text_line_height(&b);
        float ih = fmaxf(dp(16), fmaxf(colh, badge_h())) + 2 * dp(4);
        float tw = fmaxf(ceilf(text_measure(tr(S_preview_channel), &a, NULL).w),
                         ceilf(text_measure(tr(S_preview_viewers), &b, NULL).w));
        TextStyle ls = st_font(6, FW_BOLD, 0.5f);
        float bw = ceilf(text_measure(tr(S_home_live_badge), &ls, NULL).w) + 2 * dp(3);
        float iw = dp(6) + dp(16) + dp(5) + tw + dp(5) + bw + dp(6);
        Rectf box = rectf(video.x + dp(8), video.y + dp(8), iw, ih);
        gfx_rrect(box, rad(10), composite(glass(0.16f), 0xFF000000u, 0.55f));
        float cy = box.y + ih / 2, x = box.x + dp(6);
        gfx_circle(x + dp(8), cy, dp(8), T.c.accent);
        x += dp(16) + dp(5);
        text_draw(tr(S_preview_channel), &a, NULL, x, cy - colh / 2, TV.c.text);
        text_draw(tr(S_preview_viewers), &b, NULL, x, cy - colh / 2 + text_line_height(&a), TV.c.textMedium);
        x += tw + dp(5);
        live_badge(x, cy - badge_h() / 2);
    }
    /* bar */
    {
        TextStyle q = st_font(6, FW_REGULAR, 0.5f), clock = st_font(8, FW_SEMIBOLD, 0.5f);
        float rowh = fmaxf(dp(14), text_line_height(&clock));
        float bh = dp(6) + dp(3) + dp(4) + rowh + dp(6);
        Rectf bar = rectf(video.x, video.y + video.h - bh, video.w, bh);
        Shade sh;
        memset(&sh, 0, sizeof sh);
        sh.horizontal = 0; sh.from = 0; sh.to = 1; sh.n = 2;
        sh.s[0].pos = 0; sh.s[0].c = 0x00000000u;
        sh.s[1].pos = 1; sh.s[1].c = 0xB3000000u;
        gfx_shade(bar, &sh);
        float x = bar.x + dp(8), y = bar.y + dp(6), w = bar.w - dp(16);
        gfx_rrect(rectf(x, y, w, dp(3)), dp(1.5f), glass(0.25f));
        gfx_push_clip(rectf(x, y, w * 0.62f, dp(3)));
        gfx_rrect(rectf(x, y, w, dp(3)), dp(1.5f), T.c.accent);
        gfx_pop_clip();
        y += dp(3) + dp(4);
        float cy = y + rowh / 2;
        Rectf pill = rectf(x, cy - dp(7), dp(34), dp(14));
        gfx_rrect(pill, rad(10) < dp(7) ? rad(10) : dp(7), glass(0.14f));
        float tw = text_measure("720p60", &q, NULL).w;
        text_draw("720p60", &q, NULL, pill.x + (pill.w - tw) / 2, cy - text_line_height(&q) / 2, TV.c.text);
        float cx = x + dp(34) + dp(5) + dp(7);
        gfx_circle(cx, cy, dp(7), TV.c.ink);
        float pw = text_measure("\xE2\x96\xB6", &q, NULL).w;
        text_draw("\xE2\x96\xB6", &q, NULL, cx - pw / 2, cy - text_line_height(&q) / 2, TV.c.background);
        cx += dp(14) + dp(5);
        gfx_circle(cx, cy, dp(7), glass(0.14f));
        cx += dp(14) + dp(5);
        gfx_circle(cx, cy, dp(7), glass(0.14f));
        if (pref_bool(PREF_pref_clock_showclock)) {
            const char *t = strchr(pref_str(PREF_pref_clock_time_format), 'a') ? "8:15 PM" : "20:15";
            float cw = text_measure(t, &clock, NULL).w;
            text_draw(t, &clock, NULL, x + w - cw, cy - text_line_height(&clock) / 2, TV.c.text);
        }
    }
    if (chat_on && side) chat_mock(rectf(r.x + r.w - dp(130), r.y, dp(130), r.h), 0);
    else if (chat_on) {
        float h = video.h * 0.78f;
        chat_mock(rectf(video.x + video.w - dp(130), video.y + (video.h - h) / 2, dp(124), h),
                  !strcmp(layout, "overlay"));
    }
    st_round_corners(r, rad(10), T.c.background);
}

/* ---------------------------------------------------------------- the column */

/* One cached layer per panel variant (home 1 or 2 rows, player with / without chat and its height): moving between
 * the preview pages and scenes copies layers; only a value, theme or language change draws a panel again. */
enum { PV_HOME1, PV_HOME2, PV_PLAYER, PV_PLAYER_CHAT_S, PV_PLAYER_CHAT_L, PV__N };

static void panel_draw(int pv, Rectf r)
{
    switch (pv) {
    case PV_HOME1: home_panel(r, 1); break;
    case PV_HOME2: home_panel(r, 2); break;
    case PV_PLAYER: player_panel(r, 0); break;
    default: player_panel(r, 1); break;
    }
}

static void panel(int pv, float x, float y, float h)
{
    Layer *l = gfx_cached_layer(0x5032395056000000ULL + (uint64_t)pv, (int)COL_W, (int)h);
    if (!l) { panel_draw(pv, rectf(x, y, COL_W, h)); return; }
    unsigned gen = theme_gen() * 2654435761u ^ prefs_version() * 40503u ^ (unsigned)tr_lang() * 131u ^
                   theme_font_gen() * 7919u;
    if (gfx_cached_begin(l, gen)) {
        panel_draw(pv, rectf(0, 0, COL_W, h));
        gfx_cached_end();
    }
    gfx_cached_draw(l, rectf(x, y, COL_W, h), 1.0f);
}

void sp_draw(int scene, const char *title, float x, float y)
{
    TextStyle t = ts_title(), c = ts_caption();
    text_draw(title, &t, NULL, x + dp(4), y, T.c.accentLight);
    y += text_line_height(&t) + dp(6);
    switch (scene) {
    case SCENE_HOME: panel(PV_HOME2, x, y, dp(300)); break;
    case SCENE_PLAYER: panel(PV_PLAYER, x, y, dp(300)); break;
    case SCENE_CHAT: panel(PV_PLAYER_CHAT_L, x, y, dp(380)); break;
    default:
        panel(PV_HOME1, x, y, dp(196));
        panel(PV_PLAYER_CHAT_S, x, y + dp(196) + dp(6), dp(196));
        break;
    }
    y += scene_h(scene) + dp(6);
    st_block(tr(S_theme_preview_line), &c, 12, COL_W - dp(4), 0, x + dp(4), y, T.c.textMuted, 1);
}
