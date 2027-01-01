#include "syscall.h"
#include "syscall_trap.h"

#ifdef __ISA_NATIVE__
#error can not support ISA=native
#endif

/**
 * @brief Exercise image loading and trap return through the raw syscall trampoline.
 * @return The result of SYS_sched_yield, normally zero.
 */
int main()
{
    return _syscall_(SYS_sched_yield, 0, 0, 0);
}
