/*
 * The search page of the settings. The rail's first entry opens it, the yellow key, and on a
 * keyboard typing, "/" or Ctrl+K (settings_screen.c). settings_find.c does the searching, at every letter.
 *
 * A remote: the field and the on-screen keyboard (osk.h) on the left, the hits on the right. Right at the end of a
 * keyboard row or its magnifier goes to the hits, Left goes back to the keyboard. A PC keyboard (KP_KEYBOARD): no
 * on-screen keyboard, one column; the first hit has the focus, Up/Down move it, every letter goes to the field,
 * Ctrl+V pastes.
 * OK opens the row on its page, also one that "Show advanced settings" hides (marked here). Back there comes back
 * with the query and the hit; Back here closes the search.
 */
#include "settings_int.h"

#include "app.h"
#include "focus.h"
#include "gfx.h"
#include "icons.h"
#include "icons_ids.h"
#include "keys.h"
#include "osk.h"
#include "prefs.h"
#include "reg.h"
#include "scr.h"
#include "settings_model.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <stdio.h>
#include <string.h>

#define MAX_HITS 40
#define QUERY_MAX 60          /* UTF-16 units */
#define LIST_PAD dp(8)
#define ROW_GAP dp(2)

typedef struct {
    Osk osk;                  /* the text; the keyboard itself only with a remote */
    int in_hits;              /* remote: the focus is in the hits (else on the keyboard) */
    short hit[MAX_HITS];
    int n, sel;
    float y[MAX_HITS], h[MAX_HITS];
    Scroller sc;
    int dirty;
    unsigned seen_sm, seen_theme, seen_font;
    int seen_lang;
} Ssr;

typedef struct { const char *text; int again; } SsrArg;

static char last_query[256];  /* of the last jump, until the settings close */
static int last_node = -1;

static int kb_only(void) { return keys_profile() == KP_KEYBOARD; }
static int hits_focused(const Ssr *c) { return c->in_hits || kb_only(); }

/* ---------------------------------------------------------------- geometry */

typedef struct { float x, w, title_y, field_y, field_h, list_x, list_w, list_y; } Geo;

static Geo geo(void)
{
    Geo g;
    TextStyle tt = st_font(22, FW_EXTRABOLD, 0.5f);
    g.title_y = dp(48);
    g.field_y = g.title_y + text_line_height(&tt) + dp(14) + dp(4);
    g.field_h = dp(36);
    if (kb_only()) {
        g.w = dp(560);
        g.x = (SCREEN_W - g.w) / 2;
        g.list_x = g.x;
        g.list_w = g.w;
        g.list_y = g.field_y + g.field_h + dp(12);
    } else {
        g.x = dp(30);
        g.w = 840;                                             /* the keyboard's width (osk.h) */
        g.list_x = g.x + g.w + dp(30);
        g.list_w = SCREEN_W - dp(60) - g.list_x;
        g.list_y = g.field_y;
    }
    return g;
}

/* ---------------------------------------------------------------- hits */

typedef struct { char value[192], desc[2400]; } RowText;

static void fill(const Ssr *c, int i, ListRow *lr, RowText *t)
{
    int whole = i == c->sel && hits_focused(c);
    int node = c->hit[i];
    const SetNode *n = sm_node(node);
    memset(lr, 0, sizeof *lr);
    lr->icon = IC_NONE;
    lr->toggle = -1;
    lr->title = sf_title(node);
    /* where it is; on the focused row also what it does */
    sf_path(node, t->desc, sizeof t->desc);
    size_t o = strlen(t->desc);
    if (sf_advanced(node)) o += (size_t)snprintf(t->desc + o, sizeof t->desc - o, " \xC2\xB7 %s", tr(S_pref_title_advanced));
    char *d = t->desc + o;
    size_t left = sizeof t->desc - o;
    if (whole && left > 4) {
        sm_summary(node, d + 1, left - 1);
        d[0] = d[1] ? '\n' : 0;
    }
    lr->desc = t->desc;
    t->value[0] = 0;
    if (n->kind == SN_SWITCH) {
        if (n->pref >= 0) snprintf(t->value, sizeof t->value, "%s", tr(pref_bool(n->pref) ? S_webos_on : S_webos_off));
    } else if (n->kind == SN_SCREEN || n->kind == SN_LINK) {
        lr->chevron = 1;
    } else {
        sm_value_label(node, t->value, sizeof t->value);
    }
    lr->value = t->value[0] ? t->value : NULL;
}

static void layout(Ssr *c)
{
    Geo g = geo();
    static RowText t;
    ListRow lr;
    float y = LIST_PAD;
    for (int i = 0; i < c->n; i++) {
        fill(c, i, &lr, &t);
        c->y[i] = y;
        c->h[i] = w_list_row_height(&lr, g.list_w - 2 * LIST_PAD, i == c->sel && hits_focused(c));
        y += c->h[i] + ROW_GAP;
    }
    c->sc.content = c->n ? y - ROW_GAP + LIST_PAD : 0;
    c->sc.viewport = SCREEN_H - g.list_y;
    c->dirty = 0;
}

static void bring(Ssr *c)
{
    layout(c);
    if (c->n) scroller_focus(&c->sc, c->y[c->sel], c->h[c->sel], PIVOT_DEFAULT);
    app_dirty();
}

static void run(Ssr *c)
{
    c->n = sf_find(c->osk.text, c->hit, MAX_HITS);
    c->sel = 0;
    if (!c->n) c->in_hits = 0;
    scroller_snap(&c->sc, 0);
    layout(c);
    app_dirty();
}

static void open_hit(Ssr *c)
{
    if (c->sel < 0 || c->sel >= c->n) return;
    int node = c->hit[c->sel];
    snprintf(last_query, sizeof last_query, "%s", c->osk.text);
    last_node = node;
    nav_pop();                                                 /* c is gone */
    ss_open_row(node);
}

/* ---------------------------------------------------------------- screen */

static void enter(Screen *s, const void *arg)
{
    Ssr *c = s->st;
    const SsrArg *a = arg;
    int again = a && a->again && last_query[0];
    osk_init(&c->osk, OSK_SEARCH, again ? last_query : "", QUERY_MAX);
    if (a && !again && a->text && a->text[0]) osk_text(&c->osk, a->text);
    sf_build();
    c->seen_sm = sm_version();
    c->seen_lang = (int)tr_lang();
    run(c);
    if (again)
        for (int i = 0; i < c->n; i++)
            if (c->hit[i] == last_node) { c->sel = i; c->in_hits = 1; bring(c); scroller_snap(&c->sc, scroll_pivot_target(c->y[i], c->h[i], c->sc.viewport, c->sc.content, PIVOT_DEFAULT)); break; }
    keys_text_mode(1);
}

static void leave(Screen *s)
{
    (void)s;
    keys_text_mode(0);
    sf_free();
}

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

static void move(Ssr *c, int step)
{
    int to = c->sel + step;
    if (to < 0 || to >= c->n) return;
    c->sel = to;
    bring(c);
}

static void to_hits(Ssr *c)
{
    if (!c->n || c->in_hits) return;
    c->in_hits = 1;
    bring(c);
}

static void caret(Osk *o, int dir)
{
    int p = o->cursor, n = (int)strlen(o->text);
    if (dir < 0 && p > 0) { p--; while (p > 0 && ((unsigned char)o->text[p] & 0xC0) == 0x80) p--; }
    if (dir > 0 && p < n) { p++; while (p < n && ((unsigned char)o->text[p] & 0xC0) == 0x80) p++; }
    o->cursor = p;
    app_dirty();
}

static int key(Screen *s, const KeyEv *k)
{
    Ssr *c = s->st;
    int ok = (k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK;
    if (k->code == K_BACK) { if (k->act == KA_DOWN) nav_pop(); return 1; }
    if (osk_paste(&c->osk, k) == OSK_CHANGED) { run(c); return 1; }          /* Ctrl+V */
    /* Backspace, and the remote's digits; a keyboard's digits come as text */
    int digit = k->code >= K_0 && k->code <= K_9;
    if (k->code == K_DEL || (digit && k->src != KS_KEYBOARD)) {
        if (osk_key(&c->osk, k) == OSK_CHANGED) run(c);
        return 1;
    }
    if (hits_focused(c)) {
        if (k->code == K_UP && arrow(k)) move(c, -1);
        else if (k->code == K_DOWN && arrow(k)) move(c, 1);
        else if (ok) open_hit(c);
        else if (kb_only() && (k->code == K_LEFT || k->code == K_RIGHT) && arrow(k)) caret(&c->osk, k->code == K_LEFT ? -1 : 1);
        else if (k->code == K_LEFT && k->act == KA_DOWN) { c->in_hits = 0; layout(c); app_dirty(); }
        return 1;
    }
    int r = osk_key(&c->osk, k);
    if (r == OSK_CHANGED) run(c);
    else if (r == OSK_SUBMIT || (r == OSK_NONE && k->code == K_RIGHT && k->act == KA_DOWN)) to_hits(c);
    else if (r != OSK_NONE) app_dirty();
    return 1;
}

static void text(Screen *s, const char *utf8)
{
    Ssr *c = s->st;
    if (osk_text(&c->osk, utf8) == OSK_CHANGED) run(c);
}

static int tick(Screen *s, Uint32 now)
{
    (void)now;
    Ssr *c = s->st;
    if (c->seen_sm != sm_version() || c->seen_lang != (int)tr_lang()) {    /* changed from the phone */
        c->seen_sm = sm_version();
        c->seen_lang = (int)tr_lang();
        sf_build();
        run(c);
    }
    if (c->seen_theme != theme_gen() || c->seen_font != theme_font_gen()) {
        c->seen_theme = theme_gen();
        c->seen_font = theme_font_gen();
        c->dirty = 1;
    }
    if (!c->dirty) return 0;
    layout(c);
    return 1;
}

/* ---------------------------------------------------------------- drawing */

/* the search page's field (search.c draw_field), narrower */
static void draw_field(const Ssr *c, const Geo *g)
{
    Rectf r = rectf(g->x, g->field_y, g->w, g->field_h);
    float radius = rad(24) < r.h / 2 ? rad(24) : r.h / 2;
    gfx_rrect(r, radius, argb_fade(T.c.ink, 0.12f));
    gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(T.c.ink, c->in_hits ? 0.2f : 0.5f));
    float ix = r.x + dp(16);
    icon_draw(IC_home_search, ix, r.y + (r.h - dp(16)) / 2, dp(16), T.c.textMuted);
    TextStyle fs = text_style(13, FW_REGULAR);
    float lh = text_line_height(&fs), tx = ix + dp(16) + dp(10), ty = r.y + (r.h - lh) / 2, tw = r.x + r.w - dp(16) - tx;
    if (!c->osk.text[0]) {
        TextBox b = { tw, 1, TXT_LEFT };
        text_draw(tr(S_webos_set_search_hint), &fs, &b, tx, ty, T.c.textMuted);
    }
    float cx = text_caret_x(c->osk.text, c->osk.cursor, &fs), off = cx > tw - dp(2) ? cx - (tw - dp(2)) : 0;
    gfx_push_clip(rectf(tx, ty - dp(2), tw, lh + dp(4)));
    if (c->osk.text[0]) text_draw(c->osk.text, &fs, NULL, tx - off, ty, T.c.text);
    if (!c->in_hits) gfx_fill(rectf(tx - off + cx, ty, dp(1), lh), T.c.text);
    gfx_pop_clip();
}

static void draw(Screen *s)
{
    Ssr *c = s->st;
    Geo g = geo();
    gfx_tag("settings_search");
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    TextStyle tt = st_font(22, FW_EXTRABOLD, 0.5f), ns = st_font(12, FW_REGULAR, 0.2f);
    text_draw(tr(S_home_nav_search), &tt, NULL, g.x, g.title_y, T.c.text);
    draw_field(c, &g);
    if (c->n) {
        float ph = SCREEN_H - g.list_y, off = scroller_offset(&c->sc);
        if (c->sc.content < ph) ph = c->sc.content;
        Rectf panel = rectf(g.list_x, g.list_y, g.list_w, ph);
        gfx_rrect(panel, rad(12), T.c.surface);
        gfx_push_clip(panel);
        static RowText t;
        ListRow lr;
        for (int i = 0; i < c->n; i++) {
            float y = g.list_y + c->y[i] - off;
            if (y > SCREEN_H || y + c->h[i] < g.list_y) continue;
            fill(c, i, &lr, &t);
            w_list_row(fid(c, 1, i), &lr, rectf(g.list_x + LIST_PAD, y, g.list_w - 2 * LIST_PAD, c->h[i]),
                       i == c->sel && hits_focused(c));
        }
        gfx_pop_clip();
    } else {
        int blank = !c->osk.text[0];
        st_block(tr(blank ? S_webos_set_search_tip : S_search_no_results), &ns, 18, g.list_w - 2 * dp(16), 4,
                 g.list_x + dp(16), g.list_y + dp(10), T.c.textMedium, 1);
    }
    if (!kb_only()) osk_draw(&c->osk, g.x, SCREEN_H - osk_height(&c->osk), !c->in_hits);
    gfx_tag(NULL);
}

const ScreenDef settings_search_def = {
    "settings_search", sizeof(Ssr), SCR_OPAQUE | SCR_OK_ON_DOWN, TRANS_FADE, TRANS_FADE,
    enter, leave, NULL, NULL, key, text, tick, draw, NULL, NULL
};
REGISTER_SCREEN(settings_search_def);

void ssr_open(const char *txt, int again)
{
    if (nav_find(&settings_search_def)) return;
    SsrArg a = { txt, again };
    nav_push(&settings_search_def, &a);
}

void ssr_forget(void) { last_query[0] = 0; last_node = -1; }

int ssr_state(char *out, size_t n)
{
    Screen *s = nav_find(&settings_search_def);
    if (!s) { snprintf(out, n, "closed"); return 0; }
    const Ssr *c = s->st;
    snprintf(out, n, "hits=%d sel=%s in=%d text=%s", c->n, c->n ? sm_node(c->hit[c->sel])->key : "-", c->in_hits, c->osk.text);
    return 1;
}
