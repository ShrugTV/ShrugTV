/* CONTRACT v1 - owner: P00b, implemented by P06. Destination: src/base/clock.h.
 * Every time read of the app goes through here so testdrive can freeze and step it (SHRUG_FAKE_NOW). Thread-safe. */
#ifndef SHRUG_CLOCK_H
#define SHRUG_CLOCK_H

#include <stdint.h>
#include <time.h>
#include <SDL2/SDL.h>

/* Monotonic milliseconds since start (SDL_GetTicks, or the fake clock). */
Uint32 now_ms(void);
/* Wall clock, Unix epoch milliseconds. With SHRUG_FAKE_NOW=<epoch ms | RFC 3339> it starts at that instant and only
 * moves by clock_fake_advance() (testdrive "wait" advances it), so uptimes, quiet hours and dates are deterministic. */
int64_t wall_ms(void);
int  clock_is_fake(void);
void clock_fake_advance(Uint32 ms);
/* Local time of the TV (TZ of the system; fake clock: UTC unless SHRUG_FAKE_TZ is set). */
void local_time(int64_t epoch_ms, struct tm *out);
/* RFC 3339 / ISO 8601 as Twitch sends it ("2026-11-30T18:04:11Z", fractions and offsets allowed); -1 on error. */
int64_t parse_rfc3339_ms(const char *s);
/* "2026-11-30T18:04:11.532Z" (millis = 1) or "2026-11-30T18:04:11Z" (millis = 0), always UTC. */
void fmt_rfc3339_ms(int64_t epoch_ms, int millis, char out[32]);

#endif
