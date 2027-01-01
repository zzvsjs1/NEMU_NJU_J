/// @file
/// @brief Fixed-width thread and futex records shared by Navy and Nanos-lite.
/// Addresses use zero extension on ILP32. Both ABIs pass records by address and size.

#pragma once

#include <stdint.h>
#include "nanos_thread_limits.h"

/// Thread request version, identity, creation flag and private clock selector.
enum
{
    NANOS_THREAD_VERSION = 1,      ///< Required version of creation and futex wait records.
    NANOS_INITIAL_TID = 1,         ///< Initial TID in a fresh image. A fork preserves the caller's TID.
    NANOS_THREAD_DETACHED = 1,     ///< Release the slot on exit without a join.
    NANOS_CLOCK_PAIR = 0x4e430001, ///< Request both clocks from SYS_clock_gettime in one trap.
};

/// The third SYS_futex argument selects how to decode the first two registers.
enum
{
    NANOS_FUTEX_WAIT = 0, ///< NanosFutexWait address and record size in bytes.
    NANOS_FUTEX_WAKE = 1, ///< Word address and maximum number of waiters to wake.
};

/// Only explicit cancellation points such as condition waits opt in.
/// Cancelling a mutex acquisition could strand a runtime lock.
enum
{
    NANOS_FUTEX_CANCELLABLE = 1, ///< Interrupt this wait when an enabled cancellation is pending.
};

/// Actions accepted by SYS_thread_cancel_state. Setters return the previous enable flag.
enum
{
    NANOS_CANCEL_DISABLE = 0, ///< Defer delivery while preserving pending requests.
    NANOS_CANCEL_ENABLE = 1,  ///< Allow delivery at the next cancellation point.
    NANOS_CANCEL_PENDING = 2, ///< Query whether a request can be delivered now.
    NANOS_CANCEL_BIND = 3,    ///< Transfer the flag once to a uint32_t in the caller's static TLS.
};

/// Paired samples for converting a realtime deadline to monotonic microseconds.
/// Pass sizeof(NanosClockPair) as the third SYS_clock_gettime argument.
typedef struct
{
    uint64_t monotonic_us; ///< AM uptime sampled first to avoid extending the timeout.
    uint64_t realtime_us;  ///< Wall-clock microseconds since the Unix epoch.
} NanosClockPair;

/// Creation request passed through the three-register syscall ABI.
/// With a caller-provided stack, the caller owns its storage until the thread exits.
typedef struct
{
    uint32_t version;    ///< Must equal NANOS_THREAD_VERSION.
    uint32_t size;       ///< Size of this entire record in bytes.
    uint64_t entry;      ///< Guest address of the thread entry function.
    uint64_t argument;   ///< Guest word passed unchanged to the entry function.
    uint64_t stack;      ///< Base of writable user storage, or zero for a kernel-managed stack.
    uint64_t stack_size; ///< Size in bytes, or zero to select the default.
    uint64_t guard_size; ///< Requested guard size in bytes for a kernel-managed stack.
    uint32_t flags;      ///< Zero for a joinable worker or NANOS_THREAD_DETACHED.
    uint32_t reserved;   ///< Must be zero for this ABI version.
} NanosThreadCreate;

/// Atomically compare a 32-bit word and register a wait keyed by process and address.
/// A wake neither modifies the word nor grants a lock. Recheck the predicate after waking.
typedef struct
{
    uint32_t version;     ///< Must equal NANOS_THREAD_VERSION.
    uint32_t size;        ///< Size of this entire record in bytes.
    uint64_t address;     ///< Four-byte-aligned virtual address of the word, including on RV64.
    uint64_t deadline_us; ///< Absolute monotonic microseconds, or zero to wait indefinitely.
    uint32_t expected;    ///< Block only if the word still has this value. A mismatch returns -EAGAIN.
    uint32_t flags;       ///< Zero or NANOS_FUTEX_CANCELLABLE.
} NanosFutexWait;
