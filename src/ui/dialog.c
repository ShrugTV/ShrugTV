/*
 * Modal dialogs (dialog.h; settings.md 4, login_misc.md 5). Each is an overlay screen that takes every key:
 *   choice   ChoiceDialog (SettingsScreen.kt L552-582): the app's one list (picklist.h), 420 to
 *            640 dp wide, at most 80 % of the screen high; focus on the stored value (else the first); centred with
 *            the platform dim (#99000000, measured: ref 77 dims 255 -> 102 = black at 0.6), or the SideDialog: 16 dp
 *            from the left, vertically centred, no dim, with an edge.
 *   text     TextDialog (L666-692): card 460 dp, padding 20 dp, 12 dp gaps; input box with a 1 dp TextMuted border,
 *            r 8 dp, padding 12 dp, Inter 14 sp; Save (Bold) and Cancel.
 *            The focus starts in the field with the keyboard open (the system IME there, osk.c here).
 *   number   NumberDialog (L584-664) with NumberInput.kt: "◀" value box "▶" "min – max", the step hint, Save/Cancel;
 *            Left/Right step on key-down (repeats), OK (key-up) types digits, Down goes to Save.
 *            Keyboard profile (the Windows app): no on-screen keyboard in text and number; what is
 *            typed goes into the field (a digit replaces the number), Enter saves, Ctrl+V pastes.
 *            Pointer: the field and the stepper are hits (a click on "◀" or "▶" steps, on the
 *            number it types); a click beside the open keyboard hides it and goes on to what it hit.
 *   info     GuideDialog (L399-418): card 560 dp, padding 22 dp, 14 dp gaps, info icon 20 dp AccentLight + title,
 *            text 13 sp / 19 sp TextMedium, one "OK" button (focused).
 *   confirm  Confirmation (dialogs/Dialogs.kt L48-74, sign-out and clear-history) and the reset-page ask (L260-282):
 *            ONE layout (Android had two, with Cancel left in one and right in the other): black
 *            at 70 % over everything, card 520 dp SurfaceHigh r 16 dp padding 28 dp, 10 dp gaps; question ExtraBold
 *            20 sp, text 13 sp / 19 sp TextMedium (dialog_style, shared with devices and follow QR); yes (Bold, red
 *            when destructive - ask always is) then Cancel, 10 dp apart, 12 dp above; the focus starts on Cancel.
 *            Cancel sits right of the main action in every dialog (Save / Cancel of text and number too).
 * Fields (text, number): dark glass (w_glass, r 8 dp); with the focus a lighter glass and a 3 dp accent bar at the
 * bottom (buttons B: no ring; replaced the white 2 dp ring of the number box).
 * Callbacks run after the dialog closed and only while the opener (the top screen when the dialog was opened) is
 * still open (nav_alive). A dialog closed by someone else (a stack reset) reports DLG_CANCEL the same way.
 * Deviations: the text cursor does not blink (a blink would draw two frames a second while idle, CPU rule).
 * Buttons B: every button is dark glass, the focused one white; the main action (Save, OK, the
 * yes of ask and confirm) is bold, a `destructive` confirmation's yes is BTN_DANGER (red edge, red when focused;
 * Android has no destructive colour); Save is a bold dialog button like the others instead of Android's ink fill.
 * The page under a dialog draws no focus (focus_cover): scr.c draws every screen from the topmost opaque one with
 * its own focus state, and nothing told the page that a dialog covers it (O1 of).
 */
#include "dialog.h"
#include "app.h"
#include "focus.h"
#include "gfx.h"
#include "icons_ids.h"
#include "keys.h"
#include "osk.h"
#include "picklist.h"
#include "reg.h"
#include "scale.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"
#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { DK_CHOICE, DK_TEXT, DK_NUMBER, DK_INFO, DK_ASK, DK_CONFIRM } DlgKind;

typedef struct {
    DlgKind kind;
    const char *title, *text, *yes, *no;
    const char *const *labels;
    int n, selected, side;
    int value, min, max, step, standard, destructive;
    const char *fmt;
    int osk_layout, max_u16;
    DialogDone done;
    DialogFocus focus_cb;
    void *ud;
} DlgArgs;

typedef struct {
    DlgKind kind;
    char *title, *text, *yes, *no, *fmt;
    char **labels;
    int n, selected, side;
    int min, max, step, standard;
    int masked, destructive;
    Osk osk;                      /* text dialog: the field; number dialog: the typed digits */
    char num[16];                 /* number dialog: NumberInput's text */
    int kb;                       /* keyboard shown (field focused) */
    int typing;                   /* number dialog: typing mode */
    float box_x0, box_x1;         /* number dialog: the value box as drawn (a click left or right of it steps) */
    int focus;                    /* choice: entry; others: 0 field/value/first button, 1, 2 */
    PickState pick;
    DialogDone done;
    DialogFocus focus_cb;
    void *ud;
    unsigned opener;
    int delivered;
} Dlg;

static char *dup(const char *s) { return strdup(s ? s : ""); }

/* the PC's own keyboard types: the on-screen one stays closed */
static int pc_keys(void) { return keys_profile() == KP_KEYBOARD; }

/* the number dialog's hint names the keys that type (its height sets the card's) */
static StrId number_hint(void) { return pc_keys() ? S_webos_number_hint_pc : S_settings_number_hint; }

/* ---- results ---- */

typedef struct { DialogDone done; void *ud; unsigned gen; int choice; char *text; } Result;

static void deliver_later(void *p_)
{
    Result *p = p_;
    if (p->done && (!p->gen || nav_alive(p->gen))) p->done(p->choice, p->text, p->ud);
    free(p->text);
    free(p);
}

/* closes the dialog s (the top screen) and runs the callback with choice/text */
static void finish(Screen *s, int choice, const char *text)
{
    Dlg *d = s->st;
    d->delivered = 1;
    DialogDone done = d->done;
    void *ud = d->ud;
    unsigned gen = d->opener;
    char *copy = text ? strdup(text) : NULL;
    nav_pop();
    if (done && (!gen || nav_alive(gen))) done(choice, copy, ud);
    free(copy);
}

static void tell_focus(Dlg *d)
{
    if (d->focus_cb && (!d->opener || nav_alive(d->opener))) d->focus_cb(d->focus, d->ud);
}

/* ---- layout helpers ---- */

static TextStyle st_of(float sp, int weight, float tracking_sp)
{
    TextStyle s = text_style(sp, weight);
    s.tracking = tracking_sp * 2.0f * T.s.textScale;
    return s;
}

/* Compose Text with lineHeight (LineHeightStyle trim both): n lines are lh apart, block = (n - 1) * lh + natural */
static float para(const char *s, const TextStyle *st0, float lh_sp, float max_w, float x, float y, Argb c, int draw)
{
    if (!s || !*s) return 0;
    TextStyle st = *st0;
    TextBox box = { max_w, 0, TXT_LEFT };
    TextMetrics m = text_measure(s, &st, &box);
    float nat = text_line_height(&st);
    if (m.lines <= 1 || lh_sp <= 0) {
        if (draw) text_draw(s, &st, &box, x, y, c);
        return m.lines > 1 ? m.h : nat;
    }
    float lh = lh_sp * 2.0f * T.s.textScale;
    float top = nat > 0 ? (lh - nat) * m.ascent / nat : 0;
    st.line_h = lh;
    if (draw) text_draw(s, &st, &box, x, y - top, c);
    return (m.lines - 1) * lh + nat;
}

TextStyle dialog_style(DlgTextKind kind)
{
    return kind == DLG_TS_TITLE ? st_of(20, FW_EXTRABOLD, 0.5f) : st_of(13, FW_REGULAR, 0.5f);
}

float dialog_para(const char *s, DlgTextKind kind, float max_w, float x, float y, Argb c, int draw)
{
    TextStyle st = dialog_style(kind);
    return para(s, &st, kind == DLG_TS_TITLE ? 0 : 19, max_w, x, y, c, draw);
}

float dialog_radius(void) { return rad(RAD_L); }

void dialog_card(Rectf r) { gfx_rrect(r, dialog_radius(), T.c.surfaceHigh); }

/* the plain tv-material Button of the settings dialogs (labelLarge 14 sp, 16 x 10 dp, pill, library scale 1.1) */
static ButtonSpec dlg_button(const char *label, int bold)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = label;
    b.icon = IC_NONE;
    b.kind = BTN_DIALOG;
    b.bold = bold;
    return b;
}

/* "Save" of the text and number dialogs: the dialog's main action, a bold dialog button (buttons B,
 *; Android drew it Ink / Background) */
static float save_button(FocusId id, float x, float y, int focused)
{
    ButtonSpec b = dlg_button(tr(S_settings_save), 1);
    return w_button(id, &b, x, y, focused, 0);
}

static float button_h(void)
{
    TextStyle ts = st_of(14, FW_MEDIUM, 0.1f);
    float h = text_line_height(&ts) + dp(20);
    return h > dp(40) ? h : dp(40);
}

/* ---- open ---- */

static const ScreenDef dlg_def, dlg_side_def, dlg_confirm_def;

static void open_dialog(const DlgArgs *a)
{
    const ScreenDef *def = a->kind == DK_CONFIRM ? &dlg_confirm_def
                         : a->kind == DK_CHOICE && a->side ? &dlg_side_def : &dlg_def;
    nav_push(def, a);
}

static void dlg_enter(Screen *s, const void *arg)
{
    const DlgArgs *a = arg;
    Dlg *d = s->st;
    d->kind = a->kind;
    d->title = dup(a->title);
    d->text = dup(a->text);
    d->yes = dup(a->yes);
    d->no = a->no ? dup(a->no) : NULL;
    d->fmt = dup(a->fmt);
    d->destructive = a->destructive;
    d->done = a->done;
    d->focus_cb = a->focus_cb;
    d->ud = a->ud;
    d->opener = 0;                                    /* set by push() right after nav_push */
    switch (d->kind) {
    case DK_CHOICE:
        d->n = a->n > 0 ? a->n : 0;
        d->labels = d->n ? calloc((size_t)d->n, sizeof *d->labels) : NULL;
        for (int i = 0; i < d->n; i++) d->labels[i] = dup(a->labels[i]);
        d->selected = a->selected;
        d->side = a->side;
        d->focus = a->selected >= 0 && a->selected < d->n ? a->selected : 0;
        break;
    case DK_TEXT:
        d->masked = (a->osk_layout & DLG_TEXT_MASKED) != 0;
        osk_init(&d->osk, a->osk_layout & 0xFF, a->text, a->max_u16);
        d->kb = !pc_keys();
        d->focus = 0;
        break;
    case DK_NUMBER:
        d->min = a->min; d->max = a->max; d->step = a->step > 0 ? a->step : 1; d->standard = a->standard;
        snprintf(d->num, sizeof d->num, "%d", a->value);
        d->focus = 0;
        break;
    case DK_ASK: case DK_CONFIRM:
        d->focus = 1;                                     /* Cancel, right of the yes (one layout) */
        break;
    default:
        d->focus = 0;
        break;
    }
}

static void dlg_leave(Screen *s)
{
    Dlg *d = s->st;
    if (!d->delivered && d->done) {
        /* closed by someone else (stack reset): Cancel, after the stack change, while the opener lives */
        Result *r = calloc(1, sizeof *r);
        if (r) { r->done = d->done; r->ud = d->ud; r->gen = d->opener; r->choice = DLG_CANCEL; app_post(deliver_later, r); }
    }
    free(d->title); free(d->text); free(d->yes); free(d->no); free(d->fmt);
    for (int i = 0; i < d->n; i++) free(d->labels[i]);
    free(d->labels);
}

/* the gen of the screen that opens a dialog = the top before the push */
static unsigned opener_gen(void)
{
    Screen *t = nav_top();
    return t ? t->gen : 0;
}

static void push(DlgArgs *a)
{
    unsigned gen = opener_gen();
    open_dialog(a);
    Screen *t = nav_top();
    if (t && (t->def == &dlg_def || t->def == &dlg_side_def || t->def == &dlg_confirm_def)) {
        focus_cover(dialog_open);                         /* the page beneath draws no focus */
        Dlg *d = t->st;
        d->opener = gen;
        if (d->kind == DK_CHOICE) tell_focus(d);          /* onFocusChanged of the first focus (live choices) */
    }
    app_dirty();
}

void dialog_confirm(const char *title, const char *text, const char *yes, const char *no, int destructive,
                    DialogDone done, void *ud)
{
    DlgArgs a;
    memset(&a, 0, sizeof a);
    a.kind = DK_CONFIRM; a.title = title; a.text = text; a.yes = yes; a.no = no; a.done = done; a.ud = ud;
    a.destructive = destructive;
    push(&a);
}

void dialog_ask(const char *title, const char *text, const char *yes, DialogDone done, void *ud)
{
    DlgArgs a;
    memset(&a, 0, sizeof a);
    a.kind = DK_ASK; a.title = title; a.text = text; a.yes = yes; a.done = done; a.ud = ud;
    a.destructive = 1;                                    /* its one caller resets a page */
    push(&a);
}

void dialog_info(const char *title, const char *text, DialogDone done, void *ud)
{
    DlgArgs a;
    memset(&a, 0, sizeof a);
    a.kind = DK_INFO; a.title = title; a.text = text; a.done = done; a.ud = ud;
    push(&a);
}

void dialog_choice_live(const char *title, const char *const *labels, int n, int selected, int side,
                        DialogFocus focus, DialogDone done, void *ud)
{
    DlgArgs a;
    memset(&a, 0, sizeof a);
    a.kind = DK_CHOICE; a.title = title; a.labels = labels; a.n = n; a.selected = selected; a.side = side;
    a.focus_cb = focus; a.done = done; a.ud = ud;
    push(&a);
}

void dialog_choice(const char *title, const char *const *labels, int n, int selected, int side,
                   DialogDone done, void *ud)
{
    dialog_choice_live(title, labels, n, selected, side, NULL, done, ud);
}

void dialog_number_ex(const char *title, int value, int min, int max, int step, int standard, const char *fmt,
                      DialogDone done, void *ud)
{
    DlgArgs a;
    memset(&a, 0, sizeof a);
    a.kind = DK_NUMBER; a.title = title; a.value = value; a.min = min; a.max = max; a.step = step;
    a.standard = standard; a.fmt = fmt; a.done = done; a.ud = ud;
    push(&a);
}

void dialog_text(const char *title, const char *initial, int osk_layout, int max_u16, DialogDone done, void *ud)
{
    DlgArgs a;
    memset(&a, 0, sizeof a);
    a.kind = DK_TEXT; a.title = title; a.text = initial; a.osk_layout = osk_layout; a.max_u16 = max_u16;
    a.done = done; a.ud = ud;
    push(&a);
}

int dialog_open(void)
{
    Screen *t = nav_top();
    return t && (t->def == &dlg_def || t->def == &dlg_side_def || t->def == &dlg_confirm_def);
}

/* ---- NumberInput.kt ---- */

static int to_int_or(const char *s, int standard)
{
    if (!s || !*s) return standard;
    long v = 0;
    int neg = 0;
    const char *p = s;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    if (!*p) return standard;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return standard;
        v = v * 10 + (*p - '0');
        if (v > 2147483647L) return standard;           /* toIntOrNull: overflow -> null */
    }
    return (int)(neg ? -v : v);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int number_input_parse(const char *text, int min, int max, int standard)
{
    return clampi(to_int_or(text, standard), min, max);
}

int number_input_step(const char *text, int direction, int step, int min, int max, int standard)
{
    return clampi(to_int_or(text, standard) + direction * step, min, max);
}

static int digits_of(int max)
{
    char b[16];
    return snprintf(b, sizeof b, "%d", max);
}

/* ---- geometry: every dialog computes its card first, then draws (draw and key code share it) ---- */

typedef struct { float x, y, w, h, pad, gap; } Card;

static PickList choice_list(const Screen *s)
{
    const Dlg *d = s->st;
    PickList p;
    memset(&p, 0, sizeof p);
    p.title = d->title;
    p.labels = (const char *const *)d->labels;
    p.n = d->n;
    p.selected = d->selected;
    p.focus = d->focus;
    p.edge = d->side;
    p.scope = d;
    p.w = picklist_w(&p, dp(420), dp(640));
    return p;
}

static Card card_of(Dlg *d)
{
    Card c;
    memset(&c, 0, sizeof c);
    TextStyle tt = st_of(16, FW_BOLD, 0.5f);
    float bh = button_h();
    switch (d->kind) {
    case DK_CHOICE: break;                                /* draw_choice */
    case DK_TEXT: {
        c.w = dp(460); c.pad = dp(20); c.gap = dp(12);
        TextStyle fs = st_of(14, FW_REGULAR, 0);
        c.h = c.pad + text_line_height(&tt) + c.gap + (text_line_height(&fs) + dp(24)) + c.gap + bh + c.pad;
        break;
    }
    case DK_NUMBER: {
        c.w = dp(460); c.pad = dp(20); c.gap = dp(12);
        TextStyle vs = st_of(16, FW_SEMIBOLD, 0.5f), hs = st_of(11, FW_REGULAR, 0.5f);
        float row = text_line_height(&vs) + dp(24);
        c.h = c.pad + text_line_height(&tt) + c.gap + row + c.gap
            + para(tr(number_hint()), &hs, 0, c.w - 2 * c.pad, 0, 0, 0, 0) + c.gap + bh + c.pad;
        break;
    }
    case DK_INFO: {
        c.w = dp(560); c.pad = dp(22); c.gap = dp(14);
        TextStyle bs = st_of(13, FW_REGULAR, 0.5f);
        float head = text_line_height(&tt) > dp(20) ? text_line_height(&tt) : dp(20);
        c.h = c.pad + head + c.gap + para(d->text, &bs, 19, c.w - 2 * c.pad, 0, 0, 0, 0) + c.gap + bh + c.pad;
        break;
    }
    case DK_ASK: case DK_CONFIRM: {
        c.w = dp(520); c.pad = dp(28); c.gap = dp(10);
        float iw = c.w - 2 * c.pad;
        float body = d->text[0] ? dialog_para(d->text, DLG_TS_BODY, iw, 0, 0, 0, 0) + c.gap : 0;
        c.h = c.pad + dialog_para(d->title, DLG_TS_TITLE, iw, 0, 0, 0, 0) + c.gap + body + dp(12) + bh + c.pad;
        break;
    }
    }
    float avail = SCREEN_H;
    if ((d->kind == DK_TEXT && d->kb) || (d->kind == DK_NUMBER && d->kb)) avail = SCREEN_H - osk_height(&d->osk);
    if (c.h > SCREEN_H) c.h = SCREEN_H;
    c.x = (SCREEN_W - c.w) / 2;
    c.y = (avail - c.h) / 2;
    if (c.y < 0) c.y = 0;
    return c;
}

/* ---- keys ---- */

static int arrow(const KeyEv *k) { return k->act == KA_DOWN || k->act == KA_REPEAT; }

static int key_choice(Screen *s, Dlg *d, const KeyEv *k)
{
    if (k->code == K_BACK) { if (k->act == KA_DOWN) finish(s, DLG_CANCEL, NULL); return 1; }
    if (k->code == K_OK || k->code == K_ENTER) {
        if (k->act == KA_CLICK && d->n > 0) finish(s, d->focus, NULL);
        return 1;
    }
    if (!arrow(k) || (k->code != K_UP && k->code != K_DOWN)) return 1;
    int nf = d->focus + (k->code == K_DOWN ? 1 : -1);
    if (nf < 0 || nf >= d->n) return 1;
    d->focus = nf;
    tell_focus(d);
    app_dirty();
    return 1;
}

/* buttons in a row: focus 1 and 2 (text, number) */
static int key_text(Screen *s, Dlg *d, const KeyEv *k)
{
    int ptr = keys_from_pointer(NULL, NULL);
    if (d->focus == 0 && osk_paste(&d->osk, k) == OSK_CHANGED) { app_dirty(); return 1; }
    if (d->kb) {
        if (osk_click_beside(&d->osk, k)) { d->kb = 0; app_dirty(); return 1; }
        if (k->code == K_BACK) { if (k->act == KA_DOWN) { d->kb = 0; app_dirty(); } return 1; }   /* Back hides the IME */
        int r = osk_key(&d->osk, k);
        if (r == OSK_SUBMIT) d->kb = 0;                   /* ImeAction.Done: hides the keyboard, the field keeps focus */
        if (r != OSK_NONE) app_dirty();
        return 1;
    }
    if (k->code == K_BACK) { if (k->act == KA_DOWN) finish(s, DLG_CANCEL, NULL); return 1; }
    if (d->focus == 0) {
        if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
            if (!pc_keys()) { d->kb = 1; app_dirty(); }
            else if (!ptr) finish(s, 1, d->osk.text);     /* Enter saves; a click only takes the focus */
            return 1;
        }
        if (k->code == K_DOWN && arrow(k)) { d->focus = 1; app_dirty(); return 1; }
        if (ptr && k->code != K_DEL) return 1;            /* the pointer's arrows do not move the caret */
        if ((k->code == K_LEFT || k->code == K_RIGHT || k->code == K_DEL) && arrow(k)) {
            Osk *o = &d->osk;
            if (k->code == K_DEL) { KeyEv e = *k; if (osk_key(o, &e) != OSK_NONE) app_dirty(); return 1; }
            int c = o->cursor, n = (int)strlen(o->text);
            if (k->code == K_LEFT && c > 0) { c--; while (c > 0 && ((unsigned char)o->text[c] & 0xC0) == 0x80) c--; }
            if (k->code == K_RIGHT && c < n) { c++; while (c < n && ((unsigned char)o->text[c] & 0xC0) == 0x80) c++; }
            if (c != o->cursor) { o->cursor = c; app_dirty(); }
            return 1;
        }
        return 1;
    }
    if (k->code == K_UP && arrow(k)) { d->focus = 0; app_dirty(); return 1; }
    if (k->code == K_LEFT && arrow(k) && d->focus == 2) { d->focus = 1; app_dirty(); return 1; }
    if (k->code == K_RIGHT && arrow(k) && d->focus == 1) { d->focus = 2; app_dirty(); return 1; }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        if (d->focus == 1) finish(s, 1, d->osk.text);    /* Save stores the text as is (no trimming) */
        else finish(s, DLG_CANCEL, NULL);
    }
    return 1;
}

static void number_stop_typing(Dlg *d)
{
    snprintf(d->num, sizeof d->num, "%d", number_input_parse(d->osk.text, d->min, d->max, d->standard));
    d->typing = 0;
    d->kb = 0;
}

/* typing mode, from the shown number or (PC: a typed or pasted digit) from nothing */
static void number_start_typing(Dlg *d, const char *from)
{
    osk_init(&d->osk, OSK_NUMBERS, from, digits_of(d->max));
    d->typing = 1;
    d->kb = !pc_keys();
    app_dirty();
}

static void number_save(Screen *s, Dlg *d)
{
    finish(s, number_input_parse(d->typing ? d->osk.text : d->num, d->min, d->max, d->standard), NULL);
}

static int key_number(Screen *s, Dlg *d, const KeyEv *k)
{
    if (d->typing && d->kb) {
        if (osk_click_beside(&d->osk, k)) { d->kb = 0; app_dirty(); return 1; }
        if (k->code == K_BACK) { if (k->act == KA_DOWN) { d->kb = 0; app_dirty(); } return 1; }
        int r = osk_key(&d->osk, k);
        if (r == OSK_SUBMIT) number_stop_typing(d);      /* onDone: parse, clamp, leave typing */
        if (r != OSK_NONE) app_dirty();
        return 1;
    }
    if (k->code == K_BACK) { if (k->act == KA_DOWN) finish(s, DLG_CANCEL, NULL); return 1; }
    if (d->focus == 0) {
        float px = 0;
        int ptr = keys_from_pointer(&px, NULL), dir = 0;
        Osk clip;
        osk_init(&clip, OSK_NUMBERS, "", digits_of(d->max));
        if (pc_keys() && osk_paste(&clip, k) == OSK_CHANGED) {
            number_start_typing(d, clip.text);
        } else if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
            if (ptr && px < d->box_x0) dir = -1;          /* a click on the arrows of the stepper */
            else if (ptr && px >= d->box_x1) dir = 1;
            else if (pc_keys()) { if (!ptr) { number_save(s, d); return 1; } }
            else if (d->typing) { d->kb = 1; app_dirty(); }       /* typing with the keyboard hidden: shows it */
            else number_start_typing(d, d->num);          /* OK on key-up */
        } else if ((k->code == K_LEFT || k->code == K_RIGHT) && arrow(k)) {
            if (!ptr) dir = k->code == K_RIGHT ? 1 : -1;  /* the pointer's arrows do not step */
        } else if (k->code == K_DOWN && arrow(k)) {
            d->focus = 1;                                 /* focusProperties { down = Save } */
            app_dirty();
        } else if (k->code == K_DEL && arrow(k) && (d->typing || pc_keys())) {
            if (!d->typing) number_start_typing(d, d->num);
            if (osk_key(&d->osk, k) != OSK_NONE) app_dirty();
        }
        if (dir) {
            if (d->typing) number_stop_typing(d);
            snprintf(d->num, sizeof d->num, "%d",
                     number_input_step(d->num, dir, d->step, d->min, d->max, d->standard));
            app_dirty();
        }
        return 1;
    }
    if (k->code == K_UP && arrow(k)) { d->focus = 0; app_dirty(); return 1; }
    if (k->code == K_LEFT && arrow(k) && d->focus == 2) { d->focus = 1; app_dirty(); return 1; }
    if (k->code == K_RIGHT && arrow(k) && d->focus == 1) { d->focus = 2; app_dirty(); return 1; }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        if (d->focus == 1) number_save(s, d);
        else finish(s, DLG_CANCEL, NULL);
    }
    return 1;
}

static int key_buttons(Screen *s, Dlg *d, const KeyEv *k, int n)
{
    if (k->code == K_BACK) { if (k->act == KA_DOWN) finish(s, DLG_CANCEL, NULL); return 1; }
    if (k->code == K_LEFT && arrow(k) && d->focus > 0) { d->focus--; app_dirty(); return 1; }
    if (k->code == K_RIGHT && arrow(k) && d->focus < n - 1) { d->focus++; app_dirty(); return 1; }
    if ((k->code == K_OK || k->code == K_ENTER) && k->act == KA_CLICK) {
        int yes = d->kind == DK_INFO ? 1 : d->focus == 0;
        finish(s, yes ? 1 : DLG_CANCEL, NULL);
    }
    return 1;
}

static int dlg_key(Screen *s, const KeyEv *k)
{
    Dlg *d = s->st;
    switch (d->kind) {
    case DK_CHOICE: return key_choice(s, d, k);
    case DK_TEXT: return key_text(s, d, k);
    case DK_NUMBER: return key_number(s, d, k);
    case DK_INFO: return key_buttons(s, d, k, 1);
    default: return key_buttons(s, d, k, 2);
    }
}

static void dlg_text(Screen *s, const char *utf8)
{
    Dlg *d = s->st;
    if (d->kind == DK_TEXT && d->focus == 0) { if (osk_text(&d->osk, utf8) != OSK_NONE) app_dirty(); }
    else if (d->kind == DK_NUMBER && d->focus == 0) {
        /* PC: a digit replaces the shown number, like typing over a selected one */
        if (!d->typing && pc_keys() && strpbrk(utf8, "0123456789")) number_start_typing(d, "");
        if (d->typing && osk_text(&d->osk, utf8) != OSK_NONE) app_dirty();
    }
}

/* ---- drawing ---- */

/* single-line field text with the caret; scrolls left to keep the caret in the box */
static void field_text(const Osk *o, int masked, const TextStyle *st, float x, float y, float w, int caret, Argb c)
{
    static char shown[OSK_TEXT_MAX * 3 + 4];
    int cursor = o->cursor;
    if (masked) {                                         /* PasswordVisualTransformation: U+2022 per character */
        size_t n = 0, pc = 0;
        for (int i = 0; o->text[i] && n + 4 < sizeof shown; i++) {
            if (((unsigned char)o->text[i] & 0xC0) == 0x80) continue;
            if (i < cursor) pc += 3;
            memcpy(shown + n, "\xE2\x80\xA2", 3); n += 3;
        }
        shown[n] = 0;
        cursor = (int)pc;
    } else snprintf(shown, sizeof shown, "%s", o->text);
    float cx = text_caret_x(shown, cursor, st), lh = text_line_height(st);
    float off = cx > w - dp(1) ? cx - (w - dp(1)) : 0;
    gfx_push_clip(rectf(x, y - dp(2), w, lh + dp(4)));
    if (shown[0]) text_draw(shown, st, NULL, x - off, y, c);
    if (caret) gfx_fill(rectf(x - off + cx, y, dp(1), lh), T.c.text);   /* cursorBrush = Text */
    gfx_pop_clip();
}

/* an input box (text field, number value): dark glass; focused a lighter glass with a 3 dp accent bar at the bottom,
 * no ring (buttons B) */
static void field_box(Rectf r, int hot)
{
    if (!hot) { w_glass(r, rad(RAD_S), 0); return; }
    gfx_rrect(r, rad(RAD_S), argb_fade(T.c.ink, 0.16f));
    gfx_rrect_stroke(r, rad(RAD_S), dp(1.5f), w_glass_edge(0));
    float bw = r.w - 2 * rad(RAD_S);
    gfx_rrect(rectf(r.x + rad(RAD_S), r.y + r.h - dp(3), bw > 0 ? bw : r.w, dp(3)), dp(1.5f), T.c.accent);
}

static void draw_choice(Screen *s, Dlg *d)
{
    PickList p = choice_list(s);
    picklist_draw(&p, &d->pick, d->side ? dp(16) : (SCREEN_W - p.w) / 2, (SCREEN_H - picklist_h(&p)) / 2);
}

static void draw_text_dialog(Screen *s, Dlg *d, Card c)
{
    TextStyle tt = st_of(16, FW_BOLD, 0.5f), fs = st_of(14, FW_REGULAR, 0);
    dialog_card(rectf(c.x, c.y, c.w, c.h));
    float y = c.y + c.pad, iw = c.w - 2 * c.pad;
    text_draw(d->title, &tt, NULL, c.x + c.pad, y, T.c.text);
    y += text_line_height(&tt) + c.gap;
    float bh = text_line_height(&fs) + dp(24);
    field_box(rectf(c.x + c.pad, y, iw, bh), d->focus == 0);
    if (!d->kb) focus_hit_rect(fid(s->st, 3, 0), rectf(c.x + c.pad, y, iw, bh), d->focus == 0);   /* else the keys */
    field_text(&d->osk, d->masked, &fs, c.x + c.pad + dp(12), y + dp(12), iw - dp(24), d->focus == 0, T.c.text);
    y += bh + c.gap;
    float x = c.x + c.pad;
    x += save_button(fid(s->st, 2, 1), x, y, d->focus == 1) + dp(8);
    ButtonSpec cancel = dlg_button(tr(S_dialog_cancel), 0);
    w_button(fid(s->st, 2, 2), &cancel, x, y, d->focus == 2, 0);
    if (d->kb) osk_draw(&d->osk, (SCREEN_W - 840) / 2, SCREEN_H - osk_height(&d->osk), 1);
}

static void draw_number(Screen *s, Dlg *d, Card c)
{
    TextStyle tt = st_of(16, FW_BOLD, 0.5f), vs = st_of(16, FW_SEMIBOLD, 0.5f), as = st_of(18, FW_REGULAR, 0.5f);
    TextStyle rs = st_of(12, FW_REGULAR, 0.5f), hs = st_of(11, FW_REGULAR, 0.5f);
    dialog_card(rectf(c.x, c.y, c.w, c.h));
    float y = c.y + c.pad, x = c.x + c.pad;
    text_draw(d->title, &tt, NULL, x, y, T.c.text);
    y += text_line_height(&tt) + c.gap;
    float row = text_line_height(&vs) + dp(24), cy = y + row / 2;
    const char *left = "\xE2\x97\x80", *right = "\xE2\x96\xB6";
    float step_x = x;
    text_draw(left, &as, NULL, x, cy - text_line_height(&as) / 2, T.c.textMedium);
    x += ceilf(text_measure(left, &as, NULL).w) + dp(14);
    int hot = d->focus == 0 || d->typing;
    d->box_x0 = x;
    d->box_x1 = x + dp(110);
    field_box(rectf(x, y, dp(110), row), hot);
    if (d->typing) field_text(&d->osk, 0, &vs, x + dp(12), y + dp(12), dp(110) - dp(24), d->focus == 0, T.c.text);
    else {
        char shown[64];
        if (d->fmt && d->fmt[0]) snprintf(shown, sizeof shown, d->fmt, to_int_or(d->num, d->standard));
        else snprintf(shown, sizeof shown, "%s", d->num);
        TextBox b = { dp(110) - dp(24), 1, TXT_LEFT };
        text_draw(shown, &vs, &b, x + dp(12), y + dp(12), T.c.text);
    }
    x += dp(110) + dp(14);
    text_draw(right, &as, NULL, x, cy - text_line_height(&as) / 2, T.c.textMedium);
    x += ceilf(text_measure(right, &as, NULL).w) + dp(14);
    /* "◀ number ▶" is one element of the focus; the side of the box a click hit steps (key_number) */
    if (!d->kb) focus_hit_rect(fid(s->st, 3, 0), rectf(step_x - dp(8), y, x - dp(6) - (step_x - dp(8)), row), d->focus == 0);
    char range[48];
    snprintf(range, sizeof range, "%d \xE2\x80\x93 %d", d->min, d->max);
    text_draw(range, &rs, NULL, x, cy - text_line_height(&rs) / 2, T.c.textMuted);
    y += row + c.gap;
    char hint[400];
    TRF(hint, sizeof hint, number_hint(), TA_D(d->step));
    y += para(hint, &hs, 0, c.w - 2 * c.pad, c.x + c.pad, y, T.c.textMuted, 1) + c.gap;
    x = c.x + c.pad;
    x += save_button(fid(s->st, 2, 1), x, y, d->focus == 1) + dp(8);
    ButtonSpec cancel = dlg_button(tr(S_dialog_cancel), 0);
    w_button(fid(s->st, 2, 2), &cancel, x, y, d->focus == 2, 0);
    if (d->typing && d->kb) osk_draw(&d->osk, (SCREEN_W - 840) / 2, SCREEN_H - osk_height(&d->osk), 1);
}

static void draw_info(Screen *s, Dlg *d, Card c)
{
    TextStyle tt = st_of(16, FW_BOLD, 0.5f), bs = st_of(13, FW_REGULAR, 0.5f);
    dialog_card(rectf(c.x, c.y, c.w, c.h));
    float x = c.x + c.pad, y = c.y + c.pad;
    float lh = text_line_height(&tt), head = lh > dp(20) ? lh : dp(20);
    icon_draw(IC_ic_baseline_info_24px, x, y + (head - dp(20)) / 2, dp(20), T.c.accentLight);
    text_draw(d->title, &tt, NULL, x + dp(20) + dp(8), y + (head - lh) / 2, T.c.text);
    y += head + c.gap;
    y += para(d->text, &bs, 19, c.w - 2 * c.pad, x, y, T.c.textMedium, 1) + c.gap;
    ButtonSpec ok = dlg_button(tr(S_webos_dialog_ok), 1);
    w_button(fid(s->st, 2, 0), &ok, x, y, 1, 0);
}

static void draw_confirm(Screen *s, Dlg *d, Card c)
{
    /* Color.Black.copy(alpha = 0.7f); the ask lies on dlg_def's platform dim (0.6), and 0.25 more makes the same 0.7 */
    gfx_scrim(d->kind == DK_ASK ? 0x40000000u : 0xB3000000u);
    dialog_card(rectf(c.x, c.y, c.w, c.h));
    float x = c.x + c.pad, y = c.y + c.pad, w = c.w - 2 * c.pad;
    y += dialog_para(d->title, DLG_TS_TITLE, w, x, y, T.c.text, 1) + c.gap;
    if (d->text[0]) y += dialog_para(d->text, DLG_TS_BODY, w, x, y, T.c.textMedium, 1) + c.gap;
    y += dp(12);
    ButtonSpec yes, cancel;
    memset(&yes, 0, sizeof yes);
    yes.label = d->yes; yes.icon = IC_NONE; yes.kind = d->destructive ? BTN_DANGER : BTN_PLAIN; yes.bold = 1;
    cancel = yes;
    cancel.label = d->no ? d->no : tr(S_dialog_cancel);
    cancel.kind = BTN_PLAIN;
    cancel.bold = 0;
    x += w_button(fid(s->st, 2, 0), &yes, x, y, d->focus == 0, 0) + dp(10);
    w_button(fid(s->st, 2, 1), &cancel, x, y, d->focus == 1, 0);
}

static void dlg_draw(Screen *s)
{
    Dlg *d = s->st;
    Card c = card_of(d);
    if (s == nav_top()) focus_cover_drawn();             /* from here on the focus is ours again */
    gfx_tag("dialog");
    switch (d->kind) {
    case DK_CHOICE: draw_choice(s, d); break;
    case DK_TEXT: draw_text_dialog(s, d, c); break;
    case DK_NUMBER: draw_number(s, d, c); break;
    case DK_INFO: draw_info(s, d, c); break;
    case DK_ASK: case DK_CONFIRM: draw_confirm(s, d, c); break;
    }
    gfx_tag(NULL);
}

/* keys_text_focus (PC): Backspace, Space and M are text only while a text or number field has the focus; in a
 * confirm, info or choice dialog Backspace is Back */
static int dlg_text_probe(void)
{
    Screen *t = nav_top();
    if (!t || !t->def || t->def->key != dlg_key) return 1;
    const Dlg *d = t->st;
    return (d->kind == DK_TEXT || d->kind == DK_NUMBER) && d->focus == 0;
}

static void dlg_open(Screen *s, const void *arg)
{
    keys_text_modal_probe(dlg_text_probe);
    dlg_enter(s, arg);
}

static const ScreenDef dlg_def = {
    "dialog", sizeof(Dlg), SCR_OVERLAY | SCR_MODAL | SCR_SCRIM | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    dlg_open, dlg_leave, NULL, NULL, dlg_key, dlg_text, NULL, dlg_draw, NULL, NULL
};
static const ScreenDef dlg_side_def = {
    "dialog_side", sizeof(Dlg), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    dlg_open, dlg_leave, NULL, NULL, dlg_key, dlg_text, NULL, dlg_draw, NULL, NULL
};
static const ScreenDef dlg_confirm_def = {
    "dialog_confirm", sizeof(Dlg), SCR_OVERLAY | SCR_MODAL | SCR_OK_ON_DOWN, TRANS_SLIDE_UP, TRANS_NONE,
    dlg_open, dlg_leave, NULL, NULL, dlg_key, dlg_text, NULL, dlg_draw, NULL, NULL
};
