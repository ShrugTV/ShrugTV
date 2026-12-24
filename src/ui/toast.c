/*
 * Glass toasts (login_misc.md 6.3, settings.md 4.8): kt/notification/ToastNotification.kt with
 * res/layout/toast_notification_card(_detailed).xml and res/drawable/notice_card.xml, drawn above every screen.
 *
 * Card for every layout: the note stack's glass box (ns_box: the same card in the player and outside it,
 *; Android: #EB16161C with a 1 dp #1FFFFFFF stroke, radius 16 dp). Texts are TextViews: no letter
 * spacing (tracking 0), white.
 *   HINT / SYSTEM  LAYOUT_PLAIN: min width 150 dp, padding 16 x 10 dp, Inter SemiBold font_sp (default 20 sp)
 *   MINIMAL        LAYOUT_LIVE_TEXT: notice_is_live (or ToastSpec.text) with the channel name in the skin's accent
 *   DETAILED       avatar 44 dp circle, 12 dp gap, "<name> is live" Bold (max 320 dp, 1 line, ellipsis) and the
 *                  stream title 12 sp #ADADB8 (2 dp below, max 320 dp, 1 line); padding 14/18 x 12 dp; without an
 *                  avatar address the avatar slot folds away (18 dp on both sides,: was a 44 dp
 *                  hole)
 * Position 0..6 = Gravity TOP|START ... BOTTOM|END, 48 dp from every edge it touches (TOAST_EDGE, the TV's safe
 * margin); 3 = centred and moved down by the same. anything else = 1 (top middle). HINT and
 * SYSTEM sit bottom middle (5). Android has a 30 dp y offset and no x offset at all (ToastNotification.kt L127 tests
 * `gravity and Gravity.CENTER_HORIZONTAL != 0`, a bit of LEFT and RIGHT too), so its corner toasts stuck to the
 * screen edge.
 *
 * Queue (login_misc-v5, decided by the author 2026-12-08: one after the other): one toast at a
 * time, each for its full duration_ms from the moment it is shown (TOAST_QUEUE_POLICY 1), so when several channels
 * go live in one poll every toast is seen. Android's effective behaviour stays as policy 0 for comparison: its
 * NotificationManager shows one toast at a time for LENGTH_LONG (3.5 s) and the app's CountDownTimer cancels a toast
 * duration_ms after it was CREATED, so a queued toast whose timer ran out while it waited is removed unseen, and a
 * shown one ends at min(shown + 3.5 s, created + duration).
 * pref_notification_animation is stored but never read by ToastNotification: every toast uses the system toast fade
 * (toast_enter/toast_exit: alpha over config_longAnimTime 500 ms, decelerate / accelerate quad - from AOSP, not
 * measured on the Fire TV), whatever ToastSpec.animation says.
 * Deviations: SYSTEM (Android's plain Toast.makeText for "phone connected" and hub notify) is drawn as the plain glass
 * card bottom middle for 3.5 s (login_misc-v6, the spec's recommendation); ToastSpec.tag drops a toast while one
 * with the same tag is queued or shown (Android has no tags; one toast per channel, home-38).
 * Note stack (notestack.h): in a frame whose screen opened the stack (the player) the toast takes
 * the next slot there instead of its position, at most NS_MAX_W wide (its texts wrap or end in an ellipsis), in the
 * shared glass box, faded in over NS_FADE_MS. While the screen's own notes fill the stack a queued toast waits.
 */
#include "toast.h"
#include "anim.h"
#include "app.h"
#include "gfx.h"
#include "img.h"
#include "notestack.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

#ifndef TOAST_QUEUE_POLICY
#define TOAST_QUEUE_POLICY 1          /* 1 = each for its duration; 0 = Android (timer from
                                         creation, 3.5 s cap) */
#endif

#define TOAST_LONG_MS 3500            /* Toast.LENGTH_LONG */
#define TOAST_FADE_MS 500             /* config_longAnimTime of the system toast animation (AOSP) */
#define TOAST_QMAX 8
#define TOAST_EDGE dp(48)             /* the margin to every edge a toast touches (file head) */
#define TITLE_GREY 0xFFADADB8u

typedef struct {
    ToastLayout layout;
    int position, font_sp;
    char name[96], text[400], title[300], url[512], tag[96];
    Uint32 created, cancel_at;        /* cancel_at 0 = no timer */
    Uint32 shown_at, hide_at;
    int has_timer;
} Toast;

static Toast queue[TOAST_QMAX];
static int nq;
static Toast cur, gone;               /* the toast on screen and the one fading out */
static int has_cur, has_gone;
static Uint32 gone_at;

static float cap_w;                  /* the stack's width while a toast is laid out for it, 0 = none */

static void cpy(char *d, size_t n, const char *s) { snprintf(d, n, "%s", s ? s : ""); }

static int same_tag(const Toast *t, const char *tag) { return tag[0] && !strcmp(t->tag, tag); }

static Uint32 hide_time(const Toast *t, Uint32 now)
{
#if TOAST_QUEUE_POLICY == 1
    (void)now;
    return t->shown_at + (Uint32)(t->has_timer ? (int)(t->cancel_at - t->created) : TOAST_LONG_MS);
#else
    Uint32 end = now + TOAST_LONG_MS;
    if (t->has_timer && (Sint32)(t->cancel_at - end) < 0) end = t->cancel_at;
    return end;
#endif
}

static void next_deadline(void)
{
    Uint32 now = app_now(), best = 0;
    int any = 0;
    if (has_cur) { best = cur.hide_at; any = 1; }
#if TOAST_QUEUE_POLICY == 0
    for (int i = 0; i < nq; i++)
        if (queue[i].has_timer && (!any || (Sint32)(queue[i].cancel_at - best) < 0)) { best = queue[i].cancel_at; any = 1; }
#endif
    if (any) app_dirty_at((Sint32)(best - now) > 0 ? best : now);
}

/* the formatted first line: Android's formatIsNowLive / formatPlain */
static int formatted_empty(const ToastSpec *t)
{
    if (t->layout == TOAST_MINIMAL || t->layout == TOAST_DETAILED) return 0;   /* "%1$s is live" is never empty */
    return !t->text || !t->text[0];
}

void toast_show(const ToastSpec *t)
{
    if (!t || formatted_empty(t)) return;                 /* ToastNotification.kt: no toast for an empty text */
    const char *tag = t->tag ? t->tag : "";
    if (tag[0]) {
        if (has_cur && same_tag(&cur, tag)) return;
        for (int i = 0; i < nq; i++) if (same_tag(&queue[i], tag)) return;
    }
    if (nq == TOAST_QMAX) { memmove(queue, queue + 1, sizeof queue[0] * (TOAST_QMAX - 1)); nq--; }
    Toast *q = &queue[nq++];
    memset(q, 0, sizeof *q);
    q->layout = t->layout;
    q->position = t->layout == TOAST_HINT || t->layout == TOAST_SYSTEM ? 5
                : (t->position >= 0 && t->position <= 6 ? t->position : 1);
    q->font_sp = t->font_sp > 0 ? t->font_sp : 20;
    cpy(q->name, sizeof q->name, t->name);
    cpy(q->text, sizeof q->text, t->text);
    cpy(q->title, sizeof q->title, t->title);
    cpy(q->url, sizeof q->url, t->avatar_url);
    cpy(q->tag, sizeof q->tag, tag);
    q->created = app_now();
    q->has_timer = t->layout != TOAST_SYSTEM && t->duration_ms > 0;
    q->cancel_at = q->created + (Uint32)(q->has_timer ? t->duration_ms : 0);
    app_dirty();
    next_deadline();
}

void toast_hint(const char *text, int ms)
{
    ToastSpec t;
    memset(&t, 0, sizeof t);
    t.layout = TOAST_HINT;
    t.text = text;
    t.duration_ms = ms;
    t.font_sp = 20;
    toast_show(&t);
}

void toast_system(const char *text)
{
    ToastSpec t;
    memset(&t, 0, sizeof t);
    t.layout = TOAST_SYSTEM;
    t.text = text;
    t.font_sp = 20;
    toast_show(&t);
}

void toast_clear(void)
{
    nq = 0;
    if (has_cur) { gone = cur; has_gone = 1; gone_at = app_now(); has_cur = 0; }
    app_dirty();
}

int toast_active(void) { return has_cur || nq > 0 || has_gone; }

int toast_tick(Uint32 now)
{
    int changed = 0;
#if TOAST_QUEUE_POLICY == 0
    /* a queued toast whose timer ran out is cancelled before it was ever shown */
    for (int i = 0; i < nq;)
        if (queue[i].has_timer && (Sint32)(now - queue[i].cancel_at) >= 0) {
            memmove(queue + i, queue + i + 1, sizeof queue[0] * (size_t)(nq - i - 1));
            nq--;
        } else i++;
#endif
    if (has_cur && (Sint32)(now - cur.hide_at) >= 0) {
        gone = cur; has_gone = 1; gone_at = now; has_cur = 0;
        changed = 1;
    }
    /* the player's own notes fill the stack: the toast waits (toast_draw wakes the loop once a slot is free) */
    if (!has_cur && nq > 0 && ns_last_busy() < NS_MAX) {
        cur = queue[0];
        memmove(queue, queue + 1, sizeof queue[0] * (size_t)(nq - 1));
        nq--;
        has_cur = 1;
        cur.shown_at = now;
        cur.hide_at = hide_time(&cur, now);
        changed = 1;
    }
    if (has_gone && now - gone_at >= TOAST_FADE_MS) { has_gone = 0; changed = 1; }
    if (has_cur && now - cur.shown_at < TOAST_FADE_MS) changed = 1;
    if (has_gone) changed = 1;
    if (changed) next_deadline();
    return changed;
}

/* ---- drawing ---- */

static TextStyle tv_style(float sp, int weight)
{
    TextStyle s = text_style(sp, weight);
    s.tracking = 0;                   /* TextView: no letter spacing */
    return s;
}

/* "%1$s is live" (or the toast's own line) split around the name, so the name can take the accent colour
 * (formatIsNowLive). */
static void live_parts(const Toast *t, char *pre, size_t pn, char *post, size_t sn)
{
    char full[512];
    if (t->text[0]) cpy(full, sizeof full, t->text);
    else TRF(full, sizeof full, S_notice_is_live, TA_S("\x01"));
    char *m = strchr(full, '\x01');
    if (!m) { cpy(pre, pn, full); post[0] = 0; return; }
    *m = 0;
    cpy(pre, pn, full);
    cpy(post, sn, m + 1);
}

typedef struct { float w, h; } Size;

/* Draws (or only measures, draw = 0) the "<name> is live" line: name in accent, rest white; max_w 0 = no limit. */
static Size live_line(const Toast *t, const TextStyle *st, float x, float y, float max_w, int draw)
{
    char pre[256], post[256];
    live_parts(t, pre, sizeof pre, post, sizeof post);
    float pw = text_measure(pre, st, NULL).w, nw = text_measure(t->name, st, NULL).w;
    float sw = text_measure(post, st, NULL).w;
    Size s = { pw + nw + sw, text_line_height(st) };
    if (max_w > 0 && s.w > max_w) s.w = max_w;
    if (!draw) return s;
    float xx = x, left = max_w > 0 ? max_w : 1e9f;
    const char *part[3] = { pre, t->name, post };
    float pwid[3] = { pw, nw, sw };
    for (int i = 0; i < 3 && left > 0; i++) {
        if (!part[i][0]) continue;
        Argb c = i == 1 ? T.c.accent : 0xFFFFFFFFu;
        if (pwid[i] <= left) { text_draw(part[i], st, NULL, xx, y, c); xx += pwid[i]; left -= pwid[i]; }
        else { TextBox b = { left, 1, TXT_LEFT }; text_draw(part[i], st, &b, xx, y, c); left = 0; }
    }
    return s;
}

/* the toast window wraps up to the screen width; in the stack up to its width */
static float max_text_w(void) { return cap_w > 0 ? cap_w - dp(32) : SCREEN_W - dp(32); }
static float col_max_w(void) { return cap_w > 0 && cap_w - dp(88) < dp(320) ? cap_w - dp(88) : dp(320); }

static Size card_size(const Toast *t)
{
    Size s;
    if (t->layout == TOAST_DETAILED) {
        TextStyle a = tv_style((float)t->font_sp, FW_BOLD), b = tv_style(12, FW_REGULAR);
        Size l1 = live_line(t, &a, 0, 0, col_max_w(), 0);
        float w2 = t->title[0] ? text_measure(t->title, &b, NULL).w : 0;
        if (w2 > col_max_w()) w2 = col_max_w();
        float col_w = l1.w > w2 ? l1.w : w2;
        float col_h = l1.h + dp(2) + text_line_height(&b);
        float av = t->url[0] ? dp(44) : 0;               /* no avatar: the slot folds away (file head) */
        s.w = (av > 0 ? dp(14) + av + dp(12) : dp(18)) + col_w + dp(18);
        s.h = dp(12) + (col_h > av ? col_h : av) + dp(12);
        return s;
    }
    TextStyle st = tv_style((float)t->font_sp, FW_SEMIBOLD);
    float tw, th;
    if (t->layout == TOAST_MINIMAL) {
        Size l = live_line(t, &st, 0, 0, cap_w > 0 ? max_text_w() : 0, 0);
        tw = l.w; th = l.h;
    } else {
        TextBox box = { max_text_w(), 0, TXT_LEFT };
        TextMetrics m = text_measure(t->text, &st, &box);
        tw = m.w; th = m.h;
    }
    s.w = tw + dp(32);
    if (s.w < dp(150)) s.w = dp(150);
    s.h = th + dp(20);
    return s;
}

static Rectf place(const Toast *t, Size s)
{
    float x, y;
    int p = t->position;
    if (p == 0 || p == 4) x = TOAST_EDGE;
    else if (p == 2 || p == 6) x = SCREEN_W - TOAST_EDGE - s.w;
    else x = (SCREEN_W - s.w) / 2;
    if (p <= 2) y = TOAST_EDGE;
    else if (p == 3) y = (SCREEN_H - s.h) / 2 + TOAST_EDGE;
    else y = SCREEN_H - TOAST_EDGE - s.h;
    return rectf(x, y, s.w, s.h);
}

static void draw_toast(const Toast *t, float alpha)
{
    if (alpha <= 0) return;
    Size s = card_size(t);
    Rectf r;
    if (cap_w > 0) {
        if (!ns_place(s.w, s.h, &r)) return;     /* the stack is full: the screen's notes go first */
    } else {
        r = place(t, s);
    }
    gfx_tag("toast");
    gfx_push_alpha(alpha);
    ns_box(r, 1.0f);                         /* the same glass in the player's stack and outside it */
    if (t->layout == TOAST_DETAILED) {
        TextStyle a = tv_style((float)t->font_sp, FW_BOLD), b = tv_style(12, FW_REGULAR);
        float col_h = text_line_height(&a) + dp(2) + text_line_height(&b);
        float inner = s.h - dp(24);
        float ax = r.x + (t->url[0] ? dp(14) : dp(18)), ay = r.y + dp(12) + (inner - dp(44)) / 2;
        if (t->url[0]) {
            ImgReq rq;
            memset(&rq, 0, sizeof rq);
            rq.w = rq.h = (int)dp(44);
            rq.circle = 1;
            rq.tick = IMG_TICK_DAY;      /* Glide signature: the day of the year */
            rq.visible = 1;
            img_draw(t->url, &rq, rectf(ax, ay, dp(44), dp(44)), 0, 1.0f);
        }
        float cx = ax + (t->url[0] ? dp(44) + dp(12) : 0), cy = r.y + dp(12) + (inner - col_h) / 2;
        live_line(t, &a, cx, cy, col_max_w(), 1);
        if (t->title[0]) {
            TextBox tb = { col_max_w(), 1, TXT_LEFT };
            text_draw(t->title, &b, &tb, cx, cy + text_line_height(&a) + dp(2), TITLE_GREY);
        }
    } else {
        TextStyle st = tv_style((float)t->font_sp, FW_SEMIBOLD);
        if (t->layout == TOAST_MINIMAL) live_line(t, &st, r.x + dp(16), r.y + dp(10), cap_w > 0 ? max_text_w() : 0, 1);
        else {
            TextBox box = { max_text_w(), 0, TXT_LEFT };
            text_draw(t->text, &st, &box, r.x + dp(16), r.y + dp(10), 0xFFFFFFFFu);
        }
    }
    gfx_pop_alpha();
    gfx_tag(NULL);
}

void toast_draw(void)
{
    Uint32 now = app_now();
    int stack = ns_active(), busy = ns_count(), was_busy = ns_last_busy();
    float fade = stack ? NS_FADE_MS : TOAST_FADE_MS;
    cap_w = stack ? NS_MAX_W : 0;
    int still = anim_still();
    if (has_gone && !still) {
        float f = (float)(now - gone_at) / fade;
        if (f < 1) { draw_toast(&gone, 1 - f * f); app_animating(); }      /* accelerate_quad */
    }
    if (has_cur) {
        float f = (float)(now - cur.shown_at) / fade;
        if (f < 1 && !still) { draw_toast(&cur, 1 - (1 - f) * (1 - f)); app_animating(); }   /* decelerate_quad */
        else draw_toast(&cur, 1);
    }
    cap_w = 0;
    ns_frame_end(busy);
    if (was_busy >= NS_MAX && ns_last_busy() < NS_MAX && nq > 0) app_dirty();   /* a slot is free: the queue moves */
}

#ifdef SHRUG_DESKTOP
/* testdrive / gallery support (dev_overlays.c): the rect of the toast on screen, 0 = none */
int toast_debug_rect(Rectf *out)
{
    if (!has_cur) return 0;
    *out = place(&cur, card_size(&cur));
    return 1;
}
int toast_debug_queued(void) { return nq; }
#endif
