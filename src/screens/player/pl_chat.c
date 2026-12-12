/*
 * Interim chat of the player while chatpanel.h is still the wave-0 shim (P28 builds the real chat view after this
 * package). Without it the live player would show no chat where the 0.6.x player had one (legacy_chatview.c). It is
 * the 0.6.x view on the P17 chat core: a panel on the right side of the video area, newest line at the bottom, names
 * in their chat colour, Twitch and third-party emotes as pictures, at most four redraws a second.
 *
 * Detection (player.c): after chat_panel_open + chat_panel_set_visible(1) of a live item, a real chat view reports
 * its rect (chat_panel_rect = 1); the shim reports none, and then this view stands in for the player's lifetime.
 * PL_CHAT_INTERIM 0 switches it off for good (cr_P26.md 1: P28 or the integrator deletes this file with it).
 */
#include "player_int.h"

#include "chat.h"
#include "chatcolor.h"
#include "emotes.h"
#include "gfx.h"
#include "img.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <string.h>

#ifndef PL_CHAT_INTERIM
#define PL_CHAT_INTERIM 1
#endif

#define PANEL_W 448             /* 1920 - 1472: the chat's width at the default text size (ref shots 81, 84) */
#define PAD 28
#define EMOTE 48
#define SHOWN 60

static ChatMsg msgs[SHOWN];
static int n_msgs;
static unsigned shown_version;
static Uint32 shown_at;
static char joined[64];

int pl_chat_interim(void)
{
    return PL_CHAT_INTERIM && pl.interim == 1;
}

void pl_chat_open(const Item *it)
{
    if (!it || !it->login[0]) { pl_chat_close(); return; }
    if (!strcmp(joined, it->login)) return;
    snprintf(joined, sizeof joined, "%s", it->login);
    chat_join(it->login);
    emotes_enter(it->user_id, it->login, pref_bool(PREF_pref_chat_recent_messages));
    n_msgs = 0;
    shown_version = 0;
    app_dirty();
}

void pl_chat_close(void)
{
    if (joined[0]) chat_leave();
    joined[0] = 0;
    n_msgs = 0;
    app_dirty();
}

Rectf pl_chat_rect(void)
{
    if (!pl_chat_interim() || !joined[0] || !pl.chat_on) return rectf(0, 0, 0, 0);
    return rectf(SCREEN_W - PANEL_W, 0, PANEL_W, SCREEN_H);
}

int pl_chat_tick(Uint32 now)
{
    if (!joined[0]) return 0;
    unsigned v = chat_changes() ^ emotes_changes();
    if (v == shown_version) return 0;
    if (now - shown_at < 250) { app_dirty_at(shown_at + 250); return 0; }
    shown_version = v;
    shown_at = now;
    n_msgs = chat_snapshot(msgs, SHOWN, NULL);
    return 1;
}

static TextStyle chat_style(void) { return text_style(16, FW_REGULAR); }

/* lays out one message in the panel; draws it when draw is set; returns its height */
static float message(const ChatMsg *m, float y, int draw)
{
    TextStyle ts = chat_style(), ns = ts, ss = text_style(14, FW_REGULAR);
    ns.weight = FW_BOLD;
    float lh = text_line_height(&ts);
    if (lh < EMOTE + 4) lh = EMOTE + 4;
    float x0 = SCREEN_W - PANEL_W + PAD, right = SCREEN_W - PAD;
    float x = x0, top = y, space = text_space_width(&ts);
    Argb body = m->flags & CHAT_DELETED ? 0xFF77777Fu : TV.c.text;
    if (m->system[0]) {
        TextBox b = { right - x0, 3, TXT_LEFT };
        TextMetrics sm = draw ? text_draw(m->system, &ss, &b, x0, y, 0xFFD6CCFF) : text_measure(m->system, &ss, &b);
        y += sm.h;
        if (!m->text[0]) return y - top + 8;
    }
    char name[80];
    snprintf(name, sizeof name, "%s:", m->name[0] ? m->name : m->user);
    unsigned col = chat_name_color(chat_name_mode(pref_str(PREF_pref_chat_name_colors)), m->color_tag, m->name,
                                   TV.c.chatSide & 0xFFFFFF, TV.c.accent & 0xFFFFFF);
    float nw = text_measure(name, &ns, NULL).w;
    if (draw) text_draw(name, &ns, NULL, x, y + (lh - text_line_height(&ns)) / 2, ARGB(0xFF, col));
    x += nw + space;
    EmotePlace ep[32];
    int ne = emotes_place(m, EMOTES_ALL, 0, ep, 32);
    int e = 0;
    const char *t = m->text;
    int len = (int)strlen(t), p = 0;
    while (p < len) {
        while (p < len && t[p] == ' ') p++;
        if (p >= len) break;
        if (e < ne && ep[e].start <= p) {
            char url[200];
            const char *u = ep[e].e.provider == EMOTES_TWITCH ? emote_twitch_url(ep[e].e.id, 0, url, sizeof url) : ep[e].e.url;
            float ew = EMOTE;
            if (ep[e].e.w > 0 && ep[e].e.h > 0) ew = (float)ep[e].e.w * EMOTE / ep[e].e.h;
            if (ew > 3 * EMOTE) ew = 3 * EMOTE;
            if (ep[e].base < 0) {
                if (x + ew > right && x > x0) { x = x0; y += lh; }
                if (draw && u && u[0]) {
                    ImgReq rq;
                    memset(&rq, 0, sizeof rq);
                    rq.w = (int)ew;
                    rq.h = EMOTE;
                    rq.group = pl.gen;
                    rq.visible = 1;
                    img_draw(u, &rq, rectf(x, y + (lh - EMOTE) / 2, ew, EMOTE), 0x00000000, 1.0f);
                }
                x += ew + space;
            }
            p = ep[e].start + ep[e].len;
            e++;
            continue;
        }
        int q = p;
        while (q < len && t[q] != ' ' && !(e < ne && ep[e].start == q)) q++;
        char word[256];
        int n = q - p < (int)sizeof word - 1 ? q - p : (int)sizeof word - 1;
        memcpy(word, t + p, (size_t)n);
        word[n] = 0;
        float ww = text_measure(word, &ts, NULL).w;
        if (x + ww > right && x > x0) { x = x0; y += lh; }
        if (draw) {
            TextBox b = { right - x, 1, TXT_LEFT };
            text_draw(word, &ts, &b, x, y + (lh - text_line_height(&ts)) / 2, body);
        }
        x += ww + space;
        p = q;
    }
    return y + lh - top + 8;
}

void pl_chat_draw(void)
{
    if (!pl_chat_interim() || !joined[0] || !pl.chat_on) return;
    Rectf r = pl_chat_rect();
    gfx_fill(r, ARGB(0xFF, TV.c.chatSide));
    if (!n_msgs) return;
    float y = SCREEN_H - dp(12);
    int first = n_msgs;
    while (first > 0) {
        float h = message(&msgs[first - 1], 0, 0);
        if (y - h < dp(10)) break;
        y -= h;
        first--;
    }
    gfx_push_clip(r);
    for (int i = first; i < n_msgs; i++) y += message(&msgs[i], y, 1);
    gfx_pop_clip();
}
