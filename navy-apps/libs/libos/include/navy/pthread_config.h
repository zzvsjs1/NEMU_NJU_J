#ifndef NAVY_PTHREAD_CONFIG_H
#define NAVY_PTHREAD_CONFIG_H

#include "../../src/nanos_thread_limits.h"

/* Newlib uses these switches in public types as well as implementation
 * files. Include this before any system header in every threaded object,
 * including the matching libgcc and libstdc++ builds. */
#define __NAVY_PTHREAD__ 1
#define __DYNAMIC_REENT__
#define _RETARGETABLE_LOCKING 1
#define _REENT_GLOBAL_ATEXIT 1
#define _REENT_GLOBAL_STDIO_STREAMS 1
#define _POSIX_THREADS 200809L
#define _UNIX98_THREAD_MUTEX_ATTRIBUTES 1
#define _POSIX_TIMEOUTS 200809L
#define _POSIX_READER_WRITER_LOCKS 200809L
#define _POSIX_BARRIERS 200809L
#define _POSIX_MONOTONIC_CLOCK 200809L
#define _POSIX_SPIN_LOCKS 200809L
#define _POSIX_THREAD_PROCESS_SHARED (-1)
#define _POSIX_THREAD_PRIORITY_SCHEDULING (-1)
#define _POSIX_TIMERS (-1)
#define PTHREAD_STACK_MIN NANOS_THREAD_STACK_MIN
#define PTHREAD_KEYS_MAX 128
#define PTHREAD_DESTRUCTOR_ITERATIONS 4

#if defined(__cplusplus) && defined(__NAVY_CXX_RUNTIME__)
/* The bare-metal Newlib target cannot probe an OS at configure time.
 * Nanos-lite loads native static TLS and libos supplies these clock APIs. */
#define _GLIBCXX_HAVE_TLS 1
#define _GLIBCXX_USE_CLOCK_MONOTONIC 1
#define _GLIBCXX_USE_CLOCK_REALTIME 1
#define _GLIBCXX_USE_NANOSLEEP 1
#define _GLIBCXX_USE_SCHED_YIELD 1
#endif

#endif
