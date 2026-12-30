#include <am.h>
#include <klib-macros.h>

bool mpe_init(void (*entry)())
{
    // The NEMU AM target is single-core, so MPE startup is a direct call on the
    // boot CPU. A returning entry is a programming error because there are no
    // secondary CPUs or scheduler hand-off point to resume.
    entry();
    panic("MPE entry returns");
}

int cpu_count()
{
    // Preserve the AM MPE contract even on a uniprocessor target: portable code
    // can still query the CPU count and run the same loops as on SMP platforms.
    return 1;
}

int cpu_current()
{
    return 0;
}

int atomic_xchg(int *addr, int newval)
{
#if defined(__riscv_e) && !defined(__riscv_atomic)
    /* On plain RV32E only privileged AM code can mask MIE.
     * Preserve a caller's existing critical section and order both sides of
     * the exchange, even when entering with interrupts already disabled. */
    uintptr_t status;
    asm volatile("csrrci %0, mstatus, 8" : "=r"(status) : : "memory");
    int old = *addr;
    *addr = newval;
    asm volatile("csrs mstatus, %0" : : "r"(status & 8u) : "memory");
    return old;
#elif defined(__riscv)
    /* Keep AM's baseline IM compiler flags. Only this operation requires A. */
    int old;
    asm volatile(".option push\n"
                 ".option arch,+a\n"
                 "amoswap.w.aqrl %0, %2, (%1)\n"
                 ".option pop"
                 : "=r"(old)
                 : "r"(addr), "r"(newval)
                 : "memory");
    return old;
#else
    return __atomic_exchange_n(addr, newval, __ATOMIC_SEQ_CST);
#endif
}
