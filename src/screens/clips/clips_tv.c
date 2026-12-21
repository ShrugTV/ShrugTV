/*
 * Clips layout CLIP TV (P24; browse-14; Android ui/tv/clips/ClipTvScreen.kt; browse.md 4.7).
 * Black page, the hero clip over the whole screen (its muted video, pref_clips_live_preview: at the end the next clip comes on, or it repeats while the strip has the focus) under
 * two shades. Top: "CLIP TV", "%d clips · %d min", the menus with labels (period, channels, sort). Left: the stations
 * (all clips, up to 6 categories with 2 or more clips, short ones), focusing one selects it. Bottom: the hero's
 * channel line, title and hint, "UP NEXT" and the station's first 40 clips.
 */
#include "clips_page.h"

#include "app.h"
#include "gfx.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define X0 160.0f                     /* Android 40 dp; 160 px make room for home's icon rail */
#define RIGHT (SCREEN_W - 80.0f)      /* 1840 on the TV */
#define TOP 44.0f
#define SIDE_Y 148.0f
#define SIDE_W 380.0f
#define SIDE_LIST_H 336.0f
#define ST_H 80.0f
#define ST_GAP 6.0f
#define STRIP_W 248.0f
#define STRIP_GAP 20.0f
#define STRIP_MAX 40

static float strip_h(void) { return floorf(STRIP_W * 9.0f / 16.0f + 0.5f); }
static float strip_y(void) { return SCREEN_H - 36 - 8 - strip_h(); }

static const Station *station(const ClipsPage *P)
{
    for (int i = 0; i < P->tv.n_st; i++)
        if (!strcmp(P->tv.st[i].key, P->tv.station)) return &P->tv.st[i];
    return P->tv.n_st > 0 ? &P->tv.st[0] : NULL;
}

static int st_item(const ClipsPage *P, const Station *s, int i) { return P->tv.st_idx[s->off + i]; }

static int head_items(const ClipsPage *P, HItem *h)
{
    static const int kinds[3] = { MK_PERIOD, MK_SOURCE, MK_SORT };
    float w[3], total = 0;
    for (int i = 0; i < 3; i++) { w[i] = cu_menu_width(P, kinds[i], 1, 0); total += w[i] + (i ? dp(8) : 0); }
    float x = RIGHT - total;
    for (int i = 0; i < 3; i++) {
        h[i].type = H_MENU;
        h[i].idx = kinds[i];
        h[i].labelled = 1;
        h[i].x = x;
        h[i].y = TOP;
        h[i].w = w[i];
        h[i].h = CU_BTN_H;
        x += w[i] + dp(8);
    }
    return 3;
}

static int add_station(ClipsPage *P, const char *key, const char *name)
{
    if (P->tv.n_st >= CLIPS_MAX_STATIONS) return -1;
    Station *s = &P->tv.st[P->tv.n_st];
    snprintf(s->key, sizeof s->key, "%s", key);
    s->name = name;
    s->n = 0;
    s->off = P->tv.n_st > 0 ? P->tv.st[P->tv.n_st - 1].off + P->tv.st[P->tv.n_st - 1].n : 0;
    return P->tv.n_st++;
}

static void push_idx(ClipsPage *P, int v)
{
    Station *s = &P->tv.st[P->tv.n_st - 1];
    int at = s->off + s->n;
    if (at >= P->tv.st_cap) {
        int nc = P->tv.st_cap ? P->tv.st_cap * 2 : 256;
        while (nc <= at) nc *= 2;
        int *ni = realloc(P->tv.st_idx, sizeof *ni * (size_t)nc);
        if (!ni) return;
        P->tv.st_idx = ni;
        P->tv.st_cap = nc;
    }
    P->tv.st_idx[at] = v;
    s->n++;
}

static void tv_list_changed(ClipsPage *P)
{
    P->tv.n_st = 0;
    add_station(P, "all", tr(S_clips_tv_all));
    for (int i = 0; i < P->n_shown; i++) push_idx(P, i);
    for (int c = 0; c < P->n_cats && c < 6; c++) {
        int k = add_station(P, P->cats[c].id, P->cats[c].name);
        for (int i = 0; i < P->n_shown; i++)
            if (!strcmp(cp_shown(P, i)->game_id, P->cats[c].id)) push_idx(P, i);
        if (k >= 0 && P->tv.st[k].n < 2) P->tv.n_st--;              /* only with 2 or more clips */
    }
    int k = add_station(P, "short", tr(S_clips_row_short));
    for (int i = 0; i < P->n_shown; i++) {
        int d = cp_shown(P, i)->duration_s;
        if (d >= 1 && d <= 20) push_idx(P, i);
    }
    if (k >= 0 && P->tv.st[k].n < 2) P->tv.n_st--;
    if (P->tv.focus_st >= P->tv.n_st) P->tv.focus_st = P->tv.n_st - 1;
    const Station *s = station(P);
    int n = s ? (s->n < STRIP_MAX ? s->n : STRIP_MAX) : 0;
    if (P->tv.strip >= n) P->tv.strip = n > 0 ? n - 1 : 0;
    P->tv.side.viewport = SIDE_LIST_H;
    P->tv.side.content = P->tv.n_st * ST_H + (P->tv.n_st - 1) * ST_GAP;
    P->tv.strip_sc.viewport = SCREEN_W;
    P->tv.strip_sc.content = X0 + n * STRIP_W + (n > 0 ? (n - 1) * STRIP_GAP : 0) + X0;
    if (P->zone == Z_BODY && n == 0) P->zone = Z_SIDE;
}

static void tv_reset(ClipsPage *P)
{
    int *keep = P->tv.st_idx, cap = P->tv.st_cap;
    memset(&P->tv, 0, sizeof P->tv);
    P->tv.st_idx = keep;
    P->tv.st_cap = cap;
    snprintf(P->tv.station, sizeof P->tv.station, "all");             /* always starts on station "all" */
}

static void focus_station(ClipsPage *P, int i)
{
    if (i < 0 || i >= P->tv.n_st) return;
    P->zone = Z_SIDE;
    P->tv.focus_st = i;
    if (strcmp(P->tv.station, P->tv.st[i].key)) P->tv.on_air[0] = 0;   /* remember(station.key): a new station */
    snprintf(P->tv.station, sizeof P->tv.station, "%s", P->tv.st[i].key);
    P->tv.focus_clip[0] = 0;
    scroller_focus(&P->tv.side, i * (ST_H + ST_GAP), ST_H, PIVOT_DEFAULT);
    tv_list_changed(P);
}

static void focus_strip(ClipsPage *P, int i)
{
    const Station *s = station(P);
    int n = s ? (s->n < STRIP_MAX ? s->n : STRIP_MAX) : 0;
    if (i < 0 || i >= n) return;
    P->zone = Z_BODY;
    P->tv.strip = i;
    snprintf(P->tv.focus_clip, sizeof P->tv.focus_clip, "%s", cp_shown(P, st_item(P, s, i))->id);
    scroller_focus(&P->tv.strip_sc, X0 + i * (STRIP_W + STRIP_GAP), STRIP_W, PIVOT_DEFAULT);
    if (!strcmp(s->key, "all")) {                                    /* Watch only on station "all" */
        float right = P->tv.strip_sc.s.target + SCREEN_W;
        int last = (int)((right - X0) / (STRIP_W + STRIP_GAP));
        if (last >= n) last = n - 1;
        cp_watch(P, last > i ? last : i);
    }
}

static void tv_focus_first(ClipsPage *P)
{
    if (P->tv.n_st > 0) focus_station(P, 0);
}

static int tv_key(ClipsPage *P, const KeyEv *k)
{
    HItem h[HEAD_MAX];
    int nh = head_items(P, h);
    int moving = k->act == KA_DOWN || k->act == KA_REPEAT;
    int ok = (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK;
    const Station *s = station(P);
    int n = s ? (s->n < STRIP_MAX ? s->n : STRIP_MAX) : 0;
    if (P->zone == Z_HEAD) {
        if (k->code == K_DOWN && moving) {
            if (P->n_shown > 0) {
                int cur = 0;                                          /* the chosen station */
                for (int i = 0; s && i < P->tv.n_st; i++) if (&P->tv.st[i] == s) cur = i;
                focus_station(P, cur);
            } else if (P->failed && !P->loading) {
                P->zone = Z_RETRY;
            }
            return 1;
        }
        return cu_head_key(P, h, nh, k);
    }
    if (P->zone == Z_RETRY) {
        if (k->code == K_UP && moving && nh > 0) cu_head_focus(P, &h[0]);
        return 1;
    }
    if (P->zone == Z_SIDE) {
        if (ok) {                                                     /* the station from its first clip */
            if (s && s->n > 0) {
                const Item **q = malloc(sizeof *q * (size_t)s->n);
                if (q) {
                    for (int i = 0; i < s->n; i++) q[i] = cp_shown(P, st_item(P, s, i));
                    cp_play(P, q[0], q, s->n);
                    free(q);
                }
            }
            return 1;
        }
        if (!moving) return 0;
        if (k->code == K_UP) {
            if (P->tv.focus_st > 0) focus_station(P, P->tv.focus_st - 1);
            else if (nh > 0) cu_head_focus(P, &h[0]);
        } else if (k->code == K_DOWN) {
            if (P->tv.focus_st + 1 < P->tv.n_st) focus_station(P, P->tv.focus_st + 1);
            else if (n > 0) {                                         /* the strip: its first clip on screen */
                int f = (int)(P->tv.strip_sc.s.target / (STRIP_W + STRIP_GAP) + 0.999f);
                focus_strip(P, f < n ? f : n - 1);
            }
        }
        return 1;
    }
    if (P->zone != Z_BODY) return 0;
    if (ok) {                                                         /* from here, queue = the rest of the station */
        int from = P->tv.strip, m = s->n - from;
        const Item **q = malloc(sizeof *q * (size_t)(m > 0 ? m : 1));
        if (q) {
            for (int i = 0; i < m; i++) q[i] = cp_shown(P, st_item(P, s, from + i));
            cp_play(P, q[0], q, m);
            free(q);
        }
        return 1;
    }
    if (!moving) return 0;
    if (k->code == K_LEFT && P->tv.strip > 0) focus_strip(P, P->tv.strip - 1);
    else if (k->code == K_RIGHT && P->tv.strip + 1 < n) focus_strip(P, P->tv.strip + 1);
    else if (k->code == K_UP) {
        /* back to the chosen station (its list is the nearest focusable above) */
        int cur = 0;
        for (int i = 0; i < P->tv.n_st; i++) if (&P->tv.st[i] == s) cur = i;
        P->zone = Z_SIDE;
        P->tv.focus_st = cur;
        P->tv.focus_clip[0] = 0;
    }
    return 1;
}

static const Item *tv_focused_item(const ClipsPage *P)
{
    if (P->zone != Z_BODY) return NULL;
    const Station *s = station(P);
    if (!s || P->tv.strip >= s->n) return NULL;
    return cp_shown(P, st_item(P, s, P->tv.strip));
}

static const Item *hero_of(const ClipsPage *P, const Station *s)
{
    if (!s || s->n == 0) return NULL;
    for (int pass = 0; pass < 2; pass++) {
        const char *want = pass == 0 ? P->tv.focus_clip : P->tv.on_air;
        if (!want[0]) continue;
        for (int i = 0; i < s->n; i++)
            if (!strcmp(cp_shown(P, st_item(P, s, i))->id, want)) return cp_shown(P, st_item(P, s, i));
    }
    return cp_shown(P, st_item(P, s, 0));
}

/* the hero's video ended and the strip has no focus: the station plays on */
void clips_tv_next(ClipsPage *P)
{
    const Station *s = station(P);
    const Item *hero = hero_of(P, s);
    if (!hero) return;
    int at = 0;
    while (at < s->n && strcmp(cp_shown(P, st_item(P, s, at))->id, hero->id)) at++;
    snprintf(P->tv.on_air, sizeof P->tv.on_air, "%s", cp_shown(P, st_item(P, s, (at + 1) % s->n))->id);
}

static void draw_station(ClipsPage *P, int i, float y)
{
    const Station *st = &P->tv.st[i];
    const Station *cur = station(P);
    int chosen = st == cur, focused = P->zone == Z_SIDE && !P->menu_open && P->tv.focus_st == i;
    Rectf r = rectf(X0, y, SIDE_W, ST_H);
    FocusLook f = focus_fx(fid(P, 't', i), FX_LIB_BUTTON, focused, 0);
    focus_hit_rect(fid(P, 't', i), r, focused);   /* no ring: pointer hits (#476) */
    gfx_push_scale(r.x + r.w / 2, r.y + r.h / 2, f.scale);
    /* chosen but not focused: accent text and a slim accent bar at the start, no light fill (buttons B,
     * H13); focused: the white fill */
    if (focused) gfx_rrect(r, rad(10), 0xFFFFFFFFu);
    else if (chosen) gfx_rrect(rectf(r.x, r.y + dp(9), dp(3), r.h - dp(18)), dp(1.5f), T.c.accentLight);
    Argb fg = focused ? 0xFF000000u : chosen ? T.c.accentLight : 0xFFFFFFFFu;
    char num[8], cnt[16];
    snprintf(num, sizeof num, "%02d", i + 1);
    snprintf(cnt, sizeof cnt, "%d", st->n);
    TextStyle ns = cu_btn_style(10, FW_BOLD), ms = cu_btn_style(12, chosen ? FW_BOLD : FW_REGULAR),
              cs = cu_btn_style(9, FW_REGULAR);
    float cy = r.y + r.h / 2, x = r.x + dp(10);
    text_draw(num, &ns, NULL, x, cy - text_line_height(&ns) / 2, fg);
    x += dp(18) + dp(8);
    float cw = ceilf(text_measure(cnt, &cs, NULL).w);
    float nw = r.x + r.w - dp(10) - cw - dp(8) - x;
    TextBox one = { nw > 1 ? nw : 1, 1, TXT_LEFT };
    text_draw(st->name, &ms, &one, x, cy - text_line_height(&ms) / 2, fg);
    text_draw(cnt, &cs, NULL, r.x + r.w - dp(10) - cw, cy - text_line_height(&cs) / 2, fg);
    gfx_pop_scale();
}

static void tv_draw(ClipsPage *P)
{
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xFF000000u);
    const Station *s = station(P);
    const Item *hero = hero_of(P, s);
    if (hero) cu_video(P, hero, rectf(0, 0, SCREEN_W, SCREEN_H), 0);
    Shade vs, hs;
    memset(&vs, 0, sizeof vs);
    memset(&hs, 0, sizeof hs);
    vs.to = 1;
    vs.n = 4;
    vs.s[0].pos = 0;
    vs.s[0].c = 0x99000000u;
    vs.s[1].pos = 0.25f;
    vs.s[1].c = 0;
    vs.s[2].pos = 0.45f;
    vs.s[2].c = 0;
    vs.s[3].pos = 1;
    vs.s[3].c = 0xEB000000u;
    hs.horizontal = 1;
    hs.to = 1;
    hs.n = 2;
    hs.s[0].pos = 0;
    hs.s[0].c = 0xE0000000u;
    hs.s[1].pos = 0.3f;
    hs.s[1].c = 0;
    /* only where the shades are not transparent (top 25 %, bottom 55 %, left 30 %): the same picture, less fill */
    Rectf all = rectf(0, 0, SCREEN_W, SCREEN_H);
    gfx_push_clip(rectf(0, 0, SCREEN_W, SCREEN_H * 0.25f));
    gfx_shade(all, &vs);
    gfx_pop_clip();
    gfx_push_clip(rectf(0, SCREEN_H * 0.45f, SCREEN_W, SCREEN_H * 0.55f));
    gfx_shade(all, &vs);
    gfx_pop_clip();
    gfx_push_clip(rectf(0, 0, SCREEN_W * 0.3f, SCREEN_H));
    gfx_shade(all, &hs);
    gfx_pop_clip();

    /* top row */
    HItem h[HEAD_MAX];
    int nh = head_items(P, h);
    {   /* the title block of every layout (cu_title_draw, H12): the layout's name and length */
        char len[96] = "";
        if (s && s->n > 0) {
            long secs = 0;
            for (int i = 0; i < s->n; i++) secs += cp_shown(P, st_item(P, s, i))->duration_s;
            TRF(len, sizeof len, S_clips_tv_length, TA_D(s->n), TA_D((secs + 59) / 60));
        }
        const char *name = tr_arr(A_display_clips_layout, CL_TV);
        float room = (nh > 0 ? h[0].x : RIGHT) - dp(16) - X0;
        if (len[0] && cu_title_width(name ? name : "Clip TV", len) > room) len[0] = 0;
        cu_title_draw(name ? name : "Clip TV", len, X0, TOP, CU_BTN_H, 1);
    }

    /* the stations */
    TextStyle hs2 = text_style(9, FW_BOLD);
    char up[64];
    cu_upper(tr(S_clips_tv_channels), up, sizeof up);
    text_draw(up, &hs2, NULL, X0 + dp(10), SIDE_Y, 0xB3FFFFFFu);
    float y = SIDE_Y + text_line_height(&hs2) + dp(4) + dp(3);
    float nh2 = cu_note(P, X0 + dp(10), y, SIDE_W - dp(10));
    if (nh2 > 0) y += nh2 + dp(3);
    if (P->tv.n_st > 0 && P->n_shown > 0) {
        float off = scroller_offset(&P->tv.side);
        gfx_push_clip(rectf(0, y, X0 + SIDE_W + 40, SIDE_LIST_H));
        for (int i = 0; i < P->tv.n_st; i++) {
            float sy = y + i * (ST_H + ST_GAP) - off;
            if (sy > y + SIDE_LIST_H || sy + ST_H < y) continue;
            if (P->zone == Z_SIDE && P->tv.focus_st == i) continue;
            draw_station(P, i, sy);
        }
        if (P->zone == Z_SIDE && P->tv.focus_st < P->tv.n_st)
            draw_station(P, P->tv.focus_st, y + P->tv.focus_st * (ST_H + ST_GAP) - off);
        gfx_pop_clip();
    }

    /* bottom block: hero info, "UP NEXT", the strip */
    float sy = strip_y();
    TextStyle nx = text_style(9, FW_BOLD);
    float next_y = sy - dp(4) - dp(10) - text_line_height(&nx);
    cu_upper(tr(S_clips_tv_next), up, sizeof up);
    text_draw(up, &nx, NULL, X0, next_y, 0xCCFFFFFFu);
    if (hero) {
        TextStyle hint = text_style(9, FW_REGULAR);
        float hh = text_line_height(&hint);
        float th = cu_text(hero->title, 24, FW_EXTRABOLD, 28, dp(620), 2, 0, 0, 0, 0);
        TextStyle ls = text_style(11, FW_REGULAR);
        float lh = text_line_height(&ls) > dp(20) ? text_line_height(&ls) : dp(20);
        float by = next_y - dp(10) - (lh + dp(6) + th + dp(6) + hh);
        char views[64], ago[64], extra[160];
        cu_views(hero, views, sizeof views);
        cu_ago(hero, ago, sizeof ago);
        clips_join(extra, sizeof extra, views, ago, "");
        cu_channel_line(P, hero, X0, by, dp(20), 11, extra, RIGHT - X0, T.c.textMuted);
        cu_text(hero->title, 24, FW_EXTRABOLD, 28, dp(620), 2, X0, by + lh + dp(6), 0xFFFFFFFFu, 1);
        text_draw(tr(S_clips_tv_hint), &hint, NULL, X0, by + lh + dp(6) + th + dp(6), 0xB3FFFFFFu);
    }
    int n = s ? (s->n < STRIP_MAX ? s->n : STRIP_MAX) : 0;
    float off = scroller_offset(&P->tv.strip_sc);
    int f = P->zone == Z_BODY && !P->menu_open ? P->tv.strip : -1;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            if ((pass == 0) == (i == f)) continue;                    /* the focused tile last */
            float tx = X0 + i * (STRIP_W + STRIP_GAP) - off;
            if (tx > SCREEN_W || tx + STRIP_W < 0) continue;
            const Item *it = cp_shown(P, st_item(P, s, i));
            int layered;
            cu_dim_begin(rectf(tx - 24, sy - 24, STRIP_W + 48, strip_h() + 48), it->dimmed, &layered);
            cu_tile(P, fid(P, 'v', i), it, rectf(tx, sy, STRIP_W, strip_h()), rad(10), 0, 0, 1, i == f);
            cu_dim_end(it->dimmed, layered);
        }
    }
    cu_head_draw(P, h, nh);
}

const ClipsLayoutOps clips_tv_ops = { tv_reset, tv_list_changed, tv_focus_first, tv_key, tv_focused_item, tv_draw };
