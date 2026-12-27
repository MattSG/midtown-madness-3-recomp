#ifndef MM3_TICK_CLOCK_H
#define MM3_TICK_CLOCK_H

#include <stdint.h>

/* Host deadlines only. Guest elapsed time advances when a tick is taken. */
typedef struct {
    double next_tick, next_present, step, present_step, dropped_seconds;
    uint64_t ticks, presents;
    unsigned unshown; /* ticks taken since the last present */
} Mm3TickClock;

int mm3_tick_rate(const char *value);
void mm3_tick_clock_reset(Mm3TickClock *clock, double now, int hz, int fps);
int mm3_tick_clock_take(Mm3TickClock *clock, double now);
int mm3_tick_clock_present(Mm3TickClock *clock, double now);
/* Presents fit between ticks, so a host slower than the tick rate has room for none and its window would
 * stand still. True once that has lasted longer than ordinary catch-up (at most 4 ticks). */
int mm3_tick_clock_starved(const Mm3TickClock *clock);

#endif
