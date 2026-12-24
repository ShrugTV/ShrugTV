/* The captions of the stream that plays (captions.h). */
#include "captions.h"
#include "cc608.h"
#include "prefs.h"
#include "prefs_ids.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- main thread: the text now ---- */

static char text[CC_TEXT_MAX];
static int available;
static unsigned version;

int captions_on(void) { return pref_bool(PREF_pref_captions); }
void captions_set(int on)
{
    if (on == captions_on()) return;
    pref_set_bool(PREF_pref_captions, on);
    version++;
}
int captions_available(void) { return available; }
const char *captions_text(void) { return text; }
unsigned captions_version(void) { return version; }

void captions_reset(void)
{
    if (text[0] || available) version++;
    text[0] = 0;
    available = 0;
}

void captions_found(int yes)
{
    if (!yes) { captions_reset(); return; }
    if (available) return;
    available = 1;
    version++;
    fprintf(stderr, "captions: the stream carries some\n");
}

void captions_say(const char *utf8)
{
    /* mpv shows the end of one caption and the start of the next for a moment together: only the newer one, which
     * begins with the lines of the older */
    for (const char *p = utf8; (p = strchr(p, '\n')); p++)
        if (!strncmp(p + 1, utf8, (size_t)(p - utf8))) { utf8 = p + 1; break; }
    while (*utf8 == '\n' || *utf8 == ' ') utf8++;
    if (*utf8) captions_found(1);
    if (!strncmp(utf8, text, sizeof text - 1)) return;
    snprintf(text, sizeof text, "%s", utf8);
    for (size_t n = strlen(text); n && (unsigned char)text[n - 1] >= 0x80 && strlen(utf8) >= sizeof text; n--) text[n - 1] = 0;
    version++;
}

int captions_mpv_track(const char *json)
{
    const char *cc = json ? strstr(json, "eia_608") : NULL;
    if (!cc) return 0;
    int id = 0;
    for (const char *p = json; (p = strstr(p, "\"id\":")) && p < cc; p += 5) id = atoi(p + 5);
    return id;
}

/* ---- the bridge's slots ---- */

#define SLOTS 2
#define CUES 96                   /* at most five a second: about 20 s ahead of the picture */
#define HELD 256                  /* pairs waiting for their turn: pictures come in decoding order */
#define PICTURE 96                /* pairs of one picture: some encoders send the whole caption, two messages of 31, with every word */
#define PACE_MS 200               /* roll-up captions write two letters a picture: one cue per PACE_MS is enough */

typedef struct { long at; char text[CC_TEXT_MAX]; } Cue;
typedef struct {
    Cc608 cc;
    struct { long pts; uint8_t b[2]; } held[HELD];
    int nheld;
    int fresh;                    /* letters that no cue shows yet */
    long cue_at;                  /* time of the last cue */
    CcMp4 mp4;
    long base;                    /* cc_mp4_samples: start of the segment */
    int slot;
    /* shared with the main thread under mx */
    Cue *q;                       /* CUES of them, from the first caption on */
    int head, n;
} Slot;
static Slot slots[SLOTS];
static SDL_SpinLock mx;

void captions_slot_reset(int slot)
{
    if (slot < 0 || slot >= SLOTS) return;
    Slot *s = &slots[slot];
    SDL_AtomicLock(&mx);
    Cue *q = s->q;
    memset(s, 0, sizeof *s);
    SDL_AtomicUnlock(&mx);
    free(q);
    cc608_reset(&s->cc);
    s->slot = slot;
}

static void cue(Slot *s, long at)
{
    s->fresh = 0;
    s->cue_at = at;
    char t[CC_TEXT_MAX];
    cc608_text(&s->cc, t, sizeof t);
    Cue *add = NULL;
    if (!s->q) {
        if (!t[0]) return;
        add = calloc(CUES, sizeof *add);
        if (!add) return;
        fprintf(stderr, "bridge %d: captions from %ld ms on\n", s->slot, at);
    }
    SDL_AtomicLock(&mx);
    if (add) s->q = add;
    if (s->n == CUES) { s->head = (s->head + 1) % CUES; s->n--; }
    Cue *c = &s->q[(s->head + s->n++) % CUES];
    c->at = at;
    memcpy(c->text, t, sizeof t);
    SDL_AtomicUnlock(&mx);
}

/* the held pairs up to this time, in the order they are shown */
static void take(Slot *s, long until)
{
    while (s->nheld) {
        int k = 0;
        for (int i = 1; i < s->nheld; i++) if (s->held[i].pts < s->held[k].pts) k = i;
        if (s->held[k].pts > until) break;
        long at = s->held[k].pts;
        int r = cc608_pair(&s->cc, s->held[k].b[0], s->held[k].b[1]);
        s->nheld--;
        memmove(&s->held[k], &s->held[k + 1], (size_t)(s->nheld - k) * sizeof s->held[0]);
        if (r == 2) cue(s, at);
        else if (r) s->fresh = 1;
        if (s->fresh && at - s->cue_at >= PACE_MS) cue(s, at);
    }
    if (s->fresh && until - s->cue_at >= PACE_MS) cue(s, until);
}

void captions_h264(int slot, const uint8_t *d, size_t n, int nal_len, long pts_ms, long dts_ms)
{
    if (slot < 0 || slot >= SLOTS) return;
    Slot *s = &slots[slot];
    /* every picture still to come is shown at this one's decoding time or later */
    if (s->nheld || s->fresh) take(s, dts_ms - 1);
    uint8_t b[2 * PICTURE];
    int k = cc_from_h264(d, n, nal_len, b, PICTURE);
    if (k && s->nheld + k > HELD) take(s, pts_ms);
    for (int i = 0; i < k && s->nheld < HELD; i++) {
        s->held[s->nheld].pts = pts_ms;
        memcpy(s->held[s->nheld++].b, b + 2 * i, 2);
    }
}

static void sample(void *ud, const uint8_t *d, size_t n, long pts, long dts)
{
    Slot *s = ud;
    captions_h264(s->slot, d, n, s->mp4.nal_len, s->base + pts, s->base + dts);
}

void captions_mp4(int slot, const uint8_t *init, size_t ninit, const uint8_t *seg, size_t n, long start_ms)
{
    if (slot < 0 || slot >= SLOTS || !init || !seg) return;
    Slot *s = &slots[slot];
    if (!s->mp4.track && !cc_mp4_init(&s->mp4, init, ninit)) return;      /* HEVC, AV1: none are read */
    s->slot = slot;
    s->base = start_ms;
    cc_mp4_samples(&s->mp4, seg, n, sample, s);
}

void captions_at(int slot, long pos_ms)
{
    if (slot < 0 || slot >= SLOTS) return;
    Slot *s = &slots[slot];
    char t[CC_TEXT_MAX];
    int got = 0;
    SDL_AtomicLock(&mx);
    while (s->n && s->q[s->head].at <= pos_ms) {
        memcpy(t, s->q[s->head].text, sizeof t);
        got = 1;
        s->head = (s->head + 1) % CUES;
        s->n--;
    }
    SDL_AtomicUnlock(&mx);
    if (got) captions_say(t);
}
