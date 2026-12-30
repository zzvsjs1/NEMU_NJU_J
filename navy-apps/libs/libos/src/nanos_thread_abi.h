#ifndef NANOS_THREAD_ABI_H
#define NANOS_THREAD_ABI_H

#include <stdint.h>
#include "nanos_thread_limits.h"

enum
{
    NANOS_THREAD_VERSION = 1,
    /* A fresh image starts here. A fork keeps the caller's existing TID. */
    NANOS_INITIAL_TID = 1,
    NANOS_THREAD_DETACHED = 1,
    NANOS_WAIT_CANCELLABLE = 1,
    NANOS_CLOCK_PAIR = 0x4e430001,
};

/* Setters return the previous enable flag. A query leaves the state alone
 * and reports whether a deferred request can be delivered now. BIND takes
 * the address and size of a uint32_t in the calling thread's static TLS.
 * It transfers the current flag to that word for the rest of its lifetime. */
enum
{
    NANOS_CANCEL_DISABLE = 0,
    NANOS_CANCEL_ENABLE = 1,
    NANOS_CANCEL_PENDING = 2,
    NANOS_CANCEL_BIND = 3,
};

/* Private SYS_clock_gettime selector for converting an absolute realtime
 * deadline to the monotonic microseconds used by NanosThreadWait. The
 * third argument must specify the full size of this output record. */
typedef struct
{
    uint64_t monotonic_us;
    uint64_t realtime_us;
} NanosClockPair;

/*
 * These records also travel through the three-register syscall ABI on ILP32.
 * Addresses are zero-extended, not sign-extended. A zero stack requests a
 * kernel-managed mapping. Otherwise the caller owns [stack, stack + stack_size).
 */
typedef struct
{
    uint32_t version;
    uint32_t size;
    uint64_t entry;
    uint64_t argument;
    uint64_t stack;
    uint64_t stack_size;
    uint64_t guard_size;
    uint32_t flags;
    uint32_t reserved;
} NanosThreadCreate;

/*
 * Compare the aligned user word with expected and sleep in one kernel action.
 * The address identifies a wait queue within the process. A zero absolute
 * monotonic deadline means that the caller has not requested a timeout.
 */
typedef struct
{
    uint32_t version;
    uint32_t size;
    uint64_t address;
    uint64_t deadline_us;
    uint32_t expected;
    uint32_t flags;
} NanosThreadWait;

#endif
