/* A channel's next planned stream: Helix GET schedule, the official interface with the user's
 * normal token, one request per channel. The channel page says "Next stream: Today, 20:00" while a channel is offline,
 * home has the row "Live soon". Answers are kept: a date 30 minutes, "no schedule" 3 hours, an error not at all. */
#ifndef SHRUG_TW_SCHEDULE_H
#define SHRUG_TW_SCHEDULE_H

#include "sj.h"

#include <stdint.h>

#define SCHED_LATE_MS (30 * 60000)    /* streams begin late: a planned start counts this long past its time */

typedef struct {
    int64_t start_ms;
    char title[200];                  /* what the streamer wrote; "" allowed, cut at whole characters */
    char game_id[24], game[96];       /* the planned category, "" = none */
    char login[64], name[96];         /* the channel as the answer names it */
} SchedNext;

/* 1 = *out is the next one, 0 = nothing planned (most channels keep no schedule), -1 = not known.
 * tw_schedule_next: worker thread, asks Twitch unless an answer is kept; signed out always -1, without a request.
 * tw_schedule_peek: the kept answer only, any thread. */
int  tw_schedule_next(const char *user_id, SchedNext *out);
int  tw_schedule_peek(const char *user_id, SchedNext *out);
int  tw_schedule_requests(void);      /* requests so far (log line, testdrive) */

/* The first segment of an answer that is neither cancelled, nor over, nor inside the channel's holiday; 1/0. *holiday =
 * the end of a holiday that hid at least one segment, else 0. Pure (tests/test_tw_schedule.c). */
int  tw__schedule_pick(const Sj *root, int64_t now_ms, SchedNext *out, int64_t *holiday);

#endif
