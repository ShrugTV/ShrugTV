/*
 * The tour's card "text size" (docs/arch/P29.md): three steps that set the text of the app
 * (Appearance -> Text size) and of the chat (Chat -> Font size) together, so that nobody who cannot read the cards from
 * the sofa has to find two settings on two pages first. "Normal" is both defaults. Sizes chosen in the settings that
 * match no step stay as they are until a step is picked here.
 * The picture beside the steps is a piece of the app at its real size, two cards and the chat, in the step that has the
 * focus. It is painted into the tour's cached layer: a new step paints once, a steady card nothing.
 */
#include "settings_int.h"
#include "tour_int.h"

#include "chatcfg.h"
#include "gfx.h"
#include "prefs.h"
#include "scale.h"
#include "strings_ids.h"
#include "theme.h"
#include "tr.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const struct { const char *scale; float k; const char *chat; StrId name; } STEP[TOUR_SIZES] = {
    { NULL, 1.0f, NULL, S_webos_tour_size_normal },      /* the defaults: as the skin says, chat 11 sp */
    { "1.2", 1.2f, "2", S_webos_tour_size_large },       /* chat 14 sp */
    { "1.3", 1.3f, "0", S_webos_tour_size_xlarge },      /* chat 16 sp */
};

static int stands_at(PrefId id, const char *v) { return !strcmp(pref_str(id), v ? v : pref_def(id)->def); }

int tour_size_now(void)
{
    for (int i = 0; i < TOUR_SIZES; i++)
        if (stands_at(PREF_pref_theme_text_scale, STEP[i].scale) && stands_at(PREF_prefs_chat_font_size, STEP[i].chat))
            return i;
    return -1;
}

static void put(PrefId id, const char *v)
{
    if (v) pref_set_str(id, v);
    else pref_remove(id);
}

void tour_size_set(int step)
{
    if (step < 0 || step >= TOUR_SIZES || step == tour_size_now()) return;
    prefs_batch_begin();
    put(PREF_pref_theme_text_scale, STEP[step].scale);
    put(PREF_prefs_chat_font_size, STEP[step].chat);
    prefs_batch_end();
    fprintf(stderr, "tour: text size %d\n", step);
}

const char *tour_size_name(int step) { return tr(STEP[step].name); }

/* ---- the picture ---- */

static float app_scale(int step)
{
    if (step < 0) return T.s.textScale;
    if (STEP[step].scale) return STEP[step].k;
    Theme own;                                            /* the skin's: Kontrast has 1.1 by itself */
    return theme_resolve(pref_str(PREF_pref_skin), NULL, 0, &own) ? STEP[step].k : own.s.textScale;
}

static float chat_sp(int step)
{
    if (step < 0) return chat_text_sp(pref_str(PREF_prefs_chat_font_size));
    return chat_text_sp(STEP[step].chat ? STEP[step].chat : pref_def(PREF_prefs_chat_font_size)->def);
}

unsigned tour_size_key(int step) { return (unsigned)(step + 2) * 193u ^ (unsigned)(chat_sp(step) * 16) * 3079u; }

static TextStyle st_at(float sp, int weight, float k)
{
    TextStyle s = text_style(0, weight);
    s.px = (int)lroundf(sp * 2 * k);
    return s;
}

/* a stream's card as cards.c draws it: picture, LIVE, name and second line; returns its height */
static float card(float x, float y, int variant, const char *name, const char *sub, float k, int draw)
{
    Rectf pic = rectf(x, y, dp(160), dp(90));
    TextStyle a = st_at(FS_TEXT, FW_BOLD, k), b = st_at(FS_SUB, FW_REGULAR, k), l = st_at(FS_LABEL, FW_BOLD, k);
    float la = text_line_height(&a), lb = text_line_height(&b), ty = y + pic.h + dp(9);
    if (!draw) return ty + la + lb - y;
    sp_sample_frame(pic, variant);
    st_round_corners(pic, rad(RAD_M), T.c.background);
    const char *live = tr(S_home_live_badge);
    Rectf badge = rectf(x + dp(6), y + dp(6), ceilf(text_measure(live, &l, NULL).w) + dp(12), text_line_height(&l) + dp(4));
    gfx_rrect(badge, rad(RAD_XS), T.c.live);
    text_draw(live, &l, NULL, badge.x + dp(6), badge.y + dp(2), T.on_live);
    float r = dp(12), tx = x + dp(2) + 2 * r + dp(7);
    gfx_circle(x + dp(2) + r, ty + (la + lb) / 2, r, T.c.accent);
    TextBox box = { x + pic.w - tx, 1, TXT_LEFT };
    text_draw(name, &a, &box, tx, ty, T.c.text);
    text_draw(sub, &b, &box, tx, ty + la, T.c.textMuted);
    return ty + la + lb - y;
}

/* one chat message, the text behind the name and on below it; returns its height */
static float message(const char *user, Argb colour, const char *text, const TextStyle *st, float x, float y, float w,
                     int draw)
{
    char nm[32];
    snprintf(nm, sizeof nm, "%s:", user);
    TextStyle bold = *st;
    bold.weight = FW_BOLD;
    float nw = ceilf(text_measure(nm, &bold, NULL).w + text_space_width(st)), h = text_line_height(st);
    char first[200];
    int n = text_fit(text, (int)strlen(text), st, w - nw, 1);
    snprintf(first, sizeof first, "%.*s", n, text);
    if (draw) {
        text_draw(nm, &bold, NULL, x, y, colour);
        if (n) text_draw(first, st, NULL, x + nw, y, T.c.text);
    }
    const char *rest = text + n;
    while (*rest == ' ') rest++;
    if (!*rest) return h;
    TextBox box = { w, 4, TXT_LEFT };
    TextMetrics m = draw ? text_draw(rest, st, &box, x, y + h, T.c.text) : text_measure(rest, st, &box);
    return h + m.h;
}

static void chat(Rectf r, float sp)
{
    static const struct { const char *user; Argb c; StrId text; } MSG[] = {
        { "luna", 0xFF3B8DEFu, S_preview_msg_1 }, { "mrfox", 0xFFE0622Fu, S_preview_msg_2 },
        { "shrugmod", 0xFF2E9E6Bu, S_preview_msg_3 }, { "pixelpete", 0xFFB06AE8u, S_preview_msg_5 },
        { "quietone", 0xFFE05A9Cu, S_preview_msg_6 },
    };
    TextStyle st = text_style(0, FW_REGULAR);
    st.family = FONT_INTER;                              /* the chat's own font in every skin (chatview.c) */
    st.px = (int)lroundf(sp * CHAT_DENSITY);
    st.tracking = 0;
    gfx_rrect(r, rad(RAD_S), T.c.chatSide | 0xFF000000u);
    float x = r.x + SPACE(2), w = r.w - 2 * SPACE(2), y = r.y + r.h - SPACE(2);
    gfx_push_clip(rectf(r.x, r.y + SPACE(1), r.w, r.h - 2 * SPACE(1)));
    for (int i = COUNT_OF(MSG) - 1; i >= 0 && y > r.y; i--) {       /* from the bottom, as a chat stands */
        const char *text = tr(MSG[i].text);
        y -= message(MSG[i].user, MSG[i].c, text, &st, x, 0, w, 0);
        message(MSG[i].user, MSG[i].c, text, &st, x, y, w, 1);
        y -= SPACE(2);
    }
    gfx_pop_clip();
}

void tour_size_preview(int step, Rectf a)
{
    float k = app_scale(step), cw = dp(160), gap = SPACE(4);
    float h = card(0, 0, 0, "", "", k, 0), y = a.y + (a.h - 2 * h - gap) / 2;
    gfx_push_clip(a);
    card(a.x, y, 0, tr(S_preview_channel), tr(S_preview_title), k, 1);
    card(a.x, y + h + gap, 1, "pixelpete", tr(S_preview_viewers), k, 1);
    gfx_pop_clip();
    chat(rectf(a.x + cw + gap, a.y, a.w - cw - gap, a.h), chat_sp(step));
}
