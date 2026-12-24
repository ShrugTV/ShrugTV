/* The key legend of the pages (keyhints.h): the long OK for the context menu is invisible
 * otherwise. A strip of key chips at the top right, in the empty band above the page titles (y 24-68 on home,
 * category, browse and channel: it covers no card and no hero text; at the bottom the next row is always cut there).
 * Shown only while a card has the focus in this frame (cards.c card_focused_now), so the hero buttons and the page
 * buttons get none. No network, no setting: the counter of long-OK menus lives in priv/hints.json and is read the
 * first time the legend is due (1 s after the first page), not at start.
 * The chips follow the input profile (keys.h): the LG remote shows "OK", "OK hold: Menu" and the
 * colour dots; Android TV / Fire TV the same without the dots; the Windows app the keyboard's keys - "Enter", "F1 Menu"
 * and F2/F4/F5 as caps for red, yellow and blue. There a menu opened by F1/M on a page counts like a long OK. */

#include "keyhints.h"
#include "anim.h"
#include "app.h"
#include "cards.h"
#include "gfx.h"
#include "jw.h"
#include "model.h"
#include "player.h"
#include "scale.h"
#include "scr.h"
#include "sj.h"
#include "store.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DELAY_MS 1000        /* after the page came up or a fast scroll ended */
#define IDLE_MS 300000       /* nobody there: no legend standing on a dark page (home at rest) */
#define FAST_MS 300          /* two arrow presses closer than this are a fast scroll */
#define IN_MS ANIM_NORMAL
#define OUT_MS ANIM_FAST
#define PRIV_NAME "hints"

static struct {
    int loaded, opens, multi;
    unsigned page_gen;       /* the page on top when last looked, 0 = none of ours */
    Uint32 ready_at;         /* the legend may show from then on */
    Uint32 last_move;        /* last arrow press (KA_DOWN) */
    int menu_pending;        /* a long OK on a page: count it when the context menu is on top next */
    unsigned menu_ver;       /* nav_version() at that long OK */
    int shown;               /* the target of the last frame */
    Uint32 since;            /* when shown last changed */
    float from;              /* the alpha at that moment */
    AppTimer timer;          /* fires at ready_at (due_cb) */
} kh;

static int is_page(const Screen *t)
{
    if (!t || !t->def || !t->def->name) return 0;
    const char *n = t->def->name;
    return !strcmp(n, "home") || !strcmp(n, "category") || !strcmp(n, "channel");
}

static int top_is(const char *name)
{
    Screen *t = nav_top();
    return t && t->def && t->def->name && !strcmp(t->def->name, name);
}

int keyhints_wanted(int opens, int page, int card, int mini, Uint32 now, Uint32 ready_at)
{
    return opens < KEYHINTS_MAX_OPENS && page && card && !mini && (Sint32)(now - ready_at) >= 0;
}

static int parse_count(const char *json, const char *key)
{
    if (!json) return 0;
    Sj *o = sj_parse(json);
    long long n = o ? sj_num(o, key) : 0;
    sj_free(o);
    return n < 0 ? 0 : n > 1000 ? 1000 : (int)n;
}

int keyhints_parse_opens(const char *json) { return parse_count(json, "menu_opens"); }
int keyhints_parse_multi(const char *json) { return parse_count(json, "multi_starts"); }

static void load(void)
{
    char *json = NULL;
    kh.loaded = 1;
    if (priv_read(PRIV_NAME, &json) == 0) {
        kh.opens = keyhints_parse_opens(json);
        kh.multi = keyhints_parse_multi(json);
    }
    free(json);
}

static void save(void)
{
    JsonW w;
    jw_init(&w, 0);
    jw_obj(&w);
    jw_kint(&w, "menu_opens", kh.opens);
    if (kh.multi) jw_kint(&w, "multi_starts", kh.multi);
    jw_end(&w);
    if (priv_write(PRIV_NAME, jw_cstr(&w)) != 0) fprintf(stderr, "keyhints: could not save the counter\n");
    jw_free(&w);
}

int keyhints_multi_wanted(void)
{
    if (!kh.loaded) load();
    return kh.multi < KEYHINTS_MAX_MULTI;
}

void keyhints_multi_used(void)
{
    if (!keyhints_multi_wanted()) return;
    kh.multi++;
    save();
}

/* The legend's moment came: one frame decides it (a card focused in that frame), but only while one of our pages is
 * still on top and the legend can still show. app_dirty_at could not be taken back: a page that was covered or left
 * within the second (a gallery, the player, a fast scroll on a non-page) still drew one frame at rest
 *. A focus change draws by itself and keyhints_draw then sees ready_at passed. */
static void due_cb(void *ud)
{
    (void)ud;
    kh.timer = 0;
    Screen *t = nav_top();
    if (!kh.page_gen || !t || t->gen != kh.page_gen || mini_on()) return;
    if (!kh.loaded) load();
    if (kh.opens < KEYHINTS_MAX_OPENS) app_dirty();
}

static void hold_off(Uint32 now)
{
    kh.ready_at = now + DELAY_MS;
    if (kh.timer) app_timer_cancel(kh.timer);
    kh.timer = app_timer(DELAY_MS, due_cb, NULL);
}

void keyhints_key(const KeyEv *k)
{
    Uint32 now = app_now();
    if (k->code == K_UP || k->code == K_DOWN || k->code == K_LEFT || k->code == K_RIGHT) {
        if (k->act == KA_REPEAT || (k->act == KA_DOWN && kh.last_move && now - kh.last_move < FAST_MS)) hold_off(now);
        if (k->act == KA_DOWN) kh.last_move = now;
    } else if (((k->code == K_OK && k->act == KA_LONG)
                || (k->code == K_MENU && k->act == KA_CLICK && keys_profile() == KP_KEYBOARD)) && is_page(nav_top())) {
        kh.menu_pending = 1;
        kh.menu_ver = nav_version();
    }
}

int keyhints_tick(Uint32 now)
{
    if (kh.menu_pending && nav_version() != kh.menu_ver) {
        kh.menu_pending = 0;
        if (top_is("ctxmenu")) {
            if (!kh.loaded) load();
            if (kh.opens < KEYHINTS_MAX_OPENS) {
                kh.opens++;
                save();
                fprintf(stderr, "keyhints: context menu by long OK or Menu %d/%d\n", kh.opens, KEYHINTS_MAX_OPENS);
            }
        }
    }
    Screen *t = nav_top();
    unsigned g = is_page(t) ? t->gen : 0;
    if (g != kh.page_gen) {
        kh.page_gen = g;
        if (g) hold_off(now);
    }
    if (g && !kh.loaded && (Sint32)(now - kh.ready_at) >= 0) load();
    return 0;
}

static float alpha_at(Uint32 now)
{
    Uint32 dur = kh.shown ? IN_MS : OUT_MS;
    float f = (float)(now - kh.since) / (float)dur;
    if (f >= 1) return kh.shown ? 1.0f : 0.0f;
    if (f < 0) f = 0;
    if (kh.shown) return kh.from + (1 - kh.from) * ease(EASE_COME, f);
    return kh.from * (1 - ease(EASE_GO, f));
}

/* ---- drawing ---- */

typedef struct { const char *cap; Argb dot; const char *label; } Chip;

#define H 40.0f              /* strip height (20 dp) */
#define TOP (KEYHINTS_BOTTOM - H)   /* 26: above every page title (category/browse 76, home hero line 72, channel 120) */
#define RIGHT 96.0f          /* the right content edge of the pages (160 + 1664) */

void keyhints_draw(void)
{
    Uint32 now = app_now();
    Item it;
    Screen *t = nav_top();
    int page = kh.loaded && kh.page_gen && t && t->gen == kh.page_gen;
    int card = page && card_focused_now(&it) && it.kind != IT_ACTION;
    int want = keyhints_wanted(kh.opens, page, card, mini_on(), now, kh.ready_at) &&
               now - keys_last_interaction() < IDLE_MS;
    if (want != kh.shown) {
        kh.from = alpha_at(now);
        kh.shown = want;
        kh.since = now;
    }
    float a = alpha_at(now);
    if (now - kh.since < (kh.shown ? IN_MS : OUT_MS)) app_animating();
    if (a <= 0.003f) return;
    if (!card) return;       /* fading out after the card lost the focus: nothing to describe any more */

    int watch = it.kind == IT_STREAM || it.kind == IT_VOD || it.kind == IT_CLIP;
    int fav = it.user_id[0] && it.kind != IT_GAME && it.kind != IT_CLIP;   /* colorkeys.c: red */
    Chip c[6];
    int n = 0;
    int kb = keys_profile() == KP_KEYBOARD;
    c[n++] = (Chip){ tr(kb ? S_webos_keyhint_enter : S_webos_keyhint_ok), 0,
                     tr(watch ? S_webos_keyhint_watch : S_webos_keyhint_open) };
    if (kb) c[n++] = (Chip){ "F1", 0, tr(S_webos_keyhint_menu) };
    else c[n++] = (Chip){ tr(S_webos_keyhint_ok), 0, tr(S_webos_keyhint_hold_menu) };
    /* Android TV and Fire TV: only once a colour key has arrived there (keys.h, pl_mini.c); red before yellow and blue as on the remote;
     * the keyboard names its stand-ins (F2, F4, F5) as caps instead of the dots */
    if (keys_has_colour_keys()) {
        if (fav) c[n++] = (Chip){ keys_colour_cap(K_RED), 0xFFE91916u, tr(S_webos_keyhint_favorite) };
        c[n++] = (Chip){ keys_colour_cap(K_YELLOW), 0xFFF5C518u, tr(S_webos_keyhint_search) };
        c[n++] = (Chip){ keys_colour_cap(K_BLUE), 0xFF3D8BFFu, tr(S_webos_keyhint_settings) };
        /* a remote with colour keys has digits too */
        if (last_channel()) c[n++] = (Chip){ kb ? "Tab" : "0", 0, tr(S_webos_last_channel) };
    }
    TextStyle ls = text_style(FS_NOTE, FW_MEDIUM), ks = text_style(FS_LABEL, FW_SEMIBOLD);
    ls.tracking = 0;
    ks.tracking = 0;
    float lh = text_line_height(&ls), kh_ = text_line_height(&ks);
    float cap_h = kh_ + 4, pad = dp(10), gap = dp(14), lead_gap = dp(4), dot_r = 6;
    float lw[6], lead[6], w = pad * 2;
    for (int i = 0; i < n; i++) {
        lw[i] = text_measure(c[i].label, &ls, NULL).w;
        lead[i] = c[i].cap ? text_measure(c[i].cap, &ks, NULL).w + dp(10) : dot_r * 2;
        w += lead[i] + lead_gap + lw[i] + (i ? gap : 0);
    }
    Rectf r = rectf(SCREEN_W - RIGHT - w, TOP, w, H);
    gfx_tag("keyhints");
    gfx_push_alpha(a);
    gfx_rrect(r, H / 2, argb_fade(T.c.background, 0.88f));
    float x = r.x + pad, cy = r.y + H / 2;
    for (int i = 0; i < n; i++) {
        if (i) x += gap;
        if (c[i].cap) {
            Rectf k = rectf(x, cy - cap_h / 2, lead[i], cap_h);
            gfx_rrect_stroke(k, rad(RAD_XS), 2, T.c.textMuted);
            text_draw(c[i].cap, &ks, NULL, k.x + dp(5), k.y + 2, T.c.text);
            /* a key that stands in for a colour key keeps its colour as a bar under the cap */
            if (c[i].dot) gfx_rrect(rectf(k.x + dp(4), k.y + k.h + 2, k.w - dp(8), 3), 1.5f, c[i].dot);
        } else {
            gfx_circle(x + dot_r, cy, dot_r, c[i].dot);
        }
        x += lead[i] + lead_gap;
        text_draw(c[i].label, &ls, NULL, x, cy - lh / 2, T.c.textMedium);
        x += lw[i];
    }
    gfx_pop_alpha();
    gfx_tag(NULL);
}

#ifdef SHRUG_DESKTOP
int keyhints_dbg(char *out, size_t n)
{
    snprintf(out, n, "shown %d opens %d alpha %.2f", kh.shown, kh.opens, (double)alpha_at(app_now()));
    return 0;
}

void keyhints_dbg_reset(int opens)
{
    kh.loaded = 1;
    kh.opens = opens;
    app_dirty();
}
#endif
