/* LINK: anim.c scroll.c */
/*
 * Unit test of src/ui/picklist.c: the panel's height (at most 80 % of the screen, rows closer
 * together where that avoids scrolling), its width from the longest label, and the scroll position that follows the
 * focus: at once on the first draw, animated after.
 */
#define FAKE_THEME
#include "fixtures/P08/fakes.h"
#include "gfx.h"
#include "picklist.h"
#include "scale.h"
#include "text.h"
#include "widgets.h"

#include <math.h>

/* text: 10 px per byte, lines of 40 px */
float text_line_height(const TextStyle *st) { (void)st; return 40; }
TextMetrics text_measure(const char *s, const TextStyle *st, const TextBox *box)
{
    TextMetrics m;
    (void)st; (void)box;
    memset(&m, 0, sizeof m);
    m.w = 10.0f * (float)strlen(s);
    return m;
}
static int n_text;
TextMetrics text_draw(const char *s, const TextStyle *st, const TextBox *box, float x, float y, Argb c)
{
    (void)x; (void)y; (void)c;
    n_text++;
    return text_measure(s, st, box);
}
float rad(float v) { return v * 2; }
static Rectf panel, view;
static int n_panel, n_shade;
void gfx_rrect(Rectf r, float radius_px, Argb c) { (void)radius_px; (void)c; if (!n_panel++) panel = r; }
void gfx_rrect_stroke(Rectf r, float radius_px, float width_px, Argb c) { (void)r; (void)radius_px; (void)width_px; (void)c; }
void gfx_shade(Rectf r, const Shade *s) { (void)r; (void)s; n_shade++; }
void gfx_push_alpha(float a) { (void)a; }
void gfx_pop_alpha(void) {}
void gfx_push_clip(Rectf r) { view = r; }
void gfx_pop_clip(void) {}
void icon_draw(IconId id, float x, float y, float px, Argb tint) { (void)id; (void)x; (void)y; (void)px; (void)tint; }
Argb w_glass_edge(int video) { (void)video; return 0; }
FocusId fid(const void *scope, int a, int b) { (void)scope; return (FocusId)(a * 1000 + b); }
static Rectf focused_row;
static int n_hits;
void focus_hit_rect(FocusId id, Rectf r, int focused) { n_hits += id != 0; if (focused) focused_row = r; }
int focus_lit(FocusId id, int focused) { (void)id; return focused; }
void focus_scroll_note(void *scroller) { (void)scroller; }

static const char *LABELS[40];

static void draw(PickList *p, PickState *st)
{
    n_text = n_panel = n_shade = n_hits = 0;
    picklist_draw(p, st, 100, 50);
}

int main(void)
{
    for (int i = 0; i < 40; i++) LABELS[i] = "Entry";
    /* rows: full where they fit, closer together where that shows all, full again in a list that scrolls */
    CHECK(picklist_row(5, 600, 96, 72) == 96 && picklist_row(8, 600, 96, 72) == 75 && picklist_row(9, 600, 96, 72) == 96);

    PickList p;
    memset(&p, 0, sizeof p);
    p.title = "Title";
    p.labels = LABELS;
    p.n = 4;
    p.selected = 1;
    float w = picklist_w(&p, 480, 840);
    CHECK(w == 480);                                         /* the least */
    LABELS[2] = "A long label, a long label, a long label, a long label";   /* 54 bytes: 540 px + check + paddings */
    p.w = picklist_w(&p, 480, 840);
    CHECK(p.w == 540 + 24 + 30 + 2 * (24 + 32));
    CHECK(picklist_w(&p, 480, 600) == 600);                  /* the most */
    p.selected = -1;
    CHECK(picklist_w(&p, 480, 840) == 540 + 2 * (24 + 32));  /* no check, no room for one */

    /* title 40 + 24, 4 rows of 96 with 4 between, 24 above and below */
    CHECK(picklist_h(&p) == 48 + 64 + 4 * 96 + 3 * 4);
    PickState st;
    memset(&st, 0, sizeof st);
    draw(&p, &st);
    CHECK(panel.y == 50 && panel.h == picklist_h(&p) && n_hits == 4 && n_shade == 0);
    CHECK(focused_row.y == 50 + 24 + 64 && focused_row.h == 96 && focused_row.w == p.w - 48);

    /* a long list: 80 % of the screen, it starts at the focus, shows only what is in view and fades at both ends */
    p.n = 40;
    p.focus = 20;
    CHECK(picklist_h(&p) == floorf(SCREEN_H * 0.8f));
    memset(&st, 0, sizeof st);
    draw(&p, &st);
    CHECK(n_hits < 10 && n_shade == 2);
    float want = view.y + (view.h - 96) * PIVOT_DEFAULT;
    CHECK(focused_row.y > view.y && focused_row.y + 96 < view.y + view.h && near_f(focused_row.y, want, view.h * 0.15f));
    /* one further: the same place on the screen once the spring is home */
    float before = focused_row.y;
    p.focus = 21;
    draw(&p, &st);
    CHECK(focused_row.y > before + 50);                      /* still where the list was, moving */
    for (int i = 0; i < 200; i++) { fake_now += 16; draw(&p, &st); }
    CHECK(near_f(focused_row.y, before, 1.0f));
    /* the ends: nothing to fade there */
    p.focus = 0;
    memset(&st, 0, sizeof st);
    draw(&p, &st);
    CHECK(n_shade == 1 && focused_row.y == view.y);
    p.focus = 39;
    memset(&st, 0, sizeof st);
    draw(&p, &st);
    CHECK(n_shade == 1 && near_f(focused_row.y + 96, view.y + view.h, 0.5f));

    /* a lower bound from the page (the player's menus end above the bar): six rows move together instead of scrolling */
    p.n = 6;
    p.focus = 0;
    p.max_h = 608;
    CHECK(picklist_h(&p) <= 608 && picklist_h(&p) > 580);
    draw(&p, &st);
    CHECK(n_shade == 0 && n_hits == 6);
    /* no title, no entries: still a panel */
    p.title = NULL;
    p.n = 0;
    CHECK(picklist_h(&p) == 48);
    draw(&p, &st);
    CHECK(n_panel == 1 && n_hits == 0);
    printf(failures ? "%d check(s) FAILED\n" : "all checks passed\n", failures);
    return failures != 0;
}
