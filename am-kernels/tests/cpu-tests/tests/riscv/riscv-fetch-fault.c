#include "trap.h"

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>

static volatile uintptr_t target;
static volatile unsigned faults;

static Context *on_fault(Event event, Context *context)
{
    uintptr_t value;
    asm volatile("csrr %0, mtval" : "=r"(value));
    check(event.event == EVENT_ERROR && context->mcause == 1);
    check(value == target && context->mepc == target);
    faults++;

    /* The aligned JALR completed. Resume at its link address with both
     * low bits deliberately set to exercise the MRET path through AM. */
    context->mepc = context->gpr[1] | 3;
    return context;
}

int main(void)
{
    check(cte_init(on_fault));
    iset(false);

    /* With no compressed instructions, mepc[1:0] always read as zero. */
    uintptr_t value;
    asm volatile("csrw mepc, %1\n"
                 "csrr %0, mepc"
                 : "=r"(value)
                 : "r"((uintptr_t)main | 3));
    check(value == (uintptr_t)main);

    /* Neither an unmapped address nor a readable device is executable. */
    const uintptr_t addresses[] = {0x1000, RTC_ADDR};
    for (unsigned i = 0; i < 2; ++i)
    {
        target = addresses[i];
        asm volatile("jalr ra, 0(%0)" : : "r"(target) : "ra", "memory");
        check(faults == i + 1);
    }

    return 0;
}
