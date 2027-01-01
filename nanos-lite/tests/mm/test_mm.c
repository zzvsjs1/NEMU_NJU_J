#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Exercise the real allocator without AM hardware or the full process layer.
#define PGSIZE 4096u
#define NANOS_MAX_MAPPINGS 64
#define NANOS_STACK_RESERVED (9u * PGSIZE)
#define MMAP_READ 1
#define MMAP_WRITE 2
#define Log(...) ((void)0)

typedef struct
{
    void *start;
    void *end;
} Area;

typedef struct
{
    Area area;
    void *ptr;
} AddrSpace;

typedef struct
{
    uintptr_t start;
    size_t length;
} NanosMapping;

typedef union PCB PCB;

union PCB
{
    struct
    {
        AddrSpace as;
        uintptr_t max_brk;
        NanosMapping mappings[NANOS_MAX_MAPPINGS];
    };
};

static _Alignas(PGSIZE) unsigned char page_pool[14u * PGSIZE];
Area heap;
PCB *current;

static void map(AddrSpace *address_space, void *virtual_address, void *physical_address, int protection)
{
    (void)address_space;
    (void)virtual_address;
    (void)physical_address;
    (void)protection;
}

void mm_flush_translations(void)
{
}

int nanos_pagewalk_can_map_user_page(void *root, uintptr_t address)
{
    (void)root;
    (void)address;
    return 1;
}

#include "../../src/mm.c"

static void reset_allocator(void)
{
    memset(page_pool, 0xa5, sizeof(page_pool));
    heap = (Area){.start = page_pool, .end = page_pool + sizeof(page_pool)};
    current = NULL;
    init_mm();

    // The first page stores references for the remaining thirteen pages.
    assert(free_page_count() == 13);
}

static void test_contiguous_run_crossing_search_boundary(void)
{
    reset_allocator();

    unsigned char *first_ten = new_page(10);
    assert(first_ten != NULL);

    free_page(first_ten);
    free_page(first_ten + PGSIZE);

    void *last_three = new_page(3);
    assert(last_three == first_ten + 10u * PGSIZE);

    free_page(first_ten + 2u * PGSIZE);
    const size_t free_before = free_page_count();

    // Pages 0..2 are now the only free three-page run. search_start is 2,
    // so a correct circular search must join pages 0..1 from its wrapped pass
    // to page 2 at the boundary. Stopping the second pass at that boundary
    // would reject the allocation even though three contiguous pages are free.
    void *wrapped_run = new_page(3);
    assert(wrapped_run == first_ten);
    assert(free_page_count() == free_before - 3);
}

static void test_references_delay_reuse(void)
{
    reset_allocator();

    void *retained = new_page(1);
    assert(retained != NULL);
    retain_page(retained);

    const size_t free_before = free_page_count();
    free_page(retained);
    assert(free_page_count() == free_before);

    void *next = new_page(1);
    assert(next == (unsigned char *)retained + PGSIZE);

    free_page(retained);
    assert(free_page_count() == free_before);
}

static void test_failed_allocation_preserves_count(void)
{
    reset_allocator();

    unsigned char *pages[13];

    for (size_t index = 0; index < 13; index++)
    {
        pages[index] = new_page(1);
        assert(pages[index] != NULL);
    }

    for (size_t index = 0; index < 13; index += 2)
    {
        free_page(pages[index]);
    }

    const size_t free_before = free_page_count();
    assert(free_before == 7);
    assert(new_page(2) == NULL);
    assert(free_page_count() == free_before);
}

static void test_page_table_and_brk_clear_reused_pages(void)
{
    reset_allocator();

    // Simulate a previous owner leaving non-zero bytes in the heap.
    unsigned char *prior = new_page(3);
    assert(prior != NULL);
    memset(prior, 0x7c, 3 * PGSIZE);
    free_page(prior);
    free_page(prior + PGSIZE);
    free_page(prior + 2 * PGSIZE);

    assert(pg_alloc(2 * PGSIZE) == prior);
    assert(prior[2 * PGSIZE] == 0x7c);

    PCB process = {0};
    process.as.area = (Area){.start = (void *)PGSIZE, .end = (void *)(32u * PGSIZE)};
    process.max_brk = PGSIZE;
    current = &process;
    assert(mm_brk(PGSIZE + 1) == 0);
    current = NULL;
    assert(free_page_count() == 10);

    for (size_t offset = 0; offset < 3 * PGSIZE; offset++)
    {
        assert(prior[offset] == 0);
    }

    assert(prior[3 * PGSIZE] == 0xa5);
}

/** @brief Verify that the shared mapping budget charges a full table at the 512-page boundary. */
static void test_mapping_page_budget(void)
{
    // The pool fits the reference array, 512 data pages, one full Sv39
    // table and four spare table pages exactly.
    static _Alignas(PGSIZE) unsigned char pool[(1 + 512 + 1 + 4) * PGSIZE];
    heap = (Area){.start = pool, .end = pool + sizeof(pool)};
    init_mm();
    assert(mm_mapping_pages_available(512 * PGSIZE));
    // Taking one page makes 512 fail while 511 still fits the smaller budget.
    assert(new_page(1) != NULL);
    assert(!mm_mapping_pages_available(512 * PGSIZE));
    assert(mm_mapping_pages_available(511 * PGSIZE));
}

static void test_invalid_counts_are_rejected(void)
{
    reset_allocator();

    const size_t free_before = free_page_count();
    assert(new_page(0) == NULL);
    assert(new_page(SIZE_MAX) == NULL);
    assert(free_page_count() == free_before);
}

int main(void)
{
    test_contiguous_run_crossing_search_boundary();
    test_references_delay_reuse();
    test_failed_allocation_preserves_count();
    test_page_table_and_brk_clear_reused_pages();
    test_mapping_page_budget();
    test_invalid_counts_are_rejected();
    puts("mm allocator tests passed");
    return 0;
}
