#include "trap.h"

// Native libc may allocate before main. Only replace the heap in a fresh
// freestanding guest where this test is the allocator's first caller.
#ifndef __ISA_NATIVE__
static _Alignas(16) uint8_t arena[4096 + 32];

static void check_bytes(const uint8_t *p, size_t size, uint8_t value)
{
    for (size_t i = 0; i < size; i++)
    {
        check(p[i] == value);
    }
}

static void check_recovery(void)
{
    // This only fits after the allocator has recovered nearly the entire heap.
    void *whole = malloc(4064);
    check(whole != NULL && (uintptr_t)whole % 16 == 0);
    check(malloc(32) == NULL);
    free(whole);
}

static void check_small_blocks(void)
{
    // The same small-object working set must fit in 4 KiB on both ABIs.
    // Fill the entire payload so even the smallest free-list links get overwritten.
    enum { COUNT = 85 };
    uint8_t *small[COUNT];
    uint8_t *large[COUNT];
    for (unsigned i = 0; i < COUNT; i++)
    {
        small[i] = malloc(8);
        large[i] = malloc(24);
        check(small[i] && large[i]);
        memset(small[i], i, 8);
        memset(large[i], i + 1, 24);
    }

    // The unaligned arena holds exactly 85 pairs of 16- and 32-byte blocks.
    check(malloc(1) == NULL);
    for (unsigned i = 0; i < COUNT; i++)
    {
        check_bytes(small[i], 8, i);
        free(small[i]);
    }

    for (unsigned i = 0; i < COUNT; i++)
    {
        check_bytes(large[i], 24, i + 1);
        free(large[i]);
    }

    check_recovery();
}

static void check_heap_stats(void)
{
    void *left = malloc(128);
    void *guard = malloc(64);
    check(left && guard);
    size_t capacity = klib_malloc_capacity(left);
    check(capacity >= 128 && capacity < 144);

    KlibHeapStats tail = klib_heap_stats();
    check(tail.free_bytes == tail.largest_free && tail.free_bytes > capacity);
    free(left);

    KlibHeapStats split = klib_heap_stats();
    check(split.free_bytes == tail.free_bytes + capacity);
    check(split.largest_free == tail.largest_free);
    free(guard);

    KlibHeapStats merged = klib_heap_stats();
    check(merged.free_bytes == merged.largest_free && merged.free_bytes > split.free_bytes);
    check_recovery();
}

static void check_coalescing(void)
{
    void *left = malloc(1000);
    void *middle = malloc(1000);
    void *right = malloc(1000);
    uint8_t *guard = malloc(900);
    check(left && middle && right && guard);
    memset(guard, 0x5a, 900);

    free(left);
    free(right);
    check(malloc(2000) == NULL);
    free(middle);

    // Neither neighbour alone is sufficient. Reuse must also clear the old
    // free-list links and any previous user data in the calloc payload.
    uint8_t *merged = calloc(3, 1000);
    check(merged != NULL);
    check_bytes(merged, 3000, 0);
    check_bytes(guard, 900, 0x5a);
    free(guard);
    free(merged);
    check_recovery();
}

static void check_bin_search(void)
{
    // Isolate two holes in the same (1 KiB, 2 KiB] class. The smaller one is
    // at the head, so the first request must unlink a non-head block.
    void *large = malloc(1536);
    void *guard = malloc(16);
    void *small = malloc(1152);
    void *end = malloc(16);
    check(large && guard && small && end);
    uintptr_t large_addr = (uintptr_t)large;
    uintptr_t small_addr = (uintptr_t)small;
    free(large);
    free(small);

    large = malloc(1536);
    small = malloc(1152);
    check((uintptr_t)large == large_addr && (uintptr_t)small == small_addr);

    // Reverse the free order. Splitting the first usable block here would
    // strand the next 1536-byte request despite an exact fit behind it.
    free(small);
    free(large);
    small = malloc(1152);
    large = malloc(1536);
    check(small && large);
    free(large);
    free(end);
    free(guard);
    check(realloc(small, 0) == NULL);
    check_recovery();
}

static void check_resize(void)
{
    uint8_t *p = malloc(1024);
    void *gap = malloc(1024);
    void *guard = malloc(1024);
    check(p && gap && guard);
    memset(p, 0xab, 1024);
    free(gap);

    uintptr_t original = (uintptr_t)p;
    p = realloc(p, 1600);
    check((uintptr_t)p == original);
    check_bytes(p, 1024, 0xab);
    check(realloc(p, 4096) == NULL);
    check_bytes(p, 1024, 0xab);

    // The split tail must coalesce with the remaining part of the gap.
    p = realloc(p, 64);
    check((uintptr_t)p == original);
    void *barrier = malloc(1800);
    check(barrier != NULL);

    p = realloc(p, 512);
    check(p != NULL && (uintptr_t)p != original);
    check_bytes(p, 64, 0xab);
    free(p);
    free(guard);
    free(barrier);
    check_recovery();
}

static void check_mixed_allocations(void)
{
    // Repeating the same sequence makes failures reproducible on every ISA.
    struct
    {
        uint8_t *ptr;
        size_t size;
    } slots[32] = {0};
    uint32_t state = 1;

    for (int i = 0; i < 3000; i++)
    {
        state = state * 1664525u + 1013904223u;
        unsigned index = state >> 27;
        uint8_t *old = slots[index].ptr;
        size_t old_size = slots[index].size;
        uint8_t pattern = index + 1;
        check_bytes(old, old_size, pattern);

        if (old && (state & 1))
        {
            free(old);
            slots[index].ptr = NULL;
            slots[index].size = 0;
            continue;
        }

        size_t size = 1 + ((state >> 8) & 511);
        uint8_t *p = realloc(old, size);
        if (p == NULL)
        {
            check_bytes(old, old_size, pattern);
            continue;
        }

        check((uintptr_t)p % 16 == 0);
        check_bytes(p, old_size < size ? old_size : size, pattern);
        memset(p, pattern, size);
        slots[index].ptr = p;
        slots[index].size = size;
    }

    for (size_t i = 0; i < LENGTH(slots); i++)
    {
        check_bytes(slots[i].ptr, slots[i].size, i + 1);
        free(slots[i].ptr);
    }

    check_recovery();
}
#endif

int main()
{
#ifndef __ISA_NATIVE__
    heap = RANGE(NULL, NULL);
    check(malloc(1) == NULL);
    heap = RANGE(arena + 9, arena + 10);
    check(malloc(1) == NULL);
    heap = RANGE(UINTPTR_MAX - 4, UINTPTR_MAX);
    check(malloc(1) == NULL);
#if UINTPTR_MAX > UINT32_MAX
    // An unrepresentable span must be rejected before touching any metadata.
    heap = RANGE(arena, (uintptr_t)arena + (uintptr_t)UINT32_MAX + 4096);
    check(malloc(1) == NULL);
#endif

    // Both bounds are intentionally unaligned. Keep canaries outside them.
    memset(arena, 0xcd, sizeof(arena));
    heap = RANGE(arena + 9, arena + 4113);
    check_small_blocks();
    check_heap_stats();
    check_coalescing();
    check_bin_search();
    check_resize();
    check_mixed_allocations();
    check_bytes(arena, 9, 0xcd);
    check_bytes(arena + 4113, sizeof(arena) - 4113, 0xcd);
#endif
    return 0;
}
