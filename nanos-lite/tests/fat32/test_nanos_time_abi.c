#include <stddef.h>

#include "common.h"

/* Preserve the original two-word syscall records for existing binaries.
 * Newlib 4.6 callers use NANOS_TIME64 on ILP32 for 64-bit seconds. */
_Static_assert(sizeof(time_t) == sizeof(long), "Nanos legacy time_t must be word-sized");
_Static_assert(offsetof(struct timeval, tv_usec) == sizeof(long), "struct timeval tv_usec must follow a long tv_sec");
_Static_assert(offsetof(struct timespec, tv_nsec) == sizeof(long), "struct timespec tv_nsec must follow a long tv_sec");
_Static_assert(sizeof(struct timeval) == 2 * sizeof(long), "struct timeval must contain two long-sized fields");
_Static_assert(sizeof(struct timespec) == 2 * sizeof(long), "struct timespec must contain two long-sized fields");
