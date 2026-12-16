/*
 * Control bar of the player (player_live.md 3, 2.3, 2.4, 4; PlayerControlsOverlay.kt, PlayerStreamInfo.kt): the
 * gradient, the clock plate, the info corner, the round buttons (compact / with names), the overflow into "More" and
 * its panel. Keys: Left/Right move the highlight (no wrap), OK acts on key UP and only when the bar saw the key DOWN
 * (B28), Up focuses an extension's bar row (live rewind timeline, P34), Menu toggles "More", Back closes "More" first.
 *
 * The buttons are built from the item (live / recording), the settings and the extensions' bar_buttons(): an
 * extension's buttons go in front of the first built-in button whose Android number (3.5) is larger than its slot.
 */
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
#include "widgets.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

enum {
    A_EXT, A_LIVE, A_QUALITY, A_CHAT, A_CHAT_LAYOUT, A_CHANNEL, A_FOLLOW, A_SEARCH, A_SEND, A_ADJUST, A_EMOTES,
    A_STATS, A_PHONE, A_MORE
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
static char q_label[64];

static int labels_all(void) { return !strcmp(pref_str(PREF_pref_player_bar_labels), "all"); }

static TextStyle label_style(int bold)
{
    TextStyle s = text_style(10, bold ? FW_BOLD : FW_REGULAR);
    return s;
}

static float slot_w(const Btn *b)
{
    if (!labels_all()) return dp(46);
    TextStyle s = label_style(1);
    float w = text_measure(b->label, &s, NULL).w + dp(8);
    return w > dp(76) ? w : dp(76);
}

static float gap_w(void) { return labels_all() ? dp(6) : dp(4); }
static float circle_d(void) { return labels_all() ? dp(44) : dp(40); }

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

static void build(void)
{
    n_btns = 0;
    int live = pl_is_live();
    if (live && pl_far_behind()) add(A_LIVE, 1, IC_exo_icon_fastforward, tr(S_player_btn_live), 0);
    pl_quality_label(q_label, sizeof q_label);
    add(A_QUALITY, 5, IC_ic_baseline_high_quality_24px, q_label[0] ? q_label : tr(S_player_btn_quality), 0);
    add(A_CHAT, 7, IC_ic_baseline_chat_24px, tr(S_player_btn_chat), 0);
    add(A_CHAT_LAYOUT, 8, IC_ic_baseline_aspect_ratio_24px, tr(S_player_btn_chat_layout), 0);
    add(A_CHANNEL, 9, IC_ic_baseline_person_24px, tr(S_player_btn_channel), 0);
    if (live) add(A_FOLLOW, 10, pl.followed == 1 ? IC_ic_follow_fill : IC_ic_follow_outline, tr(S_player_btn_follow), 0);
    add(A_SEARCH, 11, IC_magnify, tr(S_player_btn_search), 0);
    add(A_SEND, 14, IC_send_message, tr(S_player_more_send_message), 0);
    add(A_ADJUST, 15, IC_ic_resize_chat, tr(S_player_more_chat_position), 0);
    add(A_EMOTES, 18, IC_ic_emotes_reload, tr(S_player_more_reload_emotes), 0);
    add(A_STATS, 20, IC_stat4nerds, tr(S_player_more_stats), 0);
    if (pref_bool(PREF_pref_companion_enabled)) add(A_PHONE, 21, IC_ic_remote, tr(S_player_more_phone), 0);
    merge_ext();
    /* overflow into "More" (3.6) */
    Rectf va = pl_video_area();
    float avail = va.w - 2 * dp(32) - dp(24), g = gap_w();
    float total = 0;
    for (int i = 0; i < n_btns; i++) total += slot_w(&btns[i]) + (i ? g : 0);
    has_more = 0;
    n_visible = n_btns;
    if (total > avail) {
        Btn more = { A_MORE, 99, IC_ic_more, tr(S_player_more), 0, NULL };
        float used = slot_w(&more);
        int k = 0;
        while (k < n_btns && used + g + slot_w(&btns[k]) <= avail) { used += g + slot_w(&btns[k]); k++; }
        n_visible = k > 0 ? k : 1;
        has_more = 1;
    }
}

static int row_count(void) { return n_visible + has_more; }

static const Btn *row_btn(int i, Btn *more)
{
    if (i < n_visible) return &btns[i];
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

static void run(const Btn *b)
{
    if (b->disabled) return;
    Item it = pl.cur;
    NavArg a;
    memset(&a, 0, sizeof a);
    a.item = &it;
    switch (b->act) {
    case A_EXT: if (b->run) b->run(); break;
    case A_LIVE: pl_jump_live(); break;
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
    case A_EMOTES:
        if (pl_chat_interim()) emotes_reload(EMOTES_ALL);
        else chat_panel_reload_emotes();
        break;
    case A_STATS: pl_set_overlay(OV_STATS); break;
    case A_PHONE: pl_dismiss_overlay(); nav_go(NAV_PAIR, NULL); break;
    case A_MORE:
        pl.more_open = 1;
        pl.more_idx = 0;
        pl.moremenu_h = 0;
        break;
    default: break;
    }
    app_dirty();
}

void pl_bar_open(int from_picture, int with_more)
{
    build();
    if (from_picture) { pl.bar_idx = 0; pl.more_open = 0; }
    if (with_more) {
        int was = pl.ov == OV_CONTROLS && pl.more_open;
        pl.bar_idx = row_count() - 1;
        pl.more_open = has_more && !was;
        pl.more_idx = 0;
        pl.moremenu_h = 0;
    }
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
            if (pl.more_idx >= 0 && pl.more_idx < hidden) run(&btns[n_visible + pl.more_idx]);
        }
        return 1;
    }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return 1;
    if (k->code == K_UP && pl.more_idx > 0) pl.more_idx--;
    else if (k->code == K_DOWN && pl.more_idx < hidden - 1) pl.more_idx++;
    return k->code == K_UP || k->code == K_DOWN || k->code == K_LEFT || k->code == K_RIGHT;
}

int pl_bar_key(const KeyEv *k)
{
    build();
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
    case K_UP:
        if (row_height_ext(NULL)) { if (k->act == KA_DOWN) pl.row_focus = 1; return 1; }
        return 0;
    case K_OK: case K_ENTER:
        if (k->act == KA_DOWN) { pl.ok_seen = 1; return 1; }
        if (k->act == KA_UP) {
            if (pl.ok_seen) {
                Btn more;
                pl.ok_seen = 0;
                run(row_btn(pl.bar_idx, &more));
            }
            return 1;
        }
        return 1;
    case K_MENU:
        if (k->act == KA_DOWN) {
            if (has_more) {
                int open = !pl.more_open;
                pl.bar_idx = n - 1;
                pl.more_open = open;
                pl.more_idx = 0;
                pl.moremenu_h = 0;
            } else {
                pl.bar_idx = n - 1;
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
    const char *f = pref_str(PREF_pref_clock_time_format);
    if (!strcmp(f, "h:mm a")) {
        int h = tm.tm_hour % 12;
        snprintf(t, n, "%d:%02d %s", h ? h : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
    } else if (!strcmp(f, "HH:mm")) {
        snprintf(t, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
    } else {
        snprintf(t, n, "%d:%02d", tm.tm_hour, tm.tm_min);
    }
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

static void clock_draw(Rectf va, float a, float slide)
{
    if (!pref_bool(PREF_pref_clock_showclock) || !pref_bool(PREF_pref_clock_showlocal)) return;
    char t[32], d[32];
    clock_text(t, sizeof t, d, sizeof d);
    TextStyle ts = text_style(22, FW_SEMIBOLD), ds = text_style(12, FW_REGULAR);
    TextMetrics mt = text_measure(t, &ts, NULL), md = d[0] ? text_measure(d, &ds, NULL) : (TextMetrics){ 0 };
    float w = (mt.w > md.w ? mt.w : md.w) + dp(32), h = mt.h + (d[0] ? md.h : 0) + dp(16);
    float dx, dy;
    pl_drift("clock", &dx, &dy);
    float x = va.x + va.w - dp(40) - w + dx, y = dp(28) + slide + dy;
    gfx_push_alpha(a);
    gfx_rrect(rectf(x, y, w, h), rad(12), pl_bg_a(0xCC));
    text_draw(t, &ts, NULL, x + w - dp(16) - mt.w, y + dp(8), TV.c.text);
    if (d[0]) text_draw(d, &ds, NULL, x + w - dp(16) - md.w, y + dp(8) + mt.h, TV.c.textMuted);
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
    int box = it->game_id[0] && strcmp(it->game_id, "0");
    /* geometry: the column is at most 640 dp, and the plate keeps 24 dp off both sides of the video area */
    float colmax = dp(640), room = va.w - 2 * dp(24) - (dp(16) + dp(56) + dp(16) + dp(16));
    if (room < colmax) colmax = room;
    float lh1 = text_line_height(&ns), lh3 = text_line_height(&ts);
    float pill_w = text_measure("LIVE", &ps, NULL).w + dp(12), pill_h = text_line_height(&ps) + dp(2);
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
    float inner_h = ch > dp(56) ? ch : dp(56);
    float pw = dp(16) + dp(56) + dp(16) + cw + dp(16), ph = inner_h + dp(24);
    float dx, dy;
    pl_drift("info", &dx, &dy);
    float x = va.x + dp(24) + dx, y = dp(24) + slide + dy;
    gfx_push_alpha(a);
    gfx_rrect(rectf(x, y, pw, ph), rad(16), 0x8C000000);
    /* avatar */
    float ax = x + dp(16), ay = y + (ph - dp(56)) / 2;
    if (it->avatar[0]) {
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = rq.h = 112;
        rq.circle = 1;
        rq.group = pl.gen;
        rq.visible = 1;
        rq.tick = IMG_TICK_DAY;
        img_draw(it->avatar, &rq, rectf(ax, ay, dp(56), dp(56)), 0x00000000, 1.0f);
    }
    float cx = ax + dp(56) + dp(16), cy = y + (ph - ch) / 2;
    TextBox nb = { colmax - (w1 - text_measure(name, &ns, NULL).w), 1, TXT_LEFT };
    TextMetrics nm = text_draw(name, &ns, &nb, cx, cy, 0xFFFFFFFF);
    float ix = cx + nm.w;
    if (pl.followed == 1) { ix += dp(8); icon_draw(IC_home_heart, ix, cy + (lh1 - dp(16)) / 2, dp(16), TV.c.accentLight); ix += dp(16); }
    if (fav) { ix += dp(8); icon_draw(IC_home_star, ix, cy + (lh1 - dp(16)) / 2, dp(16), 0xFFFFC34D); }
    float y2 = cy + lh1 + dp(3), tx = cx;
    if (live) {
        gfx_rrect(rectf(cx, y2 + (l2h - pill_h) / 2, pill_w, pill_h), rad(4), far ? 0xFF5C5C66 : TV.c.live);
        text_draw("LIVE", &ps, NULL, cx + dp(6), y2 + (l2h - pill_h) / 2 + dp(1), 0xFFFFFFFF);
        tx += pill_w + dp(8);
    }
    if (l2[0]) {
        TextBox b2 = { cx + colmax - tx, 1, TXT_LEFT };
        text_draw(l2, &ts, &b2, tx, y2 + (l2h - lh3) / 2, glass(0.75f) | 0xFFFFFF);
    }
    float y3 = y2 + l2h + dp(3);
    tx = cx;
    if (box) {
        char url[200];
        snprintf(url, sizeof url, "https://static-cdn.jtvnw.net/ttv-boxart/%s-52x72.jpg", it->game_id);
        ImgReq rq;
        memset(&rq, 0, sizeof rq);
        rq.w = 36;
        rq.h = 48;
        rq.radius = rad(3);
        rq.group = pl.gen;
        rq.visible = 1;
        rq.tick = IMG_TICK_DAY;
        img_draw(url, &rq, rectf(tx, y3 + (l3h - dp(24)) / 2, dp(18), dp(24)), 0x00000000, 1.0f);
        tx += dp(18) + dp(8);
    }
    if (l3[0]) {
        TextBox b3 = { l3max, 1, TXT_LEFT };
        text_draw(l3, &ts, &b3, tx, y3 + (l3h - lh3) / 2, glass(0.75f) | 0xFFFFFF);
    }
    gfx_pop_alpha();
}

static void more_draw(Rectf va)
{
    Menu *m = &pl.moremenu;
    menu_init(m, tr(S_player_more), -1);
    m->glass = 1;
    for (int i = n_visible; i < n_btns; i++) {
        int k = menu_add(m, btns[i].label, btns[i].icon);
        if (k >= 0) m->disabled[k] = (unsigned char)btns[i].disabled;
    }
    m->focus = pl.more_idx;
    m->nav.idx = pl.more_idx;
    float right = va.x + va.w - dp(32), bottom = SCREEN_H - dp(140);
    if (pl.moremenu_h <= 0) {
        gfx_push_clip(rectf(0, 0, 0, 0));
        pl.moremenu_h = menu_draw(m, 0, 0, bottom);
        gfx_pop_clip();
    }
    menu_draw(m, right - dp(280), bottom - pl.moremenu_h, bottom);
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

void pl_bar_draw(void)
{
    float a = tween_value(&pl.bar_fade);
    if (a <= 0.001f) return;
    build();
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
    gfx_pop_alpha();
    pl_info_corner_draw(va, a, slide_top);
    clock_draw(va, a, slide_top);
    /* the bar column at the bottom */
    int all = labels_all();
    float d = circle_d(), g = gap_w();
    TextStyle lab = label_style(0), labb = label_style(1);
    float llh = text_line_height(&labb);
    float bottom = SCREEN_H - dp(20) + slide_bot;
    float row_top = bottom - llh - dp(4) - d;
    gfx_push_alpha(a);
    const PlayerExt *rx = NULL;
    if (row_height_ext(&rx) && rx->bar_row_draw) {
        float rh = rx->bar_row_height();
        rx->bar_row_draw(rectf(va.x + dp(32), row_top - dp(12) - rh, va.w - dp(64), rh), pl.row_focus);
    }
    float x = va.x + dp(32) + dp(24);
    int n = row_count();
    for (int i = 0; i < n; i++) {
        Btn more;
        const Btn *b = row_btn(i, &more);
        float sw = slot_w(b);
        int f = i == pl.bar_idx && !pl.row_focus;
        w_round_button(fid(&pl, 7, i), b->icon, x + (sw - d) / 2, row_top, d, f && !pl.more_open ? 1 : f, 0, b->disabled);
        if (b->act == A_CHAT && !b->disabled) {     /* blue on the remote toggles it */
            gfx_circle(x + (sw - d) / 2 + d - 6, row_top + 6, 10, 0xFF101014u);
            gfx_circle(x + (sw - d) / 2 + d - 6, row_top + 6, 7, 0xFF3D8BFFu);
        }
        if (f || all) {
            const TextStyle *ls = f ? &labb : &lab;
            float lw = text_measure(b->label, ls, NULL).w;
            if (b->disabled) gfx_push_alpha(0.35f);
            text_draw(b->label, ls, NULL, x + (sw - lw) / 2, row_top + d + dp(4), f ? TV.c.focus : TV.c.textMedium);
            if (b->disabled) gfx_pop_alpha();
        }
        x += sw + g;
    }
    if (pl.more_open && pl.ov == OV_CONTROLS) more_draw(va);
    gfx_pop_alpha();
}
