/*
 * Content cards 1:1 (cards.h; theme.md 5.1-5.6, browse.md 0.4, home.md 3.6, player_vod.md 3.8).
 * Android sources: Widgets.kt L67-L268 (LiveBadge, ContentCard, WideCard, StreamCard, VodCard, ChannelCard, GameCard,
 * number/durationShort), VodSeen.kt (watched >= 90 %, dim/hide), ClipsCommon.kt L165-L180 (rank badge) and
 * ClipsStageScreen.kt L151-L157 (outlined stage number).
 *
 * Geometry in px at scale 1 (1 dp = 2 px, sp through text.h):
 *   WideCard   W x round(W * 9 / 16) picture (320 x 180), radius 12 dp, LIVE badge 6 dp in, pills bottom-left
 *              (6 dp in, 8 dp above a progress strip), strip 3 dp; info row 9 dp below: 24 dp avatar, 7 dp gap,
 *              name 12 sp Bold text / second line 10 sp textMuted, centred on the taller of the two. Badge and pills
 *              10 sp. Larger than Android's 10/8 sp, readable from 3 m (H1; scale.h).
 *              Pills (H5): viewers and clip views compact ("27K"); a stream's uptime only from 5 minutes on, a
 *              recording's length only when it has one. The LIVE badge only where the row mixes live and not live
 *              (cardrow.c sets hide_badge for a row of streams only).
 *   ChannelCard 96 dp circle + name 10 sp textMedium centred, 6 dp below.
 *   GameCard   96 dp x round(96 dp * 380 / 272) = 192 x 268, radius 12 dp, no text.
 * Only the picture scales with focus (tv-material Card); the info row and the channel name do not.
 * A dimmed card (seen clip, watched recording) is drawn into a group layer and copied at exactly 0.4 (Modifier.alpha
 * on the whole column, Widgets.kt L212); without render targets every primitive gets 0.4 instead.
 */
#include "cards.h"
#include "accent.h"
#include "app.h"
#include "clock.h"
#include "fmt.h"
#include "gfx.h"
#include "img.h"
#include "scale.h"
#include "text.h"
#include "theme.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* v1 append requested in docs/arch/archive/cr_P11.md 1; declared here until the integrator adds them to cards.h. */
int   card_vod_watched(const Item *it);
int   card_dimmed(const Item *it, const CardOpts *o);
/* shared with cardrow.c only (no header of its own: the package owns cards.c/cardrow.c, not a private header) */
void  card_draw_body(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed);
Rectf card_bounds(const Item *it, const CardOpts *o, float x, float y, int focused);
int   card_grown(FocusId id, int focused, int pressed);

#define WATCHED_PERCENT 90        /* VodSeen.WATCHED_PERCENT */
#define DIM_ALPHA 0.4f            /* Widgets.kt L212, ClipsCommon.kt seenAlpha */
#define PILL_BG 0xA6000000u       /* Color.Black.copy(alpha = 0.65f) */
#define WHITE 0xFFFFFFFFu

static int is_wide(const Item *it) { return !it || (it->kind != IT_CHANNEL && it->kind != IT_GAME); }

/* VodSeen.watched: not a clip, not stream/channel/game, resume progress >= 90 %; or the page found that it was watched
 * live (Item.seen). */
int card_vod_watched(const Item *it)
{
    if (!it) return 0;
    if (it->kind == IT_CLIP || it->kind == IT_STREAM || it->kind == IT_CHANNEL || it->kind == IT_GAME) return 0;
    return it->seen || it->progress_pct >= WATCHED_PERCENT;
}

/* VodCard's alpha (Widgets.kt L212): m.clipSeen || VodSeen.dimmed(mode, m). The clips feed sets clipSeen only while
 * pref_clips_seen = dim, VodSeen.dimmed needs pref_vods_seen = dim: CardOpts.dim carries "the setting of this row
 * says dim", Item.seen "this clip was opened before"; Item.dimmed forces it. Streams, channels, games never dim. */
int card_dimmed(const Item *it, const CardOpts *o)
{
    if (!it || it->kind == IT_STREAM || !is_wide(it)) return 0;
    if (it->dimmed) return 1;
    if (!o || !o->dim) return 0;
    return (it->kind == IT_CLIP && it->seen) || card_vod_watched(it);
}

static float wide_w(const CardOpts *o) { return dp(o && o->w_dp > 0 ? o->w_dp : 160.0f); }
/* Modifier.aspectRatio: height = (width / ratio).roundToInt() */
static float wide_h(float w) { return (float)lroundf(w * 9.0f / 16.0f); }

#define AVATAR_DP 24.0f
#define INFO_GAP_DP 9.0f          /* picture to info row */
#define UPTIME_MIN_S 300          /* a younger stream shows no uptime pill (H5) */

static TextStyle st_name(void) { return text_style(FS_TEXT, FW_BOLD); }
static TextStyle st_sub(void) { return text_style(FS_SUB, FW_REGULAR); }
static TextStyle st_channel(void) { return text_style(FS_SUB, FW_REGULAR); }

/* Height of the info row's content: Row(CenterVertically) of the avatar and the two text lines. */
static float info_h(void)
{
    TextStyle a = st_name(), b = st_sub();
    float col = text_line_height(&a) + text_line_height(&b);
    return col > dp(AVATAR_DP) ? col : dp(AVATAR_DP);
}

/* CardOpts.starts: two more lines under a channel's name, the planned start ("Today, 20:00") and the category */
static TextStyle st_when(void)
{
    TextStyle ts = st_channel();
    ts.weight = FW_BOLD;
    return ts;
}

float w_card_size(const Item *it, const CardOpts *o, float *h_card, float *h_total)
{
    float w, hc, ht;
    if (it && it->kind == IT_CHANNEL) {
        TextStyle ts = st_channel();
        w = dp(96);
        hc = dp(96);
        ht = hc + (o && o->show_info ? dp(6) + text_line_height(&ts) : 0);
        if (o && o->show_info && o->starts) {
            TextStyle tw = st_when();
            ht += dp(1) + text_line_height(&tw) + text_line_height(&ts);
        }
    } else if (it && it->kind == IT_GAME) {
        w = dp(96);
        hc = (float)lroundf(w * 380.0f / 272.0f);
        ht = hc;
        if (o && o->game_info) {
            TextStyle tn = text_style(FS_NOTE, FW_SEMIBOLD), tv = st_channel();
            ht += dp(6) + text_line_height(&tn) + dp(1) + text_line_height(&tv);
        }
    } else {
        w = wide_w(o);
        hc = wide_h(w);
        ht = hc + (o && o->show_info ? dp(INFO_GAP_DP) + info_h() : 0);
    }
    if (h_card) *h_card = hc;
    if (h_total) *h_total = ht;
    return w;
}

/* What a dimmed card's layer must hold: the column, and for a grown card (card_grown) the grown picture with its ring
 * (half outside the shape) and glow (gfx_glow pads 3 sigma, sigma = 0.577 * blur + 0.5). */
Rectf card_bounds(const Item *it, const CardOpts *o, float x, float y, int focused)
{
    float hc, ht;
    float w = w_card_size(it, o, &hc, &ht);
    float m = 0;
    if (focused) {
        float glow = dp(14);
        m = (w > hc ? w : hc) * (T.s.focusScale > 1 ? T.s.focusScale - 1 : 0) / 2 + dp(T.s.borderWidth) + 2;
        if (T.s.focusStyle == FOCUS_GLOW) m += 3 * (0.577f * glow + 0.5f);
    }
    return rectf(x - m, y - m, w + 2 * m, ht + 2 * m);
}

/* ---- pieces ---- */

/* LiveBadge (Widgets.kt L67-L72): 10 sp Bold on `live` (Android 8 sp, H1), radius 4 dp, padding 6 x 2 dp; white, dark
 * where the skin's red is light (T.on_live). */
static void live_badge(float x, float y)
{
    TextStyle ts = text_style(FS_LABEL, FW_BOLD);
    const char *s = tr(S_home_live_badge);
    float tw = ceilf(text_measure(s, &ts, NULL).w);
    gfx_rrect(rectf(x, y, tw + dp(12), text_line_height(&ts) + dp(4)), rad(RAD_XS), T.c.live);
    text_draw(s, &ts, NULL, x + dp(6), y + dp(2), T.on_live);
}

/* The rank badge of ClipPicture (ClipsCommon.kt L170-L177): 11 sp (14 sp big) ExtraBold; places 1-3 onAccent on
 * accent, the rest white on black 0.6; radius 4 dp; padding 7 dp (9 dp big) x 2 dp. */
static void rank_badge(int rank, float x, float y, int big)
{
    char s[16];
    SDL_snprintf(s, sizeof s, "%d", rank);
    TextStyle ts = text_style(big ? FS_SECTION : FS_NOTE, FW_EXTRABOLD);
    float tw = ceilf(text_measure(s, &ts, NULL).w), ph = dp(big ? 9 : 7);
    gfx_rrect(rectf(x, y, tw + 2 * ph, text_line_height(&ts) + dp(4)), rad(RAD_XS), rank <= 3 ? T.c.accent : 0x99000000u);
    text_draw(s, &ts, NULL, x + ph, y + dp(2), rank <= 3 ? T.c.onAccent : WHITE);
}

/* The bottom-left pills of WideCard (L169-L182): 10 sp SemiBold (Android 8 sp, H1) white on black 0.65, radius 4 dp,
 * padding 5 x 2 dp, 4 dp apart; empty texts are skipped. */
static void pills(const char *a, const char *b, Rectf pic, int progress)
{
    if (!a[0] && !b[0]) return;
    TextStyle ts = text_style(FS_LABEL, FW_SEMIBOLD);
    float h = text_line_height(&ts) + dp(4);
    float x = pic.x + dp(6), y = pic.y + pic.h - (progress > 0 ? dp(8) : dp(6)) - h;
    const char *t[2] = { a, b };
    for (int i = 0; i < 2; i++) {
        if (!t[i][0]) continue;
        float w = ceilf(text_measure(t[i], &ts, NULL).w) + dp(10);
        gfx_rrect(rectf(x, y, w, h), rad(RAD_XS), PILL_BG);
        text_draw(t[i], &ts, NULL, x + dp(5), y + dp(2), WHITE);
        x += w + dp(4);
    }
}

/* Resume strip (L183-L194): 3 dp at the bottom, track glass(0.25), fill accent x percent; clipped by the card's rounded
 * shape like the Card's content, so the rounded rect of the card is drawn through a clip of the band. */
static void progress_strip(Rectf pic, int pct)
{
    if (pct <= 0) return;
    if (pct > 100) pct = 100;
    Rectf band = rectf(pic.x, pic.y + pic.h - dp(3), pic.w, dp(3));
    gfx_push_clip(band);
    gfx_rrect(pic, rad(RAD_M), glass(0.25f));
    gfx_pop_clip();
    gfx_push_clip(rectf(band.x, band.y, (float)lroundf(pic.w * (float)pct / 100.0f), band.h));
    gfx_rrect(pic, rad(RAD_M), T.c.accent);
    gfx_pop_clip();
}

/* seed/label: the colourful placeholder of pref_placeholder_art - the name its colours come from
 * and the small text in its middle (NULL = none); with the option off the flat placeholder colour as before */
static ImgReq pic_req(Rectf r, float radius, int circle, unsigned group)
{
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    rq.w = (int)lroundf(r.w);
    rq.h = (int)lroundf(r.h);
    rq.radius = circle ? 0 : radius;
    rq.circle = circle;
    rq.group = group;
    rq.visible = 1;
    return rq;
}

static void picture(const char *url, Rectf r, float radius, int circle, unsigned group, const char *seed,
                    const char *label)
{
    ImgReq rq = pic_req(r, radius, circle, group);
    if (!accent_placeholder_art() || !seed) {
        img_draw(url, &rq, r, T.c.placeholder, 1);
        return;
    }
    ImgView v = img_get(url, &rq);   /* cards have no cross-fade: the picture as img_draw draws it, or the art */
    if (v.tex) gfx_tex(v.tex, v.src.w ? &v.src : NULL, r, 0xFFFFFFFFu);
    else placeholder_art(r, rq.radius, circle, seed, label);
}

static const char *display_name(const Item *it) { return it->name[0] ? it->name : it->login; }

static void info_row(const Item *it, float x, float y, float w, unsigned group, int stream_title)
{
    TextStyle a = st_name(), b = st_sub();
    float la = text_line_height(&a), lb = text_line_height(&b), h = info_h();
    float av = dp(AVATAR_DP), ax = x + dp(2), ay = y + dp(INFO_GAP_DP);
    picture(it->avatar, rectf(ax, ay + (float)lroundf((h - av) / 2), av, av), 0, 1, group, it->login, NULL);
    float tx = ax + av + dp(7), tw = w - dp(2) - av - dp(7);
    float ty = ay + (float)lroundf((h - la - lb) / 2);
    TextBox box = { tw > 1 ? tw : 1, 1, TXT_LEFT };
    text_draw(it->name[0] ? it->name : it->login, &a, &box, tx, ty, T.c.text);
    const char *sub = it->kind == IT_STREAM && !(stream_title && it->title[0]) ? it->game : it->title;
    text_draw(sub, &b, &box, tx, ty + la, T.c.textMuted);
}

/* the channel page's info row (CardOpts.own_channel): title, and when it was published ("3 days ago"); no avatar and
 * no name, which every card of the page would repeat (H21) */
static void info_row_own(const Item *it, float x, float y, float w)
{
    TextStyle a = st_name(), b = st_sub();
    float la = text_line_height(&a), lb = text_line_height(&b), h = info_h();
    float tx = x + dp(2), tw = w - dp(4);
    float ty = y + dp(INFO_GAP_DP) + (float)lroundf((h - la - lb) / 2);
    TextBox box = { tw > 1 ? tw : 1, 1, TXT_LEFT };
    char when[64] = "";
    if (it->published_ms > 0) fmt_ago(it->published_ms, wall_ms(), when, sizeof when);
    text_draw(it->title[0] ? it->title : display_name(it), &a, &box, tx, ty, T.c.text);
    if (when[0]) text_draw(when, &b, &box, tx, ty + la, T.c.textMuted);
}

/* A stream's uptime pill changes every minute (StreamCard reads the minute tick, L202): one frame at the next
 * minute of its uptime. Under 5 minutes ("0:03 h") it says nothing and is left out (H5); the frame at minute 5
 * brings it. */
static void uptime_text(const Item *it, char *out, size_t n)
{
    int64_t now = wall_ms();
    out[0] = 0;
    if (it->started_ms > 0 && now >= it->started_ms) {
        int64_t into = (now - it->started_ms) % 60000;
        app_redraw_at(app_now() + (Uint32)(60000 - into));
    }
    if (it->started_ms <= 0 || now - it->started_ms < (int64_t)UPTIME_MIN_S * 1000) return;
    fmt_uptime_short(it->started_ms, now, out, n);
}

/* the focused stream card's picture for card_focused_pic; frame 0 = none, or not all of it was on the screen */
static struct { Uint64 frame; char url[400]; ImgReq rq; Rectf at; } focus_pic;

static void note_pic(const char *url, Rectf pic, unsigned group)
{
    Rectf at = gfx_frame_rect(pic);
    focus_pic.frame = fabsf(at.w * pic.h - at.h * pic.w) < 2 * pic.w ? app_perf()->frames : 0;
    focus_pic.rq = pic_req(pic, rad(RAD_M), 0, group);
    focus_pic.at = at;
    snprintf(focus_pic.url, sizeof focus_pic.url, "%s", url);
}

static void wide_card(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed)
{
    float w = wide_w(o), hc = wide_h(w);
    Rectf pic = rectf(x, y, w, hc);
    unsigned group = o ? o->img_group : 0;
    int stream = it->kind == IT_STREAM;
    int pct = !stream && it->progress_pct > 0 && (!o || o->show_progress) ? it->progress_pct : 0;
    char a[40] = "", b[40] = "", url[400];

    if (stream) {
        fmt_compact(it->viewers, a, sizeof a);                    /* "27K" instead of "27.020" (H5) */
        uptime_text(it, b, sizeof b);
    } else if (it->kind == IT_VOD || it->kind == IT_CLIP) {
        if (it->duration_s > 0) fmt_hms(it->duration_s, a, sizeof a);   /* Movie.durationText = TimeUtil.hms */
        if (it->kind == IT_CLIP && it->views > 0) fmt_compact(it->views, b, sizeof b);
    }

    FocusLook f = focus_fx(id, FX_CARD, focused, pressed);
    gfx_push_scale(pic.x + pic.w / 2, pic.y + pic.h / 2, f.scale);
    focus_glow(pic, rad(RAD_M), &f);
    item_card_pic_url(it->thumb, (int)lroundf(pic.w), (int)lroundf(pic.h), url, sizeof url);   /* #493 */
    picture(url, pic, rad(RAD_M), 0, group, it->login, display_name(it));
    if (stream && focused) note_pic(url, pic, group);
    if (stream && !(o && o->hide_badge)) live_badge(pic.x + dp(6), pic.y + dp(6));
    else if (!stream && o && o->show_rank && it->rank > 0) rank_badge(it->rank, pic.x + dp(6), pic.y + dp(6), 0);
    pills(a, b, pic, pct);
    progress_strip(pic, pct);
    focus_ring(pic, rad(RAD_M), &f);
    gfx_pop_scale();

    if (o && o->show_info && o->own_channel && !stream) info_row_own(it, x, y + hc, w);
    else if (o && o->show_info) info_row(it, x, y + hc, w, group, o->stream_title);
}

static void channel_card(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed)
{
    float d = dp(96), r = d / 2, cx = x + r, cy = y + r;
    FocusLook f = focus_fx(id, FX_CARD, focused, pressed);
    gfx_push_scale(cx, cy, f.scale);
    focus_glow(rectf(x, y, d, d), r, &f);
    picture(it->avatar[0] ? it->avatar : it->thumb, rectf(x, y, d, d), 0, 1, o ? o->img_group : 0, it->login, NULL);
    focus_ring_circle(cx, cy, r, &f);
    gfx_pop_scale();
    if (!o || !o->show_info) return;
    TextStyle ts = st_channel();
    TextBox box = { d, 1, TXT_CENTER };
    text_draw(it->name[0] ? it->name : it->login, &ts, &box, x, y + d + dp(6), T.c.textMedium);
    if (!o->starts || it->started_ms <= 0) return;
    TextStyle tw = st_when();
    float ty = y + d + dp(6) + text_line_height(&ts) + dp(1);
    char when[64];
    fmt_when(it->started_ms, wall_ms(), pref_str(PREF_pref_clock_time_format), when, sizeof when);
    text_draw(when, &tw, &box, x, ty, T.c.text);
    text_draw(it->game[0] ? it->game : it->title, &ts, &box, x, ty + text_line_height(&tw), T.c.textMuted);
}

static void game_card(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed)
{
    float hc;
    float w = w_card_size(it, o, &hc, NULL);
    Rectf pic = rectf(x, y, w, hc);
    char url[400];
    FocusLook f = focus_fx(id, FX_CARD, focused, pressed);
    gfx_push_scale(pic.x + pic.w / 2, pic.y + pic.h / 2, f.scale);
    focus_glow(pic, rad(RAD_M), &f);
    item_pic_url(it->box_art[0] ? it->box_art : it->thumb, 272, 380, url, sizeof url);   /* Movie.setBoxArtUrl */
    const char *game = it->name[0] ? it->name : it->game;
    picture(url, pic, rad(RAD_M), 0, o ? o->img_group : 0, game, o && o->game_info ? NULL : game);
    focus_ring(pic, rad(RAD_M), &f);
    gfx_pop_scale();
    if (o && o->game_info) {          /* the browse page: name and viewers like Twitch's directory */
        TextStyle tn = text_style(FS_NOTE, FW_SEMIBOLD), tv = st_channel();
        TextBox one = { w, 1, TXT_LEFT };
        float ty = y + hc + dp(6);
        text_draw(it->name[0] ? it->name : it->game, &tn, &one, x, ty, T.c.text);
        if (it->viewers > 0) {
            /* compact like Twitch's directory ("539K Zuschauer"): the plural's words after its number */
            char v[96], num[24], out[128];
            TRP(v, sizeof v, P_category_viewers, it->viewers, TA_D(it->viewers));
            fmt_compact(it->viewers, num, sizeof num);
            const char *rest = strchr(v, ' ');
            snprintf(out, sizeof out, "%s%s", num, rest ? rest : "");
            text_draw(out, &tv, &one, x, ty + text_line_height(&tn) + dp(1), T.c.textMedium);
        }
    }
}

/* ContentCard (L97-L104): STREAM -> StreamCard, CHANNEL -> ChannelCard, GAME -> GameCard, else VodCard. */
void card_draw_body(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed)
{
    if (!it) return;
    if (it->kind == IT_CHANNEL) channel_card(id, it, o, x, y, focused, pressed);
    else if (it->kind == IT_GAME) game_card(id, it, o, x, y, focused, pressed);
    else wide_card(id, it, o, x, y, focused, pressed);
}

/* Whether a card draws outside its column: focused, or still shrinking after it lost the focus (FOCUS_OUT_MS; an
 * unfocused card has no ring or glow, only the scale). focus_fx with the arguments the body passes is idempotent
 * within a frame, so asking first changes nothing. Without this a dimmed card that just lost the focus was cut at its
 * resting column by its group layer for 300 ms (verifier P11, 2026-12-01). */
int card_grown(FocusId id, int focused, int pressed)
{
    if (focused) return 1;
    return focus_fx(id, FX_CARD, 0, pressed).scale > 1.0005f;
}

/* The card drawn focused in the last frame: the red key toggles its favourite (colorkeys.c) */
static Item focus_it;
static Uint64 focus_frame;

int card_focused_item(Item *out)
{
    Uint64 f = app_perf()->frames;
    if (!focus_frame || focus_frame + 1 < f) return 0;
    if (out) *out = focus_it;
    return 1;
}

/* The card drawn focused in this frame (the key legend draws after the page, keyhints.c): unlike
 * card_focused_item it is 0 in the first frame after the focus went to a button */
int card_focused_now(Item *out)
{
    if (!focus_frame || focus_frame != app_perf()->frames) return 0;
    if (out) *out = focus_it;
    return 1;
}

int card_focused_pic(const char *login, char *url, size_t n, ImgReq *rq, Rectf *at)
{
    if (!focus_pic.frame || focus_pic.frame + 1 < app_perf()->frames || strcmp(focus_it.login, login)) return 0;
    snprintf(url, n, "%s", focus_pic.url);
    *rq = focus_pic.rq;
    *at = focus_pic.at;
    return 1;
}

void w_card(FocusId id, const Item *it, const CardOpts *o, float x, float y, int focused, int pressed)
{
    if (focused && it) { focus_it = *it; focus_frame = app_perf()->frames; if (!focus_frame) focus_frame = 1; }
    if (!it) return;
    img_lead(focused);               /* its pictures load before the rest of the row */
    /* a dimmed card lights up to full opacity with its focus (focus amount t, idempotent within the frame): the
       focus look at 0.4 was hardly visible on a seen clip (H9) */
    float alpha = card_dimmed(it, o) ? DIM_ALPHA + (1.0f - DIM_ALPHA) * focus_fx(id, FX_CARD, focused, pressed).t : 1.0f;
    if (alpha >= 0.999f) {
        card_draw_body(id, it, o, x, y, focused, pressed);
        img_lead(0);
        return;
    }
    int layered = gfx_layer_begin(card_bounds(it, o, x, y, card_grown(id, focused, pressed)));
    if (!layered) gfx_push_alpha(alpha);
    card_draw_body(id, it, o, x, y, focused, pressed);
    if (!layered) gfx_pop_alpha();
    gfx_layer_end(alpha, 1.0f);
    img_lead(0);
}

/* Rank numbers.
 *  outlined = 0: the rank badge of ClipPicture with its top-left at (x, y); h_px is the text size in px (22 = 11 sp,
 *                28 = 14 sp "big"; 0 = 11 sp); scaled by textScale like any sp.
 *  outlined = 1: the stage number of ClipsStageScreen (L151-L157): 74 sp Black (Inter's heaviest file is ExtraBold,
 *                which Compose's FontMatcher also picks), line height 60 sp, textMuted, drawn as a 4 px stroke
 *                (TextStyle(drawStyle = Stroke(4f))); (x, y) = top-left of its line box, h_px the text size in px
 *                (0 = 74 sp). text.h has no stroke style: the outline is drawn as copies around a ring of 2 px (8
 *                directions) and the inside is filled with the page background (cr_P11.md 2 asks for a real stroke). */
void card_rank(int rank, float x, float y, float h_px, int outlined)
{
    if (rank <= 0) return;
    if (!outlined) {
        rank_badge(rank, x, y, h_px >= (float)sp_px(14) - 0.5f && h_px > 0);
        return;
    }
    char s[16];
    SDL_snprintf(s, sizeof s, "%d", rank);
    TextStyle ts = text_style(74, FW_EXTRABOLD);
    if (h_px > 0) ts.px = (int)lroundf(h_px);
    ts.line_h = (float)text_px(&ts) * 60.0f / 74.0f;
    static const float dir[8][2] = { { 1, 0 }, { 0.707f, 0.707f }, { 0, 1 }, { -0.707f, 0.707f }, { -1, 0 },
                                     { -0.707f, -0.707f }, { 0, -1 }, { 0.707f, -0.707f } };
    for (int i = 0; i < 8; i++) text_draw(s, &ts, NULL, x + 2 * dir[i][0], y + 2 * dir[i][1], T.c.textMuted);
    text_draw(s, &ts, NULL, x, y, T.c.background);
}
