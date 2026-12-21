/*
 * Drawing of live rewind (P34; player_live.md 3.8 timeline, 5.5 centre column): the timeline row above the bar's
 * buttons with the chapter colours, and the centre column with the seek/replay HUD and the archive switch note
 * ("Loading the recording …" / "Back to live …" until the target's first picture). Nothing here changes state or
 * rasterises: text and shapes come from their caches. The timeline looks like P27's (same VodProgressBar).
 */
#include "accent.h"
#include "rw_int.h"

#include "clock.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

static TextStyle time_style(void) { return text_style(12, FW_SEMIBOLD); }

/* closer to the live edge than this counts as live: no time on the left, the red pill on the right (#647) */
#define RW_AT_EDGE_MS 5000L

float rw_timeline_height(void)
{
    TextStyle ts = time_style();
    return text_line_height(&ts) + dp(6) + dp(20);
}

/* "−0:45" / "−1:02:03" (U+2212) */
static void behind_text(long ms, char *out, size_t n)
{
    long s = ms < 0 ? 0 : ms / 1000;
    if (s >= 3600) snprintf(out, n, "\xE2\x88\x92%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, n, "\xE2\x88\x92%ld:%02ld", s / 60, s % 60);
}

/* the LIVE pill at the right end: red at the edge; behind it the glass "back to live" hint with the fast-forward
 * symbol. Returns its width. */
static float live_pill(float right, float y, float lh, int at_edge)
{
    TextStyle ps = text_style(11, FW_BOLD);
    TextMetrics m = text_measure("LIVE", &ps, NULL);
    float ic = at_edge ? 0 : dp(12), ph = text_line_height(&ps) + dp(4);
    float pw = m.w + dp(16) + (ic > 0 ? ic + dp(4) : 0);
    float x = right - pw, py = y + (lh - ph) / 2;
    gfx_tag("rewind_live_pill");
    if (at_edge) {
        gfx_rrect(rectf(x, py, pw, ph), ph / 2, TV.c.live);
    } else {
        gfx_rrect(rectf(x, py, pw, ph), ph / 2, 0x73000000);
        gfx_rrect_stroke(rectf(x, py, pw, ph), ph / 2, dp(1.5f), 0x2EFFFFFF);
        icon_draw(IC_exo_icon_fastforward, x + dp(8), py + (ph - ic) / 2, ic, 0xFFFFFFFF);
    }
    text_draw("LIVE", &ps, NULL, x + dp(8) + (ic > 0 ? ic + dp(4) : 0), py + dp(2), 0xFFFFFFFF);
    return pw;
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

/* a seek step's HUD ("+1:30  ->  0:42:10") while the bar shows the timeline: a small line above the playhead instead
 * of the box in the centre */
static int hud_at_playhead(void)
{
    return tween_value(&rw.hud_fade) > 0.001f && rw.hud[0] && strstr(rw.hud, "\xE2\x86\x92") && player_bar_open() &&
           rw_active();
}

void rw_timeline_draw(Rectf area, int focused)
{
    long pos = rw.tl_pos, dur = rw.tl_dur;
    if (dur <= 0) rw_timeline(&pos, &dur);
    if (dur <= 0) return;
    gfx_tag("rewind_timeline");
    TextStyle ts = time_style(), cs = text_style(12, FW_REGULAR);
    float lh = text_line_height(&ts);
    /* live edge or behind it: the recording of the stream is always behind */
    long behind = dur - pos;
    if (rw.in_archive && rw.found && rw.arch.stream_start_ms > 0) {
        long lp, ld;                       /* the recording lags the stream: behind the live edge, not its own end */
        rw_live_timeline(wall_ms(), rw.arch.stream_start_ms, 0, &lp, &ld);
        if (ld > pos) behind = ld - pos;
    }
    int at_edge = !rw.in_archive && behind < RW_AT_EDGE_MS;
    float lw = 0;
    if (!at_edge) {
        char b[24];
        behind_text(behind, b, sizeof b);
        lw = text_draw(b, &ts, NULL, area.x, area.y, TV.c.text).w;
    }
    float pw = live_pill(area.x + area.w, area.y, lh, at_edge);
    gfx_tag("rewind_timeline");
    int ci = rw.nch ? chapter_index_at(rw.ch, rw.nch, pos) : -1;
    if (ci >= 0) {
        float l = area.x + (lw > 0 ? lw + dp(16) : 0), r = area.x + area.w - pw - dp(16);
        if (r > l) {
            TextBox b = { r - l, 1, TXT_CENTER };
            text_draw(rw.ch[ci].name, &cs, &b, l, area.y, focused ? TV.c.text : TV.c.textMedium);
        }
    }
    /* the bar: 6 px, 10 px with focus, round ends */
    float cy = area.y + lh + dp(6) + dp(10), w = area.w;
    float th = focused ? 10.0f : 6.0f, ty = cy - th / 2;
    float prog = (float)pos / (float)dur;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    float played = w * prog;
    if (!rw.nch) {
        bar_piece(area.x, area.x + w, ty, th, 1, 1, glass(0.2f));
        bar_piece(area.x, area.x + played, ty, th, 1, played >= w - 0.5f, accent_for(rw.cur.login, TV.c.accent));
    } else {
        for (int i = 0; i < rw.nch; i++) {
            float x0 = w * (float)rw.ch[i].pos_ms / (float)dur;
            float x1 = w * (float)chapter_end_ms(rw.ch, rw.nch, i, dur) / (float)dur;
            int first = i == 0, last = i == rw.nch - 1 || x1 >= w;
            float s = x0 + (!first ? dp(1) : 0), e = x1 - (!last ? dp(1) : 0);
            if (e > w) e = w;                      /* a chapter of the growing recording past "now" stays inside */
            if (e <= s) continue;
            Argb c = chapter_color(rw.ch[i].name);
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
    if (hud_at_playhead()) {
        TextStyle hs = text_style(14, FW_SEMIBOLD);
        TextMetrics m = text_measure(rw.hud, &hs, NULL);
        float x = area.x + hx - m.w / 2;
        if (x < area.x) x = area.x;
        if (x + m.w > area.x + area.w) x = area.x + area.w - m.w;
        float y = area.y - dp(8) - m.h;    /* above the row's texts and the pill */
        gfx_tag("rewind_hud");
        gfx_push_alpha(tween_value(&rw.hud_fade));
        text_draw(rw.hud, &hs, NULL, x, y + dp(1), 0x99000000);     /* the shadow: the same cached text, offset */
        text_draw(rw.hud, &hs, NULL, x, y, 0xFFFFFFFF);
        gfx_pop_alpha();
    }
    gfx_tag(NULL);
}

/* the centre column (PlayerScreen.kt:534-558): HUD, then the archive switch note, 12 dp apart, centred in the video
 * area. The core's own HUD and status card use the same place; they do not show at the same time as these. */
void rw_centre_draw(void)
{
    float hud_a = tween_value(&rw.hud_fade);
    int hud = hud_a > 0.001f && rw.hud[0] && !hud_at_playhead();
    int note = rw.sw != RWS_NONE;
    if (!hud && !note) return;
    TextStyle hs = text_style(24, FW_BOLD), ns = text_style(18, FW_SEMIBOLD);
    const char *nt = note ? tr(rw.sw == RWS_TO_ARCHIVE ? S_player_loading_archive : S_player_loading_live) : "";
    TextMetrics mh = hud ? text_measure(rw.hud, &hs, NULL) : (TextMetrics){ 0 };
    TextMetrics mn = note ? text_measure(nt, &ns, NULL) : (TextMetrics){ 0 };
    float hud_w = mh.w + dp(48), hud_h = mh.h + dp(24);
    float note_w = mn.w + dp(56), note_h = mn.h + dp(32);
    float total = (hud ? hud_h : 0) + (note ? note_h : 0) + (hud && note ? dp(12) : 0);
    Rectf va = player_video_rect();
    float y = va.y + (va.h - total) / 2, cx = va.x + va.w / 2;
    if (hud) {
        gfx_tag("rewind_hud");
        gfx_push_alpha(hud_a);
        Rectf r = rectf(cx - hud_w / 2, y, hud_w, hud_h);
        gfx_rrect(r, rad(12), 0xCC000000);
        gfx_rrect_stroke(r, rad(12), dp(1), glass(0.2f));
        text_draw(rw.hud, &hs, NULL, r.x + dp(24), r.y + dp(12), 0xFFFFFFFF);
        gfx_pop_alpha();
        y += hud_h + dp(12);
    }
    if (note) {
        /* PlayerArchiveSwitchNote: no animation */
        gfx_tag("rewind_note");
        Rectf r = rectf(cx - note_w / 2, y, note_w, note_h);
        gfx_rrect(r, rad(16), 0xCC000000);
        gfx_rrect_stroke(r, rad(16), dp(1), glass(0.2f));
        text_draw(nt, &ns, NULL, r.x + dp(28), r.y + dp(16), 0xFFFFFFFF);
    }
    gfx_tag(NULL);
}
