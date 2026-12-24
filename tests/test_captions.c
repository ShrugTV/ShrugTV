/* LINK: captions.c cc608.c */
/* The captions of a stream: the CEA-608 decoder (cc608.c) with re-created data of all three kinds
 * (pop-on, roll-up, paint-on), the way out of H.264 (start codes and MP4) and the cues of the bridge (captions.c). */
#define SDL_MAIN_HANDLED
#include "captions.h"
#include "cc608.h"
#include "prefs.h"
#include "prefs_ids.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

/* ---- fakes: one thread, the preference in a variable ---- */
void SDL_AtomicLock(SDL_SpinLock *l) { (void)l; }
void SDL_AtomicUnlock(SDL_SpinLock *l) { (void)l; }
static int pref_on;
int pref_bool(PrefId id) { return id == PREF_pref_captions && pref_on; }
void pref_set_bool(PrefId id, int v) { if (id == PREF_pref_captions) pref_on = v; }

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define CHECKS(got, want) do { const char *g_ = (got); \
    if (strcmp(g_, want)) { printf("FAIL line %d: [%s], want [%s]\n", __LINE__, g_, want); failures++; } } while (0)

static Cc608 cc;
static char buf[CC_TEXT_MAX];
static const char *shown(void) { cc608_text(&cc, buf, sizeof buf); return buf; }
static int ctl(int a, int b) { int r = cc608_pair(&cc, (uint8_t)a, (uint8_t)b); cc608_pair(&cc, (uint8_t)a, (uint8_t)b); return r; }
static void say(const char *s) { for (; *s; s += s[1] ? 2 : 1) cc608_pair(&cc, (uint8_t)s[0], (uint8_t)(s[1] ? s[1] : 0x80)); }

static void decoder(void)
{
    /* pop-on, two rows, nothing seen before EOC; a control pair sent twice counts once; the parity bit is ignored */
    cc608_reset(&cc);
    ctl(0x94, 0x20);
    ctl(0x94, 0xAE);
    ctl(0x13, 0x40);
    say("HELLO");
    ctl(0x14, 0x40 + 0x10);                            /* row 14 */
    say("WORLD");
    CHECKS(shown(), "");
    CHECK(ctl(0x94, 0x2F) == 2);
    CHECKS(shown(), "HELLO\nWORLD");
    ctl(0x14, 0x20);                                   /* the same end again (seen on Twitch): it stays */
    CHECK(ctl(0x14, 0x2F) == 0);
    CHECKS(shown(), "HELLO\nWORLD");
    /* the next one is written while that stands, then replaces it */
    ctl(0x14, 0x20);
    ctl(0x14, 0x2E);
    ctl(0x14, 0x70);
    say("IT");
    ctl(0x11, 0x39);                                   /* a transparent blank */
    say("CAN'");
    ctl(0x12, 0x29);                                   /* an extended letter replaces the plain one before it */
    say("T");
    CHECKS(shown(), "HELLO\nWORLD");
    ctl(0x14, 0x2F);
    CHECKS(shown(), "IT CAN'T");
    CHECK(ctl(0x14, 0x2C) == 2);
    CHECKS(shown(), "");
    CHECK(ctl(0x14, 0x2C) == 0);                       /* nothing there: no change */

    /* roll-up, two rows: every carriage return moves up, the third line pushes the first out */
    ctl(0x14, 0x25);
    ctl(0x14, 0x2D);
    ctl(0x14, 0x70);
    CHECK(cc608_pair(&cc, 'O', 'N') == 1);
    say("E");
    ctl(0x14, 0x2D);
    say("TWO");
    CHECKS(shown(), "ONE\nTWO");
    CHECK(ctl(0x14, 0x2D) == 2);
    say("THREE");
    CHECKS(shown(), "TWO\nTHREE");
    ctl(0x13, 0x70);                                   /* the window moves to row 13 with its lines */
    CHECKS(shown(), "TWO\nTHREE");

    /* paint-on shows at once; backspace, delete to the end; ñ, ♪ */
    ctl(0x14, 0x2C);
    ctl(0x14, 0x29);
    ctl(0x11, 0x40);
    say("ABX");
    ctl(0x14, 0x21);
    CHECKS(shown(), "AB");
    cc608_pair(&cc, 0x7E, 0x80);
    ctl(0x11, 0x37);
    CHECKS(shown(), "AB\xC3\xB1\xE2\x99\xAA");

    /* channel CC2 is another service */
    ctl(0x1C, 0x29);
    say("ZZ");
    CHECKS(shown(), "AB\xC3\xB1\xE2\x99\xAA");
    ctl(0x14, 0x29);
    CHECK(cc608_pair(&cc, 0x80, 0x80) == 0);
}

/* one picture: AUD, SEI with these pairs (and a field 2 pair), slice; nal_len 0 = start codes */
static size_t picture(uint8_t *o, const uint8_t *pairs, int n, int nal_len)
{
    uint8_t sei[200];
    size_t k = 0;
    sei[k++] = 6;
    sei[k++] = 5; sei[k++] = 2; sei[k++] = 9; sei[k++] = 9;               /* another message first */
    sei[k++] = 4;
    sei[k++] = (uint8_t)(11 + 3 * (n + 1));
    static const uint8_t head[] = { 0xB5, 0, 0x31, 'G', 'A', '9', '4', 3 };
    memcpy(sei + k, head, sizeof head);
    k += sizeof head;
    sei[k++] = (uint8_t)(0xC0 | (n + 1));
    sei[k++] = 0xFF;
    sei[k++] = 0xFD; sei[k++] = 'X'; sei[k++] = 'X';                      /* field 2 */
    for (int i = 0; i < n; i++) { sei[k++] = 0xFC; sei[k++] = pairs[2 * i]; sei[k++] = pairs[2 * i + 1]; }
    sei[k++] = 0xFF;
    sei[k++] = 0x80;
    static const uint8_t aud[] = { 9, 0xF0 }, slice[] = { 0x65, 0, 0, 3, 1, 6, 4, 200 };
    const uint8_t *u[] = { aud, sei, slice };
    size_t len[] = { sizeof aud, k, sizeof slice }, p = 0;
    for (int i = 0; i < 3; i++) {
        if (nal_len) { memset(o + p, 0, (size_t)nal_len); p += (size_t)nal_len; o[p - 1] = (uint8_t)len[i]; }
        else { o[p++] = 0; o[p++] = 0; o[p++] = 0; o[p++] = 1; }
        for (size_t b = 0, z = 0; b < len[i]; b++) {                      /* escape bytes, as an encoder writes them */
            if (!nal_len && i == 1 && z >= 2 && u[i][b] <= 3) { o[p++] = 3; z = 0; }
            z = u[i][b] ? 0 : z + 1;
            o[p++] = u[i][b];
        }
    }
    return p;
}

static void video(void)
{
    uint8_t v[600], out[62];
    const uint8_t two[] = { 'A', 'B', 'C', 'D' };
    size_t n = picture(v, two, 2, 0);
    CHECK(cc_from_h264(v, n, 0, out, 31) == 2 && !memcmp(out, two, 4));
    CHECK(cc_from_h264(v, n, 0, out, 1) == 1);
    n = picture(v, two, 2, 4);
    CHECK(cc_from_h264(v, n, 4, out, 31) == 2 && !memcmp(out, two, 4));
    const uint8_t none[] = { 0x80, 0x80 };
    n = picture(v, none, 1, 0);
    CHECK(cc_from_h264(v, n, 0, out, 31) == 0);
    for (size_t cut = 0; cut < n; cut++) { cc_from_h264(v, cut, 0, out, 31); cc_from_h264(v, cut, 4, out, 31); }
}

static void feed(int nal_len, int a, int b, long pts, long dts)
{
    uint8_t v[600], p[2] = { (uint8_t)a, (uint8_t)b };
    size_t n = picture(v, p, 1, nal_len);
    captions_h264(0, v, n, nal_len, pts, dts);
}

static void cues(void)
{
    captions_slot_reset(0);
    captions_reset();
    unsigned v = captions_version();
    CHECK(!captions_available());
    captions_at(0, 1000);
    CHECK(captions_version() == v);
    /* paint-on "ABCDEF"; the pictures come in decoding order (I P B B), the letters belong in the order of showing */
    feed(0, 0x14, 0x29, 0, 0);
    feed(0, 'E', 'F', 120, 40);
    feed(0, 'A', 'B', 40, 80);
    feed(0, 'C', 'D', 80, 80);
    feed(0, 0x80, 0x80, 1000, 1000);
    captions_at(0, 30);
    CHECKS(captions_text(), "");
    captions_at(0, 1200);
    CHECKS(captions_text(), "ABCDEF");
    CHECK(captions_available());
    /* cleared at 2000: only once playing is there */
    feed(0, 0x14, 0x2C, 2000, 2000);
    feed(0, 0x80, 0x80, 2100, 2100);
    captions_at(0, 1999);
    CHECKS(captions_text(), "ABCDEF");
    captions_at(0, 2000);
    CHECKS(captions_text(), "");
    CHECK(captions_available());
    captions_reset();
    CHECK(!captions_available());

    /* a full queue drops the oldest and never the newest */
    for (int i = 0; i < 400; i++) feed(4, 'a' + i % 26, 'a' + i % 26, 3000 + i * 250, 3000 + i * 250);
    feed(4, 0x14, 0x2C, 200000, 200000);
    feed(4, 0x14, 0x29, 200040, 200040);
    feed(4, 0x14, 0x70, 200060, 200060);
    feed(4, 'O', 'K', 200080, 200080);
    feed(4, 0x80, 0x80, 201000, 201000);
    captions_at(0, 300000);
    CHECKS(captions_text(), "OK");
    captions_slot_reset(0);

    /* mpv: two captions at once, its track list, the switch */
    captions_say("one\ntwo\none\ntwo three");
    CHECKS(captions_text(), "one\ntwo three");
    v = captions_version();
    captions_say("one\ntwo three");
    CHECK(captions_version() == v);
    captions_found(0);
    CHECK(!captions_available() && !captions_text()[0]);
    CHECK(captions_mpv_track("[{\"id\":1,\"type\":\"video\",\"codec\":\"h264\"},{\"id\":3,\"type\":\"sub\",\"codec\":\"eia_608\"}]") == 3);
    CHECK(captions_mpv_track("[{\"id\":1,\"type\":\"video\"}]") == 0 && captions_mpv_track(NULL) == 0);
    CHECK(!captions_on());
    captions_set(1);
    CHECK(captions_on() && pref_on);
}

int main(void)
{
    decoder();
    video();
    cues();
    printf(failures ? "test_captions: %d FAILED\n" : "test_captions: ok\n", failures);
    return failures != 0;
}
