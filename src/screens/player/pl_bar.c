/*
 * Control bar of the player (player_live.md 3, 2.3, 2.4, 4; PlayerControlsOverlay.kt, PlayerStreamInfo.kt): the
 * gradient, the clock, the info corner, the round buttons (compact / with names / "On focus"), the overflow into
 * "More" and its panel.
 *
 * The bar opens on the button used last, live and recording apart (open_index); a long OK or a right
 * click on the chat button opens "Adjust chat" on its Width.
 *
 * Layout: one edge BAR_MARGIN (96 px, title-safe) left and right for the info corner, the clock,
 * the extension's timeline row, the buttons and the volume control. Clock and info stand without plates on a soft
 * dark shade at the top (baked like the bottom gradient), their texts with a dark copy 1 dp below (the same cached
 * texture drawn twice). The avatar's and the box art's places are only kept when there is a picture to show. The
 * quality button is a chip with the quality that plays ("1080p60", "Auto"); its name "Quality" shows below as for
 * the others. Keys: Left/Right move the highlight (no wrap), OK acts on key UP and only when the bar saw the key DOWN
 * (B28), Up focuses an extension's bar row (live rewind timeline, P34), Menu toggles "More", Back closes "More" first.
 *
 * The buttons are built from the item (live / recording), the settings and the extensions' bar_buttons(): an
 * extension's buttons go in front of the first built-in button whose Android number (3.5) is larger than its slot.
 *
 * "On focus" (pref_player_bar_labels "focus",, a look of the port's own): fewer, larger circles
 * without names; the highlighted one grows into a pill with its symbol and name in FOCUS_GROW_MS while the one it
 * left shrinks back, the others stay symbols. At most FOCUS_SLOTS places (the rest in "More"), so the row stays calm.
 * The names are only measured (text.c's cache, as with names under every button), not rendered, until a pill shows
 * one; the grow tween runs only after a move. In desktop mouse mode no pill grows: the circles stay put under the pointer, the hovered one turns
 * white and shows its name as a tooltip.
 *
 * The Windows app (vol_ui()) has a volume control at the right end of the row, after "More" and
 * never in it: the round button (speaker; OK or a click mutes, Up/Down step) and a slider with the value, which
 * pl_volume.c lets the mouse click and drag (pl_bar_volume_hit).
 */
#include "accent.h"
#include "channel.h"
#include "player_int.h"

#include "chatpanel.h"
#include "clock.h"
#include "emotes.h"
#include "fmt.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "media.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "volume.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum {
    A_EXT, A_LIVE, A_QUALITY, A_CHAT, A_CHAT_LAYOUT, A_CHANNEL, A_FOLLOW, A_SEARCH, A_SEND, A_ADJUST, A_EMOTES,
    A_STATS, A_PHONE, A_MORE, A_VOLUME, A_PAUSE, A_READ
};

typedef struct {
    int act, num;                 /* action, Android number of 3.5 (slot order) */
    IconId icon;
    const char *label;
    int disabled;
    void (*run)(void);            /* extension buttons */
} Btn;

#define BTN_MAX 32
static Btn btns[BTN_MAX];
static int n_btns, n_visible, has_more;   /* visible: buttons in the row (More extra when has_more) */
static int has_vol;                       /* the volume control after them */
static Rectf vol_rail;                    /* its slider's rail as last drawn */
static int vol_drawn;                     /* the bar drew it this frame, clearly visible */
static char q_label[64];

#define BAR_MARGIN dp(48)                 /* the one left and right edge of everything in the bar (#647) */

static int labels_all(void) { return !strcmp(pref_str(PREF_pref_player_bar_labels), "all"); }
static int focus_mode(void) { return !strcmp(pref_str(PREF_pref_player_bar_labels), "focus"); }

/* "On focus" */
#define FOCUS_SLOTS 6             /* places in the row, "More" included */
#define FOCUS_TEXT_MAX dp(150)    /* a longer name ends in an ellipsis */
static Tween grow;                /* 0 -> 1: the pill of grow_idx grows, the one of grow_prev shrinks */
static int grow_idx = -1, grow_prev = -1;
static TextStyle pill_style(void) { return text_style(12, FW_SEMIBOLD); }

static TextStyle label_style(int bold)
{
    TextStyle s = text_style(10, bold ? FW_BOLD : FW_REGULAR);
    return s;
}

static float rest_w(const Btn *b);
static float slot_w(const Btn *b)
{
    float rw = rest_w(b);
    if (focus_mode()) return rw;
    if (!labels_all()) return rw + dp(6);
    TextStyle s = label_style(1);
    float w = text_measure(b->label, &s, NULL).w + dp(8);
    if (w < dp(76)) w = dp(76);
    return w > rw + dp(6) ? w : rw + dp(6);
}

/* the quality chip (#647): its text is the quality that plays */
static TextStyle chip_style(void) { return text_style(13, FW_BOLD); }
static float chip_w(void)
{
    TextStyle cs = chip_style();
    return text_measure(q_label[0] ? q_label : "Auto", &cs, NULL).w + dp(28);
}
static float circle_d(void);
/* a button's width at rest: the chip's, else the circle's */
static float rest_w(const Btn *b)
{
    if (b->act == A_QUALITY) { float w = chip_w(), d = circle_d(); return w > d ? w : d; }
    return circle_d();
}

static float gap_w(void) { return focus_mode() ? dp(10) : labels_all() ? dp(6) : dp(4); }
static float circle_d(void) { return labels_all() || focus_mode() ? dp(44) : dp(40); }
/* the full pill of a button in "On focus": circle, name, padding */
static float pill_full_w(const Btn *b)
{
    if (b->act == A_QUALITY) return rest_w(b);   /* the chip names its quality already */
    TextStyle ts = pill_style();
    float tw = text_measure(b->label, &ts, NULL).w;
    if (tw > FOCUS_TEXT_MAX) tw = FOCUS_TEXT_MAX;
    return circle_d() + tw + dp(14);
}

/* the volume control: button, rail, value */
#define VOL_RAIL_W dp(112)
static TextStyle vol_value_style(void) { return text_style(12, FW_SEMIBOLD); }
static float vol_value_w(void)
{
    TextStyle s = vol_value_style();
    return text_measure("100", &s, NULL).w;
}
static float vol_widget_w(void) { return circle_d() + dp(14) + VOL_RAIL_W + dp(12) + vol_value_w(); }

static void add(int act, int num, IconId icon, const char *label, int disabled)
{
    if (n_btns >= BTN_MAX) return;
    Btn *b = &btns[n_btns++];
    memset(b, 0, sizeof *b);
    b->act = act;
    b->num = num;
    b->icon = icon;
    b->label = label;
    b->disabled = disabled;
}

/* the extension buttons go in before the first built-in button with a larger number */
static void merge_ext(void)
{
    for (int e = 0; e < pl_ext_count(); e++) {
        const PlayerExt *x = pl_ext(e);
        if (!x->bar_buttons) continue;
        PlayerBarButton out[8];
        int slot = 99;
        int n = x->bar_buttons(out, 8, &slot);
        for (int i = 0; i < n && n_btns < BTN_MAX; i++) {
            int at = n_btns;
            for (int k = 0; k < n_btns; k++) if (btns[k].act != A_EXT && btns[k].num > slot) { at = k; break; }
            memmove(&btns[at + 1], &btns[at], (size_t)(n_btns - at) * sizeof btns[0]);
            n_btns++;
            Btn *b = &btns[at];
            memset(b, 0, sizeof *b);
            b->act = A_EXT;
            b->num = slot;
            b->icon = out[i].icon;
            b->label = tr(out[i].label);
            b->disabled = out[i].disabled;
            b->run = out[i].run;
        }
    }
}

/* "On focus": at most FOCUS_SLOTS places, and room for the widest pill among the shown ones (the names are measured
 * through text.c's cache, as with names under every button) */
static void focus_overflow(float avail, float g)
{
    float d = circle_d(), used = 0, extra = 0;
    if (n_btns <= FOCUS_SLOTS) {
        for (int i = 0; i < n_btns; i++) {
            float e = pill_full_w(&btns[i]) - rest_w(&btns[i]);
            if (e > extra) extra = e;
            used += rest_w(&btns[i]) + (i ? g : 0);
        }
        if (used + extra <= avail) return;
    }
    Btn more = { A_MORE, 99, IC_ic_more, tr(S_player_more), 0, NULL };
    used = d;
    extra = pill_full_w(&more) - d;
    int k = 0;
    while (k < n_btns && k < FOCUS_SLOTS - 1) {
        float rw = rest_w(&btns[k]);
        float e = pill_full_w(&btns[k]) - rw;
        if (e < extra) e = extra;
        if (used + g + rw + e > avail) break;
        used += g + rw;
        extra = e;
        k++;
    }
    n_visible = k > 0 ? k : 1;
    has_more = 1;
}

static void build(void)
{
    n_btns = 0;
    int live = pl_is_live();
    /* Pause/Play first, only while what plays may be paused: a live stream with its recording found;
     * paused it stays to resume. Without a recording there is no button (the Pause key gives the hint instead). */
    if (live && (media_state() == MEDIA_PAUSED || pl_pause_offered())) {
        int paused = media_state() == MEDIA_PAUSED;
        add(A_PAUSE, 0, paused ? IC_exo_icon_play : IC_exo_icon_pause, tr(paused ? S_player_btn_play : S_player_btn_pause), 0);
    }
    if (live && pl_far_behind()) add(A_LIVE, 1, IC_ic_clip_live, tr(S_player_btn_live), 0);
    pl_quality_label(q_label, sizeof q_label);
    add(A_QUALITY, 5, IC_ic_baseline_high_quality_24px, tr(S_player_btn_quality), 0);   /* drawn as a chip (#647) */
    add(A_CHAT, 7, IC_ic_baseline_chat_24px, tr(S_player_btn_chat), 0);
    add(A_CHAT_LAYOUT, 8, IC_ic_baseline_aspect_ratio_24px, tr(S_player_btn_chat_layout), 0);
    add(A_CHANNEL, 9, IC_ic_baseline_person_24px, tr(S_player_btn_channel), 0);
    if (live) add(A_FOLLOW, 10, pl.followed == 1 ? IC_ic_follow_fill : IC_ic_follow_outline, tr(S_player_btn_follow), 0);
    add(A_SEARCH, 11, IC_magnify, tr(S_player_btn_search), 0);
    add(A_SEND, 14, IC_send_message, tr(S_player_more_send_message), 0);
    add(A_ADJUST, 15, IC_ic_resize_chat, tr(S_player_more_chat_position), 0);
    add(A_EMOTES, 18, IC_ic_emotes_reload, tr(S_player_more_reload_emotes), 0);
    add(A_STATS, 20, IC_ic_stats_24px, tr(S_player_more_stats), 0);
    if (pref_bool(PREF_pref_companion_enabled)) add(A_PHONE, 21, IC_ic_remote, tr(S_player_more_phone), 0);
    add(A_READ, 22, IC_read_chat, tr(S_webos_chat_read), 0);     /* last: first to go under "More" */
    merge_ext();
    /* overflow into "More" (3.6) */
    Rectf va = pl_video_area();
    float avail = va.w - 2 * BAR_MARGIN, g = gap_w();
    has_vol = vol_ui();
    if (has_vol) avail -= vol_widget_w() + dp(32);
    has_more = 0;
    n_visible = n_btns;
    if (focus_mode()) { focus_overflow(avail, g); return; }
    float total = 0;
    for (int i = 0; i < n_btns; i++) total += slot_w(&btns[i]) + (i ? g : 0);
    if (total > avail) {
        Btn more = { A_MORE, 99, IC_ic_more, tr(S_player_more), 0, NULL };
        float used = slot_w(&more);
        int k = 0;
        while (k < n_btns && used + g + slot_w(&btns[k]) <= avail) { used += g + slot_w(&btns[k]); k++; }
        n_visible = k > 0 ? k : 1;
        has_more = 1;
    }
}

/* Which button has the highlight, by what it does: the row changes while it is open and between
 * two openings (Pause comes once a recording is found, "Back to live" after a while), so a place in it is no memory. */
typedef struct { int act; void (*run)(void); } BtnKey;
static BtnKey last_used[2] = { { -1, NULL }, { -1, NULL } };   /* this session: [0] recording or clip, [1] live */
static BtnKey at_key = { -1, NULL };                           /* the button at pl.bar_idx when last looked */
static int at_idx = -1;

static const Btn *row_btn(int i, Btn *more);
static int row_count(void);

static int row_find(BtnKey k)
{
    Btn more;
    int n = row_count();
    for (int i = 0; i < n && k.act >= 0; i++) {
        const Btn *b = row_btn(i, &more);
        if (b->act == k.act && b->run == k.run) return i;
    }
    return -1;
}

static void focus_note(void)
{
    Btn more;
    at_idx = pl.bar_idx;
    at_key = (BtnKey){ -1, NULL };
    if (at_idx < 0 || at_idx >= row_count()) return;
    const Btn *b = row_btn(at_idx, &more);
    at_key = (BtnKey){ b->act, b->run };
}

/* after build(): a button that came or went before the highlighted one does not move the highlight to another */
static void focus_keep(void)
{
    if (pl.ov == OV_CONTROLS && pl.bar_idx == at_idx) {
        int i = row_find(at_key);
        if (i >= 0) pl.bar_idx = i;
    }
    focus_note();
}

/* where the bar opens: on the button used last. Before the first use on Play while paused, else on the first one that
 * is always there: Pause and "Back to live" come and go, and OK, OK did now this, now that. */
static int open_index(void)
{
    int live = pl_is_live(), i = row_find(last_used[live]);
    if (live && media_state() == MEDIA_PAUSED) { int p = row_find((BtnKey){ A_PAUSE, NULL }); if (p >= 0) return p; }
    if (i >= 0) return i;
    for (i = 0; live && i < n_visible; i++) if (btns[i].act != A_PAUSE && btns[i].act != A_LIVE) return i;
    return 0;
}

/* the bar's Pause button: 0 = none, 1 = Pause, 2 = Play (dev_player.c player_bar_pause) */
int pl_bar_pause_button(void)
{
    build();
    for (int i = 0; i < n_btns; i++)
        if (btns[i].act == A_PAUSE) return btns[i].icon == IC_exo_icon_play ? 2 : 1;
    return 0;
}

/* the buttons in the row, "More" not counted (dev_player.c player_is bar_visible) */
int pl_bar_visible(void)
{
    build();
    return n_visible;
}

static int row_count(void) { return n_visible + has_more + has_vol; }
static int more_index(void) { return n_visible + has_more - 1; }   /* "More", else the last button */
static int vol_index(void) { return has_vol ? n_visible + has_more : -1; }

static const Btn *row_btn(int i, Btn *more)
{
    if (i < n_visible) return &btns[i];
    if (i == vol_index()) {
        memset(more, 0, sizeof *more);
        more->act = A_VOLUME;
        more->num = 100;
        more->icon = pl_volume_icon();
        more->label = tr(vol_silent() ? S_webos_volume_muted : S_webos_volume);
        return more;
    }
    more->act = A_MORE;
    more->num = 99;
    more->icon = IC_ic_more;
    more->label = tr(S_player_more);
    more->disabled = 0;
    more->run = NULL;
    return more;
}

/* The channel button focused: its page loads meanwhile */
static void bar_dwell(void)
{
    Btn more;
    const Btn *b = row_btn(pl.bar_idx, &more);
    channel_prefetch(b && b->act == A_CHANNEL && !b->disabled ? &pl.cur : NULL);
}

static void more_toggle(int open)
{
    pl.more_open = open;
    pl.more_idx = 0;
    memset(&pl.moremenu.scroll, 0, sizeof pl.moremenu.scroll);   /* comes in anew, at its first entry */
}

/* from_row: a button of the row (not one of "More", which opens on "More" then) */
static void run(const Btn *b, int from_row)
{
    if (b->disabled) return;
    if (b->act != A_LIVE) last_used[pl_is_live()] = from_row ? (BtnKey){ b->act, b->run } : (BtnKey){ A_MORE, NULL };
    Item it = pl.cur;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &it;
    switch (b->act) {
    case A_EXT: if (b->run) b->run(); break;
    case A_LIVE: pl_jump_live(); break;
    case A_PAUSE: pl_toggle_pause(); break;
    case A_QUALITY: pl_show_overlay(OV_QUALITY); break;
    case A_CHAT: pl_toggle_chat(); break;
    case A_CHAT_LAYOUT: pl_toggle_chat_layout(); break;
    case A_CHANNEL: pl_dismiss_overlay(); pl.channel_mini_want = 1; nav_go(NAV_CHANNEL, &a); break;
    case A_FOLLOW: pl_dismiss_overlay(); nav_go(NAV_FOLLOW_QR, &a); break;
    case A_SEARCH: pl_dismiss_overlay(); a.item = NULL; nav_go(NAV_SEARCH, &a); break;
    case A_SEND:
        if (!pl_chat_interim()) { chat_panel_open_send(); pl_show_overlay(OV_CHAT); }
        break;
    case A_ADJUST:
        if (!pl_chat_interim()) { chat_panel_open_adjust(); pl_show_overlay(OV_CHAT); }
        break;
    case A_READ:                              /* */
        if (pl_chat_interim()) break;
        if (!pl.chat_on) pl_toggle_chat();
        chat_panel_open_read();
        pl_show_overlay(OV_CHAT);
        break;
    case A_EMOTES:
        if (pl_chat_interim()) emotes_reload(EMOTES_ALL);
        else chat_panel_reload_emotes();
        break;
    case A_STATS: pl_set_overlay(OV_STATS); break;
    case A_PHONE: pl_dismiss_overlay(); nav_go(NAV_PAIR, NULL); break;
    case A_MORE: more_toggle(1); break;
    case A_VOLUME: vol_toggle_mute(); pl_volume_sign(); break;
    default: break;
    }
    app_dirty();
}

int pl_bar_volume_hit(float x, float y, Rectf *rail)
{
    if (!vol_drawn || !has_vol || pl.ov != OV_CONTROLS) return 0;
    if (rail) *rail = vol_rail;
    if (x < 0) return 1;
    /* the rail is thin: the whole height of the button counts, and a bit beyond its ends */
    float d = circle_d();
    return x >= vol_rail.x - dp(10) && x < vol_rail.x + vol_rail.w + dp(10) &&
           y >= vol_rail.y + vol_rail.h / 2 - d / 2 && y < vol_rail.y + vol_rail.h / 2 + d / 2;
}

void pl_bar_volume_focus(void)
{
    if (!has_vol) return;
    pl.bar_idx = vol_index();
    pl.row_focus = 0;
    app_dirty();
}

void pl_bar_open(int from_picture, int with_more)
{
    build();
    if (from_picture) { pl.bar_idx = open_index(); pl.more_open = 0; }
    if (with_more) {
        int was = pl.ov == OV_CONTROLS && pl.more_open;
        pl.bar_idx = more_index();
        more_toggle(has_more && !was);
    }
    focus_note();
    pl_show_overlay(OV_CONTROLS);
}

static int row_height_ext(const PlayerExt **who)
{
    for (int e = 0; e < pl_ext_count(); e++) {
        const PlayerExt *x = pl_ext(e);
        if (x->bar_row_height && x->bar_row_height() > 0) { if (who) *who = x; return 1; }
    }
    return 0;
}

static int more_key(const KeyEv *k)
{
    int hidden = n_btns - n_visible;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) pl.more_open = 0; return 1; }
    if (k->code == K_MENU) { if (k->act == KA_DOWN) pl.more_open = 0; return 1; }
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act == KA_DOWN) pl.ok_seen = 1;
        if (k->act == KA_UP && pl.ok_seen) {
            pl.ok_seen = 0;
            pl.more_open = 0;
            if (pl.more_idx >= 0 && pl.more_idx < hidden) run(&btns[n_visible + pl.more_idx], 0);
        }
        return 1;
    }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    if (k->code == K_UP && pl.more_idx > 0) pl.more_idx--;
    else if (k->code == K_DOWN && pl.more_idx < hidden - 1) pl.more_idx++;
    return k->code == K_UP || k->code == K_DOWN || k->code == K_LEFT || k->code == K_RIGHT;
}

/* A long OK or a right click on the chat button: "Adjust chat" at once, its highlight on Width */
static int chat_adjust_direct(void)
{
    Btn more;
    const Btn *b = row_btn(pl.bar_idx, &more);
    if (b->act != A_CHAT || pl_chat_interim()) return 0;
    pl.ok_seen = 0;
    last_used[pl_is_live()] = (BtnKey){ A_CHAT, NULL };
    chat_panel_open_adjust();
    ca_focus_width();
    pl_show_overlay(OV_CHAT);
    return 1;
}

static int bar_key(const KeyEv *k);
int pl_bar_key(const KeyEv *k)
{
    build();
    focus_keep();
    int r = bar_key(k);
    if (pl.ov == OV_CONTROLS) focus_note();
    return r;
}

static int bar_key(const KeyEv *k)
{
    int n = row_count();
    if (pl.bar_idx >= n) pl.bar_idx = n - 1;
    if (pl.more_open) return more_key(k);
    if (pl.row_focus) {
        if (k->code == K_DOWN) { if (k->act == KA_DOWN) pl.row_focus = 0; return 1; }
        if (k->code == K_BACK) { if (k->act == KA_DOWN) pl.row_focus = 0; return 1; }
        if (k->code == K_OK || k->code == K_ENTER) { if (k->act == KA_UP) pl.row_focus = 0; return 1; }
        if (k->code == K_LEFT || k->code == K_RIGHT || k->code == K_UP) return 1;   /* the row's ext had them */
        return 0;
    }
    switch (k->code) {
    case K_LEFT:
        if (k->act == KA_DOWN || k->act == KA_REPEAT) { if (pl.bar_idx > 0) pl.bar_idx--; bar_dwell(); }
        return 1;
    case K_RIGHT:
        if (k->act == KA_DOWN || k->act == KA_REPEAT) { if (pl.bar_idx < n - 1) pl.bar_idx++; bar_dwell(); }
        return 1;
    case K_UP: case K_DOWN:
        /* the volume button: Up and Down step */
        if (has_vol && pl.bar_idx == vol_index()) {
            if (k->act == KA_DOWN || k->act == KA_REPEAT) { vol_step(k->code == K_UP ? 1 : -1); pl_volume_sign(); }
            return 1;
        }
        if (k->code == K_DOWN) return 0;
        if (row_height_ext(NULL)) { if (k->act == KA_DOWN) pl.row_focus = 1; return 1; }
        return 0;
    case K_OK: case K_ENTER:
        if (k->act == KA_DOWN) { pl.ok_seen = 1; return 1; }
        if (k->act == KA_UP) {
            if (pl.ok_seen) {
                Btn more;
                pl.ok_seen = 0;
                run(row_btn(pl.bar_idx, &more), 1);
            }
            return 1;
        }
        if (k->act == KA_LONG && pl.ok_seen) chat_adjust_direct();
        return 1;
    case K_MENU:
        if (keys_from_pointer(NULL, NULL)) {
            int chat = pl.bar_idx < n_visible && btns[pl.bar_idx].act == A_CHAT && !pl_chat_interim();
            if (chat) { if (k->act == KA_CLICK) chat_adjust_direct(); return 1; }
        }
        if (k->act == KA_DOWN) {
            if (has_more) {
                pl.bar_idx = more_index();
                more_toggle(!pl.more_open);
            } else {
                pl.bar_idx = more_index();
            }
        }
        return 1;
    default:
        return 0;
    }
}

int pl_bar_tick(Uint32 now)
{
    (void)now;
    if (pl.ov != OV_CONTROLS) return 0;
    /* far behind live and the clock re-read once a second while the bar is open */
    if (!pl.info_tick || now - pl.info_tick >= 1000) {
        int first = !pl.info_tick;
        pl.info_tick = now;
        app_dirty_at(now + 1000);
        return !first;
    }
    return 0;
}

/* ---- drawing ---- */

static void clock_text(char *t, size_t n, char *d, size_t dn)
{
    struct tm tm;
    local_time(wall_ms(), &tm);
    fmt_time_of_day(tm.tm_hour, tm.tm_min, pref_str(PREF_pref_clock_time_format), t, n);
    d[0] = 0;
    if (pref_bool(PREF_pref_clock_show_date_v2)) {
        const char *df = pref_str(PREF_pref_clock_date_format);
        if (!strcmp(df, "dd-MM-yyyy")) snprintf(d, dn, "%02d-%02d-%04d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
        else if (!strcmp(df, "MM-dd-yyyy")) snprintf(d, dn, "%02d-%02d-%04d", tm.tm_mon + 1, tm.tm_mday, tm.tm_year + 1900);
        else snprintf(d, dn, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    }
    /* the plate ticks at the next full minute (+50 ms) */
    int64_t now = wall_ms();
    app_dirty_at(app_now() + (Uint32)(60000 - now % 60000 + 50));
}

/* text over the picture without a plate: a dark copy 1 dp below (the same cached texture), then the text (#647) */
static void stext(const char *t, const TextStyle *st, const TextBox *b, float x, float y, Argb c)
{
    text_draw(t, st, b, x, y + dp(1), 0xA6000000);
    text_draw(t, st, b, x, y, c);
}

static TextMetrics stext_m(const char *t, const TextStyle *st, const TextBox *b, float x, float y, Argb c)
{
    text_draw(t, st, b, x, y + dp(1), 0xA6000000);
    return text_draw(t, st, b, x, y, c);
}

static void clock_draw(Rectf va, float a, float slide)
{
    if (!strcmp(pref_str(PREF_pref_clock_time_format), "off")) return;
    char t[32], d[32];
    clock_text(t, sizeof t, d, sizeof d);
    TextStyle ts = text_style(22, FW_SEMIBOLD), ds = text_style(12, FW_REGULAR);
    TextMetrics mt = text_measure(t, &ts, NULL), md = d[0] ? text_measure(d, &ds, NULL) : (TextMetrics){ 0 };
    float dx, dy;
    pl_drift("clock", &dx, &dy);
    /* no plate (#647): right-aligned at the bar's edge, the top where the plate's text stood */
    float right = va.x + va.w - BAR_MARGIN + dx, y = dp(36) + slide + dy;
    gfx_push_alpha(a);
    gfx_tag("bar_clock");
    stext(t, &ts, NULL, right - mt.w, y, 0xFFFFFFFF);
    if (d[0]) stext(d, &ds, NULL, right - md.w, y + mt.h, 0xD9FFFFFF);
    gfx_tag(NULL);
    gfx_pop_alpha();
}

static void join(char *out, size_t n, const char *part)
{
    if (!part || !part[0]) return;
    size_t k = strlen(out);
    snprintf(out + k, n - k, "%s%s", k ? " \xC2\xB7 " : "", part);
}

static void behind_text(long ms, char *out, size_t n)
{
    long s = ms / 1000;
    if (s >= 3600) snprintf(out, n, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, n, "%ld:%02ld", s / 60, s % 60);
}

void pl_info_corner_draw(Rectf va, float a, float slide)
{
    if (!pl.has_item || !pref_bool(PREF_pref_player_info_corner)) return;
    const Item *it = &pl.cur;
    int live = pl_is_live() || pl.builtin == 0;
    if (pl.mode && strcmp(pl.mode->name, "live")) live = 0;
    if (pl.builtin == 2) live = 0;
    TextStyle ns = text_style(20, FW_BOLD), ps = text_style(12, FW_BOLD), ts = text_style(14, FW_REGULAR);
    const char *name = it->name[0] ? it->name : it->login;
    int fav = it->user_id[0] && fav_has(it->user_id);
    /* line 2 */
    char l2[512] = "", part[160];
    int far = live && pl_far_behind();
    if (live) {
        if (far) {
            char b[32];
            behind_text(pl_behind_ms(), b, sizeof b);
            TRF(part, sizeof part, S_player_behind_live, TA_S(b));
            join(l2, sizeof l2, part);
        }
        if (it->viewers > 0) {
            char num[32];
            fmt_int_nf(it->viewers, num, sizeof num);
            TRP(part, sizeof part, P_player_viewers, it->viewers, TA_S(num));
            join(l2, sizeof l2, part);
        }
        if (it->started_ms > 0) {
            char up[32];
            long secs = (long)((wall_ms() - it->started_ms) / 1000);
            fmt_hmm(secs < 0 ? 0 : secs, up, sizeof up);
            TRF(part, sizeof part, S_player_info_since, TA_S(up));
            join(l2, sizeof l2, part);
        }
    } else {
        if (it->published_ms > 0) {
            time_t tt = (time_t)(it->published_ms / 1000);
            struct tm tm;
            local_time(it->published_ms, &tm);
            (void)tt;
            fmt_date_medium(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, part, sizeof part);
            join(l2, sizeof l2, part);
        }
        if (it->duration_s > 0) {
            char len[32];
            if (it->kind == IT_CLIP) {          /* "0:40": hours and minutes showed every clip as "0:00 h" */
                snprintf(part, sizeof part, "%d:%02d", (int)it->duration_s / 60, (int)it->duration_s % 60);
            } else {
                fmt_hmm(it->duration_s, len, sizeof len);
                TRF(part, sizeof part, S_player_info_length, TA_S(len));
            }
            join(l2, sizeof l2, part);
        }
    }
    if (it->language[0] && strcmp(it->language, "N/A")) {
        char lang[12];
        int i = 0;
        for (; it->language[i] && i < 11; i++)
            lang[i] = (char)(it->language[i] >= 'a' && it->language[i] <= 'z' ? it->language[i] - 32 : it->language[i]);
        lang[i] = 0;
        join(l2, sizeof l2, lang);
    }
    /* line 3 */
    char l3[700] = "";
    join(l3, sizeof l3, it->game);
    join(l3, sizeof l3, it->title);
    /* the box art's place, too, only with its picture (#647) */
    char box_url[200] = "";
    ImgReq brq;
    memset(&brq, 0, sizeof brq);
    brq.w = 36;
    brq.h = 48;
    brq.radius = rad(3);
    brq.group = pl.gen;
    brq.visible = 1;
    brq.tick = IMG_TICK_DAY;
    if (it->game_id[0] && strcmp(it->game_id, "0"))
        snprintf(box_url, sizeof box_url, "https://static-cdn.jtvnw.net/ttv-boxart/%s-52x72.jpg", it->game_id);
    int box = box_url[0] && img_get(box_url, &brq).state == IMG_READY;
    /* the avatar's place only with a picture to show (#647): a missing or failed avatar leaves no gap */
    ImgReq arq;
    memset(&arq, 0, sizeof arq);
    arq.w = arq.h = 112;
    arq.circle = 1;
    arq.group = pl.gen;
    arq.visible = 1;
    arq.tick = IMG_TICK_DAY;
    int av = it->avatar[0] && img_get(it->avatar, &arq).state == IMG_READY;
    float avw = av ? dp(56) + dp(16) : 0;
    /* geometry: the column is at most 640 dp, inside the bar's edges */
    float colmax = dp(640), room = va.w - 2 * BAR_MARGIN - avw;
    if (room < colmax) colmax = room;
    float lh1 = text_line_height(&ns), lh3 = text_line_height(&ts);
    const char *live_t = tr(S_home_live_badge);                 /* the word of the cards */
    float pill_w = text_measure(live_t, &ps, NULL).w + dp(12), pill_h = text_line_height(&ps) + dp(2);
    float w1 = text_measure(name, &ns, NULL).w + (pl.followed == 1 ? dp(8) + dp(16) : 0) + (fav ? dp(8) + dp(16) : 0);
    float w2 = (live ? pill_w + (l2[0] ? dp(8) : 0) : 0) + (l2[0] ? text_measure(l2, &ts, NULL).w : 0);
    float l3max = colmax - (box ? dp(18) + dp(8) : 0);
    float w3t = l3[0] ? text_measure(l3, &ts, NULL).w : 0;
    if (w3t > l3max) w3t = l3max;
    float w3 = (box ? dp(18) + dp(8) : 0) + w3t;
    float cw = w1 > w2 ? w1 : w2;
    if (w3 > cw) cw = w3;
    if (cw > colmax) cw = colmax;
    float l2h = live ? (pill_h > lh3 ? pill_h : lh3) : lh3;
    float l3h = box ? (dp(24) > lh3 ? dp(24) : lh3) : lh3;
    float ch = lh1 + dp(3) + l2h + dp(3) + l3h;
    float ph = av && ch < dp(56) ? dp(56) : ch;
    (void)cw;
    float dx, dy;
    pl_drift("info", &dx, &dy);
    /* no plate (#647): the column starts at the bar's edge, its top where the plate's text stood */
    float x = va.x + BAR_MARGIN + dx, y = dp(36) + slide + dy;
    gfx_push_alpha(a);
    gfx_tag("bar_info");
    /* avatar */
    float ax = x, ay = y + (ph - dp(56)) / 2;
    if (av) {
        img_draw(it->avatar, &arq, rectf(ax, ay, dp(56), dp(56)), 0x00000000, 1.0f);
        accent_learn(it->login, it->avatar, &arq, 0);   /* the progress bar's stream accent */
    }
    float cx = x + avw, cy = y + (ph - ch) / 2;
    TextBox nb = { colmax - (w1 - text_measure(name, &ns, NULL).w), 1, TXT_LEFT };
    TextMetrics nm = stext_m(name, &ns, &nb, cx, cy, 0xFFFFFFFF);
    float ix = cx + nm.w;
    if (pl.followed == 1) { ix += dp(8); icon_draw(IC_home_heart, ix, cy + (lh1 - dp(16)) / 2, dp(16), TV.c.accentLight); ix += dp(16); }
    if (fav) { ix += dp(8); icon_draw(IC_home_star, ix, cy + (lh1 - dp(16)) / 2, dp(16), 0xFFFFC34D); }
    float y2 = cy + lh1 + dp(3), tx = cx;
    if (live) {
        gfx_rrect(rectf(cx, y2 + (l2h - pill_h) / 2, pill_w, pill_h), rad(4), far ? 0xFF5C5C66 : TV.c.live);
        text_draw(live_t, &ps, NULL, cx + dp(6), y2 + (l2h - pill_h) / 2 + dp(1), far ? 0xFFFFFFFF : TV.on_live);
        tx += pill_w + dp(8);
    }
    if (l2[0]) {
        TextBox b2 = { cx + colmax - tx, 1, TXT_LEFT };
        stext(l2, &ts, &b2, tx, y2 + (l2h - lh3) / 2, 0xE6FFFFFF);
    }
    float y3 = y2 + l2h + dp(3);
    tx = cx;
    if (box) {
        img_draw(box_url, &brq, rectf(tx, y3 + (l3h - dp(24)) / 2, dp(18), dp(24)), 0x00000000, 1.0f);
        tx += dp(18) + dp(8);
    }
    if (l3[0]) {
        TextBox b3 = { l3max, 1, TXT_LEFT };
        stext(l3, &ts, &b3, tx, y3 + (l3h - lh3) / 2, 0xE6FFFFFF);
    }
    gfx_tag(NULL);
    gfx_pop_alpha();
}

/* The More menu hangs above its button: left-aligned with it, kept inside the bar's edges,
 * its foot 12 dp above the row, its top never above 116 dp (the info corner; the anchor of the quality and speed
 * menus, pl_over.c pl_quality_draw). */
static float more_x = -1;                 /* the More button's left edge as last drawn */
static void more_draw(Rectf va, float row_top)
{
    Menu *m = &pl.moremenu;
    PickState scroll = m->scroll;         /* the entries are built anew every frame, the scroll position stays */
    menu_init(m, tr(S_player_more), -1);
    m->scroll = scroll;
    m->glass = 1;
    for (int i = n_visible; i < n_btns; i++) {
        int k = menu_add(m, btns[i].label, btns[i].icon);
        if (k >= 0) m->disabled[k] = (unsigned char)btns[i].disabled;
    }
    m->focus = pl.more_idx;
    float w = menu_width(m), right = va.x + va.w - BAR_MARGIN, bottom = row_top - dp(12), max_h = bottom - dp(116);
    float x = more_x >= 0 ? more_x : right - w;
    if (x > right - w) x = right - w;
    if (x < va.x + BAR_MARGIN) x = va.x + BAR_MARGIN;
    menu_draw(m, x, bottom - menu_height(m, max_h), max_h);
}

/* After a zap: the info corner alone over a short dark fade at the top. Gone as soon as an
 * overlay opens; under the bar while it fades in, so the two never stack. */
void pl_zap_info_draw(void)
{
    float a = tween_value(&pl.zap_fade) * (1.0f - tween_value(&pl.bar_fade));
    if (a <= 0.001f) return;
    Rectf va = pl_video_area();
    if (!pref_bool(PREF_pref_player_info_corner)) {
        /* the corner is switched off: the channel's name in the centre instead */
        const char *name = pl.cur.name[0] ? pl.cur.name : pl.cur.login;
        if (name[0] && strcmp(pl.hud, name)) pl_hud(name, PL_HUD_NOTE_MS);
        return;
    }
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 0;
    sh.from = 0;
    sh.to = 1;
    /* dark enough behind the grey second and third line on a bright picture: 0xB3 fading over 200 dp was hard to read
     * on the C3 (2026-12-10); now nearly black behind all three lines, fading out below them */
    sh.n = 3;
    sh.s[0] = (GradStop){ 0.0f, 0xE6000000 };
    sh.s[1] = (GradStop){ 0.65f, 0xB3000000 };
    sh.s[2] = (GradStop){ 1.0f, 0x00000000 };
    /* the corner sits at dp(24) from the screen's top, not the video's: with the chat beside it the video is
     * letterboxed and starts lower, so the fade starts at the top of the screen */
    Rectf top = { va.x, 0, va.w, dp(220) };
    gfx_push_alpha(a);
    gfx_shade(top, &sh);
    gfx_pop_alpha();
    pl_info_corner_draw(va, a, -(1.0f - a) * dp(24));
}

/* the volume control at the right end of the row */
static float row_end;                     /* the right end of the row's buttons at rest ("On focus") */
static float grow_follow(int want, float a);
static void pill_draw(FocusId id, const Btn *b, float x, float y, float d, float w, int focused, int rtl);
static void vol_draw(float row_top, float d, int f, const TextStyle *labb, float a)
{
    Rectf va = pl_video_area();
    float w = vol_widget_w(), x = va.x + va.w - BAR_MARGIN - w;
    int silent = vol_silent(), lvl = vol_level(), hot = f || pl_volume_dragging();
    FocusId id = fid(&pl, 7, vol_index());
    if (focus_mode()) {
        /* "On focus": a pill with its name like the other buttons, growing to the left (the rail
         * is on its right), never into the row; no name below */
        Btn vb;
        const Btn *b = row_btn(vol_index(), &vb);
        int want = keys_mouse_mode() || pl.row_focus ? -1 : pl.bar_idx;
        float t = grow_follow(want, a), ext = pill_full_w(b) - d, room = x - row_end - dp(16);
        if (ext > room) ext = room > 0 ? room : 0;
        float pw = d;
        if (grow_idx == vol_index()) pw = d + ext * t;
        else if (grow_prev == vol_index()) pw = d + ext * (1.0f - t);
        pill_draw(id, b, x + d - pw, row_top, d, pw, f, 1);
        if (pw <= d + 0.5f) focus_hit_tip(id, b->label);
    } else {
        w_round_button(id, pl_volume_icon(), x, row_top, d, f, 0, 0);
        if (!f) focus_hit_tip(id, tr(silent ? S_webos_volume_muted : S_webos_volume));
    }
    if (f && !focus_mode()) {
        const char *lab = tr(silent ? S_webos_volume_muted : S_webos_volume);
        float lw = text_measure(lab, labb, NULL).w;
        text_draw(lab, labb, NULL, x + (d - lw) / 2, row_top + d + dp(4), TV.c.focus);
    }
    float cy = row_top + d / 2, th = hot ? dp(6) : dp(4), rx = x + d + dp(14);
    vol_rail = rectf(rx, cy - th / 2, VOL_RAIL_W, th);
    vol_drawn = a > 0.5f;
    gfx_rrect(vol_rail, th / 2, 0x40FFFFFFu);                /* as the sign's (pl_volume.c), white in every skin */
    float fw = VOL_RAIL_W * (float)lvl / 100.0f;
    Argb fill = silent ? 0x73FFFFFFu : hot ? TV.c.focus : 0xFFFFFFFF;
    if (fw > 0) gfx_rrect(rectf(rx, vol_rail.y, fw, th), th / 2, fill);
    float kr = hot ? dp(8) : dp(6);
    gfx_circle(rx + fw, cy, kr, silent ? 0x99FFFFFFu : 0xFFFFFFFF);
    if (hot && !silent) gfx_circle_stroke(rx + fw, cy, kr, dp(2), TV.c.focus);
    char v[8];
    snprintf(v, sizeof v, "%d", lvl);
    TextStyle vs = vol_value_style();
    float vw = text_measure(v, &vs, NULL).w;
    text_draw(v, &vs, NULL, rx + VOL_RAIL_W + dp(12) + vol_value_w() - vw, cy - text_line_height(&vs) / 2,
              silent ? TV.c.textMuted : TV.c.text);
}

/* ---- "On focus" ---- */

/* the pill that should stand (-1 none) and how far the move is: a new one starts the tween, a fresh bar (still
 * fading in) shows it at once */
static float grow_follow(int want, float a)
{
    if (want != grow_idx) {
        grow_prev = grow_idx;
        grow_idx = want;
        if (a < 0.999f) {
            grow_prev = -1;
            tween_set(&grow, 1.0f);
        } else {
            tween_set(&grow, 0.0f);
            tween_to(&grow, 1.0f, ANIM_FAST, EASE_COME);
        }
    }
    return tween_value(&grow);
}

/* a button as circle (w == d) or pill (w > d): symbol in the circle's place, the name after it once there is room */
static void pill_draw(FocusId id, const Btn *b, float x, float y, float d, float w, int focused, int rtl)
{
    focus_hit_rect(id, rectf(x, y, w, d), focused);    /* pointer hit list */
    int lit = focus_lit(id, focused);                   /* mouse mode: the hovered one is white (#630) */
    float r = d / 2, ip = d / 2;
    gfx_tag("bar_pill");
    if (b->disabled) gfx_push_alpha(0.35f);
    /* the app's focus look (#647): the skin's ink (white, green in Retro) like every other button, a little larger, a soft shadow, no ring; at rest dark glass */
    if (lit) {
        gfx_push_scale(x + w / 2, y + r, 1.08f);
        gfx_glow(rectf(x, y + dp(2), w, d), r, dp(8), 0x8C000000);
        gfx_rrect(rectf(x, y, w, d), r, ARGB(0xFF, TV.c.ink));
    } else {
        gfx_rrect(rectf(x, y, w, d), r, 0x73000000);
        gfx_rrect_stroke(rectf(x, y, w, d), r, dp(1.5f), 0x2EFFFFFF);
    }
    Argb fg = lit ? TV.c.background : TV.c.text;
    /* rtl: the symbol at the right end, the name before it (the volume button, whose rail is on its right) */
    float icx = rtl ? x + w - r : x + r;
    if (b->icon != IC_NONE) icon_draw(b->icon, icx - ip / 2, y + r - ip / 2, ip, fg);
    float full = pill_full_w(b);
    if (w > d + dp(4) && full > d) {
        float p = (w - d) / (full - d);
        TextStyle ts = pill_style();
        TextBox box = { FOCUS_TEXT_MAX, 1, TXT_LEFT };
        /* the name fades in over the second half of the growth, so the clip's hard edge is not seen (#649) */
        float ta = (p - 0.45f) / 0.55f;
        ta = ta < 0 ? 0 : ta > 1 ? 1 : ta;
        if (ta > 0.001f) {
            float tw = text_measure(b->label, &ts, &box).w;
            float tx = rtl ? x + w - d + dp(4) - tw : x + d - dp(4);
            gfx_push_clip(rtl ? rectf(x + dp(10), y, w - dp(10), d) : rectf(x, y, w - dp(10), d));
            gfx_push_alpha(ta * ta);
            text_draw(b->label, &ts, &box, tx, y + (d - text_line_height(&ts)) / 2, fg);
            gfx_pop_alpha();
            gfx_pop_clip();
        }
    }
    if (lit) gfx_pop_scale();
    if (b->disabled) gfx_pop_alpha();
    gfx_tag(NULL);
}

/* the quality chip (#647): the quality that plays as text, in the same looks as the round buttons */
static void chip_draw(FocusId id, const Btn *b, float x, float y, float d, float w, int focused)
{
    focus_hit_rect(id, rectf(x, y, w, d), focused);
    int lit = focus_lit(id, focused);
    float r = d / 2;
    TextStyle cs = chip_style();
    const char *t = q_label[0] ? q_label : "Auto";
    gfx_tag("bar_chip");
    if (b->disabled) gfx_push_alpha(0.35f);
    if (lit) {
        gfx_push_scale(x + w / 2, y + r, 1.08f);
        gfx_glow(rectf(x, y + dp(2), w, d), r, dp(8), 0x8C000000);
        gfx_rrect(rectf(x, y, w, d), r, ARGB(0xFF, TV.c.ink));
    } else {
        gfx_rrect(rectf(x, y, w, d), r, 0x73000000);
        gfx_rrect_stroke(rectf(x, y, w, d), r, dp(1.5f), 0x2EFFFFFF);
    }
    TextBox box = { w - dp(16), 1, TXT_CENTER };
    text_draw(t, &cs, &box, x + dp(8), y + (d - text_line_height(&cs)) / 2, lit ? TV.c.background : 0xFFFFFFFF);
    if (lit) gfx_pop_scale();
    if (b->disabled) gfx_pop_alpha();
    gfx_tag(NULL);
}

/* the blue dot on the chat button (the remote's blue key toggles the chat): only while it is
 * focused, sized in dp (#647) */
static void chat_dot(const Btn *b, float right, float top, int focused)
{
    if (b->act != A_CHAT || b->disabled || !focused) return;
    gfx_circle(right - dp(3), top + dp(3), dp(5), 0xFF101014u);
    gfx_circle(right - dp(3), top + dp(3), dp(3.5f), 0xFF3D8BFFu);
}

static void focus_row_draw(float x, float row_top, float d, float g, int n, float a)
{
    /* mouse mode: no pill, the circles stay where the pointer found them */
    int want = keys_mouse_mode() || pl.row_focus ? -1 : pl.bar_idx;
    float t = grow_follow(want, a);
    for (int i = 0; i < n; i++) {
        Btn more;
        const Btn *b = row_btn(i, &more);
        float rw = rest_w(b), w = rw;
        if (i == grow_idx) w = rw + (pill_full_w(b) - rw) * t;
        else if (i == grow_prev) w = rw + (pill_full_w(b) - rw) * (1.0f - t);
        int f = i == pl.bar_idx && !pl.row_focus;
        FocusId id = fid(&pl, 7, i);
        if (b->act == A_QUALITY) chip_draw(id, b, x, row_top, d, w, f);
        else pill_draw(id, b, x, row_top, d, w, f, 0);
        if (b->act == A_MORE) more_x = x;
        if (w <= rw + 0.5f) focus_hit_tip(id, b->label);  /* mouse mode: the name as a tooltip */
        chat_dot(b, x + w, row_top, focus_lit(id, f));
        x += w + g;
    }
}

void pl_bar_draw(void)
{
    float a = tween_value(&pl.bar_fade);
    vol_drawn = 0;
    if (a <= 0.001f) return;
    build();
    focus_keep();
    Rectf va = pl_video_area();
    float slide_top = -(1.0f - a) * dp(24), slide_bot = (1.0f - a) * dp(24);
    /* gradient over the whole video area (3.1) */
    Shade sh;
    memset(&sh, 0, sizeof sh);
    sh.horizontal = 0;
    sh.from = 0;
    sh.to = 1;
    sh.n = 4;
    sh.s[0] = (GradStop){ 0.0f, 0x00000000 };
    sh.s[1] = (GradStop){ 0.6f, 0x66000000 };
    sh.s[2] = (GradStop){ 0.8f, pl_bg_a(0xCC) };
    sh.s[3] = (GradStop){ 1.0f, pl_bg_a(0xF2) };
    gfx_push_alpha(a);
    gfx_shade(va, &sh);
    /* a soft shade at the top for clock and info, which have no plates (#647); baked and cached like the gradient */
    if (pref_bool(PREF_pref_player_info_corner) || strcmp(pref_str(PREF_pref_clock_time_format), "off")) {
        Shade top;
        memset(&top, 0, sizeof top);
        top.from = 0;
        top.to = 1;
        top.n = 3;
        top.s[0] = (GradStop){ 0.0f, 0x99000000 };
        top.s[1] = (GradStop){ 0.55f, 0x4D000000 };
        top.s[2] = (GradStop){ 1.0f, 0x00000000 };
        gfx_shade(rectf(va.x, 0, va.w, dp(200)), &top);
    }
    gfx_pop_alpha();
    pl_info_corner_draw(va, a, slide_top);
    clock_draw(va, a, slide_top);
    pl_captions_draw();
    /* the bar column at the bottom */
    int all = labels_all();
    float d = circle_d(), g = gap_w();
    TextStyle lab = label_style(0), labb = label_style(1);
    float llh = text_line_height(&labb);
    float bottom = SCREEN_H - dp(20) + slide_bot;
    int focus = focus_mode();
    float row_top = focus ? bottom - dp(12) - d : bottom - llh - dp(4) - d;   /* "On focus": no names below */
    gfx_push_alpha(a);
    const PlayerExt *rx = NULL;
    if (row_height_ext(&rx) && rx->bar_row_draw) {
        float rh = rx->bar_row_height();
        rx->bar_row_draw(rectf(va.x + BAR_MARGIN, row_top - dp(12) - rh, va.w - 2 * BAR_MARGIN, rh), pl.row_focus);
    }
    float x = va.x + BAR_MARGIN;
    int n = row_count() - has_vol;
    row_end = x;
    for (int i = 0; i < n; i++) {
        Btn more;
        row_end += slot_w(row_btn(i, &more)) + (i ? g : 0);
    }
    if (has_vol) vol_draw(row_top, d, pl.bar_idx == vol_index() && !pl.row_focus && !pl.more_open, &labb, a);
    if (focus) {
        focus_row_draw(x, row_top, d, g, n, a);
        n = 0;
    }
    for (int i = 0; i < n; i++) {
        Btn more;
        const Btn *b = row_btn(i, &more);
        float sw = slot_w(b), bw = rest_w(b);
        int f = i == pl.bar_idx && !pl.row_focus;
        FocusId id = fid(&pl, 7, i);
        if (b->act == A_MORE) more_x = x + (sw - bw) / 2;
        if (b->act == A_QUALITY) chip_draw(id, b, x + (sw - bw) / 2, row_top, d, bw, f);
        else w_round_button(id, b->icon, x + (sw - d) / 2, row_top, d, f && !pl.more_open ? 1 : f, 0, b->disabled);
        if (!f && !all) focus_hit_tip(id, b->label);   /* mouse mode: its label, when not shown below */
        chat_dot(b, x + (sw - bw) / 2 + bw, row_top, focus_lit(id, f));
        if (f || all) {
            const TextStyle *ls = f ? &labb : &lab;
            float lw = text_measure(b->label, ls, NULL).w;
            if (b->disabled) gfx_push_alpha(0.35f);
            text_draw(b->label, ls, NULL, x + (sw - lw) / 2, row_top + d + dp(4), f ? TV.c.focus : TV.c.textMedium);
            if (b->disabled) gfx_pop_alpha();
        }
        x += sw + g;
    }
    if (pl.more_open && pl.ov == OV_CONTROLS) more_draw(va, row_top);
    gfx_pop_alpha();
}
