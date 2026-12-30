#include "trap.h"
#include <stdint.h>

#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)
static void check_long_bin(void)
{
    // Put more than 16 undersized blocks ahead of the only fit in the
    // (256, 512] bin. The search budget must start at the first usable block.
    enum { COUNT = 24 };
    void *holes[COUNT];
    void *guards[COUNT + 1];
    void *target = malloc(488);
    guards[0] = malloc(8);
    check(target && guards[0]);
    for (unsigned i = 0; i < COUNT; i++)
    {
        holes[i] = malloc(264);
        guards[i + 1] = malloc(8);
        check(holes[i] && guards[i + 1]);
    }

    uintptr_t address = (uintptr_t)target;
    free(target);
    for (unsigned i = 0; i < COUNT; i++)
    {
        free(holes[i]);
    }

    target = malloc(488);
    check((uintptr_t)target == address);
    free(target);
    for (unsigned i = 0; i <= COUNT; i++)
    {
        free(guards[i]);
    }
}
#endif

int main()
{
#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)
    check(malloc(0) == NULL);
    check(calloc(0, 10) == NULL);
    // Without a multiplication check this would wrap to a valid two-byte allocation.
    check(calloc(SIZE_MAX / 2 + 2, 2) == NULL);

    free(NULL);

    void *first = malloc(1);
    void *second = malloc(17);

    check(first != NULL);
    check(second != NULL);
    check(((uintptr_t)first & 0xfu) == 0);
    check(((uintptr_t)second & 0xfu) == 0);
    check((uintptr_t)second > (uintptr_t)first);

    void *too_large = malloc((size_t)-1);
    check(too_large == NULL);

    void *after_failed = malloc(16);
    check(after_failed != NULL);
    check(((uintptr_t)after_failed & 0xfu) == 0);

    free(first);
    free(second);
    free(after_failed);

    // Exercise the large size classes on the platform heap.
    uint8_t *large = realloc(NULL, 65536);
    check(large != NULL);
    large[65535] = 0x5a;
    check(realloc(large, SIZE_MAX - 16) == NULL);
#if SIZE_MAX > UINT32_MAX
    // A 32-bit truncation would turn this request into a valid 24-byte one.
    size_t oversized = (size_t)UINT32_MAX + 25;
    check(malloc(oversized) == NULL);
    check(realloc(large, oversized) == NULL);
#endif
    check(large[65535] == 0x5a);

    large = realloc(large, 131072);
    check(large != NULL && large[65535] == 0x5a);
    check(realloc(large, 0) == NULL);
    check_long_bin();
#endif

    return 0;
}
