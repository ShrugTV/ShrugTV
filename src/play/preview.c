/* See preview.h. The player side (start, take-over by the player screen) is playstart.c's ps_preview. */
#include "preview.h"

#include "anim.h"
#include "app.h"
#include "events.h"
#include "media.h"
#include "playstart.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "reg.h"
#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#include <stdio.h>
#include <string.h>

#define DWELL_MS 800
#define FADE_LIVE_MS 600
#define FADE_CLIP_MS 400
#define UNWATCHED_MS (10 * 60 * 1000)   /* no key for this long: the still picture again, so the TV's screen saver can come */

static struct {
    unsigned owner;
    Item item;
    int has, loop;
    Rectf window;
    Uint32 due;                 /* the start, 0 = not waiting */
    int running;                /* ps_preview started it and still owns it */
    int failed, ended;
    Tween fade;
} pv;
static Uint32 key_at;

static void wake(void *ud) { (void)ud; }

static void arm(void)
{
    pv.due = app_now() + DWELL_MS;
    if (!pv.due) pv.due = 1;
    app_timer(DWELL_MS + 5, wake, NULL);
}

static void halt(void)
{
    if (pv.running) ps_preview_stop();   /* does nothing when the player took the stream over */
    pv.running = 0;
    pv.due = 0;
    tween_set(&pv.fade, 0);
}

static int same(const Item *a, const Item *b)
{
    return a->kind == b->kind && (a->kind == IT_CLIP ? !strcmp(a->id, b->id) : !strcmp(a->login, b->login));
}

void preview_want(unsigned owner, const Item *it, Rectf window, int loop)
{
    if (it && !(it->kind == IT_CLIP ? pref_bool(PREF_pref_clips_live_preview)
                                    : it->live && pref_bool(PREF_pref_show_stream_preview))) it = NULL;
    if (!it) {
        if (pv.owner != owner || !pv.has) return;
        /* ended in preview_tick: an OK that opens the player comes in the same pass and takes the stream over */
        pv.has = 0;
        pv.due = 0;
        return;
    }
    pv.loop = loop;
    if (pv.has && pv.owner == owner && same(&pv.item, it)) {
        if (memcmp(&window, &pv.window, sizeof window)) {
            pv.window = window;
            if (pv.running) media_set_window(window);
        }
        return;
    }
    halt();
    pv.owner = owner;
    pv.item = *it;
    pv.has = 1;
    pv.window = window;
    pv.failed = pv.ended = 0;
    arm();
}

float preview_shown(unsigned owner)
{
    if (!pv.has || pv.owner != owner || !pv.running) return 0;
    return tween_value(&pv.fade);
}

int preview_coming(unsigned owner) { return pv.has && pv.owner == owner && (pv.due || pv.running); }

int preview_ended(unsigned owner)
{
    if (pv.owner != owner || !pv.ended) return 0;
    pv.ended = 0;
    return 1;
}

void preview_user_key(void)
{
    key_at = app_now();
    if (pv.has && !pv.running && !pv.due && !pv.failed) arm();      /* it ended because nobody was there */
}

int preview_tick(Uint32 now)
{
    if (!pv.has) {
        if (!pv.running) return 0;
        halt();
        return 1;
    }
    if (pv.due && (Sint32)(now - pv.due) >= 0) {
        pv.due = 0;
        if (!app_foreground()) return 0;        /* on_fg arms it again */
        if (!key_at) key_at = now;
        pv.running = ps_preview(&pv.item);
        if (pv.running) media_set_window(pv.window);
        tween_set(&pv.fade, 0);
        return 0;
    }
    if (!pv.running) return 0;
    if (now - key_at > UNWATCHED_MS) {
        fprintf(stderr, "preview: nobody there, the still picture again\n");
        halt();
        return 1;
    }
    int redraw = 0;
    switch (ps_preview_state()) {
    case PREVIEW_NONE:                          /* the player has it, or the app left the screen */
        pv.running = 0;
        tween_set(&pv.fade, 0);
        redraw = 1;
        break;
    case PREVIEW_FAILED:
        pv.failed = 1;
        redraw = pv.fade.to > 0;                /* the picture was never away: nothing to draw */
        halt();
        break;
    case PREVIEW_PICTURE:
        if (pv.fade.to < 1) {
            tween_to(&pv.fade, 1, anim_enabled() ? (pv.item.kind == IT_CLIP ? FADE_CLIP_MS : FADE_LIVE_MS) : 1,
                     EASE_FAST_OUT_SLOW_IN);
            redraw = 1;
        }
        break;
    case PREVIEW_ENDED:
        if (pv.loop) ps_preview_again();
        else if (!pv.ended) { pv.ended = 1; redraw = 1; }
        break;
    default:
        break;
    }
    if (!tween_done(&pv.fade)) redraw = 1;
    return redraw;
}

static void on_fg(int ev, int on, void *data, void *ud)
{
    (void)ev; (void)data; (void)ud;
    if (on) preview_user_key();
}

REGISTER_INIT(preview_init, INIT_SERVICES + 70);
int preview_init(void)
{
    memset(&pv, 0, sizeof pv);
    app_listen(EV_FOREGROUND, on_fg, NULL);
    return 0;
}
