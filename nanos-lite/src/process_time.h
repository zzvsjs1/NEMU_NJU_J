#ifndef NANOS_PROCESS_TIME_H
#define NANOS_PROCESS_TIME_H

#include <stdint.h>

typedef unsigned long NanosClockTick;

typedef struct
{
    NanosClockTick tms_utime;
    NanosClockTick tms_stime;
    NanosClockTick tms_cutime;
    NanosClockTick tms_cstime;
} NanosTms;

/* The trap validates us_per_tick before converting either counter.
 * Narrow only after conversion. The 32-bit Newlib targets use both
 * microsecond and millisecond clocks, with different wrap periods. */
static inline NanosClockTick process_ticks(uint64_t us, uintptr_t us_per_tick)
{
    return (NanosClockTick)(us / us_per_tick);
}

#endif
