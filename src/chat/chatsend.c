/*
 * "Send message" (P28, chat-21, player_live-30): PlayerSearchAndMessageOverlay.kt SEND_MESSAGE and
 * LiveChatClient.sendMessage (chat.md 1.10, 2.2, 2.9; player_live.md 15).
 *
 * A glass pill at the bottom centre (540 dp, Panel fill, 1.5 dp border glass 0.2, radius 26 dp x cornerScale):
 * send icon, a one-line text field (accent cursor, placeholder "Nachricht an <channel> ..." - German in every
 * language, as Android hard-codes it) and a white "send" button. The webOS app has no system keyboard, so the
 * on-screen keyboard of osk.h sits under the pill (Android's IME takes that place); the pill rises with it.
 *
 * Sending: the trimmed text, not blank, by Helix POST chat/messages (user token, user:write:chat). Only live chat
 * sends; signed out, no user id or a recording: nothing (silently, like Android). A failure comes back as the client
 * line "Message not sent: <reason>". After a send the overlay closes to the bare video; Back closes it to the bar.
 * The text is empty on every opening.
 */
#include "account.h"
#include "anim.h"
#include "app.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "jobs.h"
#include "keys.h"
#include "log.h"
#include "osk.h"
#include "player.h"
#include "sj.h"
#include "strings_ids.h"
#include "tapi.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#define CHATPANEL_DECLS_ONLY
#include "chatpanel.c"
#define CHATVIEW_DECLS_ONLY
#include "chatview.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PILL_W 1080.0f
#define BUTTON_H 72.0f

enum { F_KEYBOARD, F_BUTTON };

static struct {
    int open;
    Osk osk;
    int focus;
    int live;
    char channel[96];
    char broadcaster_id[24];
    int swallow;            /* OK release/click of the opening press (on the bar) still to come */
    Spring rise;            /* 0 = shown, 1 = half a screen lower (slideInVertically { +height/2 }) */
} S;

typedef struct {
    char broadcaster_id[24], sender_id[24];
    char text[OSK_TEXT_MAX];
    char reason[256];
    int failed;
} SendJob;

int cs_is_open(void) { return S.open; }

/* the field of the Windows app (below) */
int cf_focused(void);

/* keys_text_focus(): the pill or the Windows app's field takes the keyboard's characters */
static int text_probe(void) { return S.open || cf_focused(); }

void cs_open(const char *channel_name, const char *broadcaster_id, int live)
{
    keys_text_overlay_probe(text_probe);   /* PC: Backspace deletes in the pill instead of closing it */
    S.open = 1;
    S.focus = F_KEYBOARD;
    S.swallow = 1;
    S.live = live;
    snprintf(S.channel, sizeof S.channel, "%s", channel_name ? channel_name : "");
    snprintf(S.broadcaster_id, sizeof S.broadcaster_id, "%s", broadcaster_id ? broadcaster_id : "");
    osk_init(&S.osk, OSK_LETTERS, "", 500);
    spring_snap(&S.rise, 1);
    spring_to(&S.rise, 0, 400);
    app_dirty();
}

void cs_close(void)
{
    S.open = 0;
    app_dirty();
}

void cs_text(const char *utf8)
{
    if (S.open && osk_text(&S.osk, utf8) != OSK_NONE) app_dirty();
}

static void send_run(void *ud)
{
    SendJob *j = ud;
    char esc[OSK_TEXT_MAX * 2], body[OSK_TEXT_MAX * 2 + 128];
    sj_escape(j->text, esc, sizeof esc);
    snprintf(body, sizeof body, "{\"broadcaster_id\":\"%s\",\"sender_id\":\"%s\",\"message\":\"%s\"}",
             j->broadcaster_id, j->sender_id, esc);
    TapiOpts o;
    memset(&o, 0, sizeof o);
    o.prio = NETP_VISIBLE;
    Sj *root = NULL;
    int st = tapi_helix_send(&o, "POST", "chat/messages", body, &root);
    if (st >= 200 && st < 300) {
        const Sj *d = root ? sj_at(sj_get(root, "data"), 0) : NULL;
        if (d && !sj_bool(d, "is_sent", 1)) {
            j->failed = 1;
            snprintf(j->reason, sizeof j->reason, "%s", sj_str(sj_get(d, "drop_reason"), "message"));
        }
    } else {
        /* tapi.h hands no body for an error status, so Twitch's message is not known here: "HTTP n" */
        j->failed = 1;
        snprintf(j->reason, sizeof j->reason, "HTTP %d", st);
    }
    sj_free(root);
}

static void send_done(void *ud, int dropped)
{
    SendJob *j = ud;
    if (!dropped && j->failed) {
        LOGW("chat", "send failed: %s", j->reason);
        cp_add_system_line(CV_SYS_SEND_FAILED, j->reason);
    }
    free(j);
}

/* PlayerViewModel.sendChatMessage -> LiveChatClient.sendMessage; the pill and the Windows app's field both send here.
 * 1 = submitted (the answer comes later, a failure as the client line). */
static int send_to(const char *broadcaster_id, int live, const char *text)
{
    const Account *a = acc_get();
    if (!live || !a || !a->signed_in || !a->user_id[0] || !broadcaster_id || !broadcaster_id[0]) return 0;
    SendJob *j = calloc(1, sizeof *j);
    if (!j) return 0;
    snprintf(j->broadcaster_id, sizeof j->broadcaster_id, "%s", broadcaster_id);
    snprintf(j->sender_id, sizeof j->sender_id, "%s", a->user_id);
    snprintf(j->text, sizeof j->text, "%s", text);
    LOGI("chat", "message submitted (%u bytes)", (unsigned)strlen(text));   /* never the text itself */
    jobs_submit(JP_VISIBLE, 0, NULL, send_run, send_done, j);
    return 1;
}

static void send_text(const char *text) { send_to(S.broadcaster_id, S.live, text); }

/* trims like Kotlin's trim() (code units <= ' ') */
static int trimmed(const char *in, char *out, size_t n)
{
    while (*in && (unsigned char)*in <= ' ') in++;
    size_t k = strlen(in);
    while (k > 0 && (unsigned char)in[k - 1] <= ' ') k--;
    if (k >= n) k = n - 1;
    memcpy(out, in, k);
    out[k] = 0;
    return (int)k;
}

static int submit(void)
{
    char t[OSK_TEXT_MAX];
    if (!trimmed(S.osk.text, t, sizeof t)) return 0;      /* blank: nothing, the overlay stays */
    send_text(t);
    cs_close();
    /* dismissOverlay: back to the bare video */
    player_bar_show(1);
    player_bar_show(0);
    return 1;
}

int cs_key(const KeyEv *k)
{
    if (!S.open) return 0;
    if (k->act == KA_DOWN) S.swallow = 0;
    else if (S.swallow && (k->code == K_OK || k->code == K_ENTER)) return 1;
    if (k->code == K_BACK) {
        if (k->act == KA_DOWN) {
            cs_close();
            return 0;          /* the player goes back to the control bar */
        }
        return 1;
    }
    if (S.focus == F_BUTTON) {
        int down = k->act == KA_DOWN || k->act == KA_REPEAT;
        if (k->code == K_DOWN && down) S.focus = F_KEYBOARD;
        else if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) submit();
        app_dirty();
        return 1;
    }
    if (k->code == K_ENTER && k->act == KA_DOWN) { submit(); return 1; }
    int r = osk_key(&S.osk, k);
    if (r == OSK_SUBMIT) submit();
    else if (r == OSK_LEAVE_UP) S.focus = F_BUTTON;
    app_dirty();
    return 1;
}

int cs_tick(Uint32 now)
{
    (void)now;
    return !spring_done(&S.rise);
}

void cs_draw(void)
{
    if (!S.open) return;
    float rise = spring_value(&S.rise);
    float alpha = 1.0f - rise;
    if (alpha < 0) alpha = 0;
    float oh = osk_height(&S.osk);
    float dy = roundf(rise * SCREEN_H / 2);
    gfx_push_alpha(alpha);
    gfx_tag("chat_send");
    /* the pill */
    TextStyle field = text_style(15, FW_REGULAR);
    TextStyle ph = text_style(14, FW_REGULAR);
    TextStyle btn = text_style(12, FW_BOLD);
    float fh = text_line_height(&field);
    float inner = BUTTON_H > fh ? BUTTON_H : fh;
    float H = inner + dp(10) * 2;
    float x = roundf((SCREEN_W - PILL_W) / 2);
    float y = roundf(SCREEN_H - oh - dp(16) - H) + dy;
    Rectf pill = rectf(x, y, PILL_W, H);
    gfx_rrect(pill, rad(26), ARGB(0xF0, TV.c.surface));
    gfx_rrect_stroke(pill, rad(26), dp(1.5f), glass(0.2f));
    float cx = x + dp(18), mid = y + H / 2;
    icon_draw(IC_send_message, cx, mid - dp(10), dp(20), TV.c.textMuted);
    cx += dp(20) + dp(12);
    /* the button, right */
    const char *bl = tr(S_input_send);
    float bw = text_measure(bl, &btn, NULL).w + dp(16) * 2;
    float bx = x + PILL_W - dp(18) - bw;
    Rectf b = rectf(bx, mid - BUTTON_H / 2, bw, BUTTON_H);
    int bf = S.focus == F_BUTTON;
    if (bf) gfx_push_scale(b.x + b.w / 2, b.y + b.h / 2, 1.1f);
    gfx_rrect(b, BUTTON_H / 2, ARGB(0xFF, TV.c.ink));
    text_draw(bl, &btn, NULL, b.x + dp(16), mid - text_line_height(&btn) / 2, ARGB(0xFF, TV.c.background));
    if (bf) gfx_pop_scale();
    /* the field */
    float fw = bx - dp(8) - cx;
    Rectf fr = rectf(cx, mid - fh / 2, fw, fh);
    if (!S.osk.text[0]) {
        char hint[200];
        TRF(hint, sizeof hint, S_webos_chat_send_hint, TA_S(S.channel));
        TextBox tb = { fw, 1, TXT_LEFT };
        text_draw(hint, &ph, &tb, cx, mid - text_line_height(&ph) / 2, 0xFF8C8C99u);
        gfx_fill(rectf(cx, fr.y + 2, 2, fh - 4), TV.c.accent);
    } else {
        char before[OSK_TEXT_MAX];
        int c = S.osk.cursor;
        if (c < 0) c = 0;
        if (c > (int)strlen(S.osk.text)) c = (int)strlen(S.osk.text);
        memcpy(before, S.osk.text, (size_t)c);
        before[c] = 0;
        float cw = text_measure(before, &field, NULL).w;
        float shift = cw > fw - 4 ? cw - (fw - 4) : 0;    /* keep the cursor in view */
        gfx_push_clip(fr);
        text_draw(S.osk.text, &field, NULL, cx - shift, fr.y, 0xFFFFFFFFu);
        if (S.focus == F_KEYBOARD) gfx_fill(rectf(cx - shift + cw, fr.y + 2, 2, fh - 4), TV.c.accent);
        gfx_pop_clip();
    }
    gfx_tag(NULL);
    gfx_pop_alpha();
    /* the keyboard below it */
    gfx_push_translate(0, dy);
    gfx_push_alpha(alpha);
    osk_draw(&S.osk, (SCREEN_W - 840) / 2.0f, SCREEN_H - oh, S.focus == F_KEYBOARD);
    gfx_pop_alpha();
    gfx_pop_translate();
}

/*
 * The Windows app's chat field (keyboard profile, the side-by-side layout of a live chat): a
 * one-line field fixed at the foot of the side chat, as on the Twitch website, always showing "Message <channel>".
 * The chat list ends above it (chatpanel.c reserves cf_height()). The TV and the Fire TV keep the pill above.
 *  - Focus: a click into it, or T over the bare picture (player.c; Enter there is OK and opens the bar). Focused, the
 *    keyboard's characters arrive as SDL_TEXTINPUT (keys_text_mode: umlauts, dead keys, IME) and no key reaches the
 *    player's shortcuts (keys_text_focus through text_probe: Space, Backspace, M, + and - stay text; cf_key takes
 *    every other key but the media keys). Backspace deletes, Left/Right move the caret, Ctrl+V pastes the clipboard
 *    (line breaks become spaces), Enter sends (send_to, the pill's path) and empties the field, Esc, the right button
 *    or a click beside it leaves. A click on the send symbol sends.
 *  - Signed out: the field stays, greyed (half alpha), with "Sign in to chat"; it takes no focus. Recordings and clips
 *    show none (their chat is a replay).
 *  - Looks like the search field (search.c, buttons B): dark glass at rest, hovered a light ground, focused a lighter
 *    ground and a stronger edge; a text-coloured caret that does not blink (no frames while it rests).
 * Cost: one cached rounded rect and edge, one cached text line and a 14 dp symbol per drawn chat frame; nothing per
 * frame while nothing changes.
 */
#ifdef SHRUG_DESKTOP
#include "scr.h"
#include "widgets.h"

#include <SDL2/SDL.h>

#define CF_GAP_TOP 8.0f
#define CF_GAP_BOTTOM 12.0f
#define CF_MAX_U16 500             /* Twitch's limit of a chat message */

static struct {
    int ready;
    int focused;
    Osk in;                 /* text and caret; osk_text inserts, osk_key's K_DEL deletes; its keys are never drawn */
    Rectf rect, send;       /* frame px of the last drawn frame; w = 0: not drawn */
    int hover;
    int swallow_up;         /* the left button's release of a click the field took */
    int eat_ch;             /* the character of the T that focused it: its SDL_TEXTINPUT is not typed */
} F;

static void cf_ensure(void)
{
    if (F.ready) return;
    osk_init(&F.in, OSK_LETTERS, "", CF_MAX_U16);
    F.ready = 1;
}

static int player_on_top(void)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, "player");
}

int cf_focused(void) { return F.focused && player_on_top(); }

void cf_blur(void)
{
    F.eat_ch = 0;
    if (!F.focused) return;
    F.focused = 0;
    keys_text_mode(0);
    LOGD("chat", "field left");
    app_dirty();
}

int cf_focus(int eat_ch)
{
    if (cp_field_mode() != CF_ACTIVE) return 0;
    cf_ensure();
    F.eat_ch = eat_ch;
    if (F.focused) return 1;
    if (S.open) cs_close();
    F.focused = 1;
    keys_text_overlay_probe(text_probe);
    keys_text_mode(1);
    LOGD("chat", "field focused");
    app_dirty();
    return 1;
}

void cf_reset(void)
{
    cf_blur();
    F.ready = 0;
    F.hover = 0;
    F.swallow_up = 0;
    F.rect = F.send = rectf(0, 0, 0, 0);
}

static void cf_submit(void)
{
    char t[OSK_TEXT_MAX];
    if (!trimmed(F.in.text, t, sizeof t)) return;
    const Item *it = cp_item();
    if (!send_to(it ? it->user_id : NULL, cp_is_live(), t)) return;   /* no channel id yet: the text stays */
    osk_init(&F.in, OSK_LETTERS, "", CF_MAX_U16);
    app_dirty();
}

static int cp_prev(const char *s, int c)
{
    if (c <= 0) return 0;
    c--;
    while (c > 0 && ((unsigned char)s[c] & 0xC0) == 0x80) c--;
    return c;
}

static int cp_next(const char *s, int c)
{
    int n = (int)strlen(s);
    if (c >= n) return n;
    c++;
    while (c < n && ((unsigned char)s[c] & 0xC0) == 0x80) c++;
    return c;
}

static void cf_paste(void)
{
    if (!SDL_HasClipboardText()) return;
    char *c = SDL_GetClipboardText();
    if (!c) return;
    for (char *p = c; *p; p++)
        if (*p == '\r' || *p == '\n' || *p == '\t') *p = ' ';
    if (osk_text(&F.in, c) == OSK_CHANGED) app_dirty();
    SDL_free(c);
}

void cf_text(const char *utf8)
{
    if (!F.focused || !utf8) return;
    int eat = F.eat_ch;
    F.eat_ch = 0;
    if (eat && utf8[0] && !utf8[1] && (utf8[0] | 0x20) == (eat | 0x20)) return;   /* the T that focused it */
    if (osk_text(&F.in, utf8) == OSK_CHANGED) app_dirty();
}

int cf_key(const KeyEv *k)
{
    if (!F.focused) return 0;
    if (cp_field_mode() != CF_ACTIVE || !player_on_top()) { cf_blur(); return 0; }
    int move = k->act == KA_DOWN || k->act == KA_REPEAT;
    if (k->act == KA_DOWN && k->code != K_CHAR) F.eat_ch = 0;
    switch (k->code) {
    case K_PLAYPAUSE: case K_PLAY: case K_PAUSE: case K_STOP:
        return 0;                                   /* the keyboard's media keys stay the player's */
    case K_BACK:
        if (k->act == KA_DOWN) cf_blur();
        return 1;
    case K_OK: case K_ENTER:
        if (k->act == KA_DOWN) cf_submit();
        return 1;
    case K_DEL:
        if (osk_key(&F.in, k) != OSK_NONE) app_dirty();
        return 1;
    case K_LEFT: case K_RIGHT:
        if (move) {
            int c = k->code == K_LEFT ? cp_prev(F.in.text, F.in.cursor) : cp_next(F.in.text, F.in.cursor);
            if (c != F.in.cursor) { F.in.cursor = c; app_dirty(); }
        }
        return 1;
    case K_CHAR:
        if (k->act == KA_DOWN && (k->ch == 'v' || k->ch == 'V') && (SDL_GetModState() & KMOD_CTRL)) cf_paste();
        return 1;
    default:
        return 1;                                   /* the text comes through cf_text; no shortcut fires */
    }
}

static int inside(Rectf r, float x, float y) { return r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

int cf_mouse(const SDL_Event *e)
{
    if (e->type == SDL_MOUSEMOTION) {
        int h = cp_field_mode() == CF_ACTIVE && inside(F.rect, (float)e->motion.x, (float)e->motion.y);
        if (h != F.hover) { F.hover = h; app_dirty(); }
        return 0;
    }
    if (e->type == SDL_MOUSEBUTTONUP) {
        if (e->button.button != SDL_BUTTON_LEFT || !F.swallow_up) return 0;
        F.swallow_up = 0;
        return 1;
    }
    if (e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) return 0;
    float x = (float)e->button.x, y = (float)e->button.y;
    if (inside(F.rect, x, y) && cp_field_mode() != CF_NONE) {
        F.swallow_up = 1;
        if (cp_field_mode() != CF_ACTIVE) return 1;    /* greyed: nothing */
        cf_focus(0);
        if (inside(F.send, x, y)) cf_submit();
        return 1;
    }
    if (F.focused) {                                  /* a click beside it only leaves the field */
        cf_blur();
        F.swallow_up = 1;
        return 1;
    }
    return 0;
}

static TextStyle cf_style(void) { return text_style(13, FW_REGULAR); }

float cf_height(void)
{
    TextStyle fs = cf_style();
    float lh = text_line_height(&fs);
    return CF_GAP_TOP + dp(9) * 2 + (lh > dp(16) ? lh : dp(16)) + CF_GAP_BOTTOM;
}

/* area: the panel's inner width at its foot (x, w), y = the top of the reserved cf_height() */
void cf_draw(Rectf area, int mode, const char *channel)
{
    if (mode == CF_NONE) { F.rect = F.send = rectf(0, 0, 0, 0); return; }
    cf_ensure();
    float h = cf_height() - CF_GAP_TOP - CF_GAP_BOTTOM;
    Rectf r = rectf(area.x, area.y + CF_GAP_TOP, area.w, h);
    F.rect = r;
    float radius = rad(24) < h / 2 ? rad(24) : h / 2;
    int active = mode == CF_ACTIVE, focused = F.focused && active;
    gfx_tag("chat_field");
    if (focused) {
        gfx_rrect(r, radius, argb_fade(TV.c.ink, 0.12f));
        gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(TV.c.ink, 0.5f));
    } else if (F.hover && active) {
        gfx_rrect(r, radius, argb_fade(TV.c.ink, 0.08f));
        gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(TV.c.ink, 0.32f));
    } else {
        w_glass(r, radius, 1);
    }
    if (!active) gfx_push_alpha(0.5f);
    TextStyle fs = cf_style();
    float lh = text_line_height(&fs), ic = dp(14);
    float tx = r.x + dp(14), ty = r.y + (h - lh) / 2;
    float sx = r.x + r.w - dp(12) - ic;
    F.send = active ? rectf(sx - dp(6), r.y, r.x + r.w - (sx - dp(6)), h) : rectf(0, 0, 0, 0);
    float tw = sx - dp(8) - tx;
    if (!F.in.text[0]) {
        char hint[200];
        if (active) TRF(hint, sizeof hint, S_webos_chat_field_hint, TA_S(channel ? channel : ""));
        else snprintf(hint, sizeof hint, "%s", tr(S_webos_chat_field_signed_out));
        TextBox b = { tw, 1, TXT_LEFT };
        text_draw(hint, &fs, &b, tx, ty, TV.c.textMuted);
    }
    /* the text, scrolled so the caret stays inside (search.c) */
    static char pre[OSK_TEXT_MAX];
    snprintf(pre, sizeof pre, "%.*s", F.in.cursor, F.in.text);
    float cx = F.in.text[0] ? text_measure(pre, &fs, NULL).w : 0;
    float off = cx > tw - dp(2) ? cx - (tw - dp(2)) : 0;
    gfx_push_clip(rectf(tx, ty - dp(2), tw, lh + dp(4)));
    if (F.in.text[0]) text_draw(F.in.text, &fs, NULL, tx - off, ty, TV.c.text);
    if (focused) gfx_fill(rectf(tx - off + cx, ty, dp(1), lh), TV.c.text);
    gfx_pop_clip();
    icon_draw(IC_send_message, sx, r.y + (h - ic) / 2, ic, F.in.text[0] && active ? TV.c.text : TV.c.textMuted);
    if (!active) gfx_pop_alpha();
    gfx_tag(NULL);
}

int cf_text_len(void) { return F.ready ? (int)strlen(F.in.text) : 0; }

#else  /* the TV and Android: no field */
int cf_focused(void) { return 0; }
void cf_blur(void) {}
int cf_focus(int eat_ch) { (void)eat_ch; return 0; }
void cf_reset(void) {}
void cf_text(const char *utf8) { (void)utf8; }
int cf_key(const KeyEv *k) { (void)k; return 0; }
int cf_mouse(const SDL_Event *e) { (void)e; return 0; }
float cf_height(void) { return 0; }
void cf_draw(Rectf area, int mode, const char *channel) { (void)area; (void)mode; (void)channel; }
int cf_text_len(void) { return 0; }
#endif
