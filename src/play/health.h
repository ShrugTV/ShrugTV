/* Package-local header of P18 (ARCHITECTURE.md 8.4: included only by P18's own files). Destination:
 * src/play/health.h. The stall watch of the main player (Android PlaybackHealth, player_live.md 12.3, player_live-19)
 * and the error retry policy (PlayerViewModel.kt:554-579, player_live-v7). Pure C, no clock of its own: the caller
 * feeds the time, so tests/test_health.c runs it with a fake clock (the Android tests ported). */
#ifndef SHRUG_HEALTH_H
#define SHRUG_HEALTH_H

typedef enum { HK_NONE, HK_BUFFERING, HK_FROZEN } HealthKind;
typedef enum { HV_OK, HV_STALL_STARTED, HV_STALL_ENDED, HV_RELOAD, HV_GIVE_UP } HealthVerdictType;

typedef struct {
    HealthVerdictType type;
    HealthKind kind;
    long long ms;           /* StallEnded / Reload / GiveUp: how long the stall lasted */
    int attempt;            /* Reload: counts from 1 */
} HealthVerdict;

#define HEALTH_STALL_LIMIT_MS   10000LL
#define HEALTH_LOST_LIMIT_MS    4000LL      /* buffering with the play lost (health_set_play_lost) */
#define HEALTH_MAX_RELOADS      3
#define HEALTH_MOVE_TOLERANCE   200LL
#define HEALTH_HEALTHY_RESET_MS 60000LL
#define HEALTH_FROZEN_AFTER_MS  3000LL

typedef struct {
    HealthKind stall_kind;
    long long stall_since, last_pos, last_move_at, healthy_since;
    int have_pos, reloads, gave_up, started;
    int play_lost;
} Health;

void health_init(Health *h);
/* New item (zap, archive, a play() not started by the watch): stall timers start again; the reload counter and the
 * give-up only for a new item (new_item = 1). The watch's own reload passes 0. */
void health_reset(Health *h, int new_item);
/* Once a second. wants: playWhenReady and nothing else holds the picture (paused, ps_set_hold, loading the recording);
 * buffering / ready: the pipeline's state; pos: playback position in ms. */
HealthVerdict health_check(Health *h, long long now_ms, int wants, int buffering, int ready, long long pos);
/* Before each check: the buffer is full again, but the pipeline took no "play", not even repeated
 * ones. Waiting on is pointless: the reload comes after HEALTH_LOST_LIMIT_MS of the stall instead of 10 s. */
void health_set_play_lost(Health *h, int lost);
const char *health_kind_name(HealthKind k);

/* Error retry: two retries with a fresh resolve after 2 s, then 4 s; then the error stands (ERROR + offer next). The
 * counter is reset when the item plays (READY) and by a user's retry (OK on the error card). */
typedef struct { int attempts; } Retry;
#define RETRY_MAX 2
void retry_reset(Retry *r);
/* The delay before the next retry in ms (2000, 4000), or -1 when the retries are used up. */
long retry_next(Retry *r);

/* ---- media layer internals shared within P18 (media_webos.c and media_desktop.c implement them) ---- */
/* Puts the pipeline into MEDIA_ERROR with that text (the watch gave up, the retries are used up). */
void media_force_error(const char *why);
/* TV only (media_webos.c): 1 = "bufferingEnd" came, but none of the repeated "play" calls led to "playing" */
int  media__play_lost(void);

/* ---- keeping the live edge after a stall ----
 * The offset behind the live edge is noted once a second while the picture plays; its lowest value since the start
 * is where this item normally plays. A stall that pushed it from near there to behind_ms or more past it brings the
 * picture back to the edge. A picture that was already further behind before the stall (rewound, paused on purpose
 * with the recording found) stays where it is: the user wanted it there. -1 = unknown. */
typedef struct { long base, last; } EdgeKeep;
void edge_keep_reset(EdgeKeep *k);
void edge_keep_note(EdgeKeep *k, long off);             /* it plays, no stall: the offset now (-1 is ignored) */
int  edge_keep_after_stall(const EdgeKeep *k, long off, long behind_ms);   /* 1 = back to the edge */

/* ---- lowering the quality after repeated stalls ----
 * A stall of at least QWATCH_MIN_STALL_MS counts (shorter ones are often a single buffering message of the TV that
 * nobody saw); the second within QWATCH_WINDOW_MS asks for one step down. After QWATCH_CALM_MS without a counted stall
 * since the last stall or step, one step back up is due while a step down is in effect. */
#define QWATCH_MIN_STALL_MS 1500LL
#define QWATCH_WINDOW_MS    60000LL
#define QWATCH_CALM_MS      600000LL
typedef struct { long long last_stall, calm_since; int steps; } QualityWatch;
void qwatch_reset(QualityWatch *q);
int  qwatch_stall(QualityWatch *q, long long now);       /* a counted stall ended or was reloaded; 1 = lower now */
void qwatch_stepped(QualityWatch *q, long long now, int dir);   /* the step was made: -1 down, 1 up */
int  qwatch_raise_due(const QualityWatch *q, long long now, long long calm_ms);   /* calm_ms: QWATCH_CALM_MS */

#endif
