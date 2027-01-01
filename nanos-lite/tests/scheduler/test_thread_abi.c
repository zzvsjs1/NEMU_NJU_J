#include <stddef.h>
#include <nanos_thread_abi.h>

// The same records cross the trap boundary on RV32, RV32E and RV64.
// Check field offsets too. A layout change can preserve the overall size.
_Static_assert(sizeof(NanosThreadCreate) == 56, "thread creation ABI changed");
_Static_assert(offsetof(NanosThreadCreate, stack_size) == 32, "thread stack offset changed");
_Static_assert(sizeof(NanosFutexWait) == 32, "futex wait ABI changed");
_Static_assert(offsetof(NanosFutexWait, deadline_us) == 16, "unaligned 64-bit deadline");
