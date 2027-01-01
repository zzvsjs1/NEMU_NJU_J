#include <klib.h>

#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)

// Single-threaded, non-reentrant allocator. From the first allocation onwards
// the AM heap must remain fixed and exclusively owned by klib. Its aligned
// span must be less than 4 GiB, but its base address can be anywhere.
typedef struct Block
{
    union
    {
        // In a live block, the distance to a free predecessor, zero otherwise.
        uint32_t prev_free_size;
        // Immediate coalescing means a free block never needs the tag.
        uint32_t next;
    };
    uint32_t size_flags;
} Block;

// A free block's payload holds a pointer to its incoming link, either the
// bin head or the previous node's next field. This keeps removal O(1).
typedef struct
{
    uint32_t *prev_link;
} FreeLinks;

// C++ new can delegate ordinary requests directly to malloc. Keep block
// rounding and the threshold for over-aligned allocations in sync.
#define ALIGNMENT KLIB_MALLOC_ALIGNMENT
#define ALLOCATED ((size_t)1)
#define MIN_BLOCK_SIZE ROUNDUP(sizeof(Block) + sizeof(FreeLinks), ALIGNMENT)

static_assert((ALIGNMENT & (ALIGNMENT - 1)) == 0);
// Any non-empty aligned remainder can hold a free block, including on RV64.
static_assert(MIN_BLOCK_SIZE == ALIGNMENT);

// Exact 16-byte classes through 256 bytes avoid splitting a larger block
// while an exact fit is available. Double the class width up to 64 KiB.
#define SMALL_MAX 256
#define SMALL_BINS ((SMALL_MAX - MIN_BLOCK_SIZE) / ALIGNMENT + 1)
#define RANGE_BINS 8
#define LAST_BIN (SMALL_BINS + RANGE_BINS)
#define FIT_CANDIDATES 16

static uint32_t bins[LAST_BIN + 1];
static size_t first_bin = LAST_BIN;
static uintptr_t heap_limit;

/**
 * @brief Decode a free-list link relative to the exclusive heap limit.
 * @pre The offset is non-zero. The limit lies outside the heap, so zero can represent an empty link.
 */
static Block *block_at(size_t offset)
{
    return (Block *)(heap_limit - offset);
}

/**
 * @brief Locate the first header so that the following payload satisfies KLIB_MALLOC_ALIGNMENT.
 * @pre Heap initialisation has checked that rounding the address cannot overflow.
 */
static uintptr_t first_block_address(void)
{
    return ROUNDUP((uintptr_t)heap.start + sizeof(Block), ALIGNMENT) - sizeof(Block);
}

static size_t bin_index(size_t size)
{
    if (size <= SMALL_MAX)
    {
        return (size - MIN_BLOCK_SIZE) / ALIGNMENT;
    }

    if (size > (SMALL_MAX << RANGE_BINS))
    {
        return LAST_BIN;
    }

    // Skip the lower half of the range bins for larger requests.
    size_t offset = size > (SMALL_MAX << (RANGE_BINS / 2)) ? RANGE_BINS / 2 : 0;
    size_t index = SMALL_BINS + offset;
    for (size_t upper = (SMALL_MAX * 2) << offset; size > upper; upper *= 2)
    {
        index++;
    }

    return index;
}

static size_t block_size(const Block *block)
{
    return block->size_flags & ~ALLOCATED;
}

static Block *block_after(Block *block, size_t size)
{
    uintptr_t end = (uintptr_t)block + size;
    return end == heap_limit ? NULL : (Block *)end;
}

static FreeLinks *links(Block *block)
{
    return (FreeLinks *)(block + 1);
}

#if defined(KLIB_HEAP_CHECK) && !defined(NDEBUG)
/**
 * @brief Cross-check physical blocks and free lists after a change in diagnostic builds.
 * @note The independent count of free blocks bounds traversal even if the links form a cycle.
 */
static void check_heap(void)
{
    uintptr_t cursor = first_block_address();
    size_t prev_free_size = 0;
    size_t free_count = 0;
    while (cursor < heap_limit)
    {
        Block *block = (Block *)cursor;
        size_t size = block_size(block);
        assert(size >= MIN_BLOCK_SIZE && size % ALIGNMENT == 0 && size <= heap_limit - cursor);
        if (block->size_flags & ALLOCATED)
        {
            assert(block->prev_free_size == prev_free_size);
            prev_free_size = 0;
        }
        else
        {
            assert(prev_free_size == 0);
            prev_free_size = size;
            free_count++;
        }

        cursor += size;
    }

    for (size_t i = 0; i < LENGTH(bins); i++)
    {
        uint32_t *link = &bins[i];
        while (*link)
        {
            Block *block = block_at(*link);
            assert(free_count > 0 && i >= first_bin);
            assert((uintptr_t)block >= (uintptr_t)heap.start && (uintptr_t)block <= heap_limit - MIN_BLOCK_SIZE);
            assert(((uintptr_t)block + sizeof(Block)) % ALIGNMENT == 0);
            assert(!(block->size_flags & ALLOCATED) && bin_index(block_size(block)) == i);
            assert(links(block)->prev_link == link);
            link = &block->next;
            free_count--;
        }
    }

    assert(free_count == 0);
}
#else
#define check_heap() ((void)0)
#endif

static void unlink_free(Block *block)
{
    uint32_t *incoming = links(block)->prev_link;
    *incoming = block->next;
    if (block->next)
    {
        links(block_at(block->next))->prev_link = incoming;
    }
}

/**
 * @brief Link a fully coalesced span into its size class.
 * @pre Both neighbours are allocated or absent, keeping the next merge bounded to two unlinks.
 */
static void insert_free(Block *block, size_t size)
{
    block->size_flags = size;
    Block *after = block_after(block, size);
    if (after)
    {
        after->prev_free_size = size;
    }

    size_t index = bin_index(size);
    if (index < first_bin)
    {
        first_bin = index;
    }

    uint32_t *head = &bins[index];
    links(block)->prev_link = head;
    block->next = *head;
    if (*head)
    {
        links(block_at(*head))->prev_link = &block->next;
    }

    *head = heap_limit - (uintptr_t)block;
}

static bool init_heap(size_t needed)
{
    // Native startup can call malloc before AM has supplied a heap. Leave
    // the allocator uninitialised on failure so that a later call can retry.
    uintptr_t start = (uintptr_t)heap.start;
    uintptr_t end = (uintptr_t)heap.end;
    if (!start || start > UINTPTR_MAX - sizeof(Block) - (ALIGNMENT - 1))
    {
        return false;
    }

    uintptr_t first = first_block_address();
    if (first >= end)
    {
        return false;
    }

    // The entire span must fit a 32-bit byte count, including when all
    // blocks coalesce. Keep addresses and request arithmetic full width.
    size_t size = ROUNDDOWN(end - first, ALIGNMENT);
    if (size < needed || size > UINT32_MAX)
    {
        return false;
    }

    heap_limit = first + size;
    insert_free((Block *)first, size);
    return true;
}

static size_t request_size(size_t bytes)
{
    if (!bytes || bytes > SIZE_MAX - sizeof(Block) - (ALIGNMENT - 1))
    {
        return 0;
    }

    return ROUNDUP(bytes + sizeof(Block), ALIGNMENT);
}

/**
 * @brief Commit an allocation and return any aligned remainder to the free lists.
 * @pre The caller has detached all free blocks in the span.
 * @note Preserve the left boundary tag because realloc may have a free predecessor.
 */
static inline void allocate_span(Block *block, size_t available, size_t needed)
{
    block->size_flags = needed | ALLOCATED;
    Block *after = block_after(block, needed);
    if (available > needed)
    {
        insert_free(after, available - needed);
    }
    else if (after)
    {
        after->prev_free_size = 0;
    }

    check_heap();
}

static inline void *take_block(Block *block, size_t available, size_t needed)
{
    unlink_free(block);
    // Restore the boundary tag. Eager coalescing guarantees that the
    // physical predecessor of a free block cannot itself be free.
    block->prev_free_size = 0;
    allocate_span(block, available, needed);
    return block + 1;
}

void *malloc(size_t bytes)
{
    size_t needed = request_size(bytes);
    if (!needed || (!heap_limit && !init_heap(needed)))
    {
        return NULL;
    }

    // A direct hit on an exact-size bin needs neither a search nor a split.
    size_t index = bin_index(needed);
    if (index < SMALL_BINS && bins[index])
    {
        return take_block(block_at(bins[index]), needed, needed);
    }

    // All bins below first_bin are empty. Advance this lower bound lazily
    // to avoid scanning empty bins on every allocation from the heap tail.
    if (index < first_bin)
    {
        index = first_bin;
    }

    for (size_t i = index; i < LENGTH(bins); i++)
    {
        // Never stop before the first fit. Once one is found in a range
        // bin, limit the search for a closer fit to keep long lists cheap.
        Block *best = NULL;
        size_t best_size = SIZE_MAX;
        unsigned remaining = FIT_CANDIDATES;
        for (size_t offset = bins[i]; offset; offset = block_at(offset)->next)
        {
            Block *block = block_at(offset);
            size_t size = block_size(block);
            if (size >= needed && size < best_size)
            {
                best = block;
                best_size = size;
                if (size == needed || i < SMALL_BINS)
                {
                    break;
                }
            }

            if (best && --remaining == 0)
            {
                break;
            }
        }

        if (best)
        {
            return take_block(best, best_size, needed);
        }

        if (!bins[i] && i == first_bin)
        {
            first_bin++;
        }
    }

    return NULL;
}

static Block *allocated_block(void *ptr)
{
    assert(heap_limit && (uintptr_t)ptr >= (uintptr_t)heap.start + sizeof(Block));
    assert((uintptr_t)ptr < heap_limit && (uintptr_t)ptr % ALIGNMENT == 0);
    Block *block = (Block *)ptr - 1;
    assert(block->size_flags & ALLOCATED);
    return block;
}

size_t klib_malloc_capacity(void *ptr)
{
    return block_size(allocated_block(ptr)) - sizeof(Block);
}

KlibHeapStats klib_heap_stats(void)
{
    // Walk only free blocks on demand. The allocation paths need no counters.
    KlibHeapStats stats = {0};
    for (size_t i = first_bin; i < LENGTH(bins); i++)
    {
        for (size_t offset = bins[i]; offset; offset = block_at(offset)->next)
        {
            Block *block = block_at(offset);
            size_t payload = block_size(block) - sizeof(Block);
            stats.free_bytes += payload;
            if (payload > stats.largest_free)
            {
                stats.largest_free = payload;
            }
        }
    }

    return stats;
}

void free(void *ptr)
{
    if (!ptr)
    {
        return;
    }

    Block *block = allocated_block(ptr);
    size_t size = block_size(block);
    Block *after = block_after(block, size);
    if (after && !(after->size_flags & ALLOCATED))
    {
        unlink_free(after);
        size += block_size(after);
    }

    if (block->prev_free_size)
    {
        // Invalidate the old header even when merging into the left block.
        block->size_flags &= ~ALLOCATED;
        size += block->prev_free_size;
        block = (Block *)((uintptr_t)block - block->prev_free_size);
        unlink_free(block);
    }

    insert_free(block, size);
    check_heap();
}

void *calloc(size_t count, size_t size)
{
    if (count && size > SIZE_MAX / count)
    {
        return NULL;
    }

    size_t bytes = count * size;
    void *ptr = malloc(bytes);
    if (ptr)
    {
        memset(ptr, 0, bytes);
    }

    return ptr;
}

void *realloc(void *ptr, size_t bytes)
{
    if (!ptr)
    {
        return malloc(bytes);
    }

    if (!bytes)
    {
        free(ptr);
        return NULL;
    }

    size_t needed = request_size(bytes);
    if (!needed)
    {
        return NULL;
    }

    Block *block = allocated_block(ptr);
    size_t size = block_size(block);
    if (needed == size)
    {
        return ptr;
    }

    // Include a free successor even when shrinking, so the split tail
    // cannot leave two adjacent free blocks. Commit only once it fits.
    Block *after = block_after(block, size);
    bool next_free = after && !(after->size_flags & ALLOCATED);
    size_t available = size + (next_free ? block_size(after) : 0);
    if (available >= needed)
    {
        if (next_free)
        {
            unlink_free(after);
        }

        allocate_span(block, available, needed);
        return ptr;
    }

    // Only growth reaches this path. Failure leaves the old allocation live.
    void *replacement = malloc(bytes);
    if (replacement)
    {
        memcpy(replacement, ptr, size - sizeof(Block));
        free(ptr);
    }

    return replacement;
}

#endif
