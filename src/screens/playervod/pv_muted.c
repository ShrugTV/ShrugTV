/*
 * The parts of a recording Twitch muted because of the music in them. play/mutedparts.h knows them
 * from the playlist that was read anyway. The timeline shows them grey (pv_draw.c); when playing reaches one, a note at
 * the top right says so and OK on the plain picture goes on behind it; with the bar open the bar has a button for it
 * while the part lasts. A part shorter than MIN_LEFT_MS that is left gets no note, one that reaches to the end of the
 * recording is named but not skipped (behind it is only the end).
 *
 * At rest this costs nothing: one timer waits for the next edge of a part, no frame is drawn for it.
 */
#include "pv_int.h"

#include "app.h"
#include "gfx.h"
#include "log.h"
#include "media.h"
#include "notestack.h"
#include "scale.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <string.h>

#ifdef SHRUG_DESKTOP
#include "testdrive.h"
#endif

#define TAG "vod"
#define NOTE_MS 10000
#define MIN_LEFT_MS 5000
#define SKIP_PAST_MS 100         /* behind the edge: a seek that lands on the last muted picture is still muted */

static struct {
    long long id;                /* the recording r belongs to */
    unsigned version;
    PlRange r[MUTED_MAX];
    int n;
    int in;                      /* the part playing is in, -1 = none */
    Uint32 until, seen;          /* the note: shown until (0 = none), first drawn at */
    AppTimer timer;
    Uint32 due;
} M = { .in = -1 };

static void wake(void *ud) { (void)ud; M.timer = 0; }

static void drop_timer(void)
{
    if (M.timer) app_timer_cancel(M.timer);
    M.timer = 0;
}

void pv_muted_reset(void)
{
    drop_timer();
    M.id = 0;
    M.n = 0;
    M.in = -1;
    M.until = M.seen = 0;
}

const PlRange *pv_muted_parts(int *n)
{
    *n = pv.open && !pv.clip && M.id == pv.vod_id ? M.n : 0;
    return M.r;
}

/* skipping leads somewhere: the part ends before the recording does */
static int skippable(int i)
{
    long d = media_duration_ms();
    return i >= 0 && i < M.n && (d <= 0 || M.r[i].to_ms < d - MIN_LEFT_MS);
}

int pv_muted_button(void) { return pv.open && !pv.clip && M.in >= 0 && skippable(M.in); }

void pv_muted_skip(void)
{
    if (!pv_muted_button()) return;
    long to = M.r[M.in].to_ms + SKIP_PAST_MS;
    LOGI(TAG, "muted part skipped, to %ld ms", to);
    M.until = 0;
    M.in = -1;
    pv_skip_to(to);
}

/* the note stands over the plain picture only: with an overlay OK belongs to that */
static int note_on(void)
{
    return M.until && M.in >= 0 && pv.open && pv.ov == PVO_NONE && !pv_card_shown() && !player_overlay_open();
}

int pv_muted_ok(void)
{
    if (!note_on() || !skippable(M.in) || !M.seen || app_now() - M.seen < NS_OK_AFTER_MS) return 0;
    if (ns_last_keys()) return 0;                      /* a card with buttons (a live card) has the OK */
    pv_muted_skip();
    return 1;
}

int pv_muted_tick(Uint32 now)
{
    if (pv.clip || pv.vod_id <= 0) return 0;
    int redraw = 0;
    unsigned v = muted_version();
    if (M.id != pv.vod_id || M.version != v) {
        if (M.id != pv.vod_id) { M.in = -1; M.until = M.seen = 0; }
        M.id = pv.vod_id;
        M.version = v;
        int n = muted_get(pv.vod_id, M.r, MUTED_MAX);
        n = n < 0 ? 0 : n;
        if (n != M.n) redraw = player_bar_open();
        M.n = n;
        if (M.in >= n) M.in = -1;
    }
    if (!M.n) return redraw;
    if (M.until && (Sint32)(now - M.until) >= 0) { M.until = 0; redraw = 1; }
    if (pv.status != PVS_PLAYING || pv.seek_pending) { drop_timer(); return redraw; }
    long pos = pv_position();
    if (pos < 0) return redraw;
    int in = -1;
    long edge = -1;                                    /* the next start or end of a part */
    for (int i = 0; i < M.n; i++) {
        if (pos >= M.r[i].to_ms) continue;
        in = pos >= M.r[i].from_ms ? i : -1;
        edge = in >= 0 ? M.r[i].to_ms : M.r[i].from_ms;
        break;
    }
    if (in != M.in) {
        M.in = in;
        M.until = M.seen = 0;
        if (in >= 0 && M.r[in].to_ms - pos >= MIN_LEFT_MS) {
            M.until = now + NOTE_MS;
            if (!M.until) M.until = 1;
        }
        redraw = 1;
#ifdef SHRUG_DESKTOP
        td_metric("vod_muted_in", in + 1);
#endif
    }
    if (M.until) app_dirty_at(M.until);
    if (edge < 0) { drop_timer(); return redraw; }
    Uint32 left = (Uint32)((float)(edge - pos) / (pv.rate > 0.1f ? pv.rate : 1.0f)) + 30, due = now + left;
    if (!M.timer || (Sint32)(due - M.due) > 400 || (Sint32)(M.due - due) > 400) {
        drop_timer();
        M.due = due;
        M.timer = app_timer(left, wake, NULL);
    }
    return redraw;
}

void pv_muted_draw(void)
{
    if (!note_on()) return;
    Uint32 now = app_now();
    const char *s = tr(skippable(M.in) ? S_webos_vod_muted_note : S_webos_vod_muted_plain);
    TextStyle ts = text_style(FS_SECTION, FW_SEMIBOLD);
    float ph = dp(16), pv_ = dp(12);
    TextBox tb = { NS_MAX_W - 2 * ph, 2, TXT_LEFT };
    TextMetrics m = text_measure(s, &ts, &tb);
    Rectf r;
    if (!ns_place(m.w + 2 * ph, m.h + 2 * pv_, &r)) return;
    if (!M.seen) M.seen = now ? now : 1;
    float a = ns_fade(M.seen, now);
    gfx_tag("pv_note_muted");
    gfx_push_alpha(a);
    gfx_push_translate(0, (1 - a) * -dp(8));
    ns_box(r, 1.0f);
    text_draw(s, &ts, &tb, r.x + ph, r.y + pv_, 0xFFFFFFFF);
    gfx_pop_translate();
    gfx_pop_alpha();
    gfx_tag(NULL);
}

#ifdef SHRUG_DESKTOP
int pv_muted_dbg(void) { return note_on() ? (skippable(M.in) ? 2 : 1) : 0; }
#endif
