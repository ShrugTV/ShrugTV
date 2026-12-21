/*
 * Building blocks of the clips page (P24; Android ui/tv/clips/ClipsCommon.kt; browse.md 4.3): the choice menu button
 * ("Time frame 7 days ▾"), the period chips, ClipPicture (picture, shade, rank badge, views and length), ClipTile (the
 * focusable 16:9 card), ChannelLine, EmptyNote and the small text helpers. Everything draws from the caches.
 */
#include "clips_page.h"
#include "emptystate.h"
#include "icons_ids.h"

#include "anim.h"
#include "cards.h"
#include "clock.h"
#include "fmt.h"
#include "gfx.h"
#include "preview.h"
#include "img.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "utf.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define WHITE 0xFFFFFFFFu

/* ---- names of the choices (ClipsCommon.kt periodName, sourceName, sortName) ---- */

const char *cu_period_name(int p)
{
    static const StrId ids[CP__N] = { S_clips_period_day, S_clips_period_week, S_clips_period_month, S_clips_period_year,
                                      S_clips_period_all };
    return tr(ids[p >= 0 && p < CP__N ? p : CP_WEEK]);
}

const char *cu_menu_label(int kind)
{
    switch (kind) {
    case MK_PERIOD: return tr(S_settings_clips_period);
    case MK_SOURCE: return tr(S_settings_clips_source);
    case MK_CATEGORY: return tr(S_clips_category);
    default: return tr(S_settings_clips_sort);
    }
}

const char *cu_menu_value(const ClipsPage *P, int kind)
{
    switch (kind) {
    case MK_PERIOD: return cu_period_name(P->set.period);
    case MK_SOURCE: return tr(P->set.source == CSRC_FAVORITES ? S_clips_source_favorites : S_clips_source_followed);
    case MK_CATEGORY:
        for (int i = 0; P->game_filter[0] && i < P->n_cats; i++)
            if (!strcmp(P->cats[i].id, P->game_filter)) return P->cats[i].name;
        return tr(S_clips_category_all);
    default: {
        static const StrId ids[CO__N] = { S_clips_sort_views, S_clips_sort_relative, S_clips_sort_newest,
                                          S_clips_sort_shortest };
        return tr(ids[P->set.sort >= 0 && P->set.sort < CO__N ? P->set.sort : 0]);
    }
    }
}

/* ---- text ---- */

static TextStyle ts_of(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    return s;
}

/* text inside a tv-material Button: LocalTextStyle = labelLarge, letter spacing 0.1 sp (as widgets.c) */
TextStyle cu_btn_style(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    s.tracking = 0.1f * 2.0f * T.s.textScale;
    return s;
}

static float w1(const char *s, const TextStyle *st) { return s && *s ? ceilf(text_measure(s, st, NULL).w) : 0; }

/* A Compose Text: one line = the natural line box; n lines are line_h apart (LineHeightStyle trim both: the extra space
 * above the first and below the last line is cut), so the block is (n - 1) * lh + natural (as widgets.c). */
float cu_text(const char *s, float sp, int weight, float line_h_sp, float max_w, int max_lines, float x, float y, Argb c,
              int draw)
{
    if (!s || !*s) return 0;
    TextStyle st = ts_of(sp, weight);
    TextBox box = { max_w, max_w > 0 ? max_lines : 0, TXT_LEFT };
    TextMetrics m = text_measure(s, &st, max_w > 0 ? &box : NULL);
    float nat = text_line_height(&st);
    if (m.lines <= 1 || line_h_sp <= 0) {
        if (draw) text_draw(s, &st, max_w > 0 ? &box : NULL, x, y, c);
        return m.lines > 1 ? m.h : nat;
    }
    float lh = line_h_sp * 2.0f * T.s.textScale;
    float extra = lh - nat, top = nat > 0 ? extra * m.ascent / nat : 0;
    st.line_h = lh;
    if (draw) text_draw(s, &st, &box, x, y - top, c);
    return (m.lines - 1) * lh + nat;
}

void cu_ago(const Item *it, char *out, size_t n)
{
    out[0] = 0;
    if (it->published_ms > 0) fmt_ago(it->published_ms, wall_ms(), out, n);
}

static uint32_t upper_cp(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0x80) return c;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;                 /* Latin-1 */
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x17F) {                                           /* Latin Extended-A pairs */
        if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return (c & 1) ? c : c - 1;
        if (c == 0x131) return 'I';
        return (c & 1) ? c - 1 : c;
    }
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;                /* Greek */
    if (c >= 0x430 && c <= 0x44F) return c - 32;                              /* Cyrillic */
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}

void cu_upper(const char *in, char *out, size_t n)
{
    size_t k = 0;
    const char *s = in;
    int cp;
    while ((cp = utf8_next(&s)) >= 0) {
        char b[8];
        int len;
        if (cp == 0xDF) { b[0] = 'S'; b[1] = 'S'; len = 2; }                   /* "ß".uppercase() = "SS" */
        else len = utf8_encode(upper_cp((uint32_t)cp), b);
        if (k + (size_t)len + 1 > n) break;
        memcpy(out + k, b, (size_t)len);
        k += (size_t)len;
    }
    if (n) out[k < n ? k : n - 1] = 0;
}

void cu_views(const Item *it, char *out, size_t n)
{
    out[0] = 0;
    if (it->views <= 0) return;
    char num[32];
    fmt_int_nf(it->views, num, sizeof num);
    TRF(out, n, S_clips_views, TA_S(num));
}

/* ---- the choice menu button (ChoiceMenu, ClipsCommon.kt L118-L158) ---- */

typedef struct { TextStyle lab, val, arr; float lw, vw, aw, h, content_w; } MenuGeo;

/* The "▾" of the button: no bundled face has it, and the system fallback of the PC is wider than Android's (ref 41:
 * advance about 15 px, ink 6 x 6 px at 11 sp). Drawn as that triangle, scaled with the text size. */
static float arrow_adv(const TextStyle *st) { return 15.0f * (float)text_px(st) / 22.0f; }

static void arrow_draw(const TextStyle *st, float x, float cy, Argb c)
{
    float k = (float)text_px(st) / 22.0f;
    SDL_FPoint p[3] = { { x + 4.5f * k, cy - 1.0f * k }, { x + 10.5f * k, cy - 1.0f * k }, { x + 7.5f * k, cy + 4.5f * k } };
    gfx_poly(p, 3, c);
}

static void menu_geo(const ClipsPage *P, int kind, int labelled, MenuGeo *g)
{
    g->lab = cu_btn_style(11, FW_REGULAR);
    g->val = cu_btn_style(12, FW_BOLD);
    g->arr = cu_btn_style(11, FW_REGULAR);
    g->lw = labelled ? w1(cu_menu_label(kind), &g->lab) : 0;
    g->vw = w1(cu_menu_value(P, kind), &g->val);
    g->aw = arrow_adv(&g->arr);
    float gap = dp(7);
    g->content_w = (g->lw > 0 ? g->lw + gap : 0) + g->vw + gap + g->aw;
    float lh = text_line_height(&g->val);
    g->h = lh + 2 * dp(6) > CU_BTN_H ? lh + 2 * dp(6) : CU_BTN_H;
}

float cu_menu_width(const ClipsPage *P, int kind, int labelled, float max_w)
{
    MenuGeo g;
    menu_geo(P, kind, labelled, &g);
    float w = g.content_w + 2 * dp(16);
    if (w < dp(58)) w = dp(58);
    return max_w > 0 && w > max_w ? max_w : w;
}

void cu_menu_draw(const ClipsPage *P, int kind, int labelled, float x, float y, float w, int focused)
{
    MenuGeo g;
    menu_geo(P, kind, labelled, &g);
    Rectf r = rectf(x, y, w, g.h);
    float radius = g.h / 2;
    /* buttons B: white when focused (or hovered), else dark glass with an outline; over the
     * picture of Stage and Clip TV the video glass, so a bright frame does not swallow the button (#649 H2) */
    FocusId id = fid(P, 'm', kind);
    FocusLook f = focus_fx(id, FX_BUTTON, focused, 0);
    int hot = focus_lit(id, focused), video = P->layout == CL_STAGE || P->layout == CL_TV;
    Argb fg = hot ? (video ? TV.c.background : T.c.background) : video ? TV.c.text : T.c.text;
    gfx_tag("clips_menu");
    gfx_push_scale(x + w / 2, y + g.h / 2, f.scale);
    focus_glow(r, radius, &f);
    if (hot) gfx_rrect(r, radius, video ? TV.c.ink : T.c.ink);
    else w_glass(r, radius, video);
    /* the value shrinks first when the button gets less than it needs (weight(1f, fill = false)) */
    float gap = dp(7);
    float room = w - 2 * dp(16) - (g.lw > 0 ? g.lw + gap : 0) - gap - g.aw;
    float vw = g.vw < room ? g.vw : room > 0 ? room : 0;
    float cw = (g.lw > 0 ? g.lw + gap : 0) + vw + gap + g.aw;
    float cx = x + (w - cw) / 2, cy = y + g.h / 2;
    if (g.lw > 0) {
        text_draw(cu_menu_label(kind), &g.lab, NULL, cx, cy - text_line_height(&g.lab) / 2, argb_fade(fg, 0.7f));
        cx += g.lw + gap;
    }
    TextBox one = { vw > 1 ? vw : 1, 1, TXT_LEFT };
    text_draw(cu_menu_value(P, kind), &g.val, &one, cx, cy - text_line_height(&g.val) / 2, fg);
    cx += vw + gap;
    arrow_draw(&g.arr, cx, cy, fg);
    focus_ring(r, radius, &f);
    gfx_pop_scale();
    gfx_tag(NULL);
}

static ButtonSpec chip_spec(const char *label, int selected)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = label;
    b.icon = IC_NONE;
    b.kind = selected ? BTN_SELECTED : BTN_PLAIN;
    b.sp = 12;
    b.pad_h_dp = 12;
    b.pad_v_dp = 5;
    b.bold = selected;
    return b;
}

float cu_chip_width(const ClipsPage *P, int period)
{
    ButtonSpec b = chip_spec(cu_period_name(period), P->set.period == period);
    return w_button_width(&b);
}

/* ---- the title block (one for every layout, H12) ---- */

float cu_title_width(const char *title, const char *sub)
{
    TextStyle t = text_style(26, FW_EXTRABOLD);
    float w = ceilf(text_measure(title, &t, NULL).w);
    if (sub && *sub) {
        TextStyle cs = text_style(12, FW_REGULAR);
        w += dp(10) + ceilf(text_measure(sub, &cs, NULL).w);
    }
    return w;
}

void cu_title_draw(const char *title, const char *sub, float x, float y, float h, int video)
{
    TextStyle t = text_style(26, FW_EXTRABOLD);
    float th = text_line_height(&t), ty = y + (h - th) / 2;
    text_draw(title, &t, NULL, x, ty, video ? 0xFFFFFFFFu : T.c.text);
    if (sub && *sub) {
        TextStyle cs = text_style(12, FW_REGULAR);
        float cx = x + ceilf(text_measure(title, &t, NULL).w) + dp(10);
        text_draw(sub, &cs, NULL, cx, ty + th - dp(4) - text_line_height(&cs), video ? 0xCCFFFFFFu : T.c.textMuted);
    }
}

/* ---- the header row (chips and menus) ---- */

int cu_head_find(const ClipsPage *P, const HItem *h, int n)
{
    for (int i = 0; i < n; i++)
        if (h[i].type == P->head_type && h[i].idx == P->head_idx) return i;
    return -1;
}

int cu_head_nearest(const HItem *h, int n, float cx)
{
    int best = -1;
    float bd = 1e9f;
    for (int i = 0; i < n; i++) {
        float d = fabsf(h[i].x + h[i].w / 2 - cx);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

void cu_head_focus(ClipsPage *P, const HItem *h)
{
    P->zone = Z_HEAD;
    P->head_type = h->type;
    P->head_idx = h->idx;
}

void cu_head_draw(ClipsPage *P, const HItem *h, int n)
{
    /* the button keeps its focused look under its open popup (the popup is another window; ref 39) */
    int f = P->zone == Z_HEAD ? cu_head_find(P, h, n) : -1;
    for (int i = 0; i < n; i++) {
        if (h[i].type == H_CHIP) {
            ButtonSpec b = chip_spec(cu_period_name(h[i].idx), P->set.period == h[i].idx);
            w_button(fid(P, 'c', h[i].idx), &b, h[i].x, h[i].y, i == f, 0);
        } else {
            cu_menu_draw(P, h[i].idx, h[i].labelled, h[i].x, h[i].y, h[i].w, i == f);
        }
    }
}

int cu_head_key(ClipsPage *P, const HItem *h, int n, const KeyEv *k)
{
    int i = cu_head_find(P, h, n);
    if (i < 0) {
        if (n <= 0) return 0;
        i = cu_head_nearest(h, n, h[0].x);
        cu_head_focus(P, &h[i]);
    }
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (k->code == K_LEFT && moving) {
        if (i > 0) cu_head_focus(P, &h[i - 1]);
        return 1;
    }
    if (k->code == K_RIGHT && moving) {
        if (i < n - 1) cu_head_focus(P, &h[i + 1]);
        return 1;
    }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        if (h[i].type == H_CHIP) cp_pick_period(P, h[i].idx);
        else cp_open_menu(P, h[i].idx, h[i].x, h[i].y);
        return 1;
    }
    return 0;
}

/* ---- pictures ---- */

void cu_picture(const char *url, Rectf r, float radius, int circle, unsigned group, float alpha)
{
    cu_picture_fade(url, r, radius, circle, group, alpha, 0);
}

/* crossfade 1: a hero, the one picture of its size on the page. It keeps the last shown picture until the next one
 * is there (img.c's site), fading over 150 ms with animations on, as the home hero does; without it every focus step
 * showed the placeholder for the 800 x 450 download (100-400 ms, estimated). Never for tiles: the
 * site is found by size, and the tiles of a layout share theirs. */
void cu_picture_fade(const char *url, Rectf r, float radius, int circle, unsigned group, float alpha, int crossfade)
{
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    /* decoded at the displayed size; the big heroes at Android's 800 x 450 and stretched (memory) */
    float s = r.w > 800 ? 800.0f / r.w : 1.0f;
    rq.w = (int)lroundf(r.w * s);
    rq.h = (int)lroundf(r.h * s);
    rq.radius = circle ? 0 : radius * s;
    rq.circle = circle;
    rq.group = group;
    rq.visible = 1;
    if (crossfade) rq.crossfade_ms = anim_enabled() ? 150 : 1;
    img_draw(url, &rq, r, T.c.placeholder, alpha);
}

/* draw() keeps the state (scr.h), except where the video is: the layout knows its place only here; clips_tick hands it
 * to preview.h. The hole is a rectangle, as Android's SurfaceView. */
void cu_video(ClipsPage *P, const Item *it, Rectf r, float radius)
{
    P->video = *it;
    P->video_r = r;
    float v = preview_shown(P->gen);
    if (v > 0) gfx_punch(r);
    if (v < 1) cu_picture_fade(it->thumb, r, radius, 0, P->gen, 1 - v, 1);
}

void cu_shade_bottom(Rectf r, float radius)
{
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 0;
    sh.from = 0;
    sh.to = 1;
    sh.n = 2;
    sh.s[0].pos = 0.55f;
    sh.s[0].c = 0x00000000u;
    sh.s[1].pos = 1.0f;
    sh.s[1].c = 0xC7000000u;
    if (radius <= 0.5f) { gfx_shade(r, &sh); return; }
    /* the Card clips its content to the rounded shape: above the corners the exact gradient, the band of the bottom
     * corners in its mean colour with rounded bottom corners (at most 0.03 alpha off, one primitive instead of three) */
    float bh = radius < r.h ? radius : r.h;
    gfx_push_clip(rectf(r.x, r.y, r.w, r.h - bh));
    gfx_shade(r, &sh);
    gfx_pop_clip();
    float t = 1.0f - bh / (2 * r.h);
    float a = t <= 0.55f ? 0 : 0.78f * (t - 0.55f) / 0.45f;
    gfx_rrect_corners(rectf(r.x, r.y + r.h - bh, r.w, bh), 0, 0, radius, radius, ARGB((Uint32)lroundf(a * 255.0f), 0));
}

/* ClipPicture (ClipsCommon.kt L163-L194): picture, shade, rank badge top-left, "▶ views" and the length at the bottom */
void cu_clip_picture(const ClipsPage *P, const Item *it, Rectf r, float radius, int rank, int big, int show_length)
{
    cu_picture_fade(it->thumb, r, radius, 0, P->gen, 1.0f, 0);
    cu_shade_bottom(r, radius);
    if (rank > 0) card_rank(rank, r.x + dp(big ? 8 : 6), r.y + dp(big ? 8 : 6), big ? (float)sp_px(14) : 0, 0);
    if (!show_length) return;
    float sp = big ? 11 : 9;
    TextStyle vs = ts_of(sp, FW_BOLD), ls = ts_of(sp, FW_SEMIBOLD);
    char dur[24], views[48] = "";
    clips_duration(it->duration_s, dur, sizeof dur);
    float ph = text_line_height(&ls) + dp(2);                          /* padding 5 x 1 dp */
    float pw = w1(dur, &ls) + dp(10);
    float padh = dp(big ? 10 : 7), padv = dp(big ? 8 : 6);
    float rowh = ph > text_line_height(&vs) ? ph : text_line_height(&vs);
    float y = r.y + r.h - padv - rowh;
    if (it->views > 0) {
        char c[24];
        fmt_compact(it->views, c, sizeof c);
        snprintf(views, sizeof views, "\xE2\x96\xB6 %s", c);
        text_draw(views, &vs, NULL, r.x + padh, y + (rowh - text_line_height(&vs)) / 2, WHITE);
    }
    float px = r.x + r.w - padh - pw, py = y + (rowh - ph) / 2;
    gfx_rrect(rectf(px, py, pw, ph), rad(4), 0x8C000000u);
    text_draw(dur, &ls, NULL, px + dp(5), py + dp(1), WHITE);
}

/* ClipTile (L217-L228): a tv Card 16:9, focus scale focusScale, frame and glow of the theme, no surface */
void cu_tile(const ClipsPage *P, FocusId id, const Item *it, Rectf r, float radius, int rank, int big, int show_length,
             int focused)
{
    FocusLook f = focus_fx(id, FX_CARD, focused, 0);
    gfx_push_scale(r.x + r.w / 2, r.y + r.h / 2, f.scale);
    focus_glow(r, radius, &f);
    cu_clip_picture(P, it, r, radius, rank, big, show_length);
    focus_ring(r, radius, &f);
    gfx_pop_scale();
}

/* ChannelLine (L205-L213): avatar circle, then "name  ·  game  ·  extra" in textMuted (or `color`), one line */
float cu_channel_line(const ClipsPage *P, const Item *it, float x, float y, float avatar_px, float sp, const char *extra,
                      float max_w, Argb color)
{
    TextStyle ts = ts_of(sp, FW_REGULAR);
    float lh = text_line_height(&ts), h = lh > avatar_px ? lh : avatar_px;
    cu_picture(it->avatar, rectf(x, y + (h - avatar_px) / 2, avatar_px, avatar_px), 0, 1, P->gen, 1.0f);
    char line[400];
    clips_join(line, sizeof line, it->name[0] ? it->name : it->login, it->game, extra);
    float tw = max_w - avatar_px - dp(5);
    TextBox box = { tw > 1 ? tw : 1, 1, TXT_LEFT };
    text_draw(line, &ts, &box, x + avatar_px + dp(5), y + (h - lh) / 2, color);
    return h;
}

/* EmptyNote (L247-L256): only while shown is empty. A wide column shows the centred empty state with symbol, heading,
 * line and button (emptystate.h, H8) in the rest of the page below y; the TV view's narrow side
 * column keeps the one-sentence note. */
float cu_note(ClipsPage *P, float x, float y, float w)
{
    if (P->n_shown > 0) return 0;
    NoteKind k = P->loading ? NOTE_LOADING : P->failed ? NOTE_ERROR : NOTE_EMPTY;
    const char *empty = tr(P->set.source == CSRC_FAVORITES ? S_clips_empty_favorites : S_clips_empty);
    int focused = P->zone == Z_RETRY && !P->menu_open, pressed = P->zone == Z_RETRY && P->pressed && keys_ok_down();
    if (w >= dp(300)) {
        EmptyState e = { k, IC_home_clips, empty, NULL, NULL, 0 };
        float bottom = SCREEN_H - dp(60);
        return w_empty_state(fid(P, 'r', 0), &e, rectf(x, y, w, bottom > y ? bottom - y : 0), focused, pressed, NULL);
    }
    return w_status_note_ex(fid(P, 'r', 0), k, empty, NULL, 1, rectf(x, y, w, 0), focused, pressed);
}

/* seenAlpha: a whole card at 0.4 as one group (gfx_layer), the alpha stack where render targets are missing */
void cu_dim_begin(Rectf bounds, int dim, int *layered)
{
    *layered = 0;
    if (!dim) return;
    *layered = gfx_layer_begin(bounds);
    if (!*layered) gfx_push_alpha(0.4f);
}

void cu_dim_end(int dim, int layered)
{
    if (!dim) return;
    if (!layered) gfx_pop_alpha();
    gfx_layer_end(0.4f, 1.0f);
}
