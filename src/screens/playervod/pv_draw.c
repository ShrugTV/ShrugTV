/*
 * Drawing of the VOD and clip mode (P27; player_vod.md 3.1.1-3.6): the timeline row of the control bar
 * (VodProgressBar), the centre column with the seek HUD and the status card (PlayerSeekHud, PlayerStatusCard), the
 * speed menu (PlayerSpeedOverlay), the chapters overlay (PlayerChaptersOverlay) and the clip title plate
 * (PlayerClipTitle); the seek preview (pv_preview.c) is placed here. Nothing here changes state or rasterises: text
 * and shapes come from their caches.
 */
#include "pv_int.h"

#include "app.h"
#include "clock.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "media.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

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
            text_draw(pv.ch[ci].name, &cs, &b, l, area.y, focused ? TV.c.focus : TV.c.textMedium);
        }
    }
    float cy = area.y + lh + dp(6) + dp(10), w = area.w;
    float th = focused ? dp(8) : dp(4);
    float prog = (float)pos / (float)dur;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    float played = w * prog;
    gfx_fill(rectf(area.x, cy - th / 2, w, th), glass(0.2f));
    if (!pv.nch) {
        if (played > 0) gfx_fill(rectf(area.x, cy - th / 2, played, th), TV.c.accent);
    } else {
        for (int i = 0; i < pv.nch; i++) {
            float x0 = w * (float)pv.ch[i].pos_ms / (float)dur;
            float x1 = w * (float)chapter_end_ms(pv.ch, pv.nch, i, dur) / (float)dur;
            float s = x0 + (i > 0 ? dp(1) : 0), e = x1 - (i < pv.nch - 1 ? dp(1) : 0);
            /* chapters reaching past the player's duration (a recording still growing, a duration the pipeline
             * reports short) stay inside the track instead of running to the screen edge */
            if (e > w) e = w;
            if (e <= s) continue;
            Argb c = chapter_color(pv.ch[i].name);
            gfx_fill(rectf(area.x + s, cy - th / 2, e - s, th), argb_fade(c, 0.3f));
            float pe = played < e ? played : e;
            if (pe > s) gfx_fill(rectf(area.x + s, cy - th / 2, pe - s, th), c);
        }
    }
    float r = focused ? dp(7) : dp(4);
    float hx = played < r ? r : played > w - r ? w - r : played;
    gfx_circle(area.x + hx, cy, r, 0xFFFFFFFF);
    if (focused) gfx_circle_stroke(area.x + hx, cy, r, dp(2), TV.c.focus);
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

static void centre_column(Rectf va)
{
    float hud_a = tween_value(&pv.hud_fade);
    int card = pv_card_shown();
    TextStyle hs = text_style(24, FW_BOLD);
    int hud = hud_a > 0.001f && pv.hud[0];
    float pw = 0, ph = 0;
    int bar_tl = player_bar_open() && pv.tl_dur > 0;
    /* the seek preview: above the playhead while the bar is open, where it stands in place of
     * the HUD box (it names the target too and would cover the box); above the HUD while the bar is closed */
    int prev = hud && pv_preview_size(&pw, &ph);
    if (prev && bar_tl) hud = prev = 0;
    TextMetrics mh = hud ? text_measure(pv.hud, &hs, NULL) : (TextMetrics){ 0 };
    float hud_w = mh.w + dp(48), hud_h = mh.h + dp(24);
    char title[160] = "", next[400] = "", hint[160] = "", cause[200] = "";
    const char *game = "";
    TextStyle ts = text_style(20, FW_BOLD), ns = text_style(16, FW_SEMIBOLD), gs = text_style(14, FW_REGULAR);
    TextBox nb = { dp(640), 2, TXT_CENTER };
    TextMetrics mt = { 0 }, mn = { 0 }, mg = { 0 }, mi = { 0 }, mc = { 0 };
    float card_w = 0, card_h = 0;
    int sugg = card && pv.sugg_state == 2 && pv.status == PVS_ENDED;
    if (card) {
        snprintf(title, sizeof title, "%s", tr(pv.status == PVS_ERROR ? S_player_playback_error : S_player_vod_ended));
        int cause_id = pv_cause_text();      /* why it failed */
        if (cause_id >= 0) snprintf(cause, sizeof cause, "%s", tr(cause_id));
        if (sugg) {
            /* a recording is named by its title, else its channel */
            const char *nm = pv.sugg.title[0] ? pv.sugg.title : pv.sugg.name[0] ? pv.sugg.name : pv.sugg.login;
            int left = PV_COUNTDOWN_S - (int)((app_now() - pv.sugg_at) / 1000);
            if (left < 1) left = 1;
            TRF(next, sizeof next, S_player_next_channel, TA_S(nm), TA_D(left));
            game = pv.sugg.game;
        }
        if (sugg) snprintf(hint, sizeof hint, "%s", tr(S_player_next_hint));
        else if (pv.status == PVS_ERROR) pv_cause_hint(hint, sizeof hint);
        else snprintf(hint, sizeof hint, "%s", tr(S_player_status_hint));
        mt = text_measure(title, &ts, NULL);
        if (cause[0]) mc = text_measure(cause, &ns, &nb);
        if (next[0]) mn = text_measure(next, &ns, &nb);
        if (game[0]) mg = text_measure(game, &gs, NULL);
        mi = text_measure(hint, &gs, NULL);
        float cw = mt.w;
        if (mc.w > cw) cw = mc.w;
        if (mn.w > cw) cw = mn.w;
        if (mg.w > cw) cw = mg.w;
        if (mi.w > cw) cw = mi.w;
        card_w = cw + dp(64);
        card_h = dp(40) + mt.h + (cause[0] ? dp(6) + mc.h : 0) + (next[0] ? dp(10) + mn.h : 0) + (game[0] ? mg.h : 0) +
                 dp(8) + mi.h;
    }
    if (!hud && !card) return;
    float total = (prev ? ph + dp(12) : 0) + (hud ? hud_h : 0) + (card ? card_h : 0) + (hud && card ? dp(12) : 0);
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
        y += hud_h + dp(12);
    }
    if (card) {
        Rectf r = rectf(cx - card_w / 2, y, card_w, card_h);
        gfx_rrect(r, rad(16), 0xCC000000);
        gfx_rrect_stroke(r, rad(16), dp(1), glass(0.2f));
        float ty = r.y + dp(20);
        text_draw(title, &ts, NULL, cx - mt.w / 2, ty, 0xFFFFFFFF);
        ty += mt.h;
        if (cause[0]) {
            ty += dp(6);
            text_draw(cause, &ns, &nb, cx - dp(320), ty, glass(0.85f));
            ty += mc.h;
        }
        if (next[0]) {
            ty += dp(10);
            text_draw(next, &ns, &nb, cx - dp(320), ty, 0xFFFFFFFF);
            ty += mn.h;
        }
        if (game[0]) {
            text_draw(game, &gs, NULL, cx - mg.w / 2, ty, glass(0.7f));
            ty += mg.h;
        }
        ty += dp(8);
        text_draw(hint, &gs, NULL, cx - mi.w / 2, ty, glass(0.7f));
    }
}

/* ---- speed menu (3.4) ---- */

/* PlayerSpeedOverlay.kt:93-166, drawn here rather than with menu_draw: unlike the quality menu the label starts at
 * the row's 12 dp padding, is 14 sp, Accent when selected, and the selected row carries the 16 dp check icon at the
 * right end (Row: Text weight(1f), Icon) */
static void speed_draw(float a)
{
    Menu *m = &pv.speed;
    TextStyle ts = text_style(15, FW_BOLD), ls = text_style(14, FW_REGULAR);
    float p = dp(12), w = dp(240), ic = dp(16);
    float hh = text_line_height(&ts) + dp(8), lh = text_line_height(&ls);
    float rh = (lh > ic ? lh : ic) + dp(20);
    float h = p + hh + (float)m->n * rh + p;
    float x = SCREEN_W - dp(48) - w, y = SCREEN_H - dp(120) - h;
    gfx_push_alpha(a);
    gfx_tag("speed");
    gfx_rrect(rectf(x, y, w, h), rad(16), 0xF017171Cu);
    gfx_rrect_stroke(rectf(x, y, w, h), rad(16), dp(1), (Argb)((Uint32)glass_a(0.15f) << 24 | (TV.c.ink & 0xFFFFFF)));
    text_draw(m->title, &ts, NULL, x + p + dp(8), y + p, TV.c.textMuted);
    for (int i = 0; i < m->n; i++) {
        float rx = x + p, rw = w - 2 * p, ry = y + p + hh + (float)i * rh;
        int f = i == m->focus, sel = i == m->selected;
        if (f) gfx_rrect(rectf(rx, ry, rw, rh), rad(8), 0xFFFFFFFFu);
        Argb fg = f ? TV.c.background : sel ? TV.c.accent : TV.c.text;
        TextStyle s = ls;
        if (f || sel) s.weight = FW_BOLD;
        float cx = rx + dp(12), right = rx + rw - dp(12);
        TextBox tb = { right - cx - (sel ? ic : 0), 1, TXT_LEFT };
        text_draw(m->labels[i] ? m->labels[i] : "", &s, &tb, cx, ry + (rh - lh) / 2, fg);
        if (sel) icon_draw(IC_exo_ic_check, right - ic, ry + (rh - ic) / 2, ic, f ? TV.c.background : TV.c.accent);
    }
    gfx_tag(NULL);
    gfx_pop_alpha();
}

/* ---- chapters overlay (3.5) ---- */

#define CARD_W dp(116)
#define CARD_IMG_H (CARD_W * 342.0f / 245.0f)
#define CARD_GAP dp(16)

float pv_chapters_strip_x(int i)
{
    return dp(32) + (float)i * (CARD_W + CARD_GAP) - pv.ch_scroll;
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
    TextMetrics mt = text_draw(tr(S_player_panel_chapters), &hs, NULL, va.x + dp(32), head_top + dp(12), TV.c.text);
    char cnt[64];
    TRF(cnt, sizeof cnt, S_player_chapters_count, TA_D(nch));
    float clh = text_line_height(&cs);
    text_draw(cnt, &cs, NULL, va.x + dp(32) + mt.w + dp(12), head_top + dp(12) + (mt.h - clh) / 2, TV.c.textMuted);
    int cur = chapter_index_at(ch, nch, pv.ch_open_pos);
    gfx_push_clip(rectf(va.x, strip_top - dp(4), va.w, card_h + dp(8)));
    for (int i = 0; i < nch; i++) {
        float x = va.x + pv_chapters_strip_x(i);
        if (x + CARD_W < va.x || x > va.x + va.w) continue;
        int f = i == pv.ch_focus, c = i == cur;
        Rectf ir = rectf(x, strip_top, CARD_W, CARD_IMG_H);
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
        if (f) gfx_rrect_stroke(ir, rad(8), dp(2), TV.c.focus);
        else if (c) gfx_rrect_stroke(ir, rad(8), dp(1.5f), TV.c.accent);
        char hms[24];
        vod_hms(ch[i].pos_ms / 1000, hms, sizeof hms);
        TextMetrics mp = text_measure(hms, &ps, NULL);
        float pw = mp.w + dp(12), ph = mp.h + dp(4);
        Rectf pr = rectf(ir.x + ir.w - dp(6) - pw, ir.y + ir.h - dp(6) - ph, pw, ph);
        gfx_rrect(pr, rad(4), 0xBF000000);
        text_draw(hms, &ps, NULL, pr.x + dp(6), pr.y + dp(2), 0xFFFFFFFF);
        TextBox nb = { CARD_W, 1, TXT_LEFT };
        float ny = ir.y + ir.h + dp(6);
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
