/*
 * The live preview beside the settings (P29; settings.md 7; Android ui/tv/settings/SettingsPreview.kt).
 *
 * A sample stream picture drawn in code (sky gradient, sun, two hills, a figure), a mini home screen and a player with
 * a chat mock, all in the theme in effect and reading the home, player and chat preferences, so every change shows at
 * once. The cards and the player look like the real ones (cards.c, pl_bar.c, chatpanel.c): no
 * LIVE sign in a row of streams, compact numbers, round glass buttons, texts over the picture without a plate, and
 * everything over the video in the video theme TV. Whoever changes those looks changes them here too.
 * The scene follows the focused row's key (sceneFor). Each panel is drawn into its own cached layer
 * (gfx_cached_*), keyed by the theme, the preferences and the language: moving the focus, changing the scene or
 * sliding the block left redraws nothing but texture copies.
 * Rounded pictures: the picture is drawn as a plain rect and its four outside corners are painted in the colour
 * behind it (st_round_corners), since the drawing layer has no shape clip.
 */
#include "settings_int.h"

#include "fmt.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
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
    if (!strncmp(key, "pref_chat", 9) || !strncmp(key, "prefs_chat", 10) || !strncmp(key, "pref_filter_", 12))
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
    if (!strcmp(page_key, "pref_stream_settings") || !strcmp(page_key, "pref_controls_screen")) return SCENE_PLAYER;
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
    unsigned char *step = calloc((size_t)w, 1);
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
    text_draw(t, &s, NULL, x + dp(3), y + dp(1), T.on_live);
    return h;
}

static float badge_h(void) { TextStyle s = st_font(6, FW_BOLD, 0.5f); return text_line_height(&s) + 2 * dp(1); }

/* ---------------------------------------------------------------- home panel (:135-197) */

/* the two pills of a stream card (cards.c pills): viewers and uptime, bottom left */
static void card_pills(Rectf pic, int variant)
{
    char t[2][24];
    fmt_compact((variant + 1) * 1130, t[0], sizeof t[0]);
    fmt_uptime_short(1, (int64_t)(variant + 1) * 47 * 60000 + 1, t[1], sizeof t[1]);
    TextStyle s = st_font(6, FW_SEMIBOLD, 0.2f);
    float h = text_line_height(&s) + dp(1), x = pic.x + dp(3), y = pic.y + pic.h - dp(3) - h;
    for (int i = 0; i < 2; i++) {
        float w = ceilf(text_measure(t[i], &s, NULL).w) + 2 * dp(3);
        gfx_rrect(rectf(x, y, w, h), rad(2), 0xA6000000u);
        text_draw(t[i], &s, NULL, x + dp(3), y + dp(0.5f), 0xFFFFFFFFu);
        x += w + dp(2);
    }
}

/* page: the home page the card lies on, NULL = on the picture of "Cinema", dark down there */
static void preview_card(float x, float y, float w, float h, int variant, int focused, const Rectf *page)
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
    card_pills(r, variant);
    float cr = rad(8);
    if (page) st_round_corners_page(r, cr, *page);
    else st_round_corners(r, cr, T.c.background);
    if (focused && T.s.focusStyle != FOCUS_SCALE && T.s.borderWidth > 0)
        gfx_rrect_stroke(r, cr, dp(T.s.borderWidth), T.c.focus);
    gfx_pop_scale();
}

/* avatar, name and category below a card (cards.c info_row) */
static float card_info(const char *name, const char *game, int variant, float x, float y, float w, int draw)
{
    static const Uint32 FACE[4] = { 0x5BD0C0, 0xE8618C, 0xD9E36B, 0xFF8A5B };
    TextStyle a = st_font(7, FW_BOLD, 0.2f), b = st_font(6, FW_REGULAR, 0.2f);
    float la = text_line_height(&a), lb = text_line_height(&b), h = fmaxf(la + lb, dp(12));
    if (!draw) return h;
    gfx_circle(x + dp(7), y + h / 2, dp(6), opaque(FACE[variant % 4]));
    TextBox tb = { w - dp(17), 1, TXT_LEFT };
    float ty = y + (h - la - lb) / 2;
    text_draw(name, &a, &tb, x + dp(17), ty, T.c.text);
    text_draw(game, &b, &tb, x + dp(17), ty + la, T.c.textMuted);
    return h;
}

static Rectf page_at;             /* the settings page, in the coordinates of the panel being drawn (its layer's) */

static void home_panel(Rectf r, int rows)
{
    int small = !strcmp(pref_str(PREF_prefs_video_card_size), "small");
    float cw = small ? dp(62) : dp(78), ch = small ? dp(35) : dp(44);
    /* the page's own colour, so without corners: their half-covered pixels left thin arcs on a light skin */
    if (T.s.background == BG_SOLID) gfx_fill(r, T.c.background | 0xFF000000u);
    else {
        gfx_push_clip(r);
        gfx_page_background(r);
        gfx_pop_clip();
        st_round_corners_page(r, rad(10), page_at);
    }
    float x = r.x + dp(10), y = r.y + dp(10), w = r.w - dp(20);
    /* hero; in the layout "Cinema" its picture is the whole page and the cards are larger */
    const int cinema = !strcmp(pref_str(PREF_pref_home_layout), "cinema");
    Rectf hero = cinema ? r : rectf(x, y, w, dp(70));
    if (cinema) { cw = cw * 5 / 4; ch = ch * 5 / 4; rows = 1; }
    sp_sample_frame(hero, 0);
    float dim = 0.92f * T.s.heroDim;
    dim = dim < 0 ? 0 : dim > 1 ? 1 : dim;
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 1; sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = argb_fade(T.c.background | 0xFF000000u, dim);
    sh.s[1].pos = 1; sh.s[1].c = T.c.background & 0x00FFFFFFu;
    gfx_shade(hero, &sh);
    if (cinema) {
        sh.horizontal = 0;
        sh.s[0].c = T.c.background & 0x00FFFFFFu;
        sh.s[1].c = argb_fade(T.c.background | 0xFF000000u, dim);
        float low = r.h * 0.5f, up = r.h * 0.4f;                    /* whole behind the row */
        gfx_shade(rectf(r.x, r.y + r.h - low - up, r.w, up), &sh);
        gfx_fill(rectf(r.x, r.y + r.h - low, r.w, low), sh.s[1].c);
    }
    st_round_corners_page(hero, rad(8), cinema ? page_at : r);
    TextStyle cs = st_font(12, FW_EXTRABOLD, 0.5f), ts = st_font(8, FW_REGULAR, 0.5f);
    float colh = badge_h() + dp(2) + text_line_height(&cs) + dp(2) + text_line_height(&ts);
    TextStyle rs = st_font(9, FW_BOLD, 0.5f);
    if (cinema) {                         /* the row lies at the bottom, the texts right above it */
        float row = text_line_height(&rs) + dp(6) + ch + dp(5) + card_info("", "", 0, 0, 0, cw, 0) + dp(8);
        y = r.y + r.h - row - dp(70) - dp(6);
    }
    float cy = cinema ? y + dp(70) - colh : y + (dp(70) - colh) / 2, cx = cinema ? x : x + dp(8);
    live_badge(cx, cy);
    cy += badge_h() + dp(2);
    text_draw(tr(S_preview_channel), &cs, NULL, cx, cy, T.c.text);
    cy += text_line_height(&cs) + dp(2);
    TextBox tb = { w - dp(16), 1, TXT_LEFT };
    text_draw(tr(S_preview_title), &ts, &tb, cx, cy, T.c.textMedium);
    y += dp(70) + dp(6);
    /* rows */
    static const char *const NAMES[] = { "luna", "mrfox", "pixelpete", "quietone" };
    static const char *const GAMES[] = { "Just Chatting", "Music", "Retro", "Art" };
    float ih = 0;
    for (int row = 0; row < rows; row++) {
        text_draw(tr(row ? S_home_row_top_streams : S_preview_row), &rs, NULL, x, y, T.c.text);
        y += text_line_height(&rs) + dp(6);
        /* the focused card last, so its scale draws over the neighbours */
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < 4; i++) {
                int focused = row == 0 && i == 1;
                if ((pass == 1) != focused) continue;
                float px = x + i * (cw + dp(8));
                preview_card(px, y, cw, ch, i + row * 2, focused, cinema ? NULL : &r);
                int who = (i + row * 2) % 4;
                ih = card_info(NAMES[who], GAMES[who], who, px, y + ch + dp(5), cw, 1);
            }
        y += ch + dp(5) + ih + dp(8);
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

/* the chat in the video theme like the real one (chatpanel.c), which stays dark on a light skin; beside the picture a
 * plain area, over it black at the opacity set, or no area at all */
enum { MOCK_SIDE, MOCK_OVERLAY, MOCK_TRANSPARENT };

static void chat_mock(Rectf r, int look)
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
    if (look == MOCK_SIDE) gfx_fill(r, TV.c.chatSide | 0xFF000000u);
    else if (look == MOCK_OVERLAY) gfx_fill(r, argb_fade(0xFF000000u, op / 10.0f));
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
            text_draw(st, &stamp_s, NULL, x, cy - text_line_height(&stamp_s) / 2, TV.c.textMuted);
            x += ceilf(text_measure(st, &stamp_s, NULL).w) + dp(2);
        }
        if (badges && m->role != 0) {
            static const Uint32 BADGE[] = { 0, 0x00AD03, 0xE005B9, 0xE91916 };
            float b = dp(fsp * 0.9f);
            gfx_rrect(rectf(x, cy - b / 2, b, b), rad(2), m->role == 4 ? TV.c.accent : opaque(BADGE[m->role]));
            x += b + dp(2);
        }
        Argb nc = opaque(m->color);
        if (!strcmp(names, "accent")) nc = TV.c.accent;
        else if (!strcmp(names, "readable")) nc = readable_on(nc, TV.c.chatSide | 0xFF000000u);
        char nm[32];
        snprintf(nm, sizeof nm, "%s:", m->user);
        text_draw(nm, &name_s, NULL, x, cy - text_line_height(&name_s) / 2, nc);
        x += ceilf(text_measure(nm, &name_s, NULL).w) + dp(2);
        if (m->emote) gfx_rrect(rectf(x, cy - emote / 2, emote, emote), rad(3), argb_fade(TV.c.accent, 0.8f));
        TextStyle body = text_s;
        Argb tc = TV.c.text;
        if (i == 3 && !strcmp(deleted, "grey")) tc = TV.c.textMuted;
        if (i == 3 && !strcmp(deleted, "strike")) body.strike = 1;
        st_block(tr(m->text), &body, lh, inner_w, 2, r.x + dp(4), ty + first, tc, 1);
        y += hs[i];
        if (separators && i < 5) { gfx_fill(rectf(r.x, y, r.w, dp(0.5f)), glass(0.18f)); y += dp(0.5f); }
    }
    gfx_pop_clip();
}

/* ---------------------------------------------------------------- player panel (pl_bar.c in small) */

/* text over the picture: a dark copy below it instead of a plate (pl_bar.c stext) */
static void over(const char *t, const TextStyle *s, const TextBox *b, float x, float y, Argb c)
{
    text_draw(t, s, b, x, y + dp(0.5f), 0xA6000000u);
    text_draw(t, s, b, x, y, c);
}

static void info_corner(Rectf v)
{
    TextStyle a = st_font(8, FW_BOLD, 0.2f), b = st_font(6, FW_REGULAR, 0.2f);
    float x = v.x + dp(12), y = v.y + dp(10), bh = badge_h();
    TextBox tb = { v.w * 0.6f, 1, TXT_LEFT };
    over(tr(S_preview_channel), &a, &tb, x, y, 0xFFFFFFFFu);
    y += text_line_height(&a) + dp(2);
    TextStyle ls = st_font(6, FW_BOLD, 0.5f);
    float bw = ceilf(text_measure(tr(S_home_live_badge), &ls, NULL).w) + 2 * dp(3);
    live_badge(x, y);
    over(tr(S_preview_viewers), &b, &tb, x + bw + dp(4), y + (bh - text_line_height(&b)) / 2, 0xE6FFFFFFu);
    over(tr(S_preview_title), &b, &tb, x, y + bh + dp(2), 0xE6FFFFFFu);
}

/* the row of buttons: the quality chip with the focus (white), the others round dark glass with a thin ring; the names
 * as "Names in the control bar" says */
static void button_row(Rectf v, float bottom)
{
    static const struct { IconId icon; StrId label; } B[] = {
        { IC_NONE, S_player_btn_quality }, { IC_ic_baseline_chat_24px, S_player_btn_chat },
        { IC_ic_baseline_aspect_ratio_24px, S_player_btn_chat_layout }, { IC_ic_baseline_person_24px, S_player_btn_channel },
        { IC_ic_more, S_player_more },
    };
    const char *names = pref_str(PREF_pref_player_bar_labels);
    int all = !strcmp(names, "all"), under = all || !strcmp(names, "highlighted");
    TextStyle cs = st_font(7, FW_BOLD, 0.1f), ns = st_font(5, FW_REGULAR, 0.1f), nb = st_font(5, FW_BOLD, 0.1f);
    float d = dp(17), y = bottom - d - (under ? text_line_height(&nb) + dp(2) : 0), x = v.x + dp(12);
    for (int i = 0; i < COUNT_OF(B); i++) {
        const TextStyle *ls = i ? &ns : &nb;
        float bw = i ? d : ceilf(text_measure("Auto", &cs, NULL).w) + dp(12);
        float lw = all || (under && !i) ? text_measure(tr(B[i].label), ls, NULL).w : 0;
        float slot = all && lw > bw ? lw : bw, bx = x + (slot - bw) / 2;
        if (x + slot > v.x + v.w - dp(8)) break;
        Rectf c = rectf(bx, y, bw, d);
        if (!i) {
            gfx_glow(rectf(c.x, c.y + dp(1), c.w, c.h), d / 2, dp(4), 0x8C000000u);
            gfx_rrect(c, d / 2, ARGB(0xFF, TV.c.ink));
            text_draw("Auto", &cs, NULL, bx + dp(6), y + (d - text_line_height(&cs)) / 2, TV.c.background);
        } else {
            gfx_rrect(c, d / 2, 0x73000000u);
            gfx_rrect_stroke(c, d / 2, dp(0.75f), 0x2EFFFFFFu);
            icon_draw(B[i].icon, bx + (d - dp(9)) / 2, y + (d - dp(9)) / 2, dp(9), TV.c.text);
        }
        if (lw > 0) text_draw(tr(B[i].label), ls, NULL, x + (slot - lw) / 2, y + d + dp(2), i ? TV.c.textMedium : TV.c.text);
        x += slot + dp(5);
    }
}

static void player_panel(Rectf r, int with_chat)
{
    const char *layout = pref_str(PREF_pref_chat_layout);
    int chat_on = with_chat && pref_bool(PREF_pref_join_chat) && pref_bool(PREF_pref_show_chat);
    int side = !strcmp(layout, "side_by_side");
    gfx_fill(r, 0xFF000000u);
    Rectf video = r;
    if (chat_on && side) video.w -= dp(130);
    sp_sample_frame(video, 0);
    /* Everything over the picture takes the video theme TV (white on dark on every skin, theme.md 1.8): a light skin
     * drew its dark text on the black bar. Two shades like the real bar's, no plates. */
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.from = 0; sh.to = 1; sh.n = 2;
    sh.s[0].pos = 0; sh.s[0].c = 0x00000000u;
    sh.s[1].pos = 1; sh.s[1].c = 0xD9000000u;
    float bar_h = dp(70), bottom = video.y + video.h - dp(9);
    gfx_shade(rectf(video.x, video.y + video.h - bar_h, video.w, bar_h), &sh);
    int clock = strcmp(pref_str(PREF_pref_clock_time_format), "off") != 0, info = pref_bool(PREF_pref_player_info_corner);
    if (clock || info) {
        sh.s[0].c = 0x99000000u;
        sh.s[1].c = 0x00000000u;
        gfx_shade(rectf(video.x, video.y, video.w, dp(60)), &sh);
    }
    if (info) info_corner(video);
    if (clock) {
        TextStyle cs = st_font(9, FW_SEMIBOLD, 0.1f);
        char t[16];
        fmt_time_of_day(20, 15, pref_str(PREF_pref_clock_time_format), t, sizeof t);
        over(t, &cs, NULL, video.x + video.w - dp(12) - text_measure(t, &cs, NULL).w, video.y + dp(10), 0xFFFFFFFFu);
    }
    button_row(video, bottom);
    if (pref_bool(PREF_pref_live_rewind)) {
        /* the timeline of the live stream, the one place the accent shows over the picture (rw_draw.c) */
        float x = video.x + dp(12), w = video.w - 2 * dp(12), y = bottom - dp(38), played = w * 0.72f;
        gfx_rrect(rectf(x, y - dp(0.75f), w, dp(1.5f)), dp(0.75f), 0x33FFFFFFu);
        gfx_rrect(rectf(x, y - dp(0.75f), played, dp(1.5f)), dp(0.75f), TV.c.accent);
        gfx_circle(x + played, y, dp(2.5f), 0xFFFFFFFFu);
    }
    if (chat_on && side) chat_mock(rectf(r.x + r.w - dp(130), r.y, dp(130), r.h), MOCK_SIDE);
    else if (chat_on) {
        float h = video.h * 0.78f;
        chat_mock(rectf(video.x + video.w - dp(130), video.y + (video.h - h) / 2, dp(124), h),
                  !strcmp(layout, "overlay") ? MOCK_OVERLAY : MOCK_TRANSPARENT);
    }
    st_round_corners_page(r, rad(10), page_at);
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
    page_at = l ? rectf(-x, -y, SCREEN_W, SCREEN_H) : rectf(0, 0, SCREEN_W, SCREEN_H);
    if (!l) { panel_draw(pv, rectf(x, y, COL_W, h)); return; }
    unsigned gen = theme_gen() * 2654435761u ^ prefs_version() * 40503u ^ (unsigned)tr_lang() * 131u ^
                   theme_font_gen() * 7919u;
    if (gfx_cached_panel(l, gen)) {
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
