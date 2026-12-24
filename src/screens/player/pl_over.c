/*
 * Quality menu, audio only and the statistics overlay (player_live.md 7, 8; PlayerQualityMenuOverlay.kt,
 * QualityController.kt, PlayerStatsOverlay.kt).
 *
 * The list is the master playlist's (qualitiesFromMaster: "Auto", Twitch's names, audio only last). The start path
 * keeps its parsed list to itself (quality.h is P18's), so the player reads the master once more in the background
 * 3 s after the picture started (cr_P26.md 2 asks for a reader of the start path's list); until it is there the menu
 * shows the current name only, like Android with no qualities known. Every choice is a reload of the same item with
 * the item's height cap (media_set_quality, playstart.h), as the TV pipeline has no track override (7.3 C mapping).
 */
#include "player_int.h"

#include "chatpanel.h"
#include "fmt.h"
#include "gfx.h"
#include "jobs.h"
#include "log.h"
#include "media.h"
#include "net.h"
#include "playerr.h"
#include "playstart.h"
#include "reg.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#define EMOTE_ANIM_DECLS_ONLY
#include "emote_anim.c"      /* frame meter of animated emotes (P36, U5) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- names ---- */

/* SDL_strcasestr arrived in SDL 2.26; the TV's SDL is 2.0.14 */
static const char *find_nocase(const char *hay, const char *needle)
{
    size_t len = SDL_strlen(needle);
    for (; *hay; hay++)
        if (!SDL_strncasecmp(hay, needle, len))
            return hay;
    return NULL;
}

static void display_name(const char *raw, char *out, size_t n)
{
    /* QualityMatch.displayName */
    if (!SDL_strcasecmp(raw, "audio_only") || !SDL_strcasecmp(raw, "Audio Only")) {
        snprintf(out, n, "%s", tr(S_player_quality_audio_only));
        return;
    }
    const char *s = find_nocase(raw, "(source)");
    if (s) {
        snprintf(out, n, "%.*s(%s)%s", (int)(s - raw), raw, tr(S_player_quality_source), s + 8);
        return;
    }
    snprintf(out, n, "%s", raw);
}

static long setting(void)
{
    return pref_int(pl.builtin == 2 ? PREF_prefs_VOD_video_quality_v3 : PREF_prefs_video_quality_v3);
}

const char *pl_quality_label(char *buf, size_t n)
{
    if (pl.q_cur >= 0 && pl.q_cur < pl.nq) display_name(pl.q[pl.q_cur].name, buf, n);
    else snprintf(buf, n, "%s", setting() == 4 ? "Source" : "Auto");
    return buf;
}

static int setting_cap(void)
{
    long v = setting();
    return v == 2 ? 720 : v == 3 ? 480 : 1080;
}

/* ---- the quality lowered after repeated stalls ----
 * The start path counts the stalls of the live item and asks here for one step down (the second stall within a
 * minute) and, after ten calm minutes, for one step back up. A step is the error card's lower cap (perr_lower_cap on
 * the variant list), at most down to AUTO_FLOOR, and a warm quality change with a note. The menu stays at "Auto": a
 * quality chosen in the menu (or lowered on the error card) is never changed here, and choosing one ends the steps. */
#define AUTO_FLOOR 360
static int auto_cap;                 /* the lowered cap, 0 = none */
static char auto_login[64];

static int auto_on(void)
{
    return auto_cap && pl_is_live() && !pl.mode && pl.q_cur < 0 && !pl.perr_cap && !strcmp(auto_login, pl.cur.login);
}

static int quality_step(int dir, int cap, const char *login)
{
    if (!login || strcmp(login, pl.cur.login)) return 0;
    if (!pl_is_live() || pl.mode) return -1;    /* not now (mini player, a mode): playstart asks again later */
    if (pl.q_cur >= 0 || pl.perr_cap) { auto_cap = 0; return 0; }   /* the menu's or the error card's choice holds */
    int was = auto_on() && auto_cap == cap ? auto_cap : 0;
    int h[PL_QMAX], n = 0;
    for (int i = 0; i < pl.nq && n < PL_QMAX; i++)
        if (pl.q[i].height > 0) h[n++] = pl.q[i].height;
    int top = setting_cap(), next;
    if (dir < 0) {
        next = perr_lower_cap(was ? was : cap > 0 ? cap : top, h, n);
        if (next < AUTO_FLOOR) return 0;
    } else {
        if (!was) { auto_cap = 0; return 0; }
        next = top;                          /* the next height above, at most the setting's */
        for (int i = 0; i < n; i++)
            if (h[i] > was && h[i] < next) next = h[i];
    }
    char hd[16], msg[96];
    snprintf(hd, sizeof hd, "%dp", next);
    if (dir > 0 && next >= top) {
        auto_cap = 0;
        media_set_quality(top);
    } else {
        auto_cap = next;
        snprintf(auto_login, sizeof auto_login, "%s", pl.cur.login);
        media_set_quality(next);
    }
    TRF(msg, sizeof msg, dir < 0 ? S_webos_quality_auto_lowered : S_webos_quality_auto_raised, TA_S(hd));
    LOGI("player", "%s: quality %s to %dp after %s", pl.cur.login, dir < 0 ? "lowered" : "raised", next,
         dir < 0 ? "repeated stalls" : "a calm time");
    pl_restart_stream();
    pl_hud(msg, 3000);
    return 1;
}

REGISTER_INIT(pl_quality_auto_init, INIT_SERVICES + 51);
int pl_quality_auto_init(void)
{
    ps_set_quality_step(quality_step);
    return 0;
}

int pl_quality_cap(void)
{
    if (pl.perr_cap) return pl.perr_cap;            /* lowered on the error card */
    if (auto_on()) return auto_cap;
    if (pl.q_cur >= 0 && pl.q_cur < pl.nq) return pl.q[pl.q_cur].height;
    return setting_cap();
}

void pl_quality_select(int i)
{
    pl_dismiss_overlay();   /* beforeSelect = dismissOverlay: all overlays close */
    if (i < 0 || i >= pl.nq) return;
    pl.perr_cap = 0;
    auto_cap = 0;           /* a choice in the menu ends the steps after stalls */
    if (pl.q[i].height == 0) {
        pl.q_cur = -1;
        media_set_quality(setting_cap());
    } else {
        pl.q_cur = i;
        if (pl.q[i].height > 0) pl.q_last_picture = i;
        media_set_quality(pl.q[i].height);
    }
    pl_restart_stream();
    pl_publish();
}

void pl_toggle_audio_only(void)
{
    int audio = -1;
    for (int i = 0; i < pl.nq; i++) if (pl.q[i].height == -1) audio = i;
    if (audio < 0) return;   /* no audio only (clips): nothing happens */
    if (pl.q_cur == audio) {
        if (pl.q_last_picture > 0) pl_quality_select(pl.q_last_picture);
        else pl_quality_select(0);
    } else {
        int keep_overlay = pl.ov;
        pl_quality_select(audio);
        (void)keep_overlay;
    }
}

/* ---- the list (background) ---- */

typedef struct { char login[64]; PlQuality q[PL_QMAX]; int n; } QJob;

static void q_run(void *ud)
{
    QJob *j = ud;
    j->n = twp_master_qualities(j->login, j->q, PL_QMAX);
}

/* One request at a time; an empty answer (network, a token refused twice) is asked again after 2, 4 and 8 s for the
 * same channel, and opening the menu asks at once: one failure left the menu, the audio key and the hub's list empty
 * until the next channel */
#define Q_RETRIES 3
static int q_busy, q_tries;
static char q_login[64];

static void q_retry(void *ud)
{
    (void)ud;
    pl_quality_fetch();
}

static void q_done(void *ud, int dropped)
{
    QJob *j = ud;
    q_busy = 0;
    int same = !dropped && pl.open && pl.has_item && !SDL_strcasecmp(pl.cur.login, j->login);
    if (same && j->n > 0) {
        memcpy(pl.q, j->q, sizeof pl.q);
        pl.nq = j->n;
        pl.q_loaded = 1;
        pl_publish();
        if (pl.ov == OV_QUALITY) {
            Uint32 at = pl.qmenu.scroll.at;      /* the open menu gets its list: it stands already */
            pl_quality_open();
            pl.qmenu.scroll.at = at;
            app_dirty();
        }
    } else if (same && q_tries < Q_RETRIES) {
        app_timer(2000u << q_tries, q_retry, NULL);
        q_tries++;
    } else if (!same && pl.open && pl.has_item && !pl.q_loaded) {
        /* the answer of a channel zapped away from: the one that plays now was skipped while it ran (q_busy) */
        pl_quality_fetch();
    }
    free(j);
}

void pl_quality_fetch(void)
{
    if (!pl.has_item || pl.builtin != 1 || !pl.cur.login[0] || pl.q_loaded || q_busy) return;
    if (SDL_strcasecmp(q_login, pl.cur.login) != 0) {
        snprintf(q_login, sizeof q_login, "%s", pl.cur.login);
        q_tries = 0;
    }
    /* a replayed run (testdrive) skips it: its usher URL takes a random number out of the start path's order, so the
     * start's own recorded requests would be missed; scripts set the list with "player_quality" */
    if (net_replaying()) return;
    QJob *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->login, sizeof j->login, "%s", pl.cur.login);
    if (!jobs_submit(JP_BACKGROUND, pl.gen, "pl_q", q_run, q_done, j)) free(j);
    else q_busy = 1;
}

/* ---- quality menu (7.1) ---- */

static char qnames[PL_QMAX][64];
static char qcur_name[64];

void pl_quality_open(void)
{
    if (!pl.q_loaded) pl_quality_fetch();   /* opened before the list came, or after it failed */
    Menu *m = &pl.qmenu;
    menu_init(m, tr(S_player_panel_quality), -1);
    m->glass = 1;
    char cur[64];
    pl_quality_label(cur, sizeof cur);
    if (!pl.nq) {
        snprintf(qcur_name, sizeof qcur_name, "%s", cur);
        menu_add(m, qcur_name, IC_NONE);
        m->selected = -1;
        m->focus = 0;
    } else {
        int sel = -1;
        for (int i = 0; i < pl.nq && i < PL_QMAX; i++) {
            display_name(pl.q[i].name, qnames[i], sizeof qnames[i]);
            menu_add(m, qnames[i], IC_NONE);
            if (pl.q_cur == i || (pl.q_cur < 0 && i == 0 && !strcmp(cur, "Auto"))) sel = i;
        }
        m->selected = sel;
        m->focus = sel >= 0 ? sel : 0;
    }
    pl.ok_seen = 0;
}

int pl_quality_key(const KeyEv *k)
{
    Menu *m = &pl.qmenu;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) pl_show_overlay(OV_CONTROLS); return 1; }
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act == KA_DOWN) pl.ok_seen = 1;
        if (k->act == KA_UP && pl.ok_seen) {
            pl.ok_seen = 0;
            if (!pl.nq) pl_dismiss_overlay();
            else pl_quality_select(m->focus);
        }
        return 1;
    }
    if (k->act != KA_DOWN && k->act != KA_REPEAT) return k->code == K_UP || k->code == K_DOWN;
    if (k->code == K_UP) { if (m->focus > 0) m->focus--; return 1; }
    if (k->code == K_DOWN) { if (m->focus < m->n - 1) m->focus++; return 1; }
    return k->code == K_LEFT || k->code == K_RIGHT;
}

/* The menus that stand without the bar (quality here, speed in pv_draw.c speed_draw) share one anchor
 *: the video's right edge less the bar's 48 dp (not the screen's, under a chat beside the
 * video), bottom 120 dp above the screen's foot, the top never above 116 dp so the info corner stays readable. The
 * More menu hangs above its button (pl_bar.c more_draw). */
void pl_quality_draw(void)
{
    Menu *m = &pl.qmenu;
    Rectf va = pl_video_area();
    float bottom = SCREEN_H - dp(120), max_h = bottom - dp(116), right = va.x + va.w - dp(48);
    menu_draw(m, right - menu_width(m), bottom - menu_height(m, max_h), max_h);
}

/* ---- statistics (8) ---- */

static int stat_val(const char *stats, const char *key, double *v)
{
    char k[24];
    snprintf(k, sizeof k, "%s=", key);
    for (const char *p = stats; p && *p; ) {
        if (!strncmp(p, k, strlen(k))) { *v = atof(p + strlen(k)); return 1; }
        p = strchr(p, ';');
        if (p) p++;
    }
    return 0;
}

int pl_stats_tick(Uint32 now)
{
    if (pl.stats_at && now - pl.stats_at < 1000) return 0;
    pl.stats_at = now;
    char st[256];
    media_stats(st, sizeof st);
    double br = 0, buf = -1;
    stat_val(st, "bitrate", &br);
    if (!stat_val(st, "buffer", &buf)) buf = (double)media_buffered_ms();
    if (pl.n_spark == 30) {
        memmove(pl.spark_rate, pl.spark_rate + 1, 29 * sizeof(float));
        memmove(pl.spark_buf, pl.spark_buf + 1, 29 * sizeof(float));
        pl.n_spark--;
    }
    pl.spark_rate[pl.n_spark] = (float)br;
    pl.spark_buf[pl.n_spark] = (float)(buf < 0 ? 0 : buf);
    pl.n_spark++;
    app_dirty_at(now + 1000);
    return 1;
}

static void sparkline(const float *v, int n, Rectf r, Argb c)
{
    if (n < 2) return;
    float lo = v[0], hi = v[0];
    for (int i = 1; i < n; i++) { if (v[i] < lo) lo = v[i]; if (v[i] > hi) hi = v[i]; }
    float range = hi - lo > 0 ? hi - lo : 1;
    float step = r.w / (float)(n - 1);
    for (int i = 1; i < n; i++) {
        float x0 = r.x + step * (i - 1), x1 = r.x + step * i;
        float y0 = r.y + (1 - (v[i - 1] - lo) / range) * r.h, y1 = r.y + (1 - (v[i] - lo) / range) * r.h;
        gfx_line(x0, y0, x1, y1, dp(2), 1, c);
    }
}

static float stats_h;
Rectf pl_stats_box(void) { return rectf(dp(32), dp(32), dp(360), stats_h); }

void pl_stats_draw(void)
{
    char st[256];
    media_stats(st, sizeof st);
    double w = 0, h = 0, fps = 0, br = 0, dropped = -1, buf = -1;
    stat_val(st, "width", &w);
    stat_val(st, "height", &h);
    stat_val(st, "fps", &fps);
    stat_val(st, "bitrate", &br);
    stat_val(st, "dropped", &dropped);
    if (!stat_val(st, "buffer", &buf)) buf = (double)media_buffered_ms();
    if (w <= 0 && h > 0) w = (double)(long)(h * 16 / 9);
    char res[64], rate[48], drop[48], bufs[32], lat[32], delay[32], mem[32], n1[24];
    if (h > 0) snprintf(res, sizeof res, "%d \xC3\x97 %d @ %d fps", (int)w, (int)h, (int)fps);
    else snprintf(res, sizeof res, "\xE2\x80\x93");
    snprintf(rate, sizeof rate, "%ld kbps", (long)(br / 1000));
    if (dropped >= 0) snprintf(drop, sizeof drop, "%d / %d", (int)dropped, (int)dropped);
    else snprintf(drop, sizeof drop, "\xE2\x80\x93");
    fmt_dec1(buf < 0 ? 0 : buf / 1000.0, n1, sizeof n1);
    snprintf(bufs, sizeof bufs, "%s s", n1);
    long off = pl_is_live() ? media_live_offset_ms() : -1;
    lat[0] = 0;
    if (off >= 0) { fmt_dec1(off / 1000.0, n1, sizeof n1); snprintf(lat, sizeof lat, "%s s", n1); }
    float cd = chat_panel_delay_s();
    delay[0] = 0;
    if (cd >= 0 && pl_is_live() && !pl_chat_interim()) { fmt_dec1(cd, n1, sizeof n1); snprintf(delay, sizeof delay, "%s s", n1); }
    snprintf(mem, sizeof mem, "%ld MB", (long)(app_perf()->rss_bytes >> 20));
    /* "Animated emotes": n x fps each = frames/s (PlayerStatsOverlay.kt, EmoteFrameMeter.kt) */
    char emo[64];
    float efps = 0;
    int nem = 0;
    emo[0] = 0;
    if (ea_meter(&efps, &nem) && nem > 0) {
        char each[24];
        fmt_dec1(efps / (float)nem, each, sizeof each);
        snprintf(emo, sizeof emo, "%d \xC3\x97 %s fps = %.0f /s", nem, each, efps);
    }

    TextStyle ts = text_style(16, FW_BOLD), ls = text_style(12, FW_REGULAR), vs = text_style(12, FW_SEMIBOLD);
    float lh = text_line_height(&ls) + dp(4);
    float spark = dp(28);
    int rows = 5 + (lat[0] != 0) + (delay[0] != 0) + (emo[0] != 0);
    int sparks = (pl.n_spark >= 2) * 2;
    Rectf box = pl_stats_box();
    float x = box.x, y = box.y, pw = box.w;
    float ph = stats_h = dp(16) + text_line_height(&ts) + dp(12) + rows * lh + sparks * spark + dp(16);
    gfx_rrect(rectf(x, y, pw, ph), rad(16), ARGB(0xE6, TV.c.surface));
    gfx_rrect_stroke(rectf(x, y, pw, ph), rad(16), dp(1), glass_tv(0.15f));
    float cx = x + dp(16), cw = pw - dp(32), cy = y + dp(16);
    text_draw(tr(S_player_stats_title), &ts, NULL, cx, cy, 0xFFFFFFFF);
    cy += text_line_height(&ts) + dp(12);
#define ROW(label_, value_) do { \
        text_draw(tr(label_), &ls, NULL, cx, cy + dp(2), TV.c.textMuted); \
        float vw_ = text_measure((value_), &vs, NULL).w; \
        text_draw((value_), &vs, NULL, cx + cw - vw_, cy + dp(2), 0xFFFFFFFF); \
        cy += lh; } while (0)
    ROW(S_player_stats_resolution, res);
    ROW(S_player_stats_bitrate, rate);
    if (pl.n_spark >= 2) { sparkline(pl.spark_rate, pl.n_spark, rectf(cx, cy + dp(4), cw, spark - dp(8)), TV.c.accent); cy += spark; }
    ROW(S_player_stats_dropped, drop);
    ROW(S_player_stats_buffer, bufs);
    if (pl.n_spark >= 2) { sparkline(pl.spark_buf, pl.n_spark, rectf(cx, cy + dp(4), cw, spark - dp(8)), 0xFF00E676); cy += spark; }
    if (emo[0]) ROW(S_player_stats_emotes, emo);
    if (lat[0]) ROW(S_player_stats_latency, lat);
    if (delay[0]) ROW(S_player_stats_chat_delay, delay);
    ROW(S_player_stats_memory, mem);
#undef ROW
}
