#include <stddef.h>
#include <syscall.h>
#include <nanos_thread_abi.h>

/* Keep existing binaries, including the network tests, compatible with new kernels. */
_Static_assert(SYS_resolve_ipv4 == 40, "existing syscall numbers changed");
_Static_assert(SYS_thread_create > SYS_resolve_ipv4, "thread operations must be appended");
_Static_assert(sizeof(NanosThreadCreate) == 56, "thread creation ABI changed");
_Static_assert(offsetof(NanosThreadCreate, stack_size) == 32, "thread stack offset changed");
_Static_assert(sizeof(NanosThreadWait) == 32, "thread wait ABI changed");
_Static_assert(offsetof(NanosThreadWait, deadline_us) == 16, "unaligned 64-bit deadline");
