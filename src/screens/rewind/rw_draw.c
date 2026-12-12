/*
 * Drawing of live rewind (P34; player_live.md 3.8 timeline, 5.5 centre column): the timeline row above the bar's
 * buttons with the chapter colours, and the centre column with the seek/replay HUD and the archive switch note
 * ("Loading the recording …" / "Back to live …" until the target's first picture). Nothing here changes state or
 * rasterises: text and shapes come from their caches. The timeline looks like P27's (same VodProgressBar).
 */
#include "rw_int.h"

#include "gfx.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>

static TextStyle time_style(void) { return text_style(12, FW_SEMIBOLD); }

float rw_timeline_height(void)
{
    TextStyle ts = time_style();
    return text_line_height(&ts) + dp(6) + dp(20);
}

void rw_timeline_draw(Rectf area, int focused)
{
    long pos = rw.tl_pos, dur = rw.tl_dur;
    if (dur <= 0) rw_timeline(&pos, &dur);
    if (dur <= 0) return;
    gfx_tag("rewind_timeline");
    TextStyle ts = time_style(), cs = text_style(12, FW_REGULAR);
    float lh = text_line_height(&ts);
    char p[24], d[24];
    vod_format_time(pos, p, sizeof p);
    vod_format_time(dur, d, sizeof d);
    TextMetrics mp = text_draw(p, &ts, NULL, area.x, area.y, TV.c.text);
    TextMetrics md = text_measure(d, &ts, NULL);
    text_draw(d, &ts, NULL, area.x + area.w - md.w, area.y, TV.c.textMuted);
    int ci = rw.nch ? chapter_index_at(rw.ch, rw.nch, pos) : -1;
    if (ci >= 0) {
        float l = area.x + mp.w + dp(16), r = area.x + area.w - md.w - dp(16);
        if (r > l) {
            TextBox b = { r - l, 1, TXT_CENTER };
            text_draw(rw.ch[ci].name, &cs, &b, l, area.y, focused ? TV.c.focus : TV.c.textMedium);
        }
    }
    float cy = area.y + lh + dp(6) + dp(10), w = area.w;
    float th = focused ? dp(8) : dp(4);
    float prog = (float)pos / (float)dur;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    float played = w * prog;
    gfx_fill(rectf(area.x, cy - th / 2, w, th), glass(0.2f));
    if (!rw.nch) {
        if (played > 0) gfx_fill(rectf(area.x, cy - th / 2, played, th), TV.c.accent);
    } else {
        for (int i = 0; i < rw.nch; i++) {
            float x0 = w * (float)rw.ch[i].pos_ms / (float)dur;
            float x1 = w * (float)chapter_end_ms(rw.ch, rw.nch, i, dur) / (float)dur;
            float s = x0 + (i > 0 ? dp(1) : 0), e = x1 - (i < rw.nch - 1 ? dp(1) : 0);
            if (e > w) e = w;                      /* a chapter of the growing recording past "now" stays inside */
            if (e <= s) continue;
            Argb c = chapter_color(rw.ch[i].name);
            gfx_fill(rectf(area.x + s, cy - th / 2, e - s, th), argb_fade(c, 0.3f));
            float pe = played < e ? played : e;
            if (pe > s) gfx_fill(rectf(area.x + s, cy - th / 2, pe - s, th), c);
        }
    }
    float r = focused ? dp(7) : dp(4);
    float hx = played < r ? r : played > w - r ? w - r : played;
    gfx_circle(area.x + hx, cy, r, 0xFFFFFFFF);
    if (focused) gfx_circle_stroke(area.x + hx, cy, r, dp(2), TV.c.focus);
    gfx_tag(NULL);
}

/* the centre column (PlayerScreen.kt:534-558): HUD, then the archive switch note, 12 dp apart, centred in the video
 * area. The core's own HUD and status card use the same place; they do not show at the same time as these. */
void rw_centre_draw(void)
{
    float hud_a = tween_value(&rw.hud_fade);
    int hud = hud_a > 0.001f && rw.hud[0];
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
