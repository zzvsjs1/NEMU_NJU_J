#include "trap.h"

int main(void)
{
#if defined(__riscv) && __riscv_xlen == 64
    /* The RV64 JIT indexes 2^18 four-byte positions. Put two different
     * functions one full span apart without padding the test image. */
    const size_t span = 1u << 20;
    check((uintptr_t)heap.end - (uintptr_t)heap.start >= span + 8);
    uint32_t *first = heap.start;
    uint32_t *second = first + span / sizeof(*first);
    first[0] = 0x00150513u;             /* addi a0, a0, 1 */
    second[0] = 0x00250513u;            /* addi a0, a0, 2 */
    first[1] = second[1] = 0x00008067u; /* ret */
    asm volatile("fence.i" ::: "memory");

    typedef uintptr_t (*function_t)(uintptr_t);
    function_t call_first = (function_t)first;
    function_t call_second = (function_t)second;
    uintptr_t value = 0;
    for (int i = 0; i < 4096; ++i)
    {
        value = call_second(call_first(value));
    }

    check(value == 3 * 4096);

    /* Invalidate each target in turn. The surviving target must still be
     * found when the other slot is empty or contains a negative marker. */
    first[0] = 0x0000000fu; /* fence */
    asm volatile("fence.i" ::: "memory");
    check(call_second(10) == 12);
    check(call_first(10) == 10);
    second[0] = 0x00350513u; /* addi a0, a0, 3 */
    asm volatile("fence.i" ::: "memory");
    check(call_second(10) == 13);
    check(call_first(10) == 10);
#endif

    return 0;
}
