#include <klib.h>

#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)

// Single-threaded, non-reentrant allocator. From the first allocation onwards
// the AM heap must remain fixed and exclusively owned by klib.
typedef struct Block
{
    // Boundary tag: zero at the start of the heap or after an allocated
    // block. Otherwise this is the distance back to the previous free block.
    size_t prev_free_size;
    size_t size_flags;
} Block;

// These links occupy the payload only while the block is free. prev_link
// points to the pointer naming this block (either the bin head or a next
// field), so removal needs neither a size-class lookup nor a head case.
typedef struct
{
    Block **prev_link;
    Block *next;
} FreeLinks;

#define ALIGNMENT ((size_t)16)
#define ALLOCATED ((size_t)1)
#define MIN_BLOCK_SIZE ROUNDUP(sizeof(Block) + sizeof(FreeLinks), ALIGNMENT)

static_assert((ALIGNMENT & (ALIGNMENT - 1)) == 0);
static_assert(sizeof(Block) <= ALIGNMENT);

// Exact sizes up to 128 bytes, then (128, 256], (256, 512], ... up to
// 64 KiB. Larger blocks share the final bin, including a typical heap tail.
#define SMALL_MAX 128
#define SMALL_BINS ((SMALL_MAX - MIN_BLOCK_SIZE) / ALIGNMENT + 1)
#define RANGE_BINS 9
#define LAST_BIN (SMALL_BINS + RANGE_BINS)

static Block *bins[LAST_BIN + 1];
static size_t first_bin = LAST_BIN;
static uintptr_t heap_limit;

// Payloads must be aligned even on RV32, where a header is only 8 bytes.
// init_heap checks for overflow before computing this address.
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

    // Skip the lower half of the range bins for page-sized requests.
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
// Opt in to a linear walk after each change when diagnosing corruption.
// Count free blocks independently to catch missing links and bound cycles.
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
        assert(block->prev_free_size == prev_free_size);
        if (block->size_flags & ALLOCATED)
        {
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
        Block **link = &bins[i];
        while (*link)
        {
            Block *block = *link;
            assert(free_count > 0 && i >= first_bin);
            assert((uintptr_t)block >= (uintptr_t)heap.start && (uintptr_t)block <= heap_limit - MIN_BLOCK_SIZE);
            assert(((uintptr_t)block + sizeof(Block)) % ALIGNMENT == 0);
            assert(!(block->size_flags & ALLOCATED) && bin_index(block_size(block)) == i);
            assert(links(block)->prev_link == link);
            link = &links(block)->next;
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
    FreeLinks *node = links(block);
    *node->prev_link = node->next;
    if (node->next)
    {
        links(node->next)->prev_link = node->prev_link;
    }
}

// Adjacent free blocks are always coalesced before insertion. This makes
// both neighbours allocated (or absent) and bounds merging to two unlinks.
static void insert_free(Block *block, size_t size)
{
    block->prev_free_size = 0;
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

    Block **head = &bins[index];
    FreeLinks *node = links(block);
    node->prev_link = head;
    node->next = *head;
    if (*head)
    {
        links(*head)->prev_link = &node->next;
    }

    *head = block;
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
    if (first >= end || end - first < needed)
    {
        return false;
    }

    size_t size = ROUNDDOWN(end - first, ALIGNMENT);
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

    size_t size = ROUNDUP(bytes + sizeof(Block), ALIGNMENT);
    return size < MIN_BLOCK_SIZE ? MIN_BLOCK_SIZE : size;
}

// The caller owns the whole span and has detached any free blocks in it.
// Preserve the left boundary tag: realloc can have a free predecessor.
static void allocate_span(Block *block, size_t available, size_t needed)
{
    size_t remainder = available - needed;
    if (remainder >= MIN_BLOCK_SIZE)
    {
        block->size_flags = needed | ALLOCATED;
        insert_free(block_after(block, needed), remainder);
    }
    else
    {
        block->size_flags = available | ALLOCATED;
        Block *after = block_after(block, available);
        if (after)
        {
            after->prev_free_size = 0;
        }
    }

    check_heap();
}

void *malloc(size_t bytes)
{
    size_t needed = request_size(bytes);
    if (!needed || (!heap_limit && !init_heap(needed)))
    {
        return NULL;
    }

    // All bins below first_bin are empty. Advance this lower bound lazily
    // to avoid scanning empty bins on every allocation from the heap tail.
    size_t index = bin_index(needed);
    if (index < first_bin)
    {
        index = first_bin;
    }

    for (size_t i = index; i < LENGTH(bins); i++)
    {
        for (Block *block = bins[i]; block; block = links(block)->next)
        {
            size_t size = block_size(block);
            if (size >= needed)
            {
                unlink_free(block);
                allocate_span(block, size, needed);
                return block + 1;
            }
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
        for (Block *block = bins[i]; block; block = links(block)->next)
        {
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
    if (needed <= size && size - needed < MIN_BLOCK_SIZE)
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
