/*
 * Building blocks of the clips page (P24; Android ui/tv/clips/ClipsCommon.kt; browse.md 4.3): the header with its four
 * choice menus (one for every layout), ClipPicture (picture, shade, rank badge, views and length),
 * ClipTile (the focusable 16:9 card), ChannelLine, EmptyNote and the small text helpers. Sizes come from scale.h, the
 * cards match home's (cards.c). Everything draws from the caches.
 */
#include "clips_page.h"
#include "account.h"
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

static const char *cu_menu_value(const ClipsPage *P, int kind)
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

/* text inside a tv-material Button: LocalTextStyle = labelLarge, letter spacing 0.1 sp (as widgets.c) */
TextStyle cu_btn_style(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    s.tracking = 0.1f * 2.0f * T.s.textScale;
    return s;
}

static float w1(const char *s, const TextStyle *st) { return s && *s ? ceilf(text_measure(s, st, NULL).w) : 0; }

/* a text block of at most max_lines lines in max_w, the font's own line spacing */
float cu_text(const char *s, float sp, int weight, float max_w, int max_lines, float x, float y, Argb c, int draw)
{
    if (!s || !*s) return 0;
    TextStyle st = text_style(sp, weight);
    TextBox box = { max_w, max_lines, TXT_LEFT };
    if (draw) text_draw(s, &st, &box, x, y, c);
    TextMetrics m = text_measure(s, &st, &box);
    return m.lines > 1 ? m.h : text_line_height(&st);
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

/* ---- the header, the same in all four layouts ---- */

#define BTN_H 80.0f                   /* tv Button min height 40 dp */
#define ARROW 20.0f                   /* the arrow's symbol, px */
#define CAT_MAX_W 400.0f              /* a category's name may be long: the button stops here */

/* one menu button with its geometry */
typedef struct { float x, w; } HItem;

static float head_h(void)
{
    TextStyle t = text_style(FS_HEADLINE, FW_EXTRABOLD);
    float th = text_line_height(&t);
    return th > BTN_H ? th : BTN_H;
}

float cu_body_y(void) { return CU_HEAD_Y + head_h() + SPACE(4); }

void cu_count(const ClipsPage *P, char *out, size_t n)
{
    out[0] = 0;
    if (P->n_shown > 0) TRF(out, n, S_clips_count, TA_D(P->n_shown));
}

static float title_w(void)
{
    TextStyle t = text_style(FS_HEADLINE, FW_EXTRABOLD);
    return w1(tr(S_clips_title_short), &t);
}

/* The four menus, right-aligned in their own widths. They always stand there, the category too when the list has
 * none yet: nothing jumps when the clips arrive. Too wide for the room beside the title (a large text size, a long
 * language): the widest ones give way first and shorten their values. */
static void head_items(const ClipsPage *P, HItem *h)
{
    TextStyle vs = cu_btn_style(FS_TEXT, FW_BOLD);
    float w[MK__N], total = 0;
    for (int i = 0; i < MK__N; i++) {
        w[i] = w1(cu_menu_value(P, i), &vs) + SPACE(2) + ARROW + 2 * SPACE(4);
        if (w[i] < dp(58)) w[i] = dp(58);
        if (i == MK_CATEGORY && w[i] > CAT_MAX_W) w[i] = CAT_MAX_W;
    }
    clips_fit_widths(w, MK__N, CU_RIGHT - CU_X0 - title_w() - SPACE(4) - (MK__N - 1) * SPACE(2));
    for (int i = 0; i < MK__N; i++) total += w[i] + (i ? SPACE(2) : 0);
    float x = CU_RIGHT - total;
    for (int i = 0; i < MK__N; i++) {
        h[i].x = x;
        h[i].w = w[i];
        x += w[i] + SPACE(2);
    }
}

/* buttons B: white when focused (or hovered), else dark glass with an outline; over Clip TV's
 * picture the video glass, so a bright frame does not swallow the button (#649 H2). Under its open menu it is accent
 * text: the focus is in the menu, and only there */
static void menu_button(const ClipsPage *P, int kind, const HItem *h, int video)
{
    int open = P->menu_open && P->menu_kind == kind, focused = P->zone == Z_HEAD && !P->menu_open && P->head == kind;
    TextStyle vs = cu_btn_style(FS_TEXT, FW_BOLD);
    float y = CU_HEAD_Y + (head_h() - BTN_H) / 2, radius = BTN_H / 2, cy = y + BTN_H / 2;
    Rectf r = rectf(h->x, y, h->w, BTN_H);
    FocusId id = fid(P, 'm', kind);
    FocusLook f = focus_fx(id, FX_BUTTON, focused, 0);
    int hot = focus_lit(id, focused);
    const Theme *th = video ? &TV : &T;
    Argb fg = hot ? th->c.background : open ? th->c.accentLight : th->c.text;
    gfx_push_scale(r.x + r.w / 2, cy, f.scale);
    focus_glow(r, radius, &f);
    if (hot) gfx_rrect(r, radius, th->c.ink);
    else w_glass(r, radius, video);
    const char *value = cu_menu_value(P, kind);
    float vw = w1(value, &vs), room = r.w - 2 * SPACE(4) - SPACE(2) - ARROW;
    if (vw > room) vw = room > 1 ? room : 1;
    float x = r.x + (r.w - vw - SPACE(2) - ARROW) / 2;
    TextBox one = { vw, 1, TXT_LEFT };
    text_draw(value, &vs, &one, x, cy - text_line_height(&vs) / 2, fg);
    icon_draw(IC_chevron_down, x + vw + SPACE(2), cy - ARROW / 2, ARROW, fg);
    focus_ring(r, radius, &f);
    gfx_pop_scale();
}

void cu_head_draw(ClipsPage *P, const char *sub, int video)
{
    HItem h[MK__N];
    head_items(P, h);
    gfx_tag("clips_head");
    TextStyle t = text_style(FS_HEADLINE, FW_EXTRABOLD), cs = text_style(FS_TEXT, FW_REGULAR);
    float th = text_line_height(&t), ty = CU_HEAD_Y + (head_h() - th) / 2;
    text_draw(tr(S_clips_title_short), &t, NULL, CU_X0, ty, video ? WHITE : T.c.text);
    float sx = CU_X0 + title_w() + SPACE(3);
    if (sub && *sub && sx + w1(sub, &cs) + SPACE(4) <= h[0].x)       /* only where it fits before the menus */
        text_draw(sub, &cs, NULL, sx, ty + th - SPACE(1) - text_line_height(&cs), video ? 0xCCFFFFFFu : T.c.textMuted);
    for (int i = 0; i < MK__N; i++) menu_button(P, i, &h[i], video);
    gfx_tag(NULL);
}

void cu_head_enter(ClipsPage *P, float cx)
{
    HItem h[MK__N];
    head_items(P, h);
    float bd = 1e9f;
    for (int i = 0; i < MK__N; i++) {
        float d = fabsf(h[i].x + h[i].w / 2 - cx);
        if (d < bd) { bd = d; P->head = i; }
    }
    P->zone = Z_HEAD;
}

float cu_head_cx(const ClipsPage *P)
{
    HItem h[MK__N];
    head_items(P, h);
    return h[P->head].x + h[P->head].w / 2;
}

int cu_head_key(ClipsPage *P, const KeyEv *k)
{
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (k->code == K_LEFT && moving) {
        if (P->head > 0) P->head--;
        return 1;
    }
    if (k->code == K_RIGHT && moving) {
        if (P->head < MK__N - 1) P->head++;
        return 1;
    }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        HItem h[MK__N];
        head_items(P, h);
        cp_open_menu(P, P->head, h[P->head].x);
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
    /* the Card clips its content to the rounded shape: the gradient ends above the bottom corners, their band goes on
     * in its last colour (the band had the gradient's mean before, a line across every card) */
    float bh = radius < r.h * 0.4f ? radius : r.h * 0.4f, gh = r.h - bh;
    sh.s[0].pos = 0.55f * r.h / gh;
    sh.s[1].c = 0xB8000000u;
    gfx_shade(rectf(r.x, r.y, r.w, gh), &sh);
    gfx_rrect_corners(rectf(r.x, r.y + gh, r.w, bh), 0, 0, radius, radius, sh.s[1].c);
}

/* ClipPicture (ClipsCommon.kt L163-L194): picture, shade, rank badge top-left, "▶ views" and the length at the bottom,
 * in the size of home's card pills (cards.c) */
static void clip_picture(const ClipsPage *P, const Item *it, Rectf r, float radius, int rank)
{
    cu_picture_fade(it->thumb, r, radius, 0, P->gen, 1.0f, 0);
    cu_shade_bottom(r, radius);
    if (rank > 0) card_rank(rank, r.x + dp(6), r.y + dp(6), 0, 0);
    TextStyle vs = text_style(FS_LABEL, FW_BOLD);
    char dur[24], views[48] = "";
    clips_duration(it->duration_s, dur, sizeof dur);
    float lh = text_line_height(&vs), ph = lh + dp(2);                 /* padding 5 x 1 dp */
    float pw = w1(dur, &vs) + dp(10);
    float y = r.y + r.h - dp(6) - ph;
    if (it->views > 0) {
        char c[24];
        fmt_compact(it->views, c, sizeof c);
        /* U+FE0E: the plain triangle, not the emoji (skins with a monospace font fell back to it) */
        snprintf(views, sizeof views, "\xE2\x96\xB6\xEF\xB8\x8E %s", c);
        text_draw(views, &vs, NULL, r.x + dp(7), y + (ph - lh) / 2, WHITE);
    }
    float px = r.x + r.w - dp(7) - pw;
    gfx_rrect(rectf(px, y, pw, ph), rad(RAD_XS), 0x8C000000u);
    text_draw(dur, &vs, NULL, px + dp(5), y + dp(1), WHITE);
}

/* ClipTile (L217-L228): a tv Card 16:9, focus scale focusScale, frame and glow of the theme, no surface */
void cu_tile(const ClipsPage *P, FocusId id, const Item *it, Rectf r, int rank, int focused)
{
    float radius = rad(RAD_M);
    FocusLook f = focus_fx(id, FX_CARD, focused, 0);
    gfx_push_scale(r.x + r.w / 2, r.y + r.h / 2, f.scale);
    focus_glow(r, radius, &f);
    clip_picture(P, it, r, radius, rank);
    focus_ring(r, radius, &f);
    gfx_pop_scale();
}

/* ChannelLine (L205-L213): avatar circle, then "name  ·  game  ·  extra" in textMuted (or `color`), one line */
float cu_channel_line(const ClipsPage *P, const Item *it, float x, float y, float avatar_px, float sp, const char *extra,
                      float max_w, Argb color)
{
    TextStyle ts = text_style(sp, FW_REGULAR);
    float lh = text_line_height(&ts), h = lh > avatar_px ? lh : avatar_px;
    cu_picture(it->avatar, rectf(x, y + (h - avatar_px) / 2, avatar_px, avatar_px), 0, 1, P->gen, 1.0f);
    char line[400];
    clips_join(line, sizeof line, it->name[0] ? it->name : it->login, it->game, extra);
    float tw = max_w - avatar_px - dp(6);
    TextBox box = { tw > 1 ? tw : 1, 1, TXT_LEFT };
    text_draw(line, &ts, &box, x + avatar_px + dp(6), y + (h - lh) / 2, color);
    return h;
}

/* EmptyNote (L247-L256): only while shown is empty. A wide column shows the centred empty state with symbol, heading,
 * line and button (emptystate.h, H8) in the rest of the page below y; the TV view's narrow side
 * column keeps the one-sentence note. */
void cu_note(ClipsPage *P)
{
    if (P->n_shown > 0) return;
    NoteKind k = P->loading ? NOTE_LOADING : P->failed ? NOTE_ERROR : NOTE_EMPTY;
    const char *empty = tr(P->set.source == CSRC_FAVORITES ? S_clips_empty_favorites : S_clips_empty);
    int focused = P->zone == Z_RETRY && !P->menu_open, pressed = P->zone == Z_RETRY && P->pressed && keys_ok_down();
    const char *button = NULL;
    if (!P->loading && cp_no_sign_in(P)) {               /* signed out or expired: not an error of the network */
        k = NOTE_EMPTY;
        empty = tr(acc_login_dead() ? S_webos_signin_clips_expired : S_webos_signin_clips);
        button = tr(acc_login_dead() ? S_webos_signin_again : S_home_sign_in);
    }
    EmptyState e = { k, IC_home_clips, empty, NULL, button, 0 };
    float y = cu_body_y();
    w_empty_state(fid(P, 'r', 0), &e, rectf(CU_X0, y, CU_RIGHT - CU_X0, SCREEN_H - dp(60) - y), focused, pressed, NULL);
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
