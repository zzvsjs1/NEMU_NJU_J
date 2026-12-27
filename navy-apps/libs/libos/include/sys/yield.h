#ifndef NAVY_SYS_YIELD_H
#define NAVY_SYS_YIELD_H

#if !defined(__NAVY__) || defined(__ISA_NATIVE__)
#include <sched.h>
#else
/* Newlib only declares sched_yield with POSIX threads or priority scheduling.
 * Nanos-lite also supports it for single-threaded processes via SYS_yield. */
#ifdef __cplusplus
extern "C"
{
#endif

    int sched_yield(void);

#ifdef __cplusplus
}
#endif
#endif

#endif
