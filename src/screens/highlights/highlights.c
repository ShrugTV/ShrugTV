/*
 * "Highlights of this stream" in the live player (P34; player_live.md 13, 2.5 HIGHLIGHTS, 2.6 step 3; gap
 * player_live-23). Android: ui/tv/player/PlayerHighlights.kt, PlayerHighlightsOverlay.kt, PlayerViewModel.kt
 * openHighlights / playHighlight / backToLiveFromHighlight.
 *
 * A PlayerExt (player.h) named "highlights" (order 45: its keys before the live card's and P27's mode):
 *  - bar button 12 (live, pref_player_highlights) opens the strip at once (loading) and loads the five most viewed
 *    clips since the stream started (Helix clips, cache 2 min per channel and start; "Try again" forces a reload);
 *  - the strip: full-screen gradient, header, a row of clip cards (232 dp) or the status note; Left/Right move, OK
 *    (on key up) plays the clip in this player with the five as its clip queue (P27's mode, row ROW_HIGHLIGHTS), Back
 *    returns to the bar; Info/Captions/media keys keep working (Info closes the strip for the statistics);
 *  - Back on that clip, or a later one of the queue, plays the live stream again (hl_back_key, carried by rewind.c's
 *    "replay" extension after the live card): a fresh live item, no zap row (as Android). Any non-clip item forgets
 *    the way back.
 * The stream start comes from the found recording (rewind.c) when the item has none (a channel opened by link).
 * CPU rule: the strip draws only while it fades or changes; closed, nothing is drawn or ticked.
 */
#include "hl_int.h"

#include "rw_int.h"

#include "app.h"
#include "cards.h"
#include "clock.h"
#include "fmt.h"
#include "focus.h"
#include "gfx.h"
#include "icons_ids.h"
#include "img.h"
#include "jobs.h"
#include "log.h"
#include "player.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#include "scale.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "vodnav.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "highlights"
#define CARD_W dp(232)
#define CARD_GAP dp(16)
#define PAD_X dp(32)

typedef struct {
    char key[64];
    int64_t at;
    Item clips[HL_COUNT];
    int n;
} HlCache;

static struct {
    int player_open;
    Item cur;
    int has_cur;
    /* the strip */
    int open;
    HlState state;
    Item live;                        /* the live stream it belongs to */
    int64_t start_ms;                 /* its stream start (meta line), 0 unknown */
    Item clips[HL_COUNT];
    int n, focus;
    float scroll;
    unsigned seq;
    int ok_seen, retry_pressed;
    Tween fade;
    /* the way back from a clip (highlightsOf) */
    Item from;
    int has_from;
    Uint32 last_back;
    HlCache cache[4];
    int requests;                     /* testdrive */
} hl;

static int is_live(const Item *it) { return it && (it->kind == IT_STREAM || it->kind == IT_CHANNEL); }

/* ---- cache (one entry per channel and start, 2 min) ---- */

static HlCache *cache_find(const char *key, int64_t now)
{
    for (int i = 0; i < 4; i++)
        if (!strcmp(hl.cache[i].key, key) && now - hl.cache[i].at < HL_CACHE_MS) return &hl.cache[i];
    return NULL;
}

static void cache_put(const char *key, int64_t now, const Item *c, int n)
{
    int at = 0;
    for (int i = 0; i < 4; i++) {
        if (!strcmp(hl.cache[i].key, key)) { at = i; break; }
        if (hl.cache[i].at < hl.cache[at].at) at = i;
    }
    HlCache *e = &hl.cache[at];
    snprintf(e->key, sizeof e->key, "%s", key);
    e->at = now;
    e->n = n;
    memcpy(e->clips, c, (size_t)n * sizeof *c);
}

/* ---- loading ---- */

typedef struct {
    unsigned seq;
    char user_id[24], key[64];
    int64_t since;
    Item clips[HL_COUNT];
    int n, ok;
} HlJob;

static void load_run(void *ud)
{
    HlJob *j = ud;
    j->ok = twh_clips(j->user_id, j->since, j->clips, HL_COUNT, &j->n) == 0;
}

static void set_list(const Item *c, int n)
{
    hl.n = n;
    memcpy(hl.clips, c, (size_t)n * sizeof *c);
    for (int i = 0; i < n; i++) {
        /* parseClips(.., live.avatarUrl): the channel of the live stream */
        if (!hl.clips[i].login[0]) snprintf(hl.clips[i].login, sizeof hl.clips[i].login, "%s", hl.live.login);
        if (!hl.clips[i].avatar[0]) snprintf(hl.clips[i].avatar, sizeof hl.clips[i].avatar, "%s", hl.live.avatar);
        hl.clips[i].row = ROW_HIGHLIGHTS;
        hl.clips[i].rank = i + 1;
    }
    hl.state = n ? HLS_LIST : HLS_EMPTY;
    hl.focus = 0;                     /* the first card (or the note) takes the focus after every change */
    hl.scroll = 0;
}

static void load_done(void *ud, int dropped)
{
    HlJob *j = ud;
    if (!dropped && j->seq == hl.seq && hl.open) {
        if (!j->ok) {
            hl.state = HLS_ERROR;
            hl.n = 0;
        } else {
            cache_put(j->key, wall_ms(), j->clips, j->n);
            set_list(j->clips, j->n);
        }
        LOGI(TAG, "loaded: %s, %d clips", j->ok ? "ok" : "failed", j->n);
        app_dirty();
    }
    free(j);
}

static void load(int force)
{
    hl.seq++;
    int64_t now = wall_ms();
    int64_t since = hl_since_ms(hl.start_ms, now);
    char key[64];
    hl_cache_key(hl.live.user_id, since, key, sizeof key);
    HlCache *c = force ? NULL : cache_find(key, now);
    if (c) { set_list(c->clips, c->n); return; }
    hl.state = HLS_LOADING;
    hl.n = 0;
    if (!hl.live.user_id[0]) { set_list(NULL, 0); return; }   /* no user id: an empty list, not an error */
    HlJob *j = calloc(1, sizeof *j);
    if (!j) { hl.state = HLS_ERROR; return; }
    j->seq = hl.seq;
    snprintf(j->user_id, sizeof j->user_id, "%s", hl.live.user_id);
    snprintf(j->key, sizeof j->key, "%s", key);
    j->since = since;
    hl.requests++;
    if (!jobs_submit(JP_VISIBLE, 0, "hl_clips", load_run, load_done, j)) { free(j); hl.state = HLS_ERROR; }
}

/* openHighlights: the strip at once, the bar closes */
static void open_strip(void)
{
    if (!hl.player_open || !hl.has_cur || !is_live(&hl.cur)) return;
    hl.live = hl.cur;
    hl.start_ms = rw_stream_start(&hl.cur);
    hl.open = 1;
    hl.ok_seen = 0;
    hl.retry_pressed = 0;
    player_bar_show(0);
    load(0);
    tween_to(&hl.fade, 1.0f, ANIM_LARGE, EASE_COME);
    app_dirty();
}

static void close_strip(int to_bar)
{
    if (!hl.open) return;
    hl.open = 0;
    hl.seq++;
    tween_to(&hl.fade, 0.0f, ANIM_NORMAL, EASE_GO);
    if (to_bar) player_bar_show(1);  /* backTarget(HIGHLIGHTS) = CONTROLS */
    app_dirty();
}

/* playHighlight: the five become the clip queue, the clip plays in this player */
static void play_clip(int i)
{
    if (i < 0 || i >= hl.n) return;
    Item live = hl.live;
    ItemList q;
    memset(&q, 0, sizeof q);
    for (int k = 0; k < hl.n; k++) {
        Item *it = items_add(&q);
        if (it) *it = hl.clips[k];
    }
    Item clip = hl.clips[i];
    close_strip(0);
    clipsseen_mark(clip.id);          /* ClipQueueController.startClip marks it opened */
    player_switch(&clip, &q, i, -1);
    items_free(&q);
    /* set after the switch: its item change forgets the way back of an earlier highlight */
    hl.from = live;
    hl.has_from = 1;
}

/* backToLiveFromHighlight: a fresh live item (login, user id, name, avatar), so it starts without a zap row */
int hl_back_key(const KeyEv *k)
{
    if (k->code != K_BACK || k->act != KA_DOWN || !hl.has_from || !hl.player_open) return 0;
    if (!hl.has_cur || hl.cur.kind != IT_CLIP || hl.open) return 0;
    if (player_overlay_open() || pv_overlay_open()) return 0;   /* an overlay closes first (2.6 step 1) */
    /* "press Back twice" runs before (2.6 step 2): the first press only shows the core's toast */
    if (pref_bool(PREF_pref_stream_double_tap_back)) {
        Uint32 now = app_now();
        if (!hl.last_back || now - hl.last_back > 2000) { hl.last_back = now; return 0; }
    }
    Item live;
    memset(&live, 0, sizeof live);
    live.kind = IT_STREAM;
    snprintf(live.login, sizeof live.login, "%s", hl.from.login);
    snprintf(live.user_id, sizeof live.user_id, "%s", hl.from.user_id);
    snprintf(live.name, sizeof live.name, "%s", hl.from.name);
    snprintf(live.avatar, sizeof live.avatar, "%s", hl.from.avatar);
    live.offset_s = -1;
    live.progress_pct = -1;
    hl.has_from = 0;
    clipq_clear();                    /* the queue of clips ends here */
    ItemList one = { &live, 1, 1, "", 0 };
    LOGI(TAG, "back to live %s", live.login);
    player_switch(&live, &one, 0, -1);
    return 1;
}

/* ---- keys (2.5 HIGHLIGHTS) ---- */

static void bring_into_view(void)
{
    float x = PAD_X + (float)hl.focus * (CARD_W + CARD_GAP) - hl.scroll;
    float right = SCREEN_W - PAD_X;
    if (x + CARD_W > right) hl.scroll += x + CARD_W - right;
    if (x < PAD_X) hl.scroll -= PAD_X - x;
    if (hl.scroll < 0) hl.scroll = 0;
}

static int hl_key(const KeyEv *k)
{
    if (!hl.open) return 0;
    int down = k->act == KA_DOWN, rep = k->act == KA_REPEAT;
    switch (k->code) {
    case K_INFO:
        if (down) close_strip(0);     /* Info toggles the statistics: they replace the strip */
        return 0;
    case K_CAPTIONS: case K_PLAYPAUSE: case K_PLAY: case K_PAUSE: case K_STOP: case K_FF: case K_RW:
        return 0;                     /* root keys work in every overlay */
    case K_BACK:
        if (down) close_strip(1);
        return 1;
    case K_OK: case K_ENTER:
        if (down) { hl.ok_seen = 1; if (hl.state == HLS_ERROR) hl.retry_pressed = 1; }
        if (k->act == KA_UP && hl.ok_seen) {
            hl.ok_seen = 0;
            hl.retry_pressed = 0;
            if (hl.state == HLS_LIST) play_clip(hl.focus);
            else if (hl.state == HLS_ERROR) load(1);
        }
        return 1;
    case K_LEFT: case K_RIGHT:
        if ((down || rep) && hl.state == HLS_LIST) {
            int f = hl.focus + (k->code == K_RIGHT ? 1 : -1);
            if (f >= 0 && f < hl.n) { hl.focus = f; bring_into_view(); }
        }
        return 1;
    default:
        return 1;                     /* the strip has the focus: Up/Down/Menu/Yellow do nothing */
    }
}

/* ---- tick, events ---- */

static int hl_tick(Uint32 now)
{
    (void)now;
    return !tween_done(&hl.fade);
}

static void hl_event(int pev, const Item *it)
{
    switch (pev) {
    case PEV_OPENED:
    case PEV_ITEM_CHANGED:
        hl.player_open = 1;
        if (it) { hl.cur = *it; hl.has_cur = 1; }
        if (hl.open) { hl.open = 0; hl.seq++; tween_set(&hl.fade, 0); }
        /* any non-clip play() forgets the way back (a clip may be the next of the queue) */
        if (!it || it->kind != IT_CLIP) hl.has_from = 0;
        break;
    case PEV_CLOSED:
        hl.player_open = 0;
        hl.has_cur = 0;
        hl.has_from = 0;
        hl.open = 0;
        hl.seq++;
        tween_set(&hl.fade, 0);
        break;
    default:
        break;
    }
}

/* ---- drawing (PlayerHighlightsOverlay.kt) ---- */

static void clip_tile(int i, Rectf r, int focused)
{
    const Item *it = &hl.clips[i];
    FocusLook f = focus_fx(fid(&hl, 2, i), FX_CARD, focused, 0);
    focus_over_video(&f);
    float radius = rad(RAD_M);
    gfx_push_scale(r.x + r.w / 2, r.y + r.h / 2, f.scale);
    focus_glow(r, radius, &f);
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    rq.w = (int)lroundf(r.w);
    rq.h = (int)lroundf(r.h);
    rq.radius = radius;
    rq.visible = 1;
    img_draw(it->thumb, &rq, r, TV.c.placeholder, 1.0f);
    /* ClipPicture: shade at the bottom, rank top left, "▶ views" and the length */
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.to = 1;
    sh.n = 2;
    sh.s[0] = (GradStop){ 0.55f, 0x00000000u };
    sh.s[1] = (GradStop){ 1.0f, 0xC7000000u };
    gfx_push_clip(rectf(r.x, r.y, r.w, r.h - radius));
    gfx_shade(r, &sh);
    gfx_pop_clip();
    gfx_rrect_corners(rectf(r.x, r.y + r.h - radius, r.w, radius), 0, 0, radius, radius, 0xB0000000u);
    card_rank(it->rank, r.x + dp(6), r.y + dp(6), 0, 0);
    TextStyle vs = text_style(FS_LABEL, FW_BOLD), ls = text_style(FS_LABEL, FW_SEMIBOLD);
    char dur[24], views[48];
    hl_duration(it->duration_s, dur, sizeof dur);
    float ph = text_line_height(&ls) + dp(2), pw = text_measure(dur, &ls, NULL).w + dp(10);
    float rowh = ph > text_line_height(&vs) ? ph : text_line_height(&vs);
    float y = r.y + r.h - dp(6) - rowh;
    if (it->views > 0) {
        char c[24];
        fmt_compact(it->views, c, sizeof c);
        snprintf(views, sizeof views, "\xE2\x96\xB6\xEF\xB8\x8E %s", c);      /* U+FE0E: not the emoji */
        text_draw(views, &vs, NULL, r.x + dp(7), y + (rowh - text_line_height(&vs)) / 2, 0xFFFFFFFFu);
    }
    float px = r.x + r.w - dp(7) - pw, py = y + (rowh - ph) / 2;
    gfx_rrect(rectf(px, py, pw, ph), rad(RAD_XS), 0x8C000000u);
    text_draw(dur, &ls, NULL, px + dp(5), py + dp(1), 0xFFFFFFFFu);
    focus_ring(r, radius, &f);
    gfx_pop_scale();
}

/* the card's text block: title Bold 12 sp (line 15 sp, 2 lines, 6 dp above), meta 10 sp TextMuted (2 dp above) */
static float card_text(int i, float x, float y, int draw)
{
    TextStyle ts = text_style(FS_TEXT, FW_BOLD), ms = text_style(FS_SUB, FW_REGULAR);
    TextBox tb = { CARD_W - dp(2), 2, TXT_LEFT };
    float h = dp(6);
    const char *title = hl.clips[i].title;
    if (title[0]) {
        TextMetrics m = text_measure(title, &ts, &tb);
        float nat = text_line_height(&ts), lh = (float)sp_px(15);
        float th = m.lines > 1 ? (float)(m.lines - 1) * lh + nat : nat;
        if (draw) {
            if (m.lines > 1) {
                float top = nat > 0 ? (lh - nat) * m.ascent / nat : 0;
                ts.line_h = lh;
                text_draw(title, &ts, &tb, x + dp(2), y + h - top, TV.c.text);
            } else {
                text_draw(title, &ts, &tb, x + dp(2), y + h, TV.c.text);
            }
        }
        h += th;
    }
    char meta[160];
    hl_meta(&hl.clips[i], hl.start_ms, meta, sizeof meta);
    TextBox mb = { CARD_W - dp(2), 1, TXT_LEFT };
    if (draw) text_draw(meta, &ms, &mb, x + dp(2), y + h + dp(2), TV.c.textMuted);
    h += dp(2) + text_line_height(&ms);
    return h;
}

static void hl_draw(void)
{
    float a = tween_value(&hl.fade);
    if (a <= 0.001f) return;
    gfx_tag("highlights");
    gfx_push_alpha(a);
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.to = 1;
    sh.n = 4;
    sh.s[0] = (GradStop){ 0.0f, 0x00000000u };
    sh.s[1] = (GradStop){ 0.45f, 0x99000000u };
    sh.s[2] = (GradStop){ 0.7f, ARGB(0xDD, TV.c.background) };
    sh.s[3] = (GradStop){ 1.0f, ARGB(0xF8, TV.c.background) };
    gfx_shade(rectf(0, 0, SCREEN_W, SCREEN_H), &sh);
    float slide = (1.0f - a) * SCREEN_H / 2;   /* slideInVertically { it / 2 } */
    TextStyle tt = text_style(18, FW_BOLD), hs = text_style(FS_TEXT, FW_REGULAR);
    float head_h = dp(12) + text_line_height(&tt) + text_line_height(&hs) + dp(12);
    float tile_h = CARD_W * 9.0f / 16.0f;
    float row_h = dp(72);
    if (hl.state == HLS_LIST) {
        float th = 0;
        for (int i = 0; i < hl.n; i++) {
            float h = card_text(i, 0, 0, 0);
            if (h > th) th = h;
        }
        row_h = tile_h + th;
    }
    float y = SCREEN_H - dp(28) - row_h - head_h + slide;
    text_draw(tr(S_player_highlights_title), &tt, NULL, PAD_X, y + dp(12), TV.c.text);
    TextBox hb = { SCREEN_W - 2 * PAD_X, 1, TXT_LEFT };
    text_draw(tr(S_player_highlights_hint), &hs, &hb, PAD_X, y + dp(12) + text_line_height(&tt), TV.c.textMuted);
    y += head_h;
    if (hl.state != HLS_LIST) {
        NoteKind k = hl.state == HLS_LOADING ? NOTE_LOADING : hl.state == HLS_EMPTY ? NOTE_EMPTY : NOTE_ERROR;
        w_status_note_ex(fid(&hl, 1, 0), k, tr(S_player_highlights_empty), tr(S_player_highlights_error),
                         hl.state == HLS_ERROR, rectf(PAD_X, y, 0, 0), hl.state == HLS_ERROR, hl.retry_pressed && keys_ok_down());
    } else {
        gfx_push_clip(rectf(0, y - dp(24), SCREEN_W, row_h + dp(48)));
        /* the focused card last, so its scale and glow lie above its neighbours */
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < hl.n; i++) {
                int f = i == hl.focus;
                if (f != pass) continue;
                float x = PAD_X + (float)i * (CARD_W + CARD_GAP) - hl.scroll;
                if (x > SCREEN_W || x + CARD_W < 0) continue;
                clip_tile(i, rectf(x, y, CARD_W, tile_h), f);
                card_text(i, x, y + tile_h, 1);
            }
        gfx_pop_clip();
    }
    gfx_pop_alpha();
    gfx_tag(NULL);
}

/* ---- bar button 12 ---- */

static int bar_buttons(PlayerBarButton *out, int max, int *slot)
{
    *slot = 12;
    if (player_multiview() || !hl.player_open || !hl.has_cur || !is_live(&hl.cur) || !pref_bool(PREF_pref_player_highlights) || max < 1)
        return 0;
    memset(&out[0], 0, sizeof out[0]);
    out[0].icon = IC_ic_highlights;
    out[0].label = S_player_btn_highlights;
    out[0].run = open_strip;
    return 1;
}

static const PlayerExt hl_ext = {
    .name = "highlights",
    .order = 45,
    .key = hl_key,
    .tick = hl_tick,
    .draw = hl_draw,
    .event = hl_event,
    .bar_buttons = bar_buttons,
};

REGISTER_INIT(highlights_init, INIT_SERVICES + 63);
int highlights_init(void)
{
    memset(&hl, 0, sizeof hl);
    player_register_ext(&hl_ext);
    return 0;
}

#ifdef SHRUG_DESKTOP
int hl__state(void) { return hl.open ? (int)hl.state : -1; }
int hl__count(void) { return hl.n; }
int hl__focus(void) { return hl.focus; }
int hl__from_live(void) { return hl.has_from; }
int hl__requests(void) { return hl.requests; }
void hl__open(void) { open_strip(); }
#endif
