/*
 * Drawing of the VOD and clip mode (P27; player_vod.md 3.1.1-3.6): the timeline row of the control bar
 * (VodProgressBar), the centre column with the seek HUD and the status card (PlayerSeekHud, PlayerStatusCard; looks
 * as the live card since), the speed menu (the shared menu_draw), the chapters overlay (PlayerChaptersOverlay) and the clip title plate
 * (PlayerClipTitle); the seek preview (pv_preview.c) is placed here. Nothing here changes state or rasterises: text
 * and shapes come from their caches.
 */
#include "accent.h"
#include "pv_int.h"

#include "app.h"
#include "clock.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "focus.h"
#include "img.h"
#include "media.h"
#include "menu.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* ---- timeline (3.1.1) ---- */

static TextStyle time_style(void) { return text_style(12, FW_SEMIBOLD); }

float pv_timeline_height(void)
{
    TextStyle ts = time_style();
    return text_line_height(&ts) + dp(6) + dp(20);
}

/* the remaining time at the current speed and the clock time the recording ends, "-42:10 · ends at 23:15"
 *; 0 = none (a clip, an unknown length) */
int pv_left_text(long pos, long dur, char *out, size_t n)
{
    long left = pv.clip ? -1 : vod_left_ms(pos, dur, pv.rate);
    if (left < 0) return 0;
    char l[24], at[24];
    vod_format_time(left, l, sizeof l);
    struct tm tm;
    local_time(wall_ms() + left, &tm);
    vod_clock_hm(tm.tm_hour, tm.tm_min, pref_str(PREF_pref_clock_time_format), at, sizeof at);
    TRF(out, n, S_webos_vod_left_ends, TA_S(l), TA_S(at));
    return 1;
}

/* a piece of the bar with round outer ends: l / r = this piece starts / ends the bar */
static void bar_piece(float x0, float x1, float y, float th, int l, int r, Argb c)
{
    if (x1 - x0 <= 0.5f) return;
    float rr = th / 2;
    if (rr > (x1 - x0) / 2) rr = (x1 - x0) / 2;
    if (!l && !r) { gfx_fill(rectf(x0, y, x1 - x0, th), c); return; }
    gfx_rrect_corners(rectf(x0, y, x1 - x0, th), l ? rr : 0, r ? rr : 0, r ? rr : 0, l ? rr : 0, c);
}

void pv_timeline_draw(Rectf area, int focused)
{
    long pos = pv.tl_pos, dur = pv.tl_dur;
    if (dur <= 0) return;
    TextStyle ts = time_style(), cs = text_style(12, FW_REGULAR);
    float lh = text_line_height(&ts);
    char p[24], d[24];
    vod_format_time(pos, p, sizeof p);
    vod_format_time(dur, d, sizeof d);
    TextMetrics mp = text_draw(p, &ts, NULL, area.x, area.y, TV.c.text);
    TextMetrics md = text_measure(d, &ts, NULL);
    text_draw(d, &ts, NULL, area.x + area.w - md.w, area.y, TV.c.textMuted);
    float right = area.x + area.w - md.w;          /* left edge of the texts at the right end */
    char info[96];
    if (pv_left_text(pos, dur, info, sizeof info)) {
        /* a recording: "-42:10 · ends at 23:15" left of the length */
        TextMetrics mi = text_measure(info, &cs, NULL);
        right -= dp(24) + mi.w;
        text_draw(info, &cs, NULL, right, area.y, TV.c.textMedium);
    }
    int ci = pv.nch ? chapter_index_at(pv.ch, pv.nch, pos) : -1;
    if (ci >= 0) {
        /* the current chapter's name, centred in the room between the times with 16 dp on each side */
        float l = area.x + mp.w + dp(16), r = right - dp(16);
        if (r > l) {
            TextBox b = { r - l, 1, TXT_CENTER };
            text_draw(pv.ch[ci].name, &cs, &b, l, area.y, focused ? TV.c.text : TV.c.textMedium);
        }
    }
    /* the bar: 6 px, 10 px with focus, round outer ends */
    float cy = area.y + lh + dp(6) + dp(10), w = area.w;
    float th = focused ? 10.0f : 6.0f, ty = cy - th / 2;
    float prog = (float)pos / (float)dur;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    float played = w * prog;
    if (!pv.nch) {
        bar_piece(area.x, area.x + w, ty, th, 1, 1, glass(0.2f));
        bar_piece(area.x, area.x + played, ty, th, 1, played >= w - 0.5f, accent_for(pv.cur.login, TV.c.accent));
    } else {
        for (int i = 0; i < pv.nch; i++) {
            float x0 = w * (float)pv.ch[i].pos_ms / (float)dur;
            float x1 = w * (float)chapter_end_ms(pv.ch, pv.nch, i, dur) / (float)dur;
            int first = i == 0, last = i == pv.nch - 1 || x1 >= w;
            float s = x0 + (!first ? dp(1) : 0), e = x1 - (!last ? dp(1) : 0);
            /* chapters reaching past the player's duration (a recording still growing, a duration the pipeline
             * reports short) stay inside the track instead of running to the screen edge */
            if (e > w) e = w;
            if (e <= s) continue;
            Argb c = chapter_color(pv.ch[i].name);
            bar_piece(area.x + s, area.x + e, ty, th, first, last, argb_fade(c, 0.3f));
            float pe = played < e ? played : e;
            if (pe > s) bar_piece(area.x + s, area.x + pe, ty, th, first, last && pe >= e - 0.5f, c);
            if (last) break;
        }
    }
    /* the playhead: white, larger with focus, a soft shadow instead of a ring (the app's focus look) */
    float r = focused ? dp(8) : dp(5);
    float hx = played < r ? r : played > w - r ? w - r : played;
    if (focused) gfx_glow(rectf(area.x + hx - r, cy - r + dp(1), 2 * r, 2 * r), r, dp(6), 0x80000000);
    gfx_circle(area.x + hx, cy, r, 0xFFFFFFFF);
    /* the seek preview above the playhead, kept inside the row's width */
    float pw, ph;
    if (pv_preview_size(&pw, &ph)) {
        float px = area.x + hx - pw / 2;
        if (px < area.x) px = area.x;
        if (px + pw > area.x + area.w) px = area.x + area.w - pw;
        pv_preview_draw(px, area.y - dp(12) - ph, pos);
    }
}

/* ---- centre column: seek HUD and status card (3.2, 3.3) ---- */

enum { ICON_ERROR, ICON_ENDED, ICON_NEXT };

/* the card's 64 px symbol from cached circle and line primitives, as the live card (pl_cards.c card_icon) */
static void card_icon(float cx, float cy, int kind)
{
    float r = 32;
    gfx_circle(cx, cy, r, kind == ICON_ERROR ? argb_fade(T.c.live, 0.9f) : 0x33FFFFFF);
    gfx_circle_stroke(cx, cy, r, dp(1.5f), kind == ICON_ERROR ? 0x40FFFFFF : 0x80FFFFFF);
    if (kind == ICON_ERROR) {
        gfx_line(cx, cy - 14, cx, cy + 3, 6, 1, 0xFFFFFFFF);
        gfx_circle(cx, cy + 13, 3.5f, 0xFFFFFFFF);
    } else if (kind == ICON_NEXT) {
        SDL_FPoint t[3] = { { cx - 8, cy - 12 }, { cx + 13, cy }, { cx - 8, cy + 12 } };
        gfx_poly(t, 3, 0xFFFFFFFF);
    } else {
        gfx_rrect(rectf(cx - 10, cy - 10, 20, 20), 4, 0xFFFFFFFF);
    }
}

/* the card's pills, the shared glass button: the first is what OK does, the second what Back does; the focused one is
 * white, Left/Right move it and OK fires it, Back keeps its key */
static void pill_spec(ButtonSpec *b, const char *label)
{
    memset(b, 0, sizeof *b);
    b->label = label;
    b->icon = IC_NONE;
    b->kind = BTN_GLASS;
    b->sp = 14;
    b->bold = 1;
    b->pad_h_dp = 18;
    b->pad_v_dp = 8;
    b->min_h_dp = 36;
}

/* under the bar (vod_ext draw): the status card dims the picture to 30 %, as the live card (pl_cards_draw) */
void pv_card_dim(void)
{
    if (pv_card_shown()) gfx_fill(player_video_rect(), 0xB3000000);
}

static void centre_column(Rectf va)
{
    float hud_a = tween_value(&pv.hud_fade);
    int card = pv_card_shown();
    /* 18 sp semibold: the resume note ("Resumed at ... · OK: from the beginning") no longer outweighs the card's title
     * (18 sp bold) */
    TextStyle hs = text_style(18, FW_SEMIBOLD);
    int hud = hud_a > 0.001f && pv.hud[0];
    float pw = 0, ph = 0;
    int bar_tl = player_bar_open() && pv.tl_dur > 0;
    /* the seek preview: above the playhead while the bar is open, where it stands in place of
     * the HUD box (it names the target too and would cover the box); above the HUD while the bar is closed */
    int prev = hud && pv_preview_size(&pw, &ph);
    if (prev && bar_tl) hud = prev = 0;
    /* bar closed: the preview stands at the target on a thin seek line, the jump under it */
    if (prev && pv_preview_seekline(va)) hud = prev = 0;
    TextMetrics mh = hud ? text_measure(pv.hud, &hs, NULL) : (TextMetrics){ 0 };
    float hud_w = mh.w + dp(48), hud_h = mh.h + dp(24);
    /* the status card as the live one: the dimmed picture, a 64 px symbol, the title, the
     * cause, the next recording and one or two pills */
    char title[160] = "", next[400] = "", cause[200] = "", act[96] = "";
    const char *game = "";
    TextStyle ts = text_style(18, FW_BOLD), cs = text_style(13, FW_REGULAR), ns = text_style(16, FW_SEMIBOLD),
              gs = text_style(13, FW_REGULAR);
    float tw = va.w - dp(96) < dp(320) ? va.w - dp(96) : dp(320);
    float nw = va.w - dp(96) < dp(480) ? va.w - dp(96) : dp(480);   /* a recording's title is longer than a channel */
    TextBox cb = { tw, 3, TXT_CENTER }, nb = { nw, 2, TXT_CENTER };
    TextMetrics mt = { 0 }, mn = { 0 }, mg = { 0 }, mc = { 0 };
    ButtonSpec b[2];
    int np = 0, icon = ICON_ERROR;
    float card_h = 0, bh = 0, bw = 0;
    int sugg = card && pv.sugg_state == 2 && pv.status == PVS_ENDED;
    if (card) {
        snprintf(title, sizeof title, "%s", tr(pv.status == PVS_ERROR ? S_player_playback_error : S_player_vod_ended));
        icon = pv.status == PVS_ERROR ? ICON_ERROR : ICON_ENDED;
        int cause_id = pv_cause_text();      /* why it failed */
        if (cause_id >= 0) snprintf(cause, sizeof cause, "%s", tr(cause_id));
        if (sugg) {
            /* a recording is named by its title, else its channel */
            const char *nm = pv.sugg.title[0] ? pv.sugg.title : pv.sugg.name[0] ? pv.sugg.name : pv.sugg.login;
            int left = PV_COUNTDOWN_S - (int)((app_now() - pv.sugg_at) / 1000);
            if (left < 1) left = 1;
            TRF(next, sizeof next, S_player_next_channel, TA_S(nm), TA_D(left));
            game = pv.sugg.game;
            icon = ICON_NEXT;
            pill_spec(&b[np++], tr(S_webos_card_switch));
            pill_spec(&b[np++], tr(S_webos_card_stay));
        } else {
            if (pv_card_action_label(act, sizeof act)) pill_spec(&b[np++], act);
            pill_spec(&b[np++], tr(S_webos_card_leave));
        }
        TextStyle ps = text_style(14, FW_BOLD);
        bh = text_line_height(&ps) + 2 * dp(8);
        if (bh < dp(36)) bh = dp(36);
        for (int i = 0; i < np; i++) bw += w_button_width(&b[i]) + (i ? dp(12) : 0);
        mt = text_measure(title, &ts, NULL);
        if (cause[0]) mc = text_measure(cause, &cs, &cb);
        if (next[0]) mn = text_measure(next, &ns, &nb);
        if (game[0]) mg = text_measure(game, &gs, NULL);
        card_h = 64 + dp(12) + mt.h + (cause[0] ? dp(4) + mc.h : 0) + (next[0] ? dp(10) + mn.h : 0) +
                 (game[0] ? mg.h : 0) + dp(20) + bh;
    }
    if (!hud && !card) return;
    float total = (prev ? ph + dp(12) : 0) + (hud ? hud_h : 0) + card_h + (hud && card ? dp(16) : 0);
    float y = va.y + (va.h - total) / 2, cx = va.x + va.w / 2;
    if (prev) {
        pv_preview_draw(cx - pw / 2, y, pv.seek_target);
        y += ph + dp(12);
    }
    if (hud) {
        gfx_push_alpha(hud_a);
        Rectf r = rectf(cx - hud_w / 2, y, hud_w, hud_h);
        gfx_rrect(r, rad(12), 0xCC000000);
        gfx_rrect_stroke(r, rad(12), dp(1), glass(0.2f));
        text_draw(pv.hud, &hs, NULL, r.x + dp(24), r.y + dp(12), 0xFFFFFFFF);
        gfx_pop_alpha();
        y += hud_h + dp(16);
    }
    if (!card) return;
    gfx_tag("pv_status_card");
    card_icon(cx, y + 32, icon);
    y += 64 + dp(12);
    text_draw(title, &ts, NULL, cx - mt.w / 2, y, 0xFFFFFFFF);
    y += mt.h;
    if (cause[0]) {
        y += dp(4);
        text_draw(cause, &cs, &cb, cx - cb.max_w / 2, y, argb_fade(0xFFFFFFFF, 0.8f));
        y += mc.h;
    }
    if (next[0]) {
        y += dp(10);
        text_draw(next, &ns, &nb, cx - nb.max_w / 2, y, 0xFFFFFFFF);
        y += mn.h;
    }
    if (game[0]) { text_draw(game, &gs, NULL, cx - mg.w / 2, y, argb_fade(0xFFFFFFFF, 0.7f)); y += mg.h; }
    y += dp(20);
    /* with the bar or a menu open the keys are theirs: no pill looks focused */
    int keys = !player_bar_open() && pv.ov == PVO_NONE;
    int sel = pv_card_pills() == np ? pv.card_sel : 0;
    float x = cx - bw / 2;
    for (int i = 0; i < np; i++) {
        /* the hit rect: hover lights the pill, a click steers the focus there (Left/Right) and presses OK
         *; with the bar or a menu open there is none, the keys are theirs */
        FocusId id = fid(&pv.sugg_state, 0, i);
        float w = w_button_width(&b[i]);
        if (keys) focus_hit_rect(id, rectf(x, y, w, bh), sel == i);
        w_button(id, &b[i], x, y, keys && sel == i, 0);
        x += w + dp(12);
    }
    gfx_tag(NULL);
}

/* ---- speed menu (3.4) ---- */

/* the speed menu: the shared glass menu (menu_draw) as the quality menu, at the same anchor (pl_over.c
 * pl_quality_draw): the video's right edge less the bar's 48 dp, above the bar, never over the info corner */
static void speed_draw(float a)
{
    Menu *m = &pv.speed;
    Rectf va = player_video_rect();
    float bottom = SCREEN_H - dp(120), top = dp(116), right = va.x + va.w - dp(48);
    if (pv.speed_h <= 0) {
        gfx_push_clip(rectf(0, 0, 0, 0));
        pv.speed_h = menu_draw(m, 0, 0, bottom - top);
        gfx_pop_clip();
    }
    gfx_push_alpha(a);
    gfx_tag("speed");
    menu_draw(m, right - dp(m->w_dp > 0 ? m->w_dp : 260), bottom - pv.speed_h, bottom - top);
    gfx_tag(NULL);
    gfx_pop_alpha();
}

/* ---- chapters overlay (3.5) ---- */

#define CARD_W dp(116)
#define CARD_IMG_H (CARD_W * 342.0f / 245.0f)
#define CARD_GAP dp(16)

float pv_chapters_strip_x(int i)
{
    return PV_CH_EDGE + (float)i * (CARD_W + CARD_GAP) - pv.ch_scroll;
}

static void chapters_draw(Rectf va, float a)
{
    int nch;
    const VodChapter *ch = pv_chapter_list(&nch);
    float slide = (1.0f - a) * SCREEN_H / 2;
    gfx_push_alpha(a);
    gfx_push_translate(0, slide);
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 0;
    sh.from = 0;
    sh.to = 1;
    sh.n = 4;
    sh.s[0] = (GradStop){ 0.0f, 0x00000000 };
    sh.s[1] = (GradStop){ 0.5f, 0x99000000 };
    sh.s[2] = (GradStop){ 0.75f, ARGB(0xDD, TV.c.background) };
    sh.s[3] = (GradStop){ 1.0f, ARGB(0xF8, TV.c.background) };
    gfx_shade(va, &sh);
    TextStyle hs = text_style(18, FW_BOLD), cs = text_style(14, FW_REGULAR);
    TextStyle nsb = text_style(13, FW_BOLD), nsr = text_style(13, FW_REGULAR), ds = text_style(11, FW_REGULAR);
    TextStyle ps = text_style(10, FW_SEMIBOLD);
    float card_h = CARD_IMG_H + dp(6) + text_line_height(&nsb) + text_line_height(&ds);
    float strip_top = SCREEN_H - dp(24) - card_h;
    float head_h = dp(12) + text_line_height(&hs) + dp(12);
    float head_top = strip_top - head_h;
    TextMetrics mt = text_draw(tr(S_player_panel_chapters), &hs, NULL, va.x + PV_CH_EDGE, head_top + dp(12), TV.c.text);
    char cnt[64];
    TRF(cnt, sizeof cnt, S_player_chapters_count, TA_D(nch));
    float clh = text_line_height(&cs);
    text_draw(cnt, &cs, NULL, va.x + PV_CH_EDGE + mt.w + dp(12), head_top + dp(12) + (mt.h - clh) / 2, TV.c.textMuted);
    int cur = chapter_index_at(ch, nch, pv.ch_open_pos);
    /* room for the focused card's scale and shadow */
    gfx_push_clip(rectf(va.x, strip_top - dp(16), va.w, card_h + dp(32)));
    for (int k = 0; k < nch; k++) {
        int i = focus_draw_order(k, pv.ch_focus, nch);    /* the focused card last: it grows over its neighbours */
        float x = va.x + pv_chapters_strip_x(i);
        if (x + CARD_W < va.x || x > va.x + va.w) continue;
        int f = i == pv.ch_focus, c = i == cur;
        Rectf ir = rectf(x, strip_top, CARD_W, CARD_IMG_H);
        /* the cards' focus (cards.c item_card): scale, shadow and the skin's frame; the current chapter is named in
         * accent below, without a frame of its own */
        FocusLook fl = focus_fx(fid(&pv.ch_focus, 0, i), FX_CARD, f, 0);
        gfx_push_scale(ir.x + ir.w / 2, ir.y + ir.h / 2, fl.scale);
        focus_glow(ir, rad(8), &fl);
        char url[400];
        item_pic_url(ch[i].image, 245, 342, url, sizeof url);
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = (int)CARD_W;
        rq.h = (int)CARD_IMG_H;
        rq.radius = rad(8);
        rq.visible = 1;
        rq.tick = IMG_TICK_DAY;
        img_draw(url, &rq, ir, TV.c.surface, 1.0f);
        char hms[24];
        vod_hms(ch[i].pos_ms / 1000, hms, sizeof hms);
        TextMetrics mp = text_measure(hms, &ps, NULL);
        float pw = mp.w + dp(12), ph = mp.h + dp(4);
        Rectf pr = rectf(ir.x + ir.w - dp(6) - pw, ir.y + ir.h - dp(6) - ph, pw, ph);
        gfx_rrect(pr, rad(4), 0xBF000000);
        text_draw(hms, &ps, NULL, pr.x + dp(6), pr.y + dp(2), 0xFFFFFFFF);
        focus_ring(ir, rad(8), &fl);
        gfx_pop_scale();
        TextBox nb = { CARD_W, 1, TXT_LEFT };
        float ny = ir.y + ir.h + dp(6) + (fl.scale - 1.0f) * ir.h / 2;   /* under the grown picture */
        TextMetrics mn = text_draw(ch[i].name, f || c ? &nsb : &nsr, &nb, x, ny,
                                   f ? TV.c.focus : c ? TV.c.accent : TV.c.text);
        if (ch[i].dur_ms <= 0) continue;        /* the running chapter of a live stream has no length yet */
        vod_hms(ch[i].dur_ms / 1000, hms, sizeof hms);
        text_draw(hms, &ds, NULL, x, ny + (mn.h > 0 ? mn.h : text_line_height(&nsb)), TV.c.textMuted);
    }
    gfx_pop_clip();
    gfx_pop_translate();
    gfx_pop_alpha();
}

/* ---- clip title plate (3.6) ---- */

static void clip_title_draw(Rectf va, float a)
{
    TextStyle ts = text_style(18, FW_BOLD), ls = text_style(13, FW_REGULAR);
    char l2[200];
    int at, size;
    const char *ch = pv.cur.name[0] ? pv.cur.name : pv.cur.login;
    if (clipq_position(pv.cur.id, &at, &size)) snprintf(l2, sizeof l2, "%s \xC2\xB7 %d / %d", ch, at, size);
    else snprintf(l2, sizeof l2, "%s", ch);
    float maxw = dp(560) - dp(32);
    TextBox tb = { maxw, 2, TXT_LEFT }, lb = { maxw, 1, TXT_LEFT };
    TextMetrics mt = text_measure(pv.cur.title, &ts, &tb), ml = text_measure(l2, &ls, &lb);
    float w = (mt.w > ml.w ? mt.w : ml.w) + dp(32), h = mt.h + ml.h + dp(20);
    float x = va.x + dp(24), y = va.y + dp(24);
    gfx_push_alpha(a);
    gfx_rrect(rectf(x, y, w, h), rad(12), 0x8C000000);
    text_draw(pv.cur.title, &ts, &tb, x + dp(16), y + dp(10), 0xFFFFFFFF);
    text_draw(l2, &ls, &lb, x + dp(16), y + dp(10) + mt.h, glass(0.75f));
    gfx_pop_alpha();
}

void pv_draw_overlays(void)
{
    Rectf va = player_video_rect();
    float ta = tween_value(&pv.title_fade);
    if (ta > 0.001f && pv.clip && pv.cur.title[0]) clip_title_draw(va, ta);
    centre_column(va);
    float a = tween_value(&pv.ov_fade);
    if (a > 0.001f) {
        if (pv.ov_drawn == PVO_SPEED) speed_draw(a);
        else if (pv.ov_drawn == PVO_CHAPTERS && pv.nch) chapters_draw(va, a);
    }
}

/* the chapters overlay of another extension (pv_ext.h): drawn by that extension's draw while the mode does not play */
void pv_chapters_draw(void)
{
    if (pv.open || !pv.xch || pv.ov_drawn != PVO_CHAPTERS) return;
    float a = tween_value(&pv.ov_fade);
    if (a > 0.001f) chapters_draw(player_video_rect(), a);
}
