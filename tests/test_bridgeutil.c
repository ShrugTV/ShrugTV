/* LINK: playlist.c */
/* The bridge's rules (bridgeutil.c). */
#include "bridgeutil.h"

#include "playlist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void live_start(void)
{
    /* a cold start has one fragment when the TV gets its first bytes */
    CHECK(bu_live_start(1, 2, 0) == 0);
    CHECK(bu_live_start(0, 2, 0) == 0);
    /* a prepared one gives two */
    CHECK(bu_live_start(2, 2, 0) == 0);
    CHECK(bu_live_start(3, 2, 0) == 1);
    CHECK(bu_live_start(57, 2, 0) == 55);
    /* without low latency three, as before */
    CHECK(bu_live_start(57, 4, 0) == 54);
    CHECK(bu_live_start(2, 4, 0) == 0);
    /* the developer switch means what it says */
    CHECK(bu_live_start(57, 2, 1) == 56);
    CHECK(bu_live_start(57, 3, 1) == 55);
    CHECK(bu_live_start(57, 4, 1) == 54);
}

static void live_first(void)
{
    /* nobody connected (a prepared channel): what a start needs, for every lead */
    CHECK(bu_live_first(0, -1, 4) == 0);
    CHECK(bu_live_first(3, -1, 4) == 0);
    CHECK(bu_live_first(57, -1, 4) == 53);
    for (int lead = 2; lead <= 4; lead++)
        for (long next = 0; next < 40; next++) {
            CHECK(bu_live_first(next, -1, 4) <= bu_live_start(next, lead, 0));
            CHECK(bu_live_first(next, -1, 4) <= bu_live_start(next, lead, 1));
        }
    /* a TV that reads along: eight; one that waits keeps what it has not been sent */
    CHECK(bu_live_first(57, 57, 8) == 49);
    CHECK(bu_live_first(57, 56, 8) == 49);
    CHECK(bu_live_first(57, 45, 8) == 45);
    CHECK(bu_live_first(57, 0, 8) == 0);
    CHECK(bu_live_first(5, 5, 8) == 0);
}

static void adts(void)
{
    /* AAC LC, 48 kHz, two channels (the AudioSpecificConfig 11 90) */
    static const unsigned char lc48[7] = { 0xFF, 0xF1, 0x4C, 0x80, 0x10, 0x1F, 0xFC };
    unsigned char asc[2];
    bu_adts_config(lc48, asc);
    CHECK(asc[0] == 0x11 && asc[1] == 0x90);
    int rate, channels;
    bu_asc_read(asc, &rate, &channels);
    CHECK(rate == 48000 && channels == 2);
    static const unsigned char mono44[2] = { 0x12, 0x08 }, none[2] = { 0x17, 0x80 };
    bu_asc_read(mono44, &rate, &channels);
    CHECK(rate == 44100 && channels == 1);
    bu_asc_read(none, &rate, &channels);
    CHECK(rate == 0 && channels == 0);

    static const unsigned char plain[12] = { 0xFF, 0xF1, 0x4C, 0x80 }, crc[12] = { 0xFF, 0xF0, 0x4C, 0x80 };
    static const unsigned char raw[12] = { 0x21, 0x10, 0x04 };
    CHECK(bu_adts_cut(plain, 12) == 7 && bu_adts_cut(crc, 12) == 9);
    CHECK(bu_adts_cut(plain, 8) == 7 && bu_adts_cut(crc, 10) == 9);
    /* nothing behind the header */
    CHECK(bu_adts_cut(plain, 7) == -1);
    CHECK(bu_adts_cut(crc, 7) == -1 && bu_adts_cut(crc, 8) == -1 && bu_adts_cut(crc, 9) == -1);
    /* no header, or too short for one */
    CHECK(bu_adts_cut(raw, 12) == 0 && bu_adts_cut(plain, 6) == 0 && bu_adts_cut(plain, 0) == 0);
}

/* ---- the media playlist: one recorded from Twitch (15 segments and the two of low latency) ---- */

static char *recorded(size_t *cap)
{
    FILE *f = fopen("tests/fixtures/P18/live.m3u8", "rb");
    char *t = calloc(1, *cap = 16384);
    CHECK(f != NULL);
    if (f) {
        CHECK(fread(t, 1, 8192, f) > 1000);
        fclose(f);
    }
    return t;
}

/* the sequence numbers a start with that lead takes, the complete ones and how many prefetch segments */
static void joined(const char *t, int prefetches, int lead, long *first, int *complete, int *ahead)
{
    BuWalk w;
    *first = -1;
    *complete = *ahead = 0;
    for (bu_walk(&w, t, prefetches); bu_walk_next(&w);) {
        if (w.index < bu_join(w.complete, lead)) continue;
        if (*first < 0) *first = w.seq;
        if (w.prefetch) (*ahead)++;
        else (*complete)++;
    }
}

static void walk(void)
{
    size_t cap;
    char *t = recorded(&cap);
    int prefetches = 0, complete, ahead;
    long first;
    pl_prefetch_to_segments(t, strlen(t), cap, &prefetches);
    CHECK(prefetches == 2);
    BuWalk w;
    bu_walk(&w, t, prefetches);
    CHECK(w.complete == 15);
    CHECK(bu_walk_next(&w) && w.seq == 5202 && w.index == 1 && !w.prefetch && w.dur == 2.0);
    CHECK(!strcmp(w.pdt, "2026-10-27T19:07:08.710Z") && w.len > 40 && !strncmp(w.url, "https://video.example/", 22));
    int n = 1;
    while (bu_walk_next(&w)) n++;
    CHECK(n == 17 && w.seq == 5218 && w.prefetch && !bu_walk_next(&w));
    CHECK(w.len > 13 && !strncmp(w.url + w.len - 13, "xprefetch2.ts", 13));
    /* low latency joins one complete segment before the last, without it three; the prefetch ones come on top */
    joined(t, prefetches, 2, &first, &complete, &ahead);
    CHECK(first == 5215 && complete == 2 && ahead == 2);
    joined(t, prefetches, 4, &first, &complete, &ahead);
    CHECK(first == 5213 && complete == 4 && ahead == 2);
    free(t);

    /* a stream that just began: everything there is */
    const char *young = "#EXTM3U\r\n#EXT-X-MAP:URI=\"https://x/init.mp4\"\r\n#EXTINF:1.5,\r\n\r\nhttps://x/0.ts\r\n";
    joined(young, 0, 4, &first, &complete, &ahead);
    CHECK(first == 0 && complete == 1 && ahead == 0);
    bu_walk(&w, young, 0);
    CHECK(bu_walk_next(&w) && w.len == 14 && w.dur == 1.5 && !w.pdt[0]);
    bu_walk(&w, "", 0);
    CHECK(!bu_walk_next(&w));
    char uri[32];
    CHECK(bu_map_uri(young, uri, sizeof uri) && !strcmp(uri, "https://x/init.mp4"));
    CHECK(!bu_map_uri(young, uri, 8) && !bu_map_uri("#EXTM3U", uri, sizeof uri));
    CHECK(!bu_map_uri("#EXT-X-MAP:URI=\"cut off", uri, sizeof uri));
}

static void keep(void)
{
    static const double two[12] = { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 }, lone[3] = { 10, 10, 10 }, tiny[4] = { 0.5, 0.5, 0.5, 0.5 };
    CHECK(bu_keep(two, 12, 16, 4) == 8 && bu_keep(two, 12, 17, 4) == 9 && bu_keep(two, 12, 100, 4) == 12);
    CHECK(bu_keep(lone, 3, 16, 2) == 2 && bu_keep(lone, 3, 16, 3) == 3 && bu_keep(tiny, 4, 16, 1) == 4);
    CHECK(bu_keep(two, 0, 16, 4) == 4);
}

static void pdt(void)
{
    char s[40];
    CHECK(fabs(bu_pdt_secs("2026-11-30T18:22:08.035Z") - 1796062928.035) < 0.001);
    CHECK(bu_pdt_secs("2024-02-29T00:00:00Z") == 1709164800.0 && bu_pdt_secs("1970-01-01T00:00:01Z") == 1.0);
    CHECK(bu_pdt_secs("yesterday") == 0);
    bu_pdt_text(1709164800.25, s, sizeof s);
    CHECK(!strcmp(s, "2024-02-29T00:00:00.250Z"));
    bu_pdt_text(1798761599.5, s, sizeof s);
    CHECK(!strcmp(s, "2026-12-31T23:59:59.500Z"));
}

static BuTsWhat put(BuTs *t, int video, int key, int64_t at, int64_t *dts, int64_t *pts, double *start, double *secs)
{
    *dts = at;
    *pts = at + (video ? 3000 : 0);
    return bu_ts_packet(t, video, key, dts, pts, start, secs);
}

static void timestamps(void)
{
    BuTs t;
    int64_t dts, pts, base = 900000;
    double start = -1, secs = -1;
    bu_ts_reset(&t, -1);
    /* nothing before the first key frame; the audio before its picture goes too */
    CHECK(put(&t, 0, 1, base, &dts, &pts, &start, &secs) == BU_DROP);
    CHECK(put(&t, 1, 0, base, &dts, &pts, &start, &secs) == BU_DROP);
    CHECK(put(&t, 1, 1, base + 3000, &dts, &pts, &start, &secs) == BU_KEEP && dts == 0 && pts == 3000);
    CHECK(put(&t, 0, 1, base + 5000, &dts, &pts, &start, &secs) == BU_DROP);
    CHECK(put(&t, 0, 1, base + 6000, &dts, &pts, &start, &secs) == BU_KEEP && dts == 3000);
    /* never back, never the same twice, and no pts before its dts */
    CHECK(put(&t, 0, 1, base + 6000, &dts, &pts, &start, &secs) == BU_KEEP && dts == 3001 && pts == 3001);
    /* a key frame within a second closes nothing, one after it does */
    CHECK(put(&t, 1, 1, base + 3000 + 45000, &dts, &pts, &start, &secs) == BU_KEEP);
    CHECK(put(&t, 1, 0, base + 3000 + 90000, &dts, &pts, &start, &secs) == BU_KEEP);
    CHECK(put(&t, 1, 1, base + 3000 + 180000, &dts, &pts, &start, &secs) == BU_CUT);
    CHECK(fabs(start - 3000 / 90000.0) < 1e-9 && fabs(secs - 2.0) < 1e-9);
    CHECK(!bu_ts_end(&t, &start, &secs));
    CHECK(put(&t, 1, 0, base + 3000 + 270000, &dts, &pts, &start, &secs) == BU_KEEP);
    CHECK(bu_ts_end(&t, &start, &secs) && fabs(start - 183000 / 90000.0) < 1e-9 && fabs(secs - 87000 / 90000.0) < 1e-9);

    /* a recording from 3 s inside its first segment: the key frame at 4 s */
    bu_ts_reset(&t, 270000);
    CHECK(put(&t, 1, 1, base, &dts, &pts, &start, &secs) == BU_DROP);
    CHECK(put(&t, 1, 1, base + 180000, &dts, &pts, &start, &secs) == BU_DROP);
    CHECK(put(&t, 1, 1, base + 360000, &dts, &pts, &start, &secs) == BU_KEEP && dts == 0);
    CHECK(t.offset - t.first == 360000);
}

static void token(void)
{
    const char *u = "https://usher/x.m3u8?token=%7B%22expires%22%3A1000500%2C%22a%22%3A1%7D";
    CHECK(bu_token_until(u, 1000000, 77, 120, 600000) == 77 + 380000);
    /* the TV's clock is ahead: 90 s still */
    CHECK(bu_token_until(u, 2000000, 77, 120, 600000) == 77 + 90000);
    /* a clock years behind: capped */
    CHECK(bu_token_until(u, 0, 77, 120, 600000) == 77 + 30000000);
    CHECK(bu_token_until("https://usher/x.m3u8", 5, 77, 120, 600000) == 600077);
}

int main(void)
{
    live_start();
    live_first();
    adts();
    walk();
    pdt();
    keep();
    timestamps();
    token();
    printf("test_bridgeutil: %s\n", failures ? "failed" : "ok");
    return failures ? 1 : 0;
}
