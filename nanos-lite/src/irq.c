#include <common.h>
#include <memory.h>
#include <thread.h>
#include <device.h>

#ifdef NANOS_NET
#include <net.h>
#endif

#ifdef NANOS_INIT_PRIV_TEST
#define X86_EFLAGS_CF (1u << 0)
#define X86_EFLAGS_ZF (1u << 6)
#endif

/**
 * @brief Process one AM event and choose the frame for trap return.
 * @param e The syscall event carries its restart instruction address in ref.
 * @param c Interrupted context, also used for the syscall result.
 * @return The original frame or the scheduler's selected frame.
 */
static Context *do_event(Event e, Context *c)
{
    mm_reap_retired(c);

    if (current_thread != NULL)
    {
        current_thread->cp = c;
    }

#ifdef NANOS_NET
    // Drive lwIP in the same non-preemptible context as socket syscalls.
    // Poll before dispatch so a restarted call can see newly arrived data.
    net_poll();
#endif

    switch (e.event)
    {
    case EVENT_YIELD:
    {
        return schedule(c);
    }

    case EVENT_SYSCALL:
    {
        void do_syscall(Context * c, uintptr_t restart_pc);
        do_syscall(c, e.ref);

        // The syscall has committed its state. Schedule only here, after
        // the handler has left any non-reentrant filesystem or lwIP code.
        if (current_thread != NULL && (current_thread->reschedule || current_thread->state != THREAD_RUNNABLE))
        {
            return schedule(c);
        }

        break;
    }

    case EVENT_IRQ_TIMER:
    {
#ifndef NANOS_NET_TEST
        device_poll();
#endif
        return schedule(c);
    }

    case EVENT_PAGEFAULT:
    {
#ifdef NANOS_INIT_PF_CAUSE_TEST
        // Match the deliberate write target in pf-cause-test so an unrelated
        // page fault cannot satisfy the write-cause check below.
        const uintptr_t expected_ref = 0x50000000u;

        if (e.ref != expected_ref)
        {
            panic("pf-cause-test expected CR2 %p, got %p", (void *)expected_ref, (void *)e.ref);
        }

        if (e.cause != MMAP_WRITE)
        {
            panic("pf-cause-test expected write cause, got 0x%x", (unsigned)e.cause);
        }

        Log("pf-cause-test page fault at %p, cause = 0x%x", (void *)e.ref, (unsigned)e.cause);
        halt(0);
#elif defined(NANOS_INIT_PRIV_TEST)
        // The final priv-test write targets read-only text. A restartable
        // x86 page fault must preserve the flags from before that instruction.
        if ((c->eflags & (X86_EFLAGS_CF | X86_EFLAGS_ZF)) != (X86_EFLAGS_CF | X86_EFLAGS_ZF))
        {
            panic("priv-test #PF committed EFLAGS before the fault: eflags = 0x%x", (unsigned)c->eflags);
        }

        Log("priv-test page fault at %p, cause = 0x%x", (void *)e.ref, (unsigned)e.cause);
        halt(0);
#else
#if defined(__ISA_X86__)
        Log("x86 fault context: pid=%d pc=%p sp=%p cs=0x%x root=%p", current != NULL ? current->pid : -1,
            (void *)c->eip, (void *)c->esp, (unsigned)c->cs, c->cr3);
#endif
        panic("Unhandled page fault at %p, cause = 0x%x", (void *)e.ref, (unsigned)e.cause);
#endif
        break;
    }

    default:
    {
        panic("Unhandled event ID = %d", e.event);
        break;
    }
    }

    return c;
}

/** @brief Register the kernel event dispatcher with AM. */
void init_irq(void)
{
    Log("Initializing interrupt/exception handler...");
    cte_init(do_event);
}
