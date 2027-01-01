#include <memory.h>
#include <proc.h>
#include "pagewalk.h"

// Each live page has one reference per owner. A memory file retains its
// backing pages independently of any process mapping them.
static uint16_t *page_refs;
static uintptr_t page_start;
static size_t page_count;
static size_t available_pages;
static size_t peak_pages;
static size_t search_start;

static uintptr_t page_round_up(uintptr_t value)
{
    return (value + PGSIZE - 1u) & ~(uintptr_t)(PGSIZE - 1u);
}

void *new_page(size_t count)
{
    if (count == 0 || count > available_pages)
    {
        return NULL;
    }

    size_t begin = search_start;

    for (int pass = 0; pass < 2; pass++)
    {
        size_t run = 0;

        for (size_t index = begin; index < page_count; index++)
        {
            run = page_refs[index] == 0 ? run + 1 : 0;

            if (run == count)
            {
                const size_t first = index + 1 - count;

                for (size_t i = first; i <= index; i++)
                {
                    page_refs[i] = 1;
                }

                available_pages -= count;
                size_t used = page_count - available_pages;
                if (used > peak_pages)
                {
                    peak_pages = used;
                }

                search_start = index + 1;
                return (void *)(page_start + first * PGSIZE);
            }
        }

        if (begin == 0)
        {
            break;
        }

        // Restart across the complete array. Limiting this pass to the pages
        // before search_start would split a physically contiguous free run at
        // that search boundary and could reject an allocation that fits.
        begin = 0;
    }

    return NULL;
}

static size_t page_index(void *page)
{
    const uintptr_t address = (uintptr_t)page;

    assert(address >= page_start);
    assert((address - page_start) % PGSIZE == 0);
    const size_t index = (address - page_start) / PGSIZE;
    assert(index < page_count && page_refs[index] != 0);
    return index;
}

void retain_page(void *page)
{
    const size_t index = page_index(page);
    assert(page_refs[index] < UINT16_MAX);
    page_refs[index]++;
}

void free_page(void *page)
{
    if (page == NULL)
    {
        return;
    }

    const size_t index = page_index(page);

    if (--page_refs[index] == 0)
    {
        available_pages++;

        if (index < search_start)
        {
            search_start = index;
        }
    }
}

size_t peak_page_count(void)
{
    return peak_pages;
}

size_t free_page_count(void)
{
    return available_pages;
}

bool mm_mapping_pages_available(size_t bytes)
{
    assert(bytes % PGSIZE == 0);

    // A 4 KiB table holds 512 Sv39 PTEs or 1024 32-bit PTEs. Charge one
    // table per full group of 512 pages. Four spare pages cover partial
    // tables at both ends and the upper level of the 1 GiB Sv39 user range.
    // AM allocates missing tables inside map(), where failure is fatal.
    const size_t min_entries = PGSIZE / sizeof(uint64_t);
    const size_t spare_tables = 4;
    const size_t pages = bytes / PGSIZE;
    return pages + pages / min_entries + spare_tables <= free_page_count();
}

/**
 * @brief Provide zeroed physical pages for AM page tables and heap growth.
 * @pre The caller has ensured a contiguous run for the positive, page-aligned byte count.
 */
static void *pg_alloc(int bytes)
{
    assert(bytes > 0 && bytes % PGSIZE == 0);

    // Page boundaries are naturally aligned on all four targets. Clear
    // whole words before exposing a reused page. The byte loop in klib
    // otherwise holds up every runnable thread during large brk calls.
    typedef uintptr_t PageWord __attribute__((__may_alias__));
    _Static_assert(PGSIZE % sizeof(PageWord) == 0, "A page must contain whole words");
    PageWord *page = new_page((size_t)bytes / PGSIZE);
    assert(page != NULL);

    for (size_t word = 0; word < (size_t)bytes / sizeof(*page); word++)
    {
        page[word] = 0;
    }

    return page;
}

/**
 * @brief Extend the current heap to an absolute byte address, mapping only new pages.
 * @param brk Requested break. A lower or equal value leaves the existing heap intact.
 * @return Zero for success or a no-op, or -1 if the extension cannot be mapped.
 */
int mm_brk(uintptr_t brk)
{
    if (brk == 0 || current == NULL || brk <= current->max_brk)
    {
        return 0;
    }

    // The break is byte-granular. The old last page already covers any
    // growth up to its end, so the first new mapping starts at that boundary.
    const uintptr_t begin = page_round_up(current->max_brk);
    const uintptr_t end = page_round_up(brk);
    const uintptr_t stack_base = (uintptr_t)current->as.area.end - NANOS_STACK_RESERVED;

    if (brk < (uintptr_t)current->as.area.start || brk > stack_base || end < brk)
    {
        return -1;
    }

    // A thread's guard has no PTE. Check reservations as well as page tables.
    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        const NanosMapping *mapping = &current->mappings[i];

        if (mapping->length != 0 && begin < mapping->start + mapping->length && end > mapping->start)
        {
            return -1;
        }
    }

    if (!mm_mapping_pages_available(end - begin))
    {
        return -1;
    }

    // Check the whole extension before allocating. On x86 even an empty
    // leaf beneath a borrowed supervisor directory belongs to the kernel.
    for (uintptr_t address = begin; address < end; address += PGSIZE)
    {
        if (!nanos_pagewalk_can_map_user_page(current->as.ptr, address))
        {
            return -1;
        }
    }

    for (uintptr_t address = begin; address < end; address += PGSIZE)
    {
        void *page = pg_alloc(PGSIZE);
        map(&current->as, (void *)address, page, MMAP_READ | MMAP_WRITE);
    }

    current->max_brk = brk;
    mm_flush_translations();
    return 0;
}

/**
 * @brief Initialise page accounting before AM can allocate its first page table.
 * @pre The AM heap is exclusively available to the kernel.
 */
void init_mm(void)
{
    // Nanos owns the entire AM heap, including during early boot. Calling
    // klib malloc would place its block headers over the page references.
    // AM page tables must use the pg_alloc/free_page callbacks below.
    const uintptr_t begin = page_round_up((uintptr_t)heap.start);
    const uintptr_t end = (uintptr_t)heap.end & ~(uintptr_t)(PGSIZE - 1u);
    assert(end > begin);

    // Size the uint16_t reference table for the full span, then exclude
    // its own pages. Only page_start and above can be handed to callers.
    const size_t maximum_pages = (end - begin) / PGSIZE;
    page_refs = (uint16_t *)begin;
    page_start = page_round_up(begin + maximum_pages * sizeof(*page_refs));
    page_count = (end - page_start) / PGSIZE;
    available_pages = page_count;
    peak_pages = 0;
    search_start = 0;
    memset(page_refs, 0, maximum_pages * sizeof(*page_refs));
    Log("physical allocator: %zu pages starting at %p", page_count, (void *)page_start);

#ifdef HAS_VME
    vme_init(pg_alloc, free_page);
#endif
}
