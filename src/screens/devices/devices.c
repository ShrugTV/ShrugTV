/*
 * "Connected devices" (P30; companion.md 2.5, login_misc.md 9, companion-6, login_misc-19; Android
 * companion/CompanionDevicesActivity.kt, Companion.forget/disconnectAll).
 *
 * NAV_DEVICES (settings row pref_companion_devices): the phones and computers pairing.c remembers, last used first,
 * each with "Last used <ago> · paired <ago>" (DateUtils relative time, minute resolution). OK on a device arms it
 * (the second line turns into companion_devices_confirm in #FF8A80) for 4 s; OK again forgets it (pair_forget: its
 * connection ends with the server restart). "Forget all devices" (only while the list is not empty) forgets all.
 * The first device has the focus when the screen opens; without devices nothing is focusable. Back closes.
 * Improvement kept invisible: the list also refreshes when a phone pairs while the screen is open (EV_COMPANION 2);
 * Android reads it once and after each removal.
 *
 * Look (measured on the emulator, ref/shots/p30_devices*.png): black 80 %; a centred 620 dp surface column (radius
 * r(20), padding 28 dp, spacing 12 dp): title 22 sp ExtraBold, hint 13 sp textMedium, the empty text 14 sp textMuted
 * with 12 dp above and below, the list (at most 320 dp high, 4 dp padding above and below, rows 4 dp apart), then the
 * button (BTN_DIALOG: glass 0.14 / text, focused ink / background, scale 1.1). A row is a tv ListItem: 64 dp, 16 dp
 * inside, radius 8 dp, transparent, focused surfaceHigh with the focus stroke at r(10), no scale; name 15 sp
 * SemiBold text, the second line 12 sp textMuted, both with the ListItem's 0.2 sp letter spacing.
 */
#include "app.h"
#include "events.h"
#include "focus.h"
#include "gfx.h"
#include "httpd.h"
#include "fmt.h"
#include "jw.h"
#include "keys.h"
#include "reg.h"
#include "scr.h"
#include "sj.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "clock.h"
#include "tr.h"
#include "widgets.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEV 16
#define ARM_MS 4000

typedef struct {
    char id[24];
    char name[128];
    long long paired, seen;
} Dev;

typedef struct {
    Dev d[MAX_DEV];
    int n;
    int focus;                    /* 0..n-1 a device, n = the button; -1 nothing focusable */
    char armed[24];               /* "" = none */
    Uint32 armed_at;
    float scroll;                 /* list scroll in px */
} Devs;

extern const ScreenDef devices_def;

static void load(Devs *v)
{
    JsonW w;
    jw_init(&w, 0);
    pair_devices(&w);
    Sj *a = sj_parse(jw_cstr(&w));
    jw_free(&w);
    v->n = 0;
    for (Sj *e = a ? a->child : NULL; e && v->n < MAX_DEV; e = e->next) {
        Dev *d = &v->d[v->n++];
        snprintf(d->id, sizeof d->id, "%s", sj_str(e, "id"));
        snprintf(d->name, sizeof d->name, "%s", sj_str(e, "name"));
        d->paired = sj_num(e, "paired");
        d->seen = sj_num(e, "seen");
    }
    sj_free(a);
    if (v->focus > v->n || v->focus < 0) v->focus = v->n > 0 ? 0 : -1;
    if (v->n == 0) v->focus = -1;
    int still = 0;
    for (int i = 0; i < v->n; i++) still |= !strcmp(v->d[i].id, v->armed);
    if (!still) v->armed[0] = 0;
}

static void dev_enter(Screen *s, const void *arg)
{
    (void)arg;
    Devs *v = s->st;
    v->focus = 0;
    load(v);
}

static void forget(Devs *v, const char *id)
{
    pair_forget(id);
    v->armed[0] = 0;
    load(v);
    app_dirty();
}

static int dev_key(Screen *s, const KeyEv *k)
{
    Devs *v = s->st;
    switch (k->code) {
    case K_BACK:
        if (k->act == KA_DOWN) nav_pop();
        return 1;
    case K_UP:
        if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
        if (v->focus > 0) { v->focus--; app_dirty(); }
        return 1;
    case K_DOWN:
        if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
        if (v->focus >= 0 && v->focus < v->n) { v->focus++; app_dirty(); }
        return 1;
    case K_OK: case K_ENTER:
        if (k->act != KA_CLICK || v->focus < 0) return 1;
        if (v->focus == v->n) {               /* "Forget all devices" */
            forget(v, NULL);
            return 1;
        }
        if (!strcmp(v->armed, v->d[v->focus].id)) {
            char id[24];
            snprintf(id, sizeof id, "%s", v->armed);
            forget(v, id);
            if (v->focus > v->n) v->focus = v->n;
            if (!v->n) v->focus = -1;
        } else {
            snprintf(v->armed, sizeof v->armed, "%s", v->d[v->focus].id);
            v->armed_at = app_now();
            app_dirty_at(v->armed_at + ARM_MS);
        }
        app_dirty();
        return 1;
    default:
        return 1;
    }
}

static int dev_tick(Screen *s, Uint32 now)
{
    Devs *v = s->st;
    if (v->armed[0] && now - v->armed_at >= ARM_MS) { v->armed[0] = 0; return 1; }
    return 0;
}

static TextStyle inter(float sp, int weight)
{
    TextStyle t = text_style(sp, weight);
    t.family = FONT_INTER;
    t.tracking = 0.5f * 2.0f * T.s.textScale;
    return t;
}

/* bodyLarge line height 24 sp with Trim.Both (followqr.c) */
static float block(const char *s, const TextStyle *st0, float max_w, float x, float y, Argb col, int draw)
{
    if (!s || !*s) return text_line_height(st0);
    TextStyle st = *st0;
    TextBox box = { max_w, 0, TXT_LEFT };
    TextMetrics m = text_measure(s, &st, &box);
    float nat = text_line_height(&st);
    if (m.lines <= 1) {
        if (draw) text_draw(s, &st, &box, x, y, col);
        return nat;
    }
    float lh = 24 * 2.0f * T.s.textScale;
    float top = nat > 0 ? (lh - nat) * m.ascent / nat : 0;
    st.line_h = lh;
    if (draw) text_draw(s, &st, &box, x, y - top, col);
    return (m.lines - 1) * lh + nat;
}

#define ROW_H dp(64)
#define ROW_GAP dp(4)
#define LIST_PAD dp(4)
#define LIST_MAX dp(320)

static float list_h(const Devs *v)
{
    float content = LIST_PAD * 2 + (v->n ? v->n * ROW_H + (v->n - 1) * ROW_GAP : 0);
    return content < LIST_MAX ? content : LIST_MAX;
}

static ButtonSpec forget_btn(void)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = tr(S_settings_companion_disconnect);
    b.icon = IC_NONE;
    b.kind = BTN_DIALOG;
    b.bold = 1;
    return b;
}

/* height of everything above the list */
static float head(const Devs *v, float x, float y, float w, int draw)
{
    const float gap = dp(12);
    TextStyle title = inter(22, FW_EXTRABOLD), hint = inter(13, FW_REGULAR), empty = inter(14, FW_REGULAR);
    float y0 = y;
    y += block(tr(S_companion_devices_title), &title, w, x, y, T.c.text, draw) + gap;
    y += block(tr(S_companion_devices_hint), &hint, w, x, y, T.c.textMedium, draw) + gap;
    if (!v->n) y += dp(12) + block(tr(S_companion_devices_empty), &empty, w, x, y + dp(12), T.c.textMuted, draw) + dp(12) + gap;
    return y - y0;
}

static void row(Devs *v, int i, Rectf r, int focused, Screen *s)
{
    const Dev *d = &v->d[i];
    FocusLook f = focus_fx(fid(s, 1, i), FX_LIST, focused, 0);
    focus_hit_rect(fid(s, 1, i), r, focused);   /* ring only when focused: pointer hits (#476) */
    Argb bg = focused ? T.c.surfaceHigh : 0;
    if (bg) gfx_rrect(r, dp(8), bg);
    TextStyle name = inter(15, FW_SEMIBOLD), sub = inter(12, FW_REGULAR);
    name.line_h = dp(24) * T.s.textScale;     /* titleMedium line height */
    sub.line_h = dp(16) * T.s.textScale;      /* bodySmall line height */
    /* tv-material's ListItem slots set titleMedium / bodySmall, both 0.2 sp letter spacing (widgets.c), not the
     * 0.5 sp of the column's texts: with 0.5 sp the second line ran 27 px wider than on the emulator */
    name.tracking = sub.tracking = 0.2f * 2.0f * T.s.textScale;
    float tx = r.x + dp(16), tw = r.w - dp(32);
    /* Compose centres the two lines' boxes; their glyphs sit 1.5 dp higher and 2 dp closer than ours with the same
     * line heights (measured against ref/shots/p30_devices.png: name top 551, second line 588) */
    float th = name.line_h + sub.line_h, ty = r.y + (r.h - th) / 2 - dp(1.5f);
    TextBox nb = { tw, 1, TXT_LEFT };
    text_draw(d->name, &name, &nb, tx, ty, T.c.text);
    char line[300];
    int armed = !strcmp(v->armed, d->id);
    if (armed) {
        snprintf(line, sizeof line, "%s", tr(S_companion_devices_confirm));
    } else {
        char a[96], b[96];
        int64_t now = wall_ms();
        fmt_ago(d->seen, now, a, sizeof a);
        fmt_ago(d->paired, now, b, sizeof b);
        TRF(line, sizeof line, S_companion_devices_seen, TA_S(a), TA_S(b));
    }
    text_draw(line, &sub, &nb, tx, ty + name.line_h - dp(2), armed ? 0xFFFF8A80u : T.c.textMuted);
    if (focused) focus_ring(r, rad(10), &f);
}

static void dev_draw(Screen *s)
{
    Devs *v = s->st;
    gfx_tag("devices");
    gfx_fill(rectf(0, 0, SCREEN_W, SCREEN_H), 0xCC000000u);
    const float pad = dp(28), w = dp(620), inner = w - 2 * pad, gap = dp(12);
    ButtonSpec bs = forget_btn();
    float hh = head(v, 0, 0, inner, 0), lh = list_h(v);
    float bh = v->n ? dp(40) : 0;
    float ph = pad + hh + lh + (v->n ? gap + bh : 0) + pad;
    float px = (SCREEN_W - w) / 2, py = (SCREEN_H - ph) / 2;
    gfx_rrect(rectf(px, py, w, ph), rad(20), T.c.surface);
    float x = px + pad, y = py + pad;
    y += head(v, x, y, inner, 1);
    /* the list: keep the focused row visible */
    if (v->n) {
        float content = LIST_PAD * 2 + v->n * ROW_H + (v->n - 1) * ROW_GAP;
        if (v->focus >= 0 && v->focus < v->n) {
            float top = LIST_PAD + v->focus * (ROW_H + ROW_GAP), bot = top + ROW_H;
            if (top - v->scroll < 0) v->scroll = top - LIST_PAD;
            if (bot - v->scroll > lh) v->scroll = bot + LIST_PAD - lh;
        }
        if (v->scroll > content - lh) v->scroll = content - lh;
        if (v->scroll < 0) v->scroll = 0;
        gfx_push_clip(rectf(x - dp(8), y, inner + dp(16), lh));
        for (int i = 0; i < v->n; i++) {
            float ry = y + LIST_PAD + i * (ROW_H + ROW_GAP) - v->scroll;
            if (ry + ROW_H < y || ry > y + lh) continue;
            row(v, i, rectf(x, ry, inner, ROW_H), v->focus == i, s);
        }
        gfx_pop_clip();
        y += lh + gap;
        w_button(fid(s, 2, 0), &bs, x, y, v->focus == v->n, 0);
    } else {
        y += lh;
    }
    gfx_tag(NULL);
}

static void dev_event(Screen *s, int ev, int a, void *data)
{
    (void)data;
    if (ev == EV_COMPANION && a == 2) { load(s->st); app_dirty(); }
}

const ScreenDef devices_def = {
    "devices", sizeof(Devs), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_NONE, TRANS_NONE,
    dev_enter, NULL, NULL, NULL, dev_key, NULL, dev_tick, dev_draw, dev_event, NULL
};
REGISTER_SCREEN(devices_def);

REGISTER_ROUTE(NAV_DEVICES, devices_route, 10);
void devices_route(const struct NavArg *a)
{
    (void)a;
    nav_push(&devices_def, NULL);
}

#ifdef SHRUG_DESKTOP
/* devices_count <n>: the open devices screen lists n devices */
REGISTER_TD("devices_count", td_devices_count);
int td_devices_count(const char *args)
{
    Screen *s = nav_find(&devices_def);
    if (!s) { td_fail("devices_count: no devices screen"); return 1; }
    int want = atoi(args ? args : "0");
    const Devs *v = s->st;
    if (v->n != want) { td_fail("devices_count: %d, expected %d", v->n, want); return 1; }
    return 0;
}
#endif
