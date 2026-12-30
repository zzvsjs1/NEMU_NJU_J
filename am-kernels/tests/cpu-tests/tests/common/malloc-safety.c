#include "trap.h"
#include <stdint.h>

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
    check(large[65535] == 0x5a);

    large = realloc(large, 131072);
    check(large != NULL && large[65535] == 0x5a);
    check(realloc(large, 0) == NULL);
#endif

    return 0;
}
