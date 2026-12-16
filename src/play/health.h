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
#define HEALTH_MAX_RELOADS      3
#define HEALTH_MOVE_TOLERANCE   200LL
#define HEALTH_HEALTHY_RESET_MS 60000LL
#define HEALTH_FROZEN_AFTER_MS  3000LL

typedef struct {
    HealthKind stall_kind;
    long long stall_since, last_pos, last_move_at, healthy_since;
    int have_pos, reloads, gave_up, started;
} Health;

void health_init(Health *h);
/* New item (zap, archive, a play() not started by the watch): stall timers start again; the reload counter and the
 * give-up only for a new item (new_item = 1). The watch's own reload passes 0. */
void health_reset(Health *h, int new_item);
/* Once a second. wants: playWhenReady and nothing else holds the picture (paused, ps_set_hold, loading the recording);
 * buffering / ready: the pipeline's state; pos: playback position in ms. */
HealthVerdict health_check(Health *h, long long now_ms, int wants, int buffering, int ready, long long pos);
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

#endif
