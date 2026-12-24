/* Package-local header of P18: closed captions of a stream (CEA-608, channel CC1), decoded by hand.
 * Pure: no SDL, no allocation. tests/test_cc608.c feeds it re-created data. */
#ifndef SHRUG_CC608_H
#define SHRUG_CC608_H

#include <stddef.h>
#include <stdint.h>

#define CC_ROWS 15
#define CC_COLS 32
#define CC_TEXT_MAX 512           /* UTF-8 of what stands on screen */

typedef struct {
    uint16_t cell[2][CC_ROWS][CC_COLS];   /* [shown] is on screen, the other one is written by pop-on captions */
    int shown;
    int mode;                     /* 0 none yet, 1 pop-on, 2 paint-on, 3 roll-up, 4 text service (left out) */
    int row, col, rows;           /* roll-up: rows of the window, its foot at row */
    int next;                     /* pop-on: the unseen memory changed since the last caption came up */
    int other;                    /* the data belongs to CC2 */
    unsigned last;                /* the control pair just taken: it is sent twice */
} Cc608;

void cc608_reset(Cc608 *c);
/* One pair of field 1. 0 = nothing on screen changed, 1 = characters came, 2 = a new caption, a new line or cleared. */
int  cc608_pair(Cc608 *c, uint8_t b1, uint8_t b2);
/* What stands on screen: its lines without the blanks around them, joined by newlines; "" = nothing. */
void cc608_text(const Cc608 *c, char *out, size_t n);

/* The field 1 pairs in the SEI (ATSC A/53, "GA94") of one H.264 picture; nal_len = 0 for a byte stream with start codes
 * (MPEG-TS), else the size of the length before each unit (MP4). Stops at the first slice. Returns the number of pairs
 * (2 bytes each in out). */
int  cc_from_h264(const uint8_t *d, size_t n, int nal_len, uint8_t *out, int max);

/* The H.264 video track of an MP4 init segment; 1 = found */
typedef struct { uint32_t track, timescale, def_dur, def_size; int nal_len; } CcMp4;
int  cc_mp4_init(CcMp4 *m, const uint8_t *init, size_t n);
/* Calls fn for every video sample of a segment (moof + mdat, any number): pts and dts in ms from the segment's first. */
typedef void (*CcSample)(void *ud, const uint8_t *d, size_t n, long pts_ms, long dts_ms);
void cc_mp4_samples(const CcMp4 *m, const uint8_t *seg, size_t n, CcSample fn, void *ud);

#endif
