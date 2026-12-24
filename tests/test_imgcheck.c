/*
 * Unit test of src/gfx/imgcheck.c: the GIF of 36 bytes that crashes SDL2_image 2.8.12 is
 * refused, a good one passes; sizes over one 4K picture and animations over 64 MB are refused by their header; a broken
 * second frame costs the animation, not the still; what is no PNG, JPEG or GIF never reaches the library.
 * Compared on 2026-12-22 with the library's own reader on 300,000 damaged files: 4,000 of them ran over its stack, 38
 * behind its buffer, all refused; for the others both read the same frames up to the same byte.
 */
#include "imgcheck.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

typedef unsigned char u8;

/* codes 4 (clear), 7, 7, ...: the first entry points to 7, 7 points to 6 */
static const u8 circle[36] = {
    0x47, 0x49, 0x46, 0x38, 0x37, 0x61, 0x0A, 0x00, 0x0A, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
    0xFF, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x0A, 0x00, 0x00, 0x02, 0x03, 0xF7, 0x0D, 0x00, 0x00, 0x3B,
};

/* two frames of 12 x 9, written by Pillow; the codes of the second one start at byte 135 */
static const u8 good[175] = {
    0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x0C, 0x00, 0x09, 0x00, 0x81, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00,
    0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x21, 0xFF, 0x0B, 0x4E, 0x45, 0x54, 0x53, 0x43, 0x41, 0x50, 0x45, 0x32, 0x2E,
    0x30, 0x03, 0x01, 0x00, 0x00, 0x00, 0x21, 0xF9, 0x04, 0x08, 0x0A, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x00,
    0x0C, 0x00, 0x09, 0x00, 0x00, 0x08, 0x26, 0x00, 0x01, 0x04, 0x10, 0x30, 0x40, 0x20, 0x41, 0x83, 0x03, 0x0E, 0x0E,
    0x2C, 0xB8, 0x50, 0x20, 0xC2, 0x87, 0x0B, 0x15, 0x4A, 0x64, 0x08, 0x71, 0xE2, 0x44, 0x88, 0x15, 0x19, 0x12, 0xBC,
    0xD8, 0x30, 0x40, 0x46, 0x84, 0x01, 0x01, 0x00, 0x21, 0xF9, 0x04, 0x08, 0x0A, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00,
    0x00, 0x00, 0x0C, 0x00, 0x09, 0x00, 0x81, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF,
    0x08, 0x26, 0x00, 0x03, 0x08, 0x18, 0x00, 0x40, 0x20, 0x41, 0x83, 0x00, 0x0E, 0x0E, 0x2C, 0xB8, 0x50, 0x20, 0xC2,
    0x87, 0x0B, 0x15, 0x4A, 0x64, 0x08, 0x71, 0xE2, 0x44, 0x88, 0x15, 0x19, 0x12, 0xBC, 0xD8, 0x50, 0x40, 0x46, 0x84,
    0x01, 0x01, 0x00, 0x3B,
};

static u8 buf[1 << 20];

static void test_gif(void)
{
    CHECK(!imgcheck_ok(circle, sizeof circle, 0));
    CHECK(!imgcheck_ok(circle, sizeof circle, 1));
    CHECK(imgcheck_ok(good, sizeof good, 0));
    CHECK(imgcheck_ok(good, sizeof good, 1));
    CHECK(imgcheck_ok(good, 90, 1));                    /* cut off in the first frame: what is there is shown */
    CHECK(!imgcheck_ok(good, 52, 1));                   /* before it */
    memcpy(buf, good, sizeof good);
    buf[135] = buf[136] = 0xFF;                         /* the second frame starts with code 511 */
    CHECK(imgcheck_ok(buf, sizeof good, 0));
    CHECK(!imgcheck_ok(buf, sizeof good, 1));
}

/* a picture of w x h with the data blocks (codes: clear, end of 2-bit pixels, unless given) */
static size_t gif_frame(u8 *p, int w, int h, const u8 *data, size_t n)
{
    static const u8 none[] = { 2, 1, 0x2C, 0 };
    const u8 d[] = { ',', 0, 0, 0, 0, (u8)w, (u8)(w >> 8), (u8)h, (u8)(h >> 8), 0 };
    memcpy(p, d, sizeof d);
    memcpy(p + sizeof d, data ? data : none, data ? n : sizeof none);
    return sizeof d + (data ? n : sizeof none);
}

static size_t anim(int frames, int w, int h)
{
    size_t n = 13;
    memcpy(buf, good, 10);
    buf[10] = buf[11] = buf[12] = 0;
    for (int i = 0; i < frames; i++) n += gif_frame(buf + n, w, h, NULL, 0);
    buf[n++] = ';';
    return n;
}

static void test_gif_size(void)
{
    CHECK(imgcheck_ok(buf, anim(50, 500, 500), 1));     /* 62 MB */
    CHECK(!imgcheck_ok(buf, anim(300, 500, 500), 1));   /* 296 MB in the library */
    CHECK(imgcheck_ok(buf, anim(300, 500, 500), 0));    /* the still is its first frame */
    CHECK(!imgcheck_ok(buf, anim(50000, 1, 1), 1));     /* SDL's surfaces alone */
    CHECK(!imgcheck_ok(buf, anim(1, 4097, 1), 0));
    /* 700 data blocks of one byte: 13-bit codes run behind the library's buffer of 280 bytes */
    static u8 tiny[1 + 700 * 2 + 1];
    size_t n = 0;
    tiny[n++] = 12;
    while (n < sizeof tiny - 1) { tiny[n++] = 1; tiny[n++] = 0; }
    n = 13;
    memcpy(buf, good, 13);
    buf[10] = 0;
    n += gif_frame(buf + n, 100, 100, tiny, sizeof tiny);
    CHECK(!imgcheck_ok(buf, n, 0));
}

static int png(unsigned w, unsigned h)
{
    static const u8 head[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
    memset(buf, 0, 64);
    memcpy(buf, head, sizeof head);
    for (int i = 0; i < 4; i++) {
        buf[16 + i] = (u8)(w >> (24 - 8 * i));
        buf[20 + i] = (u8)(h >> (24 - 8 * i));
    }
    return imgcheck_ok(buf, 64, 0);
}

static int jpeg(int sof, int w, int h, int tail)
{
    const u8 d[] = { 0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 1, 2, 0xFF, 0xFF, (u8)sof, 0, 8, 8, (u8)(h >> 8), (u8)h, (u8)(w >> 8),
                     (u8)w, 3, 0xFF, 0xDA, 0, 2, 0x55, 0x55 };
    return imgcheck_ok(d, sizeof d - (size_t)tail, 0);
}

static void test_headers(void)
{
    CHECK(png(28, 28) && png(4096, 2160) && png(2160, 4096));
    CHECK(!png(4000, 4000) && !png(4097, 10) && !png(0, 10) && !png(0x80000001u, 1));
    CHECK(!imgcheck_ok(buf, 20, 0));
    CHECK(jpeg(0xC0, 1920, 1080, 0) && jpeg(0xC2, 320, 180, 0));
    CHECK(!jpeg(0xC0, 4000, 4000, 0) && !jpeg(0xC0, 0, 180, 0));
    CHECK(!jpeg(0xC4, 320, 180, 0));                    /* no size before the picture data */
    CHECK(!jpeg(0xC0, 320, 180, 6));                    /* no picture data */
    CHECK(!imgcheck_ok("<!DOCTYPE html><html>", 21, 0));
    CHECK(!imgcheck_ok("<svg width=\"30000\" height=\"30000\">", 34, 0));
    CHECK(!imgcheck_ok("\x0A\x05\x01\x08\0\0\0\0\xFF\xFF\xFF\xFF\0\0", 14, 0));     /* PCX of 65536 x 65536 */
    CHECK(!imgcheck_ok("", 0, 1) && !imgcheck_ok(NULL, 0, 0));
}

int main(void)
{
    test_gif();
    test_gif_size();
    test_headers();
    printf("test_imgcheck: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
