/* Home at rest, see home_rest.h. Costs: one picture of 1280 x 720 (3.7 MB, about 145 KB from
 * Twitch) every 30 s, one second of frames for its cross-fade, else no frame; one timer. */
#include "home_rest.h"

#include "anim.h"
#include "clock.h"
#include "fmt.h"
#include "gfx.h"
#include "img.h"
#include "log.h"
#include "prefs.h"
#include "prefs_ids.h"
#include "scale.h"
#include "scr.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <string.h>

#define DARK_ALPHA 0.55f                  /* pl_mini.c MINI_DIM_ALPHA, MINI_DIM_FADE_MS */
#define DARK_FADE_MS 600
#define NONE_ALPHA 0.85f                  /* nobody live: no pictures, darker instead */
#define PICTURES_MS 60000                 /* dark until the first picture */
#define SHOW_MS 30000                     /* a picture stays */
#define FADE_MS 1000                      /* two pictures cross-fade */
#define COMES_MS 10000                    /* a picture not there by then is passed over */
#define PIC_W 1280
#define PIC_H 720
#define EDGE 80.0f                        /* the name's distance from the screen's edges */
#define TEXT_W 900.0f

#ifdef SHRUG_DESKTOP
Uint32 home_rest_ms;                      /* testdrive "home_rest_ms": instead of the minutes of the setting, 0 = off */
#endif

static Uint32 rest_after(void)
{
    Uint32 ms = HOME_RESTS ? (Uint32)pref_int(PREF_pref_player_rest_after) * 60000u : 0;
#ifdef SHRUG_DESKTOP
    if (ms && home_rest_ms) ms = home_rest_ms;
#endif
    return ms;
}

static void wake(void *ud) { ((HomeRest *)ud)->timer = 0; }     /* home's tick looks then */

static void again_in(HomeRest *r, Sint32 ms)
{
    if (!r->timer) r->timer = app_timer(ms > 0 ? (Uint32)ms : 1, wake, r);
}

static void again_now(HomeRest *r, Sint32 ms)       /* the next step moved: the old time is void */
{
    if (r->timer) app_timer_cancel(r->timer);
    r->timer = 0;
    again_in(r, ms);
}

void home_rest_from_here(HomeRest *r) { r->from = app_now(); }

void home_rest_end(HomeRest *r)
{
    if (r->timer) app_timer_cancel(r->timer);
    r->timer = 0;
    r->stage = HR_AWAKE;
    r->has_cur = r->has_prev = r->has_next = r->none = r->failed = r->ok = 0;
}

const Item *home_rest_item(const HomeRest *r) { return r->stage == HR_PICTURES && r->has_cur ? &r->cur : NULL; }

static Uint32 idle_ms(const HomeRest *r, Uint32 now)
{
    Uint32 key = keys_last_interaction(), from = (Sint32)(r->from - key) > 0 ? r->from : key;
    return (Sint32)(now - from) > 0 ? now - from : 0;
}

static void request(const Item *it, unsigned group, char *url, size_t n, ImgReq *rq)
{
    memset(rq, 0, sizeof *rq);
    rq->w = PIC_W;
    rq->h = PIC_H;
    rq->group = group;
    rq->visible = 1;
    rq->no_redirect = 1;                  /* not Twitch's grey "no preview" */
    item_pic_url(it->thumb, PIC_W, PIC_H, url, n);
}

static int find(const ItemList *l, const Item *it)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].login, it->login)) return i;
    return -1;
}

static float fade(Uint32 now, Uint32 at, Uint32 ms)
{
    Uint32 t = now - at;
    return !anim_enabled() || t >= ms ? 1 : ease(EASE_FAST_OUT_SLOW_IN, (float)t / ms);
}

/* the pictures: the next one is loaded behind the one on show and takes over when it is there */
static int pictures(HomeRest *r, Uint32 now, const ItemList *live, unsigned group)
{
    char url[400];
    ImgReq rq;
    Argb tone;
    int none = live->n <= 0;
    if (none != r->none) {
        r->none = none;
        r->at = now;
        if (none) r->has_cur = r->has_prev = r->has_next = 0;
        return 1;
    }
    if (none) { again_in(r, SHOW_MS); return 0; }          /* the rows load on; somebody may come back */
    if (r->has_next) {
        request(&r->next, group, url, sizeof url, &rq);
        if (img_tone(url, &rq, &tone)) {
            r->prev = r->cur;
            r->has_prev = r->has_cur;
            r->cur = r->next;
            r->has_cur = 1;
            r->has_next = 0;
            r->failed = 0;
            r->cur_at = now;
            r->place = (r->place + 1) & 3;
            LOGAD(LA_NAV, "home: at rest, picture of %s", r->cur.login);
            again_now(r, SHOW_MS);
            return 1;
        }
        if (now - r->next_at < COMES_MS) { again_in(r, (Sint32)(COMES_MS - (now - r->next_at))); return 0; }
        r->has_next = 0;
        r->failed++;
    }
    /* none of them came (no network): the page stays dark, one try per picture's time */
    Uint32 since = r->failed ? r->next_at : r->cur_at;
    Uint32 wait = r->failed ? (r->failed >= live->n ? SHOW_MS : 0) : r->has_cur ? SHOW_MS : 0;
    if (now - since < wait) { again_in(r, (Sint32)(wait - (now - since))); return 0; }
    int i = r->failed ? find(live, &r->next) : r->has_cur ? find(live, &r->cur) : -1;
    r->next = live->v[(i + 1) % live->n];
    r->has_next = 1;
    r->next_at = now;
    request(&r->next, group, url, sizeof url, &rq);
    img_preload(url, &rq);                                 /* EV_IMAGE of home's group brings the tick */
    again_now(r, COMES_MS);
    return 0;
}

int home_rest_tick(HomeRest *r, Uint32 now, int can, const ItemList *live, unsigned group)
{
    Uint32 after = rest_after(), idle = idle_ms(r, now);
    if (!can || !after || (idle < after && !r->ok)) {
        int was = r->stage;
        if (was) {
            LOGAI(LA_NAV, "home: awake");
            home_rest_end(r);
        }
        if (can && after) again_in(r, (Sint32)(after - idle));
        return was != HR_AWAKE;
    }
    if (r->stage == HR_AWAKE) {
        r->stage = HR_DARK;
        r->at = now;
        /* if the TV starts a screen saver of its own, "in the background" follows this line in the log */
        LOGAI(LA_NAV, "home: at rest, dark after %u s without a key", after / 1000u);
        again_now(r, PICTURES_MS);
        return 1;
    }
    if (r->stage == HR_DARK) {
        if (now - r->at < PICTURES_MS) { again_in(r, (Sint32)(PICTURES_MS - (now - r->at))); return 0; }
        r->stage = HR_PICTURES;
        r->at = now - DARK_FADE_MS;
        LOGAI(LA_NAV, "home: at rest, pictures of %d channel(s)", live->n);
    }
    return pictures(r, now, live, group);
}

int home_rest_key(HomeRest *r, const KeyEv *k)
{
    if (r->swallow == (int)k->code && r->swallow && k->act != KA_DOWN) {      /* the rest of the press that woke it */
        if (k->act == KA_CLICK || k->act == KA_LONG) r->swallow = 0;
        return HRK_USED;
    }
    if (k->act == KA_DOWN) r->swallow = r->ok = 0;
    if (r->stage != HR_PICTURES) return HRK_HOME;
    if (k->code == K_OK && r->has_cur) {
        if (k->act == KA_DOWN) { r->ok = 1; nav_ok_on_down(); }                /* no long press here: at once */
        if (k->act != KA_CLICK) return HRK_USED;
        r->ok = 0;
        return HRK_OPEN;
    }
    if (k->act == KA_DOWN) r->swallow = (int)k->code;
    return HRK_USED;
}

int home_rest_covers(const HomeRest *r, Uint32 now)
{
    return r->stage == HR_PICTURES && r->has_cur && (r->has_prev || fade(now, r->cur_at, FADE_MS) >= 1);
}

/* the channel in one of the four corners, so that nothing stands at one place for long */
static void name(const Item *it, int place, float a)
{
    if (a <= 0.004f) return;
    const int right = place & 1, low = place & 2;
    TextStyle ns = text_style(FS_HEADLINE, FW_EXTRABOLD), cs = text_style(FS_TEXT, FW_SEMIBOLD), hs = text_style(FS_NOTE, FW_MEDIUM);
    TextBox b = { TEXT_W, 1, right ? TXT_RIGHT : TXT_LEFT };
    char viewers[32], up[16], stats[160];
    fmt_int_nf(it->viewers, viewers, sizeof viewers);
    fmt_uptime_hm(it->started_ms, wall_ms(), up, sizeof up);
    TRF(stats, sizeof stats, S_home_hero_stats, TA_S(viewers), TA_S(up));
    float nh = text_line_height(&ns), ch = text_line_height(&cs), hh = text_line_height(&hs), gap = dp(4);
    float x = right ? SCREEN_W - EDGE - TEXT_W : EDGE;
    float y = low ? SCREEN_H - EDGE - nh - 2 * ch - hh - 3 * gap : EDGE;
    text_draw(it->name, &ns, &b, x, y, argb_fade(TV.c.text, a));
    y += nh + gap;
    text_draw(it->game, &cs, &b, x, y, argb_fade(TV.c.accentLight, a));
    y += ch;
    text_draw(stats, &cs, &b, x, y, argb_fade(TV.c.textMedium, a));
    y += ch + 2 * gap;
    /* "OK Watch": the key as the legend of the pages shows it */
    const char *ok = tr(S_webos_keyhint_ok), *watch = tr(S_webos_keyhint_watch);
    float kw = text_measure(ok, &hs, NULL).w + dp(10), ww = text_measure(watch, &hs, NULL).w;
    if (right) x += TEXT_W - kw - dp(5) - ww;
    gfx_rrect_stroke(rectf(x, y - 2, kw, hh + 4), rad(RAD_XS), 2, argb_fade(TV.c.textMuted, a));
    text_draw(ok, &hs, NULL, x + dp(5), y, argb_fade(TV.c.text, a));
    text_draw(watch, &hs, NULL, x + kw + dp(5), y, argb_fade(TV.c.textMedium, a));
}

void home_rest_draw(const HomeRest *r, Uint32 now, unsigned group)
{
    if (r->stage == HR_AWAKE) return;
    gfx_tag("home_rest");
    float t = 1, dark = DARK_ALPHA;
    if (r->stage == HR_PICTURES && r->has_cur) {
        char url[400];
        ImgReq rq;
        request(&r->cur, group, url, sizeof url, &rq);
        rq.crossfade_ms = anim_enabled() ? FADE_MS : 1;
        t = fade(now, r->cur_at, FADE_MS);
        /* the first one fades in over the dark page, the others over the one before (img.c) */
        img_draw(url, &rq, rectf(0, 0, SCREEN_W, SCREEN_H), 0xFF000000u, r->has_prev ? 1 : t);
    } else {
        float f = fade(now, r->at, DARK_FADE_MS);
        dark = r->none ? DARK_ALPHA + (NONE_ALPHA - DARK_ALPHA) * f : r->stage == HR_DARK ? DARK_ALPHA * f : DARK_ALPHA;
        if (f < 1) app_animating();
    }
    gfx_scrim(argb_fade(0xFF000000u, dark));
    if (r->stage == HR_PICTURES && r->has_cur) {
        if (r->has_prev) name(&r->prev, (r->place + 3) & 3, 1 - 2 * t);
        name(&r->cur, r->place, 2 * t - 1);
        if (t < 1) app_animating();
    }
    gfx_tag(NULL);
}
