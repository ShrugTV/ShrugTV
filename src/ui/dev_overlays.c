/*
 * Overlay gallery of P12 (PC build only; testdrive "gallery overlays <page>"). A host screen (page background) opens
 * the overlay of the page, so the dialogs sit over a screen exactly as they do in the app:
 *    0  ref 77: the app-language choice dialog (centred, dim), "Deutsch" stored and focused
 *    1  the SideDialog variant (no dim, 16 dp from the left) of the skin list
 *    2  text dialog with the keyboard open          3  number dialog (pref_chat_reply_chars 78, 20..300 step 5)
 *    4  guide dialog                                 5  reset-page confirmation (Cancel focused)
 *    6  sign-out confirmation (Cancel focused)       7  ref 19: the keyboard (search layout, "q" focused)
 *    8  keyboard layouts symbols, numbers, hex       9  menus: quality panel, More panel, clips ChoiceMenu popup
 *   10 + layout * 7 + position (10..37): a toast of layout HINT/MINIMAL/DETAILED/SYSTEM at position 0..6
 *   40 + animation (40..44): a MINIMAL toast with ToastSpec.animation 0..4 (Android ignores it: all fade alike)
 * Testdrive words: overlay_result (the last dialog result the host saw), osk_is (the gallery keyboard's text and
 * focused key), dialog_check (callback rules), toast_demo / toast_state (queue policy), menu_is.
 */
#include "app.h"
#include "dialog.h"
#include "gfx.h"
#include "icons_ids.h"
#include "keys.h"
#include "log.h"
#include "menu.h"
#include "osk.h"
#include "reg.h"
#include "scr.h"
#include "strings_ids.h"
#include "testdrive.h"
#include "text.h"
#include "theme.h"
#include "toast.h"
#include "tr.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* dialog.c / osk.c / toast.c extras (v1 append requested in cr_P12.md 1; PC-only debug helpers) */
typedef void (*DialogFocus)(int index, void *ud);
void dialog_ask(const char *title, const char *text, const char *yes, DialogDone done, void *ud);
void dialog_choice_live(const char *title, const char *const *labels, int n, int selected, int side,
                        DialogFocus focus, DialogDone done, void *ud);
void dialog_number_ex(const char *title, int value, int min, int max, int step, int standard, const char *fmt,
                      DialogDone done, void *ud);
const char *osk_focused_name(const Osk *o);
int toast_debug_rect(Rectf *out);
int toast_debug_queued(void);

typedef struct {
    int page;
    Osk osk[3];
    Menu menu[3];
    int menu_focus;
} OGallery;

static int last_result = -99, results, live_calls, last_live = -1;
static char last_text[OSK_TEXT_MAX];
static OGallery *shown;          /* the open gallery (testdrive words read it) */

static void on_done(int choice, const char *text, void *ud)
{
    (void)ud;
    last_result = choice;
    results++;
    snprintf(last_text, sizeof last_text, "%s", text ? text : "");
    LOGI("overlays", "dialog result %d \"%s\"", choice, last_text);
}

static void on_live(int index, void *ud)
{
    (void)ud;
    live_calls++;
    last_live = index;
}

static const char *labels[64];

static void open_page(void *p_)
{
    int page = (int)(intptr_t)p_;
    switch (page) {
    case 0: {
        int n = tr_arr_len(A_app_language_names);
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) labels[i] = tr_arr(A_app_language_names, i);
        dialog_choice(tr(S_pref_title_app_language), labels, n, 2, 0, on_done, NULL);
        break;
    }
    case 1: {
        int n = theme_skin_count();
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) labels[i] = theme_skin(i)->name;
        dialog_choice_live(tr(S_pref_title_app_language), labels, n, 0, 1, on_live, on_done, NULL);
        break;
    }
    case 2: dialog_text(tr(S_settings_save), "ShrugTV", OSK_LETTERS, 64, on_done, NULL); break;
    case 3: dialog_number_ex(tr(S_settings_save), 78, 20, 300, 5, 78, NULL, on_done, NULL); break;
    case 4: dialog_info(tr(S_settings_guide), tr(S_settings_companion_tip), on_done, NULL); break;
    case 5: dialog_ask(tr(S_settings_reset_page_ask), tr(S_settings_reset_page_text), tr(S_settings_reset_do), on_done,
                       NULL); break;
    case 6: dialog_confirm(tr(S_dialog_logout_question), tr(S_dialog_logout_text), tr(S_dialog_logout_confirm), NULL, 1,
                           on_done, NULL); break;
    default: break;
    }
}

static void show_toast(int page)
{
    ToastSpec t;
    memset(&t, 0, sizeof t);
    t.duration_ms = 3000;
    t.font_sp = 20;
    t.name = "TestMessage";
    if (page >= 40) { t.layout = TOAST_MINIMAL; t.position = 1; t.animation = page - 40; toast_show(&t); return; }
    int l = (page - 10) / 7, pos = (page - 10) % 7;
    t.layout = (ToastLayout)l;
    t.position = pos;
    t.text = tr(S_settings_save);
    t.title = tr(S_test_detailed_title);
    if (l == TOAST_HINT) toast_hint(tr(S_settings_reset_page_ask), 3000);
    else if (l == TOAST_SYSTEM) toast_system(tr(S_settings_reset_page_ask));
    else toast_show(&t);
}

static void og_enter(Screen *s, const void *arg)
{
    OGallery *st = s->st;
    st->page = arg ? *(const int *)arg : 0;
    shown = st;
    toast_clear();
    osk_init(&st->osk[0], st->page == 7 ? OSK_SEARCH : OSK_LETTERS, "", 0);
    osk_init(&st->osk[1], OSK_NUMBERS, "78", 3);
    osk_init(&st->osk[2], OSK_HEX, "#9147FF", 9);
    st->osk[0].symbols = st->page == 8;
    /* the quality names come from the stream's master playlist (data, not UI text); "(source)" is translated */
    static char src[64];
    snprintf(src, sizeof src, "1080p60 (%s)", tr(S_player_quality_source));
    static const char *q[] = { "Auto", NULL, "720p60", "480p", "360p" };
    q[1] = src;
    menu_init(&st->menu[0], tr(S_player_panel_quality), 1);
    st->menu[0].glass = 1;
    for (int i = 0; i < 5; i++) menu_add(&st->menu[0], q[i], IC_NONE);
    menu_add(&st->menu[0], tr(S_player_quality_audio_only), IC_NONE);
    menu_init(&st->menu[1], tr(S_player_more), -1);
    st->menu[1].glass = 1;
    menu_add(&st->menu[1], tr(S_settings_save), IC_ic_baseline_chat_24px);
    menu_add(&st->menu[1], tr(S_dialog_cancel), IC_ic_remote);
    menu_add(&st->menu[1], tr(S_settings_guide), IC_vod_chapters);
    menu_init(&st->menu[2], NULL, 1);
    menu_add(&st->menu[2], tr(S_settings_save), IC_NONE);
    menu_add(&st->menu[2], tr(S_dialog_cancel), IC_NONE);
    menu_add(&st->menu[2], tr(S_settings_reset_do), IC_NONE);
    if (st->page <= 6) app_post(open_page, (void *)(intptr_t)st->page);
    if (st->page >= 10 && st->page <= 44) show_toast(st->page);
}

static void og_leave(Screen *s)
{
    if (shown == s->st) shown = NULL;
}

static int og_key(Screen *s, const KeyEv *k)
{
    OGallery *st = s->st;
    if (k->code == K_BACK && k->act == KA_DOWN && st->page != 9) { nav_pop(); return 1; }
    if (st->page == 7 || st->page == 8) {
        if (osk_key(&st->osk[0], k) != OSK_NONE) app_dirty();
        return 1;
    }
    if (st->page == 9) {
        int r = menu_key(&st->menu[st->menu_focus], k);
        if (r == MENU_BACK) nav_pop();
        else if (r == MENU_PICKED) last_result = st->menu[st->menu_focus].selected;
        if (r == MENU_NONE && (k->act == KA_DOWN || k->act == KA_REPEAT)) {
            if (k->code == K_RIGHT && st->menu_focus < 2) st->menu_focus++;
            if (k->code == K_LEFT && st->menu_focus > 0) st->menu_focus--;
        }
        app_dirty();
        return 1;
    }
    if (st->page <= 6 && k->code == K_OK && k->act == KA_CLICK) open_page((void *)(intptr_t)st->page);   /* again */
    return 1;
}

static void og_text(Screen *s, const char *utf8)
{
    OGallery *st = s->st;
    if ((st->page == 7 || st->page == 8) && osk_text(&st->osk[0], utf8) != OSK_NONE) app_dirty();
}

static void search_field(const Osk *o)
{
    /* the search page's field as P23 draws it (search.c draw_field): context for ref 19. The keyboard is open, so the
     * field has the focus: buttons B, a lighter ground and a stronger glass edge, no ring */
    TextStyle ts = text_style(13, FW_REGULAR);
    float lh = text_line_height(&ts), h = dp(10) * 2 + (lh > dp(16) ? lh : dp(16)), x = 160, y = 80;
    Rectf r = rectf(x, y, 0.6f * 1664.0f, h);
    float radius = rad(24) < h / 2 ? rad(24) : h / 2;
    gfx_rrect(r, radius, argb_fade(T.c.ink, 0.12f));
    gfx_rrect_stroke(r, radius, dp(1.5f), argb_fade(T.c.ink, 0.5f));
    float ix = x + dp(16);
    icon_draw(IC_home_search, ix, y + (h - dp(16)) / 2, dp(16), T.c.textMuted);
    float tx = ix + dp(16) + dp(10), ty = y + (h - lh) / 2;
    text_draw(o->text[0] ? o->text : tr(S_search_hint), &ts, NULL, tx, ty, o->text[0] ? T.c.text : T.c.textMuted);
}

static void og_draw(Screen *s)
{
    OGallery *st = s->st;
    gfx_page_background(rectf(0, 0, SCREEN_W, SCREEN_H));
    if (st->page == 7) {
        search_field(&st->osk[0]);
        osk_draw(&st->osk[0], 540, SCREEN_H - osk_height(&st->osk[0]), 1);
    } else if (st->page == 8) {
        osk_draw(&st->osk[0], 60, 60, 1);
        osk_draw(&st->osk[1], 1000, 60, 0);
        osk_draw(&st->osk[2], 1000, 500, 0);
    } else if (st->page == 9) {
        menu_draw(&st->menu[0], 100, 100, 0);
        menu_draw(&st->menu[1], 700, 100, 0);
        menu_draw(&st->menu[2], 1360, 100, 0);
    }
}

static int og_tick(Screen *s, Uint32 now)
{
    (void)s; (void)now;
    return 0;
}

const ScreenDef overlays_gallery_def = {
    "gallery_overlays", sizeof(OGallery), SCR_OPAQUE, TRANS_NONE, TRANS_NONE,
    og_enter, og_leave, NULL, NULL, og_key, og_text, og_tick, og_draw, NULL, NULL
};
REGISTER_SCREEN(overlays_gallery_def);

REGISTER_GALLERY("overlays", gallery_overlays);
void gallery_overlays(int page)
{
    nav_push(&overlays_gallery_def, &page);
}

/* ---- testdrive words ---- */

/* overlay_result <n> [text]: the last dialog result (and its text) the gallery host received */
REGISTER_TD("overlay_result", td_overlay_result);
int td_overlay_result(const char *args)
{
    char *av[4], buf[512];
    int n = td_args(args, av, 4, buf, sizeof buf);
    if (n < 1) return 1;
    int want = atoi(av[0]);
    if (last_result != want) { td_fail("overlay_result: %d, expected %d", last_result, want); return 1; }
    if (n > 1 && strcmp(last_text, av[1])) { td_fail("overlay_result text: \"%s\", expected \"%s\"", last_text, av[1]); return 1; }
    return 0;
}

/* osk_is "<text>" [<focused key>]: the gallery keyboard */
REGISTER_TD("osk_is", td_osk_is);
int td_osk_is(const char *args)
{
    char *av[4], buf[600];
    int n = td_args(args, av, 4, buf, sizeof buf);
    if (!shown || n < 1) { td_fail("osk_is: no overlays gallery open"); return 1; }
    if (strcmp(shown->osk[0].text, av[0])) { td_fail("osk_is: \"%s\", expected \"%s\"", shown->osk[0].text, av[0]); return 1; }
    if (n > 1 && strcmp(osk_focused_name(&shown->osk[0]), av[1])) {
        td_fail("osk_is key: \"%s\", expected \"%s\"", osk_focused_name(&shown->osk[0]), av[1]);
        return 1;
    }
    return 0;
}

/* menu_is <menu> <focus> <selected> */
REGISTER_TD("menu_is", td_menu_is);
int td_menu_is(const char *args)
{
    char *av[4], buf[128];
    if (!shown || td_args(args, av, 4, buf, sizeof buf) < 3) { td_fail("menu_is: usage menu_is <m> <focus> <sel>"); return 1; }
    Menu *m = &shown->menu[atoi(av[0]) % 3];
    if (m->focus != atoi(av[1]) || m->selected != atoi(av[2])) {
        td_fail("menu_is: focus %d selected %d, expected %s %s", m->focus, m->selected, av[1], av[2]);
        return 1;
    }
    return 0;
}

/* dialog_check: the callback rules of dialog.h without frames:
 *  1. OK on a confirmation closes it with DLG_CANCEL (the focus starts on Cancel);
 *  2. a callback is not called once the opener left (the opener closed below the open dialog);
 *  3. a dialog closed by a stack change reports DLG_CANCEL later, only while the opener lives;
 *  4. a live choice reports the first focus and each move; Back answers DLG_CANCEL. */
static int cb_calls, cb_last;
static void cb(int c, const char *t, void *ud) { (void)t; (void)ud; cb_calls++; cb_last = c; }

static void press(KeyCode c)
{
    KeyEv e;
    memset(&e, 0, sizeof e);
    e.code = c;
    e.src = KS_SCRIPT;
    e.t = e.down_t = app_now();
    e.act = KA_DOWN; nav_key(&e);
    if (c == K_OK || c == K_ENTER) { e.act = KA_UP; nav_key(&e); e.act = KA_CLICK; nav_key(&e); }
}

REGISTER_TD("dialog_check", td_dialog_check);
int td_dialog_check(const char *args)
{
    (void)args;
    int bad = 0, page = 99;
    /* 1 */
    nav_push(&overlays_gallery_def, &page);
    cb_calls = 0; cb_last = 0;
    dialog_confirm("Q", "T", "Yes", NULL, 0, cb, NULL);
    if (!dialog_open()) { LOGW("overlays", "check 1: no dialog open"); bad++; }
    press(K_OK);
    if (cb_calls != 1 || cb_last != DLG_CANCEL) { LOGW("overlays", "check 1: calls %d last %d", cb_calls, cb_last); bad++; }
    if (dialog_open()) { LOGW("overlays", "check 1: dialog still open"); bad++; }
    /* yes: Left then OK */
    cb_calls = 0;
    dialog_confirm("Q", "T", "Yes", NULL, 0, cb, NULL);
    press(K_LEFT);
    press(K_OK);
    if (cb_calls != 1 || cb_last != 1) { LOGW("overlays", "check 1b: calls %d last %d", cb_calls, cb_last); bad++; }
    /* 2: the opener closes while its dialog is open */
    Screen *host = nav_top();
    cb_calls = 0;
    dialog_ask("Q", "T", "Yes", cb, NULL);
    nav_close(host);
    press(K_OK);
    if (cb_calls != 0) { LOGW("overlays", "check 2: callback after the opener left (%d)", cb_calls); bad++; }
    /* 3: a stack change closes a dialog under a living opener: DLG_CANCEL arrives posted */
    nav_push(&overlays_gallery_def, &page);
    host = nav_top();
    cb_calls = 0;
    dialog_info("Q", "T", cb, NULL);
    nav_pop();                                      /* someone else closes the dialog */
    if (cb_calls != 0) { LOGW("overlays", "check 3: delivered synchronously"); bad++; }
    /* the posted answer runs in the next loop pass: dialog_check2 checks it */
    (void)host;
    /* 4: live choice */
    static const char *l[3] = { "a", "b", "c" };
    live_calls = 0;
    dialog_choice_live("L", l, 3, 1, 1, on_live, cb, NULL);
    if (live_calls != 1 || last_live != 1) { LOGW("overlays", "check 4: first focus %d/%d", live_calls, last_live); bad++; }
    press(K_DOWN);
    press(K_DOWN);                                  /* at the end: no move, no call */
    if (live_calls != 2 || last_live != 2) { LOGW("overlays", "check 4: moves %d/%d", live_calls, last_live); bad++; }
    press(K_BACK);
    if (cb_last != DLG_CANCEL || cb_calls != 1) { LOGW("overlays", "check 4: back %d/%d", cb_calls, cb_last); bad++; }
    cb_calls = 0;
    return bad;
}

/* dialog_check2: after a loop pass, the posted DLG_CANCEL of check 3 arrived once; closes the host */
REGISTER_TD("dialog_check2", td_dialog_check2);
int td_dialog_check2(const char *args)
{
    (void)args;
    int bad = 0;
    (void)bad;
    if (cb_calls != 1 || cb_last != DLG_CANCEL) { LOGW("overlays", "check 3: posted cancel %d/%d", cb_calls, cb_last); bad++; }
    if (nav_top() && nav_top()->def == &overlays_gallery_def) nav_pop();
    return bad;
}

/* toast_demo <case>: "queue3 <ms>" three MINIMAL toasts with that duration; "tagged" two with one tag; "empty" */
REGISTER_TD("toast_demo", td_toast_demo);
int td_toast_demo(const char *args)
{
    char *av[4], buf[128];
    int n = td_args(args, av, 4, buf, sizeof buf);
    if (n < 1) return 1;
    ToastSpec t;
    memset(&t, 0, sizeof t);
    t.layout = TOAST_MINIMAL;
    t.position = 1;
    t.font_sp = 20;
    toast_clear();
    if (!strcmp(av[0], "queue3")) {
        t.duration_ms = n > 1 ? atoi(av[1]) : 3000;
        static const char *names[3] = { "one", "two", "three" };
        for (int i = 0; i < 3; i++) { t.name = names[i]; toast_show(&t); }
    } else if (!strcmp(av[0], "tagged")) {
        t.duration_ms = 3000;
        t.tag = "c1"; t.name = "one"; toast_show(&t);
        t.tag = "c1"; t.name = "one again"; toast_show(&t);
    } else if (!strcmp(av[0], "empty")) {
        toast_hint("", 2000);
    } else return 1;
    return 0;
}

/* toast_state <shown 0/1> <queued n> */
REGISTER_TD("toast_state", td_toast_state);
int td_toast_state(const char *args)
{
    char *av[4], buf[64];
    if (td_args(args, av, 4, buf, sizeof buf) < 2) return 1;
    Rectf r;
    int sh = toast_debug_rect(&r), q = toast_debug_queued();
    if (sh != atoi(av[0]) || q != atoi(av[1])) {
        td_fail("toast_state: shown %d queued %d, expected %s %s", sh, q, av[0], av[1]);
        return 1;
    }
    return 0;
}
