/*
 * A stream's captions in the player (P26): the text of play/captions.h at the foot of the picture,
 * and the switch in the bar ("More" when the row is full), there only while the stream carries captions. An extension
 * like the others; the core knows nothing of it. A frame is drawn when the text changes (at most every PACE_MS), none
 * while the captions are off. A text nobody replaces goes after STALE_MS, as the standard's receivers do it.
 */
#include "player_int.h"

#include "app.h"
#include "captions.h"
#include "gfx.h"
#include "icons_ids.h"
#include "media.h"
#include "reg.h"
#include "scale.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"

#include <stdio.h>
#include <string.h>

#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#define PACE_MS 150
#define STALE_MS 16000
#define LINES 4

static struct {
    unsigned version;
    Uint32 at;                       /* when the shown text came */
    char text[512];
} cap;

static int cap_tick(Uint32 now)
{
    int st = media_state();
    if (!captions_on() || (st != MEDIA_PLAYING && st != MEDIA_PAUSED && st != MEDIA_LOADING)) {
        cap.version = captions_version();
        if (!cap.text[0]) return 0;
        cap.text[0] = 0;
        return 1;
    }
    if (cap.text[0] && st == MEDIA_PLAYING) {
        if (now - cap.at >= STALE_MS) { cap.text[0] = 0; return 1; }
        app_dirty_at(cap.at + STALE_MS);
    }
    if (cap.version == captions_version()) return 0;
    if (cap.text[0] && now - cap.at < PACE_MS) { app_dirty_at(cap.at + PACE_MS); return 0; }
    cap.version = captions_version();
    if (!strcmp(cap.text, captions_text())) return 0;
    snprintf(cap.text, sizeof cap.text, "%s", captions_text());
    cap.at = now ? now : 1;
    return 1;
}

/* While the bar shows, it calls this itself: its gradient would grey the text. */
void pl_captions_draw(void)
{
    if (!cap.text[0] || pl_multi_on() || pl.rest || (player_overlay_open() && !player_bar_open())) return;
    Rectf va = player_video_rect();
    char t[sizeof cap.text], *line[LINES];
    snprintf(t, sizeof t, "%s", cap.text);
    int n = 0;
    for (char *p = t; p; ) {                     /* the last LINES lines */
        char *e = strchr(p, '\n');
        if (e) *e++ = 0;
        if (n == LINES) { memmove(line, line + 1, sizeof line - sizeof *line); n--; }
        line[n++] = p;
        p = e;
    }
    TextStyle ts = text_style(FS_TITLE, FW_SEMIBOLD);
    float lh = text_line_height(&ts), w = 0, lw[LINES];
    TextBox tb = { va.w - 2 * SPACE(12), 1, TXT_LEFT };
    for (int i = 0; i < n; i++) {
        lw[i] = text_measure(line[i], &ts, &tb).w;
        if (lw[i] > w) w = lw[i];
    }
    float foot = va.y + va.h - SPACE(8);
    if (tween_value(&pl.bar_fade) > 0.001f) foot = SCREEN_H - SPACE(38);      /* over the timeline and the buttons */
    float h = lh * (float)n + 2 * SPACE(2), x = va.x + (va.w - w) / 2, y = foot - h;
    gfx_tag("pl_captions");
    gfx_rrect(rectf(x - SPACE(4), y, w + 2 * SPACE(4), h), rad(RAD_S), 0xB8000000);
    /* a line at a time: a new line renders only itself. Their left edges stand still while the last one grows */
    for (int i = 0; i < n; i++) text_draw(line[i], &ts, &tb, x, y + SPACE(2) + lh * (float)i, 0xFFFFFFFF);
    gfx_tag(NULL);
}

static void cap_draw(void) { if (tween_value(&pl.bar_fade) <= 0.001f) pl_captions_draw(); }

static void cap_event(int pev, const Item *it)
{
    (void)it;
    if (pev != PEV_OPENED && pev != PEV_ITEM_CHANGED && pev != PEV_CLOSED) return;
    captions_reset();
    cap.text[0] = 0;
}

static void toggle(void)
{
    captions_set(!captions_on());
    app_dirty();
}

static int cap_buttons(PlayerBarButton *out, int max, int *slot)
{
    *slot = 16;                                  /* after "Adjust chat", before "Reload emotes" */
    if (max < 1 || !captions_available() || pl_multi_on()) return 0;
    int on = captions_on();
    memset(out, 0, sizeof *out);
    out->icon = on ? IC_captions_on : IC_captions_off;
    out->label = on ? S_webos_captions_off : S_webos_captions_on;
    out->run = toggle;
    return 1;
}

static const PlayerExt cap_ext = {
    .name = "captions", .order = 5, .tick = cap_tick, .draw = cap_draw, .event = cap_event, .bar_buttons = cap_buttons
};

REGISTER_INIT(pl_captions_init, INIT_SERVICES + 61);
int pl_captions_init(void)
{
    player_register_ext(&cap_ext);
    return 0;
}

#ifdef SHRUG_DESKTOP
/* captions found|say <text with | between its lines>|clear: what the platform's player would report.
 * captions_is on|available <0|1>, captions_is shown <text part> ("" = nothing) */
REGISTER_TD("captions", td_captions);
int td_captions(const char *args)
{
    char buf[600], *av[2], t[600];
    int n = td_args(args, av, 2, buf, sizeof buf);
    if (n > 0 && !strcmp(av[0], "found")) captions_found(1);
    else if (n > 0 && !strcmp(av[0], "clear")) captions_say("");
    else if (n > 1 && !strcmp(av[0], "say")) {
        snprintf(t, sizeof t, "%s", av[1]);
        for (char *p = t; *p; p++) if (*p == '|') *p = '\n';
        captions_say(t);
    } else return 1;
    return 0;
}

REGISTER_TD("captions_is", td_captions_is);
int td_captions_is(const char *args)
{
    char buf[600], *av[2];
    int n = td_args(args, av, 2, buf, sizeof buf);
    if (n < 2) return 1;
    if (!strcmp(av[0], "shown")) {
        if (av[1][0] ? strstr(cap.text, av[1]) != NULL : !cap.text[0]) return 0;
        td_fail("captions_is shown: \"%s\", expected \"%s\"", cap.text, av[1]);
        return 0;
    }
    int got = !strcmp(av[0], "on") ? captions_on() : captions_available();
    if (got != atoi(av[1])) td_fail("captions_is %s: %d, expected %s", av[0], got, av[1]);
    return 0;
}
#endif
