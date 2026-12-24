/*
 * Clips layout CHARTS (P24; browse-13; Android ui/tv/clips/ClipsChartsScreen.kt; browse.md 4.6).
 * Solid background, the common header (cu_head_draw; the period chips of Android's left column are its first menu,
 *). Left column (338 dp): the ranked list (rows 48 dp, whole row focusable, ink when focused, no
 * scale). Right: the focused clip big (16:9, r 20 dp), title, channel line with the age, stats (views, length, place).
 */
#include "clips_page.h"

#include "app.h"
#include "fmt.h"
#include "gfx.h"
#include "preview.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LW 676.0f                     /* the list: 160 to 836 */
#define RX 884.0f
/* 1920 - 884 - 80 on the TV; a wider frame widens the picture as far as the frame's height keeps it whole */
#define RW SHRUG_MIN(CU_RIGHT - RX, 956.0f * SCREEN_H / 1080.0f)
#define ROW_H SPACE(12)
#define ROW_GAP SPACE(1)
#define LIST_PAD_T 8.0f
#define LIST_PAD_B 80.0f

static void charts_list_changed(ClipsPage *P)
{
    int vis = cp_visible(P);
    if (P->charts.idx >= vis) P->charts.idx = vis > 0 ? vis - 1 : 0;
    Scroller *v = &P->charts.vert;
    v->viewport = SCREEN_H - cu_body_y();
    v->content = LIST_PAD_T + (vis > 0 ? vis * ROW_H + (vis - 1) * ROW_GAP : 0) + LIST_PAD_B;
    if (P->zone == Z_BODY && vis == 0) P->zone = Z_HEAD;
}

static void charts_reset(ClipsPage *P) { memset(&P->charts, 0, sizeof P->charts); }

static void on_focus(ClipsPage *P)
{
    int i = P->charts.idx;
    if (i >= cp_visible(P)) return;
    snprintf(P->charts.hero, sizeof P->charts.hero, "%s", cp_shown(P, i)->id);
    scroller_focus(&P->charts.vert, LIST_PAD_T + i * (ROW_H + ROW_GAP), ROW_H, PIVOT_DEFAULT);
    float bottom = P->charts.vert.s.target + P->charts.vert.viewport;
    int last = (int)((bottom - LIST_PAD_T) / (ROW_H + ROW_GAP));
    if (last >= cp_visible(P)) last = cp_visible(P) - 1;
    cp_watch(P, last > i ? last : i);
}

static void charts_focus_first(ClipsPage *P)
{
    if (cp_visible(P) <= 0) return;
    P->zone = Z_BODY;
    P->charts.idx = 0;
    on_focus(P);
}

static int first_on_screen(const ClipsPage *P)
{
    int i = (int)((P->charts.vert.s.target - LIST_PAD_T) / (ROW_H + ROW_GAP) + 0.999f);
    return i < 0 ? 0 : i;
}

static int charts_key(ClipsPage *P, const KeyEv *k)
{
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    int vis = cp_visible(P);
    if (P->zone == Z_HEAD) {
        if (k->code == K_DOWN && moving) {
            if (vis > 0) {
                int i = P->charts.idx, f = first_on_screen(P);
                P->charts.idx = i >= f ? i : f < vis ? f : vis - 1;   /* the nearest row below */
                P->zone = Z_BODY;
                on_focus(P);
            } else if (P->failed && !P->loading) {
                P->zone = Z_RETRY;
            }
            return 1;
        }
        return cu_head_key(P, k);
    }
    if (P->zone == Z_RETRY) {
        if (k->code == K_UP && moving) cu_head_enter(P, 0);
        return 1;
    }
    if (P->zone != Z_BODY) return 0;
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        cp_play_shown_from(P, P->charts.idx, 0);                     /* shown.drop(i) */
        return 1;
    }
    if (!moving) return 0;
    if (k->code == K_DOWN) {
        if (P->charts.idx + 1 < vis) { P->charts.idx++; on_focus(P); }
        return 1;
    }
    if (k->code == K_UP) {
        if (P->charts.idx > 0) { P->charts.idx--; on_focus(P); }
        else cu_head_enter(P, CU_X0 + LW / 2);
        return 1;
    }
    if (k->code == K_RIGHT) {                                        /* nothing beside the list: the menus up right */
        cu_head_enter(P, CU_X0 + LW);
        return 1;
    }
    return 1;
}

static const Item *charts_focused_item(const ClipsPage *P)
{
    if (P->zone != Z_BODY || P->charts.idx >= cp_visible(P)) return NULL;
    return cp_shown(P, P->charts.idx);
}

/* the column of the places: as wide as the longest one ("360"), at least 26 dp */
static float place_w(const ClipsPage *P)
{
    char s[16];
    snprintf(s, sizeof s, "%d", P->n_shown);
    for (char *c = s; *c; c++) *c = '8';
    TextStyle rs = text_style(FS_SECTION, FW_EXTRABOLD);
    float w = ceilf(text_measure(s, &rs, NULL).w);
    return w > dp(26) ? w : dp(26);
}

/* ChartRow (L107-L136) */
static void chart_row(ClipsPage *P, int i, float y, int focused)
{
    const Item *it = cp_shown(P, i);
    Rectf r = rectf(CU_X0, y, LW, ROW_H);
    int layered;
    cu_dim_begin(rectf(r.x - 8, r.y - 8, r.w + 16, r.h + 16), it->dimmed, &layered);
    FocusLook f = focus_fx(fid(P, 'l', i), FX_LIST, focused, 0);
    focus_hit_rect(fid(P, 'l', i), r, focused);   /* no ring: pointer hits (#476) */
    if (focused) gfx_rrect(r, rad(RAD_S), T.c.ink);
    Argb text = focused ? T.c.background : T.c.text;
    Argb sub = focused ? argb_fade(T.c.background, 0.75f) : T.c.textMuted;
    float x = r.x + SPACE(2), cy = r.y + ROW_H / 2, pw = place_w(P);
    if (cp_ranked(P)) {
        char s[16];
        snprintf(s, sizeof s, "%d", i + 1);
        TextStyle rs = text_style(FS_SECTION, FW_EXTRABOLD);
        TextBox b = { pw, 1, TXT_RIGHT };
        text_draw(s, &rs, &b, x, cy - text_line_height(&rs) / 2, focused ? T.c.background : i < 3 ? T.c.accentLight : T.c.textMuted);
    }
    x += pw + SPACE(3);
    float tw = dp(56), th = tw * 9.0f / 16.0f;
    cu_picture(it->thumb, rectf(x, cy - th / 2, tw, th), rad(RAD_XS), 0, P->gen, 1.0f);
    x += tw + SPACE(3);
    TextStyle ds = text_style(FS_SUB, FW_SEMIBOLD);
    char dur[24];
    clips_duration(it->duration_s, dur, sizeof dur);
    float dw = ceilf(text_measure(dur, &ds, NULL).w);
    float colw = r.x + r.w - SPACE(3) - dw - SPACE(3) - x;
    TextStyle ts = text_style(FS_TEXT, FW_BOLD), ss = text_style(FS_SUB, FW_REGULAR);
    float lt = text_line_height(&ts), ls = text_line_height(&ss);
    float ty = cy - (lt + ls) / 2;
    TextBox one = { colw > 1 ? colw : 1, 1, TXT_LEFT };
    text_draw(it->title, &ts, &one, x, ty, text);
    char views[24] = "", line[200];
    if (it->views > 0) fmt_compact(it->views, views, sizeof views);
    clips_join(line, sizeof line, it->name[0] ? it->name : it->login, views, "");
    text_draw(line, &ss, &one, x, ty + lt, sub);
    text_draw(dur, &ds, NULL, r.x + r.w - SPACE(3) - dw, cy - text_line_height(&ds) / 2, sub);
    (void)f;
    cu_dim_end(it->dimmed, layered);
}

static void stat(const char *value, const char *label, float x, float y, float *w)
{
    TextStyle vs = text_style(FS_TITLE, FW_EXTRABOLD), ls = text_style(FS_NOTE, FW_REGULAR);
    text_draw(value, &vs, NULL, x, y, T.c.text);
    text_draw(label, &ls, NULL, x, y + text_line_height(&vs), T.c.textMuted);
    float a = ceilf(text_measure(value, &vs, NULL).w), b = ceilf(text_measure(label, &ls, NULL).w);
    *w = a > b ? a : b;
}

static void charts_draw(ClipsPage *P)
{
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), T.c.background);
    /* the list */
    float top = cu_body_y();
    cu_note(P);
    int vis = cp_visible(P);
    if (vis > 0) {
        float off = scroller_offset(&P->charts.vert);
        gfx_push_clip(rectf(0, top, 860, SCREEN_H - top));
        int first = (int)((off - LIST_PAD_T) / (ROW_H + ROW_GAP));
        if (first < 0) first = 0;
        for (int i = first; i < vis; i++) {
            float y = top + LIST_PAD_T + i * (ROW_H + ROW_GAP) - off;
            if (y > SCREEN_H) break;
            chart_row(P, i, y, P->zone == Z_BODY && !P->menu_open && i == P->charts.idx);
        }
        gfx_pop_clip();
    }

    /* the hero */
    const Item *hero = NULL;
    if (P->n_shown > 0) {
        hero = cp_shown(P, 0);
        for (int i = 0; P->charts.hero[0] && i < P->n_shown; i++)
            if (!strcmp(cp_shown(P, i)->id, P->charts.hero)) { hero = cp_shown(P, i); break; }
    }
    if (hero) {
        float y = top + LIST_PAD_T;                                   /* level with the first row */
        Rectf pic = rectf(RX, y, RW, floorf(RW * 9.0f / 16.0f + 0.5f));
        cu_video(P, hero, pic, rad(RAD_L));
        cu_shade_bottom(pic, preview_shown(P->gen) > 0 ? 0 : rad(RAD_L));   /* the video has square corners */
        y += pic.h + SPACE(3);
        y += cu_text(hero->title, FS_TITLE, FW_EXTRABOLD, RW, 2, RX, y, T.c.text, 1) + SPACE(3);
        char ago[64];
        cu_ago(hero, ago, sizeof ago);
        y += cu_channel_line(P, hero, RX, y, dp(20), FS_TEXT, ago, RW, T.c.textMuted) + SPACE(4);
        char v[32], d[24];
        if (hero->views > 0) fmt_int_nf(hero->views, v, sizeof v);
        else snprintf(v, sizeof v, "\xE2\x80\x93");
        clips_duration(hero->duration_s, d, sizeof d);
        float x = RX, w;
        stat(v, tr(S_clips_stat_views), x, y, &w);
        x += w + SPACE(7);
        stat(d, tr(S_clips_stat_length), x, y, &w);
        x += w + SPACE(7);
        int place = cp_rank_of(P, hero->id);
        if (cp_ranked(P) && place > 0) {
            char p[16];
            snprintf(p, sizeof p, "%d", place);
            stat(p, tr(S_clips_stat_place), x, y, &w);
        }
    }
    char count[64];
    cu_count(P, count, sizeof count);
    cu_head_draw(P, count, 0);
}

const ClipsLayoutOps clips_charts_ops = { charts_reset, charts_list_changed, charts_focus_first, charts_key,
                                          charts_focused_item, charts_draw };
