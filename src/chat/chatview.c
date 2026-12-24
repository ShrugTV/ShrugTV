/*
 * Chat rows (P28, chat-4, chat-5, chat-13, chat-27, chat-v3, theme-15): ChatMessageRenderer.render and
 * ChatPanel.onBindViewHolder of the Android app (chat.md 1.1, 1.3-1.7) for one ChatLine of chatlines.h.
 *
 * Left to right: timestamp (live HH:mm, recordings HH:MM:SS) / reply line "↪ @name: body" on its own line / badges
 * (Helix pictures, else the built-in ones in Android's fixed order) / name bold in the user colour / cheer " ◆N" /
 * ": " (" " for a /me) / body white (a /me in the user colour) with emotes and highlight-word backgrounds / "  ×N".
 * Notices: Twitch's text #D6CCFF with the chatter's name bold, purple bar + fill, the user's message below it like any
 * other; a chatter's first message has a head line and a bar of its own, one from another channel of a shared chat that
 * channel's picture first; a GIF of Giphy a line of its own; an announcement: "Announcement from <name>" in the colour its author picked, the message below
 *. Client lines: grey italic. Deleted lines by pref_chat_deleted_style. Row backgrounds (rounded
 * fill + bar), alternate rows, row alpha (history 0.7, struck 0.65).
 *
 * A row is laid out once (chatlayout.c) and cached by line id until the line, the size settings or the emote maps
 * change; drawing a cached row costs one texture copy per run of text in one style on one line, plus the pictures.
 * Interface below (see chatlayout.c's head for the DECLS scheme).
 */
#ifndef CHATVIEW_DECLS
#define CHATVIEW_DECLS

#include "chatcfg.h"
#include "chatfilter.h"
#include "chatlines.h"

/* Client lines of the view (ChatMsg.sys >= 100; chat.h's CHAT_SYS_* are below 100). The text of SEND_FAILED is the
 * reason (msg.text). */
enum { CV_SYS_SIGN_IN = 100, CV_SYS_SEND_FAILED = 101 };

typedef struct {
    const ChatCfg *cfg;
    const ChatFilter *filter;
    float text_px;          /* text size in px (Adjust chat changes it live) */
    int emote_px, badge_px; /* picture heights of this chat start */
    unsigned surface, accent;   /* 0xRRGGBB of the skin, read once per chat (name colours) */
    int name_mode;          /* CHAT_NAMES_* */
    char my_login[64], my_display[96];
    int profile_loaded;
    int vod;                /* lines of a recording: badges from the booleans, offsets as timestamps */
    int shadow;             /* text shadow */
    float row_w;            /* width of a row (the list's width) */
    unsigned group;         /* image group */
    unsigned gen;           /* bumps when anything above changes (rows are laid out again) */
} ChatViewCtx;

typedef struct ChatRow ChatRow;

/* The laid-out row of a line (cached; valid until the next cv_row call that evicts it, at least this frame) */
ChatRow *cv_row(const ChatLine *l, const ChatViewCtx *c);
float cv_row_height(const ChatRow *r);
/* Draws the row with its top-left at (x, y); alpha multiplies the row's own alpha. look: CV_ROW_* */
enum { CV_ROW_PLAIN, CV_ROW_HOVER, CV_ROW_SELECTED /* white ground, all text dark */ };
void cv_row_draw(const ChatRow *r, const ChatViewCtx *c, float x, float y, float alpha, int look);
/* Drops every cached row (chat restart, size change) */
void cv_clear(void);
/* Rows whose emote width was unknown until a picture arrived are laid out again (img_version moved) */
void cv_images_changed(void);
#ifdef SHRUG_DESKTOP
/* Test drive: largest width gap between a cached row's layout and its text measured in the drawing style (0 = ok) */
float cv_measure_drift(void);
#endif

#endif

#ifndef CHATVIEW_DECLS_ONLY

#include "app.h"
#include "chatcolor.h"
#include "chatsource.h"
#include "clock.h"
#include "emotes.h"
#include "fmt.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "img.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#define CHATLAYOUT_DECLS_ONLY
#include "chatlayout.c"
#define CHATBIDI_DECLS_ONLY
#include "chatbidi.c"
#include "bidi.h"
/* animated emotes, 7TV paints and badges (P36) */
#define EMOTE_ANIM_DECLS_ONLY
#include "emote_anim.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ROW_PAD_L 20
#define ROW_PAD_R 16
#define MAX_STYLES 16
#define MAX_ATOMS 640
#define MAX_PIECES 720
#define MAX_LINES 64
#define MAX_IMAGES 80
#define TEXT_CAP 2400
/* Laid-out rows, one slot per line id % CACHE. A row is ~53 KB (fixed arrays), so 256 slots grew the heap by 13 MB
 * in the first minutes of a chat and kept it; the panel shows a few dozen rows at most, and a row that fell
 * out is laid out again when it scrolls back in */
#define CACHE 96

/* hard-coded row colours (they do not follow the skin, chat.md 1.1) */
#define C_WHITE 0xFFFFFFFFu
#define C_MUTED 0xFFADADB8u
#define C_NOTICE 0xFFD6CCFFu
#define C_ACCENT 0xFF9F7AEAu
#define C_REPEAT 0xFFBF94FFu
#define C_GREY 0xFF8A8A94u
#define C_FIRST 0xFF35C9B4u
#define GIF_LINES 5.0f          /* height of a GIF in text sizes */
/* announcements, by CHAT_ANN_* (PRIMARY, the channel's own colour, is not known here) */
static const Argb C_ANNOUNCE[] = { C_ACCENT, C_ACCENT, 0xFF4FB3FFu, 0xFF00DB84u, 0xFFFFB31Au, C_ACCENT };

typedef struct {
    float px;
    short weight;
    unsigned char italic, strike, paint;   /* paint: the name in the row's 7TV paint (P36) */
    Argb color;
    Argb bg;                /* highlight word background, 0 none */
} RowStyle;

typedef struct {
    char url[360];          /* "" = icon; ChatMsg.gif_url is the longest */
    unsigned char circle, gif;
    int icon;               /* IconId when url is "" */
    int rq_w, rq_h;         /* decode size, 0 = natural */
    float w, h;             /* drawn size */
} RowImage;

struct ChatRow {
    long long id;           /* line id, -1 = free slot */
    unsigned stamp;         /* what the layout was made from (see row_stamp) */
    int pending;            /* an emote width is still unknown (picture not there) */
    int gif_wait;           /* its GIF is on the way */
    float h;                /* row height including the paddings */
    float alpha;
    float pad_v;
    ChatRowStyle bg;        /* row style, 0 = none */
    int alternate;
    SwPaint paint;          /* 7TV paint of the name, n = 0 none (P36) */
    char text[TEXT_CAP];
    int tlen;
    RowStyle styles[MAX_STYLES];
    int nstyles;
    ClAtom atoms[MAX_ATOMS];
    int natoms;
    RowImage images[MAX_IMAGES];
    int nimages;
    ClPiece pieces[MAX_PIECES];
    int npieces;
    ClLine lines[MAX_LINES];
    int nlines;
    short iso[2][2];        /* atoms that take their own reading direction: the message, the quoted one */
    int niso;
};

static ChatRow *cache[CACHE];
static unsigned img_seen;

/* ---- measuring ---- */

static TextStyle row_text_style(const RowStyle *s)
{
    /* The chat TextView's typeface is inter_regular alone, so StyleSpan(BOLD) is Android's synthetic bold: the
     * regular advances, the strokes thickened (drawn in draw_run). A real Inter Bold is 3.6 % wider (ref 86:
     * "jolo_20345:" 165 px, Inter Bold 171 px). The family is fixed to Inter, not the skin's font (ChatPanel.kt sets
     * the typeface itself): a cached row keeps its layout across a skin change, and with FAMILY_THEME a row laid out
     * in Inter was drawn in retro's Mono and ran up to 84 px over the panel. */
    TextStyle t = text_style(0, FW_REGULAR);
    t.family = FONT_INTER;
    t.px = (int)lroundf(s->px);
    t.tracking = 0;          /* TextViews without letter spacing */
    t.italic = s->italic;
    t.strike = s->strike;
    return t;
}

static float measure_cb(void *ud, int style, const char *s, int len)
{
    ChatRow *r = ud;
    char buf[1100];
    if (len > (int)sizeof buf - 1) len = (int)sizeof buf - 1;
    memcpy(buf, s, (size_t)len);
    buf[len] = 0;
    TextStyle ts = row_text_style(&r->styles[style]);
    if (len == 1 && buf[0] == ' ') return text_space_width(&ts);
    return text_measure(buf, &ts, NULL).w;
}

static int fit_cb(void *ud, int style, const char *s, int len, float max_w)
{
    ChatRow *r = ud;
    TextStyle ts = row_text_style(&r->styles[style]);
    return text_fit(s, len, &ts, max_w, 0);
}

/* ---- building ---- */

static int add_style(ChatRow *r, float px, int weight, int italic, Argb color, Argb bg)
{
    for (int i = 0; i < r->nstyles; i++) {
        RowStyle *s = &r->styles[i];
        if (s->px == px && s->weight == weight && s->italic == italic && s->color == color && s->bg == bg &&
            !s->paint)
            return i;
    }
    if (r->nstyles >= MAX_STYLES) return 0;
    RowStyle *s = &r->styles[r->nstyles];
    s->px = px;
    s->weight = (short)weight;
    s->italic = (unsigned char)italic;
    s->strike = 0;
    s->paint = 0;
    s->color = color;
    s->bg = bg;
    return r->nstyles++;
}

static ClAtom *new_atom(ChatRow *r, int kind)
{
    if (r->natoms >= MAX_ATOMS) return NULL;
    ClAtom *a = &r->atoms[r->natoms++];
    memset(a, 0, sizeof *a);
    a->kind = (unsigned char)kind;
    a->over = -1;
    return a;
}

/* Appends text in a style: words and spaces as separate atoms (breaks only after spaces) */
static void add_text(ChatRow *r, int style, const char *s, int len)
{
    int i = 0;
    while (i < len && r->tlen < TEXT_CAP - 1) {
        int sp = s[i] == ' ';
        int j = i;
        while (j < len && (s[j] == ' ') == sp) j++;
        int k = j - i;
        if (r->tlen + k > TEXT_CAP - 1) k = TEXT_CAP - 1 - r->tlen;
        if (k <= 0) break;
        int off = r->tlen;
        memcpy(r->text + off, s + i, (size_t)k);
        r->tlen += k;
        r->text[r->tlen] = 0;
        if (sp) {
            /* one atom per space: each hangs or wraps like a StaticLayout space */
            for (int q = 0; q < k; q++) {
                ClAtom *a = new_atom(r, CL_SPACE);
                if (!a) return;
                a->style = (short)style;
                a->off = off + q;
                a->len = 1;
                a->h = r->styles[style].px;
                a->w = measure_cb(r, style, " ", 1);
            }
        } else {
            ClAtom *a = new_atom(r, CL_TEXT);
            if (!a) return;
            a->style = (short)style;
            a->off = off;
            a->len = k;
            a->h = r->styles[style].px;
            a->w = measure_cb(r, style, r->text + off, k);
        }
        i = j;
    }
}

/* Atoms from `from` to the last one are what a user wrote (chatbidi.c) */
static void user_text(ChatRow *r, int from)
{
    if (r->niso == COUNT_OF(r->iso)) return;
    r->iso[r->niso][0] = (short)from;
    r->iso[r->niso++][1] = (short)r->natoms;
}

static void add_cstr(ChatRow *r, int style, const char *s) { add_text(r, style, s, (int)strlen(s)); }

static int add_image(ChatRow *r, const char *url, int icon, int rq_w, int rq_h, float w, float h)
{
    if (r->nimages >= MAX_IMAGES) return -1;
    ClAtom *a = new_atom(r, CL_IMAGE);
    if (!a) return -1;
    RowImage *im = &r->images[r->nimages];
    snprintf(im->url, sizeof im->url, "%s", url ? url : "");
    im->circle = im->gif = 0;
    im->icon = icon;
    im->rq_w = rq_w;
    im->rq_h = rq_h;
    im->w = w;
    im->h = h;
    a->off = r->nimages++;
    a->w = w;
    a->h = h;
    return r->natoms - 1;
}

/* Width of a picture of height h: the provider's size, else the loaded picture's, else square (pending) */
static float picture_width(ChatRow *r, const ChatViewCtx *c, const char *url, int pw, int ph, float h, int *natural)
{
    *natural = 0;
    if (pw > 0 && ph > 0) return h * (float)pw / (float)ph;
    ImgReq rq;
    memset(&rq, 0, sizeof rq);
    rq.group = c->group;
    rq.visible = 1;
    *natural = 1;
    ImgView v = img_get(url, &rq);
    if (v.state == IMG_READY && v.tex) {
        int tw = 0, th = 0;
        SDL_QueryTexture(v.tex, NULL, NULL, &tw, &th);
        if (tw > 0 && th > 0) return h * (float)tw / (float)th;
    }
    if (v.state != IMG_FAILED) r->pending = 1;
    return h;
}

static void add_badge_image(ChatRow *r, const ChatViewCtx *c, int body, const char *url, int icon)
{
    float h = (float)c->badge_px;
    if (add_image(r, url, icon, url && url[0] ? c->badge_px : 0, url && url[0] ? c->badge_px : 0, h, h) < 0) return;
    add_text(r, body, " ", 1);
}

/* where a message of a shared chat was written: that channel's profile picture, a person until it is known */
static void add_source(ChatRow *r, const ChatViewCtx *c, const ChatMsg *m, int body)
{
    const char *url = csrc_avatar(m->source_room);
    int n = r->nimages;
    add_badge_image(r, c, body, url, url ? IC_NONE : IC_ic_baseline_person_24px);
    if (url && r->nimages > n) r->images[n].circle = 1;
}

static void add_badges(ChatRow *r, const ChatViewCtx *c, const ChatMsg *m, int body)
{
    char url[200];
    if (!c->vod) {
        int known = 0;
        for (int i = 0; i < m->nbadges; i++)
            if (emotes_badge_url(m->badges[i].set, m->badges[i].version, url, sizeof url)) known = 1;
        if (known) {
            for (int i = 0; i < m->nbadges; i++)
                if (emotes_badge_url(m->badges[i].set, m->badges[i].version, url, sizeof url))
                    add_badge_image(r, c, body, url, IC_NONE);
            return;
        }
    }
    /* Android's built-in badges in their fixed order (no badge pictures known, and always for recordings) */
    unsigned f = m->flags;
    int hist = (f & CHAT_HISTORY) != 0;
    if (f & CHAT_PARTNER) add_badge_image(r, c, body, NULL, IC_verified);
    if (f & CHAT_VIP) add_badge_image(r, c, body, NULL, IC_vip);
    if (f & CHAT_MOD) add_badge_image(r, c, body, NULL, IC_ic_moderator);
    if ((f & CHAT_SUBSCRIBER) && !hist) {
        const char *ver = "";
        for (int i = 0; i < m->nbadges; i++)
            if (!strcmp(m->badges[i].set, "subscriber") || !strcmp(m->badges[i].set, "founder")) {
                ver = m->badges[i].version;
                break;
            }
        if (emotes_badge_url("subscriber", ver, url, sizeof url)) add_badge_image(r, c, body, url, IC_NONE);
        else if (c->vod) add_badge_image(r, c, body, NULL, IC_default_subicon);
    }
    if ((f & CHAT_PRIME) && c->cfg->show_prime) add_badge_image(r, c, body, NULL, IC_prime);
    if (f & CHAT_BROADCASTER) add_badge_image(r, c, body, NULL, IC_broadcaster);
}

/* The GIF on a line of its own, GIF_LINES high, less when it is wide */
static void add_gif(ChatRow *r, const ChatViewCtx *c, const char *url)
{
    float h = roundf(c->text_px * GIF_LINES), aspect = 4.0f / 3.0f, most = c->row_w - ROW_PAD_L - ROW_PAD_R;
    int natural;
    ea_bind_gif(url, !c->cfg->still && c->cfg->animated, (int)h);
    int known = ea_aspect(url, &aspect);
    if (known < 0) aspect = picture_width(r, c, url, 0, 0, 100, &natural) / 100;     /* a still picture */
    else if (!known) r->gif_wait = 1;
    if (h * aspect > most) h = most / aspect;
    new_atom(r, CL_BREAK);
    int n = r->nimages;
    add_image(r, url, IC_NONE, 0, 0, h * aspect, h);
    if (r->nimages > n) r->images[n].gif = 1;
}

/* Takes the emotes out of the GIF's text and puts a place for the GIF among the others: its index, -1 = none */
static int gif_place(const ChatMsg *m, EmotePlace *ep, int *ne, int max)
{
    int from = m->gif_start, to = m->gif_start + m->gif_len, k = 0, at;
    int move[64];
    for (int i = 0; i < *ne; i++) {
        move[i] = -1;
        if (ep[i].start < to && ep[i].start + ep[i].len > from) continue;
        if (ep[i].base >= 0 && move[ep[i].base] < 0) continue;
        move[i] = k;
        ep[k] = ep[i];
        if (ep[k].base >= 0) ep[k].base = move[ep[k].base];
        k++;
    }
    if (k == max) k--;
    for (at = 0; at < k && ep[at].start < from; at++) {}
    for (int i = k; i > at; i--) {
        ep[i] = ep[i - 1];
        if (ep[i].base >= at) ep[i].base++;
    }
    memset(&ep[at], 0, sizeof ep[at]);
    ep[at].start = from;
    ep[at].len = m->gif_len;
    ep[at].base = -1;
    *ne = k + 1;
    return at;
}

/* The body in the colour col with emote pictures and highlight-word backgrounds */
static void add_body(ChatRow *r, const ChatViewCtx *c, const ChatMsg *m, Argb col)
{
    int body_style = add_style(r, c->text_px, FW_REGULAR, 0, col, 0);
    int hl_style = add_style(r, c->text_px, FW_REGULAR, 0, col, (Argb)((c->cfg->hl_color & 0xFFFFFFu) | 0x66000000u));
    const char *t = m->text;
    int len = (int)strlen(t);
    EmotePlace ep[64];
    int ne = emotes_place(m, c->cfg->providers, c->cfg->zero_width, ep, 64);
    int gif = m->gif_url[0] && c->cfg->gifs ? gif_place(m, ep, &ne, 64) : -1;
    int hr[32][2];
    int nh = c->filter ? chathl_word_ranges(c->filter, t, hr, 32) : 0;
    int base_atom[64], from = r->natoms;
    int p = 0, h = 0;
    for (int e = 0; e <= ne; e++) {
        int end = e < ne ? ep[e].start : len;
        if (end > len) end = len;
        if (end < p) continue;
        /* zero-width emote: the whitespace before it takes no width (EmptySpan) */
        int skip = 0;
        if (e < ne && ep[e].base >= 0) {
            skip = 1;
            for (int q = p; q < end; q++)
                if (t[q] != ' ' && t[q] != '\t') { skip = 0; break; }
        }
        if (!skip) {
            /* text p..end split by highlight ranges */
            int q = p;
            while (q < end) {
                while (h < nh && hr[h][1] <= q) h++;
                if (h < nh && hr[h][0] <= q) {
                    int stop = hr[h][1] < end ? hr[h][1] : end;
                    add_text(r, hl_style, t + q, stop - q);
                    q = stop;
                } else {
                    int stop = h < nh && hr[h][0] < end ? hr[h][0] : end;
                    add_text(r, body_style, t + q, stop - q);
                    q = stop;
                }
            }
        }
        if (e == ne) break;
        if (e == gif) {
            add_gif(r, c, m->gif_url);
            base_atom[e] = -1;
            p = ep[e].start + ep[e].len;
            while (p < len && t[p] == ' ') p++;
            if (p < len) new_atom(r, CL_BREAK);
            continue;
        }
        const Emote *em = &ep[e].e;
        char url[200];
        int pw = em->w, ph = em->h;
        if (em->provider == EMOTES_TWITCH) {
            emote_twitch_url(em->id, 0, url, sizeof url);
            pw = ph = 1;       /* Twitch emotes are square */
        } else {
            snprintf(url, sizeof url, "%s", em->url);
        }
        float eh = (float)c->emote_px;
        int natural;
        float ew = picture_width(r, c, url, pw, ph, eh, &natural);
        int idx = add_image(r, url, IC_NONE, natural ? 0 : (int)lroundf(ew), natural ? 0 : c->emote_px, ew, eh);
        if (idx >= 0) ea_bind(url, em, c->cfg->animated, c->emote_px);
        base_atom[e] = idx;
        if (idx >= 0 && ep[e].base >= 0 && ep[e].base < e && base_atom[ep[e].base] >= 0)
            r->atoms[idx].over = base_atom[ep[e].base];
        p = ep[e].start + ep[e].len;
    }
    user_text(r, from);
}

/* Badges, the name in the user's colour, cheered bits and the text with its pictures */
static void add_message(ChatRow *r, const ChatViewCtx *c, const ChatMsg *m, int body)
{
    const ChatCfg *cfg = c->cfg;
    float px = c->text_px;
    int live = !c->vod && !(m->flags & CHAT_HISTORY);
    if (live) sw_seen(m->user_id);       /* loads the chatter's personal 7TV set (P36) */
    if (m->flags & CHAT_FOREIGN) add_source(r, c, m, body);
    if (cfg->show_badges) {
        add_badges(r, c, m, body);
        /* the chatter's 7TV badge after Twitch's; history lines have none (chat-v2) */
        char b7[200];
        if (cfg->badges_7tv && live && sw_badge_url(m->user_id, b7, sizeof b7))
            add_badge_image(r, c, body, b7, IC_NONE);
    }
    unsigned uc = chat_name_color(c->name_mode, m->color_tag, m->name, c->surface, c->accent);
    Argb ucol = ARGB(0xFF, uc);
    int action = (m->flags & CHAT_ACTION) != 0;
    int ns = add_style(r, px, FW_BOLD, 0, ucol, 0);
    if (cfg->paints_7tv && !c->vod && r->nstyles < MAX_STYLES && sw_paint(m->user_id, &r->paint)) {
        r->styles[r->nstyles] = r->styles[ns];      /* an own style: the name alone is painted */
        r->styles[r->nstyles].paint = 1;
        ns = r->nstyles++;
    }
    add_cstr(r, ns, m->name[0] ? m->name : "?");
    if (m->bits > 0) {
        char cheer[32];
        snprintf(cheer, sizeof cheer, " \xE2\x97\x86%d", m->bits);
        add_cstr(r, add_style(r, px, FW_BOLD, 0, C_ACCENT, 0), cheer);
    }
    int sep = add_style(r, px, FW_REGULAR, 0, ucol, 0);
    add_cstr(r, sep, action ? " " : ": ");
    add_body(r, c, m, action ? ucol : C_WHITE);
}

/* What Twitch says about it, then the user's message (an announcement's head line names the author already) */
static void add_notice(ChatRow *r, const ChatViewCtx *c, const ChatMsg *m, int body)
{
    float px = c->text_px;
    int own = m->announcement && !m->system[0];
    Argb col = C_ANNOUNCE[m->announcement], text = col == C_ACCENT ? C_NOTICE : col;
    char buf[400];
    if (m->sys == CHAT_SYS_HISTORY_END) snprintf(buf, sizeof buf, "%s", tr(S_player_chat_history_end));
    else if (own) TRF(buf, sizeof buf, S_webos_chat_announcement, TA_S(m->name));
    else snprintf(buf, sizeof buf, "%s", m->system);
    int st = add_style(r, px, FW_REGULAR, 0, text, 0);
    const char *at = m->name[0] && m->sys != CHAT_SYS_HISTORY_END ? strstr(buf, m->name) : NULL;
    if (at) {
        int a = (int)(at - buf), k = (int)strlen(m->name);
        add_text(r, st, buf, a);
        add_text(r, add_style(r, px, FW_BOLD, 0, text, 0), buf + a, k);
        add_cstr(r, st, buf + a + k);
    } else {
        add_cstr(r, st, buf);
    }
    if (chatline_has_text(m)) {
        if (buf[0]) new_atom(r, CL_BREAK);
        if (own) add_body(r, c, m, C_WHITE);
        else add_message(r, c, m, body);
    }
    r->bg.bar = col;
    r->bg.fill = (col & 0xFFFFFFu) | 0x26000000u;
}

static void stamp_text(const ChatLine *l, const ChatViewCtx *c, char *out, size_t n)
{
    long long off_s = c->vod ? l->msg.sent_ms / 1000 : 0;
    if (c->vod && off_s > 0) {
        fmt_hms((long)off_s, out, n);
        return;
    }
    struct tm tm;
    local_time(l->wall_ms, &tm);
    snprintf(out, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

static void build(ChatRow *r, const ChatLine *l, const ChatViewCtx *c)
{
    const ChatMsg *m = &l->msg;
    const ChatCfg *cfg = c->cfg;
    float px = c->text_px;
    int deleted = l->deleted;
    int notice = (m->flags & CHAT_NOTICE) != 0;
    int system = (m->flags & CHAT_SYSTEM) && !notice;
    r->tlen = 0;
    r->text[0] = 0;
    r->nstyles = r->natoms = r->nimages = r->niso = 0;
    r->pending = r->gif_wait = 0;
    r->alternate = 0;
    r->paint.n = 0;
    memset(&r->bg, 0, sizeof r->bg);

    int body = add_style(r, px, FW_REGULAR, 0, C_WHITE, 0);
    if (cfg->timestamps && !notice) {
        char ts[16];
        stamp_text(l, c, ts, sizeof ts);
        int st = add_style(r, px * 0.8f, FW_REGULAR, 0, C_GREY, 0);
        add_cstr(r, st, ts);
        add_text(r, st, " ", 1);
    }
    int content_from = r->natoms;     /* deleted styles apply from here (not to the time stamp) */

    if (deleted && cfg->deleted_style == CHAT_DELETED_HIDE) {
        int st = add_style(r, px, FW_REGULAR, 1, C_GREY, 0);
        char buf[200];
        snprintf(buf, sizeof buf, "%s: %s", m->name, tr(S_player_chat_message_removed));
        add_cstr(r, st, buf);
    } else if (notice) {
        add_notice(r, c, m, body);
    } else if (system) {
        char buf[1200];
        switch (m->sys) {
        case CHAT_SYS_CONNECTED: snprintf(buf, sizeof buf, "%s", tr(S_player_chat_connected)); break;
        case CHAT_SYS_RECONNECTING: snprintf(buf, sizeof buf, "%s", tr(S_player_chat_reconnecting)); break;
        case CHAT_SYS_UNENCRYPTED: snprintf(buf, sizeof buf, "%s", tr(S_webos_chat_unencrypted)); break;
        case CV_SYS_SIGN_IN: snprintf(buf, sizeof buf, "%s", tr(S_webos_chat_field_signed_out)); break;
        case CV_SYS_SEND_FAILED: TRF(buf, sizeof buf, S_player_chat_send_failed, TA_S(m->text)); break;
        default: snprintf(buf, sizeof buf, "%s", m->text); break;
        }
        add_cstr(r, add_style(r, px, FW_REGULAR, 1, C_MUTED, 0), buf);
    } else {
        int first = (m->flags & CHAT_FIRST) && cfg->first_message;
        if (first) {
            add_cstr(r, add_style(r, px * 0.85f, FW_BOLD, 0, C_FIRST, 0), tr(S_webos_chat_first));
            new_atom(r, CL_BREAK);
        }
        /* reply line */
        char rb[400];
        if (chatline_reply_body(m, cfg->reply_chars, rb, sizeof rb)) {
            char head[120];
            snprintf(head, sizeof head, "\xE2\x86\xAA @%s: ", m->reply_name);
            int st = add_style(r, px * 0.85f, FW_REGULAR, 0, C_MUTED, 0);
            add_cstr(r, st, head);
            int from = r->natoms;
            add_cstr(r, st, rb);
            user_text(r, from);
            new_atom(r, CL_BREAK);
        }
        add_message(r, c, m, body);
        r->bg = chat_row_style(c->filter, m, c->my_login, c->my_display, c->profile_loaded);
        if (first && !r->bg.bar) {              /* a highlight the user set up wins */
            r->bg.bar = C_FIRST;
            r->bg.fill = (C_FIRST & 0xFFFFFFu) | 0x26000000u;
        }
    }

    if (deleted) {
        memset(&r->bg, 0, sizeof r->bg);
        if (cfg->deleted_style == CHAT_DELETED_STRIKE || cfg->deleted_style == CHAT_DELETED_GREY) {
            /* restyle the content atoms: struck through, or grey text (pictures keep their colours) */
            int map[MAX_STYLES];
            for (int i = 0; i < MAX_STYLES; i++) map[i] = -1;
            for (int i = content_from; i < r->natoms; i++) {
                ClAtom *a = &r->atoms[i];
                if (a->kind == CL_IMAGE || a->kind == CL_BREAK) continue;
                int s = a->style;
                if (map[s] < 0) {
                    RowStyle o = r->styles[s];
                    if (r->nstyles < MAX_STYLES) {
                        RowStyle *n = &r->styles[r->nstyles];
                        *n = o;
                        if (cfg->deleted_style == CHAT_DELETED_STRIKE) n->strike = 1;
                        else n->color = C_GREY;
                        map[s] = r->nstyles++;
                    } else {
                        map[s] = s;
                    }
                }
                a->style = (short)map[s];
            }
        }
    }
    if (l->repeat > 1) {
        char rep[32];
        snprintf(rep, sizeof rep, "  \xC3\x97%d", l->repeat);
        add_cstr(r, add_style(r, px, FW_BOLD, 0, C_REPEAT, 0), rep);
    }
    if (!r->bg.bar && cfg->alternate && (l->id & 1)) r->alternate = 1;
    if (deleted && cfg->deleted_style == CHAT_DELETED_STRIKE) r->alpha = 0.65f;
    else if ((m->flags & CHAT_HISTORY) && !notice) r->alpha = 0.7f;
    else r->alpha = 1.0f;

    ClMeasure cm;
    cm.measure = measure_cb;
    cm.fit = fit_cb;
    cm.ud = r;
    cm.font_px = px;
    cm.spacing = cfg->compact ? 1.0f : 1.15f;
    r->pad_v = cfg->compact ? 4.0f : 8.0f;
    float tw = c->row_w - ROW_PAD_L - ROW_PAD_R;
    float th = cl_layout(r->atoms, r->natoms, r->text, tw, &cm, r->pieces, MAX_PIECES, &r->npieces, r->lines,
                         MAX_LINES, &r->nlines);
    if (bidi_text_rtl(r->text, r->tlen))
        r->npieces = cl_bidi(r->atoms, r->natoms, r->text, r->iso, r->niso, &cm, r->pieces, r->npieces, MAX_PIECES);
    r->h = th + 2 * r->pad_v;
}

static unsigned row_stamp(const ChatLine *l, const ChatViewCtx *c)
{
    unsigned h = c->gen * 2654435761u;
    h ^= (unsigned)l->deleted * 0x9E3779B9u;
    h ^= (unsigned)l->repeat * 0x85EBCA6Bu;
    h ^= emotes_changes() * 0xC2B2AE35u;
    if (l->msg.flags & CHAT_FOREIGN) h ^= csrc_changes() * 0x165667B1u;
    h ^= text_gen() * 0x27D4EB2Fu;          /* a fallback font arrived: the widths were measured without it */
    return h;
}

ChatRow *cv_row(const ChatLine *l, const ChatViewCtx *c)
{
    unsigned st = row_stamp(l, c);
    int slot = (int)((unsigned long long)l->id % CACHE);
    ChatRow *r = cache[slot];
    if (r && r->id == l->id && r->stamp == st) return r;
    if (!r) {
        r = malloc(sizeof *r);
        if (!r) return NULL;
        cache[slot] = r;
    }
    r->id = l->id;
    r->stamp = st;
    build(r, l, c);
    return r;
}

float cv_row_height(const ChatRow *r) { return r ? r->h : 0; }

void cv_clear(void)
{
    for (int i = 0; i < CACHE; i++) {
        free(cache[i]);
        cache[i] = NULL;
    }
}

#ifdef SHRUG_DESKTOP
/* Test drive (chat_panel report "chat_measure_drift"): the largest difference between the width a cached row was
 * laid out with and the width its text pieces have in the style they are drawn with now. Anything above zero means
 * layout and drawing use different fonts and wrapped lines run over the panel. */
float cv_measure_drift(void)
{
    float worst = 0;
    for (int i = 0; i < CACHE; i++) {
        ChatRow *r = cache[i];
        if (!r) continue;
        for (int k = 0; k < r->npieces; k++) {
            const ClPiece *p = &r->pieces[k];
            const ClAtom *at = &r->atoms[p->atom];
            if (at->kind != CL_TEXT || p->len <= 0) continue;
            float d = fabsf(measure_cb(r, at->style, r->text + p->off, p->len) - p->w);
            if (d > worst) worst = d;
        }
    }
    return worst;
}
#endif

void cv_images_changed(void)
{
    static unsigned gif_seen;
    unsigned v = img_version(), g = ea_changes();
    if (v == img_seen && g == gif_seen) return;
    int gifs = g != gif_seen;
    img_seen = v;
    gif_seen = g;
    for (int i = 0; i < CACHE; i++)
        if (cache[i] && (cache[i]->pending || (gifs && cache[i]->gif_wait))) cache[i]->stamp ^= 1;   /* laid out again on the next cv_row */
}

/* ---- drawing ---- */

static void draw_run(const ChatRow *r, const ChatViewCtx *c, int style, int dir, int off, int len, float x, float y, int look)
{
    if (len <= 0) return;
    char buf[1400];
    if (len > (int)sizeof buf - 1) len = (int)sizeof buf - 1;
    memcpy(buf, r->text + off, (size_t)len);
    buf[len] = 0;
    const RowStyle *s = &r->styles[style];
    TextStyle ts = row_text_style(s);
    ts.dir = (unsigned char)dir;
    if (look == CV_ROW_SELECTED) {
        Argb ink = TV.c.background | 0xFF000000u;
        text_draw(buf, &ts, NULL, x, y, ink);
        if (s->weight >= FW_BOLD) text_draw(buf, &ts, NULL, x + 1, y, ink);
        return;
    }
    if (c->shadow) {
        /* setShadowLayer(4, 0, 1, black): a soft dark copy one px lower */
        static const float d[4][2] = { { -1, 1 }, { 1, 1 }, { 0, 0 }, { 0, 2 } };
        for (int i = 0; i < 4; i++) text_draw(buf, &ts, NULL, x + d[i][0], y + d[i][1], 0x59000000u);
    }
    if (s->paint && r->paint.n > 0) {
        ea_paint_text(buf, &ts, x, y, &r->paint, s->weight >= FW_BOLD);
        return;
    }
    text_draw(buf, &ts, NULL, x, y, s->color);
    /* synthetic bold (Paint.setFakeBoldText: stroke textSize / 30, about 1 px at 28 px): a second copy 1 px right */
    if (s->weight >= FW_BOLD) text_draw(buf, &ts, NULL, x + 1, y, s->color);
}

void cv_row_draw(const ChatRow *r, const ChatViewCtx *c, float x, float y, float alpha, int look)
{
    if (!r) return;
    float a = (look == CV_ROW_SELECTED ? 1.0f : r->alpha) * alpha;
    if (a <= 0.004f) return;
    gfx_push_alpha(a);
    if (look == CV_ROW_SELECTED) {
        gfx_rrect(rectf(x, y, c->row_w, r->h), 10, TV.c.ink | 0xFF000000u);
    } else if (r->bg.bar) {
        Rectf b = rectf(x, y + 2, c->row_w, r->h - 4);
        gfx_rrect(b, 10, (Argb)r->bg.fill);
        gfx_rrect(rectf(x, y + 2, 6, r->h - 4), 3, (Argb)r->bg.bar);
    } else if (r->alternate) {
        gfx_fill(rectf(x, y, c->row_w, r->h), 0x14FFFFFFu);
    }
    if (look == CV_ROW_HOVER) gfx_rrect(rectf(x, y, c->row_w, r->h), 10, 0x1FFFFFFFu);
    float tx = x + ROW_PAD_L, ty = y + r->pad_v;
    /* text: highlight backgrounds, then runs of one style per line */
    int i = 0;
    while (i < r->npieces) {
        const ClPiece *p = &r->pieces[i];
        const ClAtom *at = &r->atoms[p->atom];
        if (p->line >= r->nlines) { i++; continue; }
        const ClLine *ln = &r->lines[p->line];
        if (at->kind == CL_IMAGE) {
            const RowImage *im = &r->images[at->off];
            float iy = ty + cl_image_top(ln->baseline, c->text_px, im->h);
            Rectf dst = rectf(tx + p->x, iy, im->w, im->h);
            if (im->url[0]) {
                ImgReq rq;
                memset(&rq, 0, sizeof rq);
                rq.w = im->rq_w;
                rq.h = im->rq_h;
                rq.group = c->group;
                rq.visible = 1;
                rq.circle = im->circle;
                if (im->gif) gfx_rrect(dst, 8, 0x1FFFFFFFu);       /* its place until it is there */
                if (!ea_draw(im->url, dst)) img_draw(im->url, &rq, dst, 0, 1.0f);
            } else if (im->icon != IC_NONE) {
                icon_draw((IconId)im->icon, dst.x, dst.y, im->h, 0xFFFFFFFFu);
            }
            i++;
            continue;
        }
        /* a run: following text/space pieces of the same style on the same line with contiguous bytes */
        int j = i + 1;
        int end = p->off + p->len;
        float w = p->w;
        while (!p->dir && j < r->npieces) {
            const ClPiece *q = &r->pieces[j];
            const ClAtom *qa = &r->atoms[q->atom];
            if (qa->kind == CL_IMAGE || q->line != p->line || qa->style != at->style || q->off != end ||
                q->dir) break;
            end = q->off + q->len;
            w = q->x + q->w - p->x;
            j++;
        }
        /* trailing spaces of a line draw nothing (and must not stretch a strike or a background) */
        int len = end - p->off;
        while (len > 0 && r->text[p->off + len - 1] == ' ' && !r->styles[at->style].strike) len--;
        const RowStyle *s = &r->styles[at->style];
        float baseline_off;
        {
            TextStyle ts = row_text_style(s);
            TextMetrics tm = text_measure("Ag", &ts, NULL);
            baseline_off = tm.baseline;
        }
        float yy = ty + ln->baseline - baseline_off;
        if (s->bg && len > 0 && look != CV_ROW_SELECTED) {
            /* the background ends at the last glyph */
            float ink_w = len == end - p->off ? w : measure_cb((void *)r, at->style, r->text + p->off, len);
            TextStyle ls = row_text_style(s);
            float lh = text_line_height(&ls);
            gfx_fill(rectf(tx + p->x, ty + ln->baseline - baseline_off, ink_w, lh), s->bg);
        }
        draw_run(r, c, at->style, p->dir, p->off, len, tx + p->x, yy, look);
        i = j;
    }
    gfx_pop_alpha();
}

#endif
