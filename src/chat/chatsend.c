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

void cs_open(const char *channel_name, const char *broadcaster_id, int live)
{
    keys_text_overlay_probe(cs_is_open);   /* PC: Backspace deletes in the pill instead of closing it */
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

/* PlayerViewModel.sendChatMessage -> LiveChatClient.sendMessage */
static void send_text(const char *text)
{
    const Account *a = acc_get();
    if (!S.live || !a || !a->signed_in || !a->user_id[0] || !S.broadcaster_id[0]) return;
    SendJob *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->broadcaster_id, sizeof j->broadcaster_id, "%s", S.broadcaster_id);
    snprintf(j->sender_id, sizeof j->sender_id, "%s", a->user_id);
    snprintf(j->text, sizeof j->text, "%s", text);
    jobs_submit(JP_VISIBLE, 0, NULL, send_run, send_done, j);
}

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
