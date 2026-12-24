/* A few lines a minute for something that can happen at every frame or packet: the first ones of
 * a minute and every clearly worse one get a line of their own, the rest is counted, and one line sums the minute up.
 * No fixed number per run that hides what comes after it. Pure: the caller prints, has the clock, and locks when more
 * than one thread adds. */
#ifndef SHRUG_MINUTELOG_H
#define SHRUG_MINUTELOG_H

#include <stddef.h>
#include <stdint.h>

enum { MINUTELOG_NAMES = 6, MINUTELOG_NAME = 64 };

typedef struct {
    const char *what;       /* the summary's first words, e.g. "slow frames" */
    int lines;              /* lines of their own per name and minute */
    /* the running minute, from its first event on */
    uint32_t since;
    int n, written;
    unsigned worst;
    char worst_at[MINUTELOG_NAME];
    struct { char name[MINUTELOG_NAME]; int n; } by[MINUTELOG_NAMES];
} MinuteLog;

/* It happened, in or at name, for ms (0 = has no length). 1 = write its own line. */
int  minutelog_add(MinuteLog *m, uint32_t now_ms, const char *name, unsigned ms);
/* 1 = the minute is over (or force) and had more than was written: out holds "<what>: <n> in <s> s, worst <ms> ms in
 * <name> (<name> <n>, <name> <n>, ...)". A minute that is over is forgotten either way. */
int  minutelog_sum(MinuteLog *m, uint32_t now_ms, int force, char *out, size_t n);
/* A message without its numbers, as a name: "dts: 1226700 is out of range" -> "dts: N is out of range" */
void minutelog_shape(const char *text, char *out, size_t n);

#endif
