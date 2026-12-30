#ifndef NANOS_SYSCALL_TRAP_H
#define NANOS_SYSCALL_TRAP_H

#include <stdint.h>

/* Nanos kernel tests also include this header and run without libos. */
#ifdef __NAVY_PTHREAD__
#include <errno.h>
#include <pthread.h>
#include "syscall.h"

void navy_share_locks(void);
#endif

intptr_t _syscall_(intptr_t type, intptr_t a0, intptr_t a1, intptr_t a2);

/*
 * Navy and the kernel integration tests issue the same trap. Register names
 * stay local to avoid collisions with AM Context fields. The memory clobber
 * covers buffers that the kernel accesses indirectly through the arguments.
 */
static inline intptr_t nanos_trap(intptr_t type, intptr_t a0, intptr_t a1, intptr_t a2)
{
#ifdef __NAVY_PTHREAD__
    /* A direct Navy thread request can also start a Newlib user. Publish
     * shared lock state before either creation path enters the kernel. */
    if (type == SYS_thread_create)
    {
        navy_share_locks();
    }
#endif

#define INVOKE_TRAP(instruction, number, first, second, third, result) \
    register intptr_t nr asm(number) = type; \
    register intptr_t arg0 asm(first) = a0; \
    register intptr_t arg1 asm(second) = a1; \
    register intptr_t arg2 asm(third) = a2; \
    register intptr_t ret asm(result); \
    asm volatile(instruction : "=r"(ret) : "r"(nr), "r"(arg0), "r"(arg1), "r"(arg2) : "memory")

#if defined(__ISA_X86__)
    INVOKE_TRAP("int $0x80", "eax", "ebx", "ecx", "edx", "eax");
#elif defined(__ISA_MIPS32__)
    INVOKE_TRAP("syscall", "v0", "a0", "a1", "a2", "v0");
#elif defined(__riscv)
#ifdef __riscv_e
    /* RV32E lacks a7, so the trap handler reads the call number from a5. */
    INVOKE_TRAP("ecall", "a5", "a0", "a1", "a2", "a0");
#else
    INVOKE_TRAP("ecall", "a7", "a0", "a1", "a2", "a0");
#endif
#elif defined(__ISA_AM_NATIVE__)
    INVOKE_TRAP("call *0x100000", "rdi", "rsi", "rdx", "rcx", "rax");
#elif defined(__ISA_X86_64__)
    INVOKE_TRAP("int $0x80", "rdi", "rsi", "rdx", "rcx", "rax");
#elif defined(__ISA_LOONGARCH32R__)
    INVOKE_TRAP("syscall 0", "a7", "a0", "a1", "a2", "a0");
#else
#error _syscall_ is not implemented
#endif
#undef INVOKE_TRAP

    return ret;
}

static inline intptr_t nanos_cancellable_trap(intptr_t type, intptr_t a0, intptr_t a1, intptr_t a2)
{
    /* The kernel checks a pending request on entry and after a wake. */
    intptr_t result = nanos_trap(type, a0, a1, a2);

#ifdef __NAVY_PTHREAD__
    /* The kernel cancels only before an operation makes progress. Preserve
     * successful and short transfers even if a request has since arrived. */
    if (result == -ECANCELED)
    {
        pthread_testcancel();
    }
#endif

    return result;
}

#endif
