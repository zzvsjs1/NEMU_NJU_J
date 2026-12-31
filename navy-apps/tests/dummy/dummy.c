#include "syscall.h"
#include "syscall_trap.h"

#ifdef __ISA_NATIVE__
#error can not support ISA=native
#endif

int main()
{
    /*
     * This tiny binary reaches the syscall trampoline directly. It is useful
     * when checking that nanos-lite can load a user image and return from SYS_sched_yield
     * without involving libc wrappers.
     */
    return _syscall_(SYS_sched_yield, 0, 0, 0);
}
