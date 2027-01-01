#include <am.h>
#include <klib.h>
#include <nemu.h>

extern char _heap_start;
int main(const char *args);

Area heap = RANGE(&_heap_start, PMEM_END);
static const char mainargs[MAINARGS_MAX_LEN] = MAINARGS_PLACEHOLDER; // defined in CFLAGS

/**
 * @brief Stop the guest immediately, bypassing C++ destructors and finalisers.
 * @param code Exit status passed to NEMU through the halt trap.
 */
void halt(int code)
{
    // nemu_trap() is the agreed exit path between AM guests and the emulator.
    // Returning from it would mean the emulator did not consume the halt request,
    // so spin rather than falling through into unmapped code.
    nemu_trap(code);

    // should not reach here
    while (1)
        ;
}

#ifdef __riscv
// One entry in a linker-provided startup array.
typedef void (*Initializer)(void);
extern Initializer __preinit_array_start[], __preinit_array_end[];
extern Initializer __init_array_start[], __init_array_end[];

/**
 * @brief Run callbacks in linker order over the half-open range [first, end).
 * @param first Address of the first slot, equal to end for an empty array.
 * @param end One past the last slot. The array has no terminator.
 */
static void run_initializers(Initializer *first, Initializer *end)
{
    while (first != end)
    {
        (*first++)();
    }
}
#endif

/**
 * @brief Enter the guest with the argument string embedded in its image.
 *
 * On RISC-V, preinitialisers run before global constructors. Returning from
 * main must follow the same destructor path as an explicit call to exit().
 */
void _trm_init(void)
{
    // Bare-metal startup has no argc/argv setup from an operating system. The
    // build system patches MAINARGS_PLACEHOLDER into mainargs and AM passes that
    // single string directly to the kernel or test entry point.
#ifdef __riscv
    run_initializers(__preinit_array_start, __preinit_array_end);
    run_initializers(__init_array_start, __init_array_end);
    exit(main(mainargs));
#else
    halt(main(mainargs));
#endif
}
