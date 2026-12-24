/*
 * Drawing of live rewind (P34; player_live.md 3.8 timeline, 5.5 centre column): the timeline row above the bar's
 * buttons with the chapter colours, and the centre column with the seek/replay HUD and the archive switch note
 * ("Loading the recording …" / "Back to live …" until the target's first picture). Nothing here changes state or
 * rasterises: text and shapes come from their caches. The timeline looks like P27's (same VodProgressBar).
 */
#include "accent.h"
#include "rw_int.h"
#include "chapterbar.h"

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

/* the LIVE pill at the right end: red at the edge; behind it the same pill in dark glass, the "back to live" hint
 * without a symbol (buttons B). Returns its width. */
static float live_pill(float right, float y, float lh, int at_edge)
{
    TextStyle ps = text_style(11, FW_BOLD);
    const char *live_t = tr(S_home_live_badge);
    TextMetrics m = text_measure(live_t, &ps, NULL);
    float ph = text_line_height(&ps) + dp(4), pw = m.w + dp(16);
    float x = right - pw, py = y + (lh - ph) / 2;
    gfx_tag("rewind_live_pill");
    if (at_edge) {
        gfx_rrect(rectf(x, py, pw, ph), ph / 2, TV.c.live);
    } else {
        gfx_rrect(rectf(x, py, pw, ph), ph / 2, 0x73000000);
        gfx_rrect_stroke(rectf(x, py, pw, ph), ph / 2, dp(1.5f), 0x2EFFFFFF);
    }
    text_draw(live_t, &ps, NULL, x + dp(8), py + dp(2), at_edge ? TV.on_live : 0xFFFFFFFF);
    return pw;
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
    float played = chapterbar_track(area.x, w, cy, focused, pos, dur, rw.ch, rw.nch, accent_for(rw.cur.login, TV.c.accent));
    float hx = chapterbar_playhead(area.x, w, cy, focused, played);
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
        gfx_rrect_stroke(r, rad(12), dp(1), glass_tv(0.2f));
        text_draw(rw.hud, &hs, NULL, r.x + dp(24), r.y + dp(12), 0xFFFFFFFF);
        gfx_pop_alpha();
        y += hud_h + dp(12);
    }
    if (note) {
        /* PlayerArchiveSwitchNote: no animation */
        gfx_tag("rewind_note");
        Rectf r = rectf(cx - note_w / 2, y, note_w, note_h);
        gfx_rrect(r, rad(16), 0xCC000000);
        gfx_rrect_stroke(r, rad(16), dp(1), glass_tv(0.2f));
        text_draw(nt, &ns, NULL, r.x + dp(28), r.y + dp(16), 0xFFFFFFFF);
    }
    gfx_tag(NULL);
}
