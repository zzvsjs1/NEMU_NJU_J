/// @file
/// @brief Scheduler yield declaration for hosted and Navy builds.

#pragma once

#if !defined(__NAVY__) || defined(__ISA_NATIVE__)
#include <sched.h>
#else
// Newlib only declares sched_yield with POSIX threads or priority scheduling.
// Nanos-lite also supports it for single-threaded processes via SYS_sched_yield.
#ifdef __cplusplus
extern "C"
{
#endif

    /** @brief Request rescheduling through SYS_sched_yield and return zero on success. */
    int sched_yield(void);

#ifdef __cplusplus
}
#endif
#endif
