#define _POSIX_C_SOURCE 200112L

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../src/pagewalk.h"

#ifndef PAGEWALK_TEST_MODE
#define PAGEWALK_TEST_MODE 64
#endif

#define CHECK(cond) \
    do \
    { \
        if (!(cond)) \
        { \
            printf("check failed at line %d: %s\n", __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

enum
{
    PAGE_SIZE = 4096,
    PTE_V = 0x001,
    PTE_R = 0x002,
    PTE_W = 0x004,
    PTE_X = 0x008,
    PTE_U = 0x010,
    PTE_A = 0x040,
    PTE_D = 0x080,
    X86_PTE_P = 0x001,
    X86_PTE_W = 0x002,
    X86_PTE_U = 0x004,
};

static uint8_t root_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint8_t level1_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint8_t level0_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint8_t leaf_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));

static void clear_pages(void)
{
    memset(root_page, 0, sizeof(root_page));
    memset(level1_page, 0, sizeof(level1_page));
    memset(level0_page, 0, sizeof(level0_page));
    memset(leaf_page, 0, sizeof(leaf_page));
}

/* Exercise the same ownership and traversal contract with each real page-table
 * format. These extra pages model a private user subtree and a borrowed kernel
 * subtree; the release callback records ownership without freeing static data.
 */
#if PAGEWALK_TEST_MODE == 64
typedef uint64_t TestPte;
#else
typedef uint32_t TestPte;
#endif

static uint8_t other_leaf_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint8_t kernel_level1_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint8_t kernel_level0_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint8_t kernel_leaf_page[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));

static TestPte make_test_pte(void *page, int leaf, int writable)
{
#if PAGEWALK_TEST_MODE == 320
    return (TestPte)(uintptr_t)page | 0x2u | (leaf && writable ? 0x4u : 0u);
#elif PAGEWALK_TEST_MODE == 86
    (void)leaf;
    return (TestPte)(uintptr_t)page | X86_PTE_P | X86_PTE_U | (writable ? X86_PTE_W : 0u);
#else
    return (TestPte)(((uint64_t)(uintptr_t)page >> 12) << 10) | PTE_V |
           (leaf ? PTE_R | PTE_U | PTE_A | (writable ? PTE_W | PTE_D : 0u) : 0u);
#endif
}

static int prepare_owned_and_borrowed_subtrees(void)
{
    clear_pages();
    memset(other_leaf_page, 0, sizeof(other_leaf_page));
    memset(kernel_level1_page, 0, sizeof(kernel_level1_page));
    memset(kernel_level0_page, 0, sizeof(kernel_level0_page));
    memset(kernel_leaf_page, 0, sizeof(kernel_leaf_page));

#if PAGEWALK_TEST_MODE != 64
    CHECK((uintptr_t)root_page <= UINT32_MAX);
    CHECK((uintptr_t)level1_page <= UINT32_MAX);
    CHECK((uintptr_t)level0_page <= UINT32_MAX);
    CHECK((uintptr_t)leaf_page <= UINT32_MAX);
    CHECK((uintptr_t)other_leaf_page <= UINT32_MAX);
    CHECK((uintptr_t)kernel_level1_page <= UINT32_MAX);
    CHECK((uintptr_t)kernel_level0_page <= UINT32_MAX);
    CHECK((uintptr_t)kernel_leaf_page <= UINT32_MAX);
#endif

    TestPte *root = (TestPte *)root_page;
    TestPte *user_leaves = (TestPte *)level0_page;
    TestPte *kernel_leaves = (TestPte *)kernel_level0_page;

#if PAGEWALK_TEST_MODE == 64
    TestPte *user_middle = (TestPte *)level1_page;
    TestPte *kernel_middle = (TestPte *)kernel_level1_page;

    root[1] = make_test_pte(user_middle, 0, 0);
    user_middle[0] = make_test_pte(user_leaves, 0, 0);
    root[2] = make_test_pte(kernel_middle, 0, 0);
    kernel_middle[0] = make_test_pte(kernel_leaves, 0, 0);
#else
    root[0x40000000u >> 22] = make_test_pte(user_leaves, 0, 1);
    root[0x80000000u >> 22] = make_test_pte(kernel_leaves, 0, 1);
#endif

    user_leaves[2] = make_test_pte(leaf_page, 1, 0);
    user_leaves[3] = make_test_pte(other_leaf_page, 1, 1);
    kernel_leaves[1] = make_test_pte(kernel_leaf_page, 1, 1);

#if PAGEWALK_TEST_MODE == 86
    /* protect() copies supervisor kernel directory entries into each root.
     * Their lack of U distinguishes borrowed tables from private user tables.
     */
    root[0x80000000u >> 22] &= ~X86_PTE_U;
    kernel_leaves[1] &= ~X86_PTE_U;
#endif

    kernel_leaf_page[0] = 0x5a;
    return 0;
}

typedef struct
{
    uintptr_t va[4];
    void *pa[4];
    int prot[4];
    size_t count;
    int stop_result;
} VisitLog;

static int record_visit(uintptr_t va, void *pa, int prot, void *opaque)
{
    VisitLog *log = opaque;
    CHECK(log->count < 4);

    const size_t index = log->count++;
    log->va[index] = va;
    log->pa[index] = pa;
    log->prot[index] = prot;
    return log->stop_result;
}

static int test_visit_preserves_ranges_permissions_and_stop(void)
{
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);
    VisitLog log = {0};

    CHECK(nanos_pagewalk_visit(root_page, 0x40000000u, 0x80000000u, record_visit, &log) == 0);
    CHECK(log.count == 2);
    CHECK(log.va[0] == 0x40002000u && log.pa[0] == leaf_page && log.prot[0] == 1);
    CHECK(log.va[1] == 0x40003000u && log.pa[1] == other_leaf_page && log.prot[1] == 3);

    log = (VisitLog){0};
    CHECK(nanos_pagewalk_visit(root_page, 0x40003000u, 0x40004000u, record_visit, &log) == 0);
    CHECK(log.count == 1 && log.va[0] == 0x40003000u);

    log = (VisitLog){0};
    CHECK(nanos_pagewalk_visit(root_page, 0x40004000u, 0x40004000u, record_visit, &log) == 0);
    CHECK(nanos_pagewalk_visit(root_page, 0x50000000u, 0x60000000u, record_visit, &log) == 0);
    CHECK(log.count == 0);
    CHECK(nanos_pagewalk_visit(root_page, 0x40004000u, 0x40000000u, record_visit, &log) == -1);
    CHECK(nanos_pagewalk_visit(root_page, 0x40000001u, 0x40001000u, record_visit, &log) == -1);

    log = (VisitLog){.stop_result = 17};
    CHECK(nanos_pagewalk_visit(root_page, 0x40000000u, 0x80000000u, record_visit, &log) == 17);
    CHECK(log.count == 1);
    return 0;
}

static int test_unmap_preserves_adjacent_and_borrowed_pages(void)
{
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);

    CHECK(nanos_pagewalk_unmap(root_page, 0x40002001u) == -1);
    CHECK(nanos_pagewalk_lookup_page(root_page, 0x40002000u) == leaf_page);
    CHECK(nanos_pagewalk_unmap(root_page, 0x40002000u) == 0);
    CHECK(nanos_pagewalk_lookup_page(root_page, 0x40002000u) == NULL);
    CHECK(nanos_pagewalk_lookup_page(root_page, 0x40003000u) == other_leaf_page);
    CHECK(nanos_pagewalk_lookup_page(root_page, 0x80001000u) == kernel_leaf_page);
    CHECK(nanos_pagewalk_unmap(root_page, 0x40002000u) == -1);
    CHECK(nanos_pagewalk_unmap(root_page, 0x50000000u) == -1);

    VisitLog log = {0};
    CHECK(nanos_pagewalk_visit(root_page, 0x40000000u, 0x80000000u, record_visit, &log) == 0);
    CHECK(log.count == 1 && log.pa[0] == other_leaf_page);
    return 0;
}

static void *released_pages[8];
static size_t released_count;

static void record_release(void *page)
{
    if (released_count < sizeof(released_pages) / sizeof(released_pages[0]))
    {
        released_pages[released_count] = page;
    }

    released_count++;
}

static size_t page_release_count(void *page)
{
    size_t count = 0;

    for (size_t index = 0; index < released_count && index < sizeof(released_pages) / sizeof(released_pages[0]); index++)
    {
        if (released_pages[index] == page)
        {
            count++;
        }
    }

    return count;
}

static int test_destroy_releases_owned_pages_and_preserves_kernel(void)
{
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);

    TestPte *root = (TestPte *)root_page;
    TestPte *user_leaves = (TestPte *)level0_page;
    const unsigned root_shift = PAGEWALK_TEST_MODE == 64 ? 30u : 22u;
    const TestPte borrowed_entry = root[0x80000000u >> root_shift];
    const TestPte borrowed_leaf = ((TestPte *)kernel_level0_page)[1];

    /* Two distinct mappings can own references to the same shared backing.
     * Destruction must drop both references, leaving the allocator to decide
     * when the physical page's final reference has disappeared.
     */
    user_leaves[4] = make_test_pte(other_leaf_page, 1, 1);
    released_count = 0;
    nanos_pagewalk_destroy(root_page, 0x40000000u, 0x80000000u, record_release);

    CHECK(page_release_count(leaf_page) == 1);
    CHECK(page_release_count(other_leaf_page) == 2);
    CHECK(page_release_count(level0_page) == 1);
    CHECK(page_release_count(root_page) == 1);

#if PAGEWALK_TEST_MODE == 64
    CHECK(page_release_count(level1_page) == 1);
    CHECK(released_count == 6);
#else
    CHECK(released_count == 5);
#endif

    CHECK(page_release_count(kernel_level1_page) == 0);
    CHECK(page_release_count(kernel_level0_page) == 0);
    CHECK(page_release_count(kernel_leaf_page) == 0);
    CHECK(root[0x40000000u >> root_shift] == 0);
    CHECK(root[0x80000000u >> root_shift] == borrowed_entry);
    CHECK(((TestPte *)kernel_level0_page)[1] == borrowed_leaf);
    CHECK(kernel_leaf_page[0] == 0x5a);

    /* Unmapping the last leaf leaves an empty private table. Its lifetime
     * still ends with the process, even though it owns no remaining data.
     */
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);
    CHECK(nanos_pagewalk_unmap(root_page, 0x40002000u) == 0);
    CHECK(nanos_pagewalk_unmap(root_page, 0x40003000u) == 0);
    released_count = 0;
    nanos_pagewalk_destroy(root_page, 0x40000000u, 0x80000000u, record_release);
    CHECK(page_release_count(leaf_page) == 0 && page_release_count(other_leaf_page) == 0);
    CHECK(page_release_count(level0_page) == 1 && page_release_count(root_page) == 1);
    return 0;
}

static int test_release_range_prunes_only_empty_tables(void)
{
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);
    released_count = 0;
    nanos_pagewalk_release_range(root_page, 0x40002000u, 0x40003000u, record_release);
    CHECK(page_release_count(leaf_page) == 1 && page_release_count(level0_page) == 0);
    CHECK(nanos_pagewalk_lookup_page(root_page, 0x40003000u) == other_leaf_page);

    nanos_pagewalk_release_range(root_page, 0x40003000u, 0x40004000u, record_release);
    CHECK(page_release_count(other_leaf_page) == 1 && page_release_count(level0_page) == 1);
#if PAGEWALK_TEST_MODE == 64
    CHECK(page_release_count(level1_page) == 1);
#endif
    CHECK(page_release_count(root_page) == 0 && page_release_count(kernel_leaf_page) == 0);
    CHECK(nanos_pagewalk_can_map_user_page(root_page, 0x40002000u) == 1);

    /* The same tables must not be reclaimed again at process exit. */
    nanos_pagewalk_destroy(root_page, 0x40000000u, 0x80000000u, record_release);
    CHECK(page_release_count(level0_page) == 1 && page_release_count(root_page) == 1);
    return 0;
}

static int test_pagewalk_lifetimes(void)
{
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);
    CHECK(nanos_pagewalk_can_map_user_page(root_page, 0x50000000u) == 1);
    CHECK(nanos_pagewalk_can_map_user_page(root_page, 0x40004000u) == 1);
    CHECK(nanos_pagewalk_can_map_user_page(root_page, 0x40002000u) == 0);
    CHECK(nanos_pagewalk_can_map_user_page(root_page, 0x40004001u) == 0);
    CHECK(nanos_pagewalk_can_map_user_page(NULL, 0x40004000u) == 0);

    CHECK(test_visit_preserves_ranges_permissions_and_stop() == 0);
    CHECK(test_unmap_preserves_adjacent_and_borrowed_pages() == 0);
    CHECK(test_destroy_releases_owned_pages_and_preserves_kernel() == 0);
    CHECK(test_release_range_prunes_only_empty_tables() == 0);
    return 0;
}

#if PAGEWALK_TEST_MODE == 64

static uint64_t make_rv_pte(void *page, uint64_t flags)
{
    return (((uint64_t)(uintptr_t)page >> 12) << 10) | flags;
}

static int test_sv39_lookup_returns_leaf_physical_page(void)
{
    clear_pages();

    uint64_t *root = (uint64_t *)root_page;
    uint64_t *level1 = (uint64_t *)level1_page;
    uint64_t *level0 = (uint64_t *)level0_page;
    void *leaf = leaf_page;
    const uintptr_t va = 0x40049000u;
    const size_t vpn2 = (va >> 30) & 0x1ffu;
    const size_t vpn1 = (va >> 21) & 0x1ffu;
    const size_t vpn0 = (va >> 12) & 0x1ffu;

    root[vpn2] = make_rv_pte(level1, PTE_V);
    level1[vpn1] = make_rv_pte(level0, PTE_V);
    level0[vpn0] = make_rv_pte(leaf, PTE_V | PTE_R | PTE_W | PTE_X | PTE_U | PTE_A | PTE_D);

    CHECK(nanos_pagewalk_lookup_page(root, va) == leaf);
    CHECK(nanos_pagewalk_lookup_page(root, va + 123) == leaf);

    return 0;
}

static int test_sv39_lookup_returns_null_for_missing_mapping(void)
{
    clear_pages();

    uint64_t *root = (uint64_t *)root_page;
    void *result = nanos_pagewalk_lookup_page(root, 0x40049000u);
    CHECK(result == NULL);
    return 0;
}

int main(void)
{
    if (test_sv39_lookup_returns_leaf_physical_page() != 0 || test_sv39_lookup_returns_null_for_missing_mapping() != 0 ||
        test_pagewalk_lifetimes() != 0)
    {
        return 1;
    }

    puts("nanos pagewalk tests passed");
    return 0;
}

#elif PAGEWALK_TEST_MODE == 32

static uint64_t make_rv_pte(void *page, uint64_t flags)
{
    return (((uint64_t)(uintptr_t)page >> 12) << 10) | flags;
}

static int require_32_bit_page(void *page, const char *name)
{
    const uintptr_t addr = (uintptr_t)page;

    if ((addr & (PAGE_SIZE - 1u)) != 0 || addr > UINT32_MAX)
    {
        printf("%s is not a low aligned page: 0x%lx\n", name, (unsigned long)addr);
        return 1;
    }

    return 0;
}

static int test_sv32_lookup_returns_leaf_physical_page(void)
{
    clear_pages();

    uint32_t *root = (uint32_t *)root_page;
    uint32_t *level0 = (uint32_t *)level0_page;
    void *leaf = leaf_page;
    const uintptr_t va = 0x40049000u;
    const size_t vpn1 = (va >> 22) & 0x3ffu;
    const size_t vpn0 = (va >> 12) & 0x3ffu;

    CHECK(require_32_bit_page(root, "sv32 root") == 0);
    CHECK(require_32_bit_page(level0, "sv32 level0") == 0);
    CHECK(require_32_bit_page(leaf, "sv32 leaf") == 0);

    root[vpn1] = (uint32_t)make_rv_pte(level0, PTE_V);
    level0[vpn0] = (uint32_t)make_rv_pte(leaf, PTE_V | PTE_R | PTE_W | PTE_X | PTE_U | PTE_A | PTE_D);

    CHECK(nanos_pagewalk_lookup_page(root, va) == leaf);
    CHECK(nanos_pagewalk_lookup_page(root, va + 321) == leaf);

    return 0;
}

static int test_sv32_lookup_returns_null_for_missing_mapping(void)
{
    clear_pages();

    uint32_t *root = (uint32_t *)root_page;
    void *result = nanos_pagewalk_lookup_page(root, 0x40049000u);
    CHECK(result == NULL);
    return 0;
}

int main(void)
{
    if (test_sv32_lookup_returns_leaf_physical_page() != 0 || test_sv32_lookup_returns_null_for_missing_mapping() != 0 ||
        test_pagewalk_lifetimes() != 0)
    {
        return 1;
    }

    puts("nanos pagewalk tests passed");
    return 0;
}

#elif PAGEWALK_TEST_MODE == 320

#if !defined(NANOS_PAGEWALK_MIPS32)
#error "The MIPS32 page-walk regression requires NANOS_PAGEWALK_MIPS32"
#endif

enum
{
    MIPS32_PTE_V = 0x2u,
    MIPS32_PTE_D = 0x4u,
};

#define MIPS32_PTE_ADDRESS_MASK 0xfffff000u

static int require_32_bit_page(void *page, const char *name)
{
    const uintptr_t addr = (uintptr_t)page;

    if ((addr & (PAGE_SIZE - 1u)) != 0 || addr > UINT32_MAX)
    {
        printf("%s is not a low aligned page: 0x%lx\n", name, (unsigned long)addr);
        return 1;
    }

    return 0;
}

static uint32_t make_mips32_pte(void *page, uint32_t flags)
{
    return ((uint32_t)(uintptr_t)page & MIPS32_PTE_ADDRESS_MASK) | flags;
}

static int prepare_mips32_mapping(uintptr_t va, uint32_t **root_out, void **leaf_out)
{
    clear_pages();

    uint32_t *const root = (uint32_t *)root_page;
    uint32_t *const level0 = (uint32_t *)level0_page;
    void *const leaf = leaf_page;
    const size_t directory_index = (va >> 22) & 0x3ffu;
    const size_t table_index = (va >> 12) & 0x3ffu;

    CHECK(require_32_bit_page(root, "mips32 root") == 0);
    CHECK(require_32_bit_page(level0, "mips32 level0") == 0);
    CHECK(require_32_bit_page(leaf, "mips32 leaf") == 0);

    /*
     * AM stores the raw page address in bits 31:12. Its V and D flags retain
     * the CP0 EntryLo bit positions instead of using the RISC-V PTE layout.
     */
    root[directory_index] = make_mips32_pte(level0, MIPS32_PTE_V);
    level0[table_index] = make_mips32_pte(leaf, MIPS32_PTE_V | MIPS32_PTE_D);

    *root_out = root;
    *leaf_out = leaf;
    return 0;
}

static int test_mips32_lookup_returns_raw_address_leaf(void)
{
    const uintptr_t va = 0x40049000u;
    uint32_t *root = NULL;
    void *leaf = NULL;

    CHECK(prepare_mips32_mapping(va, &root, &leaf) == 0);
    CHECK(nanos_pagewalk_lookup_page(root, va) == leaf);
    CHECK(nanos_pagewalk_lookup_page(root, va + 321u) == leaf);
    return 0;
}

static int test_mips32_lookup_returns_null_for_invalid_pde(void)
{
    clear_pages();

    uint32_t *const root = (uint32_t *)root_page;
    CHECK(nanos_pagewalk_lookup_page(root, 0x40049000u) == NULL);
    return 0;
}

static int test_mips32_lookup_returns_null_for_invalid_pte(void)
{
    clear_pages();

    uint32_t *const root = (uint32_t *)root_page;
    uint32_t *const level0 = (uint32_t *)level0_page;
    const uintptr_t va = 0x40049000u;
    const size_t directory_index = (va >> 22) & 0x3ffu;

    CHECK(require_32_bit_page(root, "mips32 root") == 0);
    CHECK(require_32_bit_page(level0, "mips32 level0") == 0);

    root[directory_index] = make_mips32_pte(level0, MIPS32_PTE_V);
    CHECK(nanos_pagewalk_lookup_page(root, va) == NULL);
    return 0;
}

int main(void)
{
    if (test_mips32_lookup_returns_raw_address_leaf() != 0 || test_mips32_lookup_returns_null_for_invalid_pde() != 0 ||
        test_mips32_lookup_returns_null_for_invalid_pte() != 0 || test_pagewalk_lifetimes() != 0)
    {
        return 1;
    }

    puts("MIPS32 nanos pagewalk tests passed");
    return 0;
}

#elif PAGEWALK_TEST_MODE == 86

static int require_32_bit_page(void *page, const char *name)
{
    const uintptr_t addr = (uintptr_t)page;

    if ((addr & (PAGE_SIZE - 1u)) != 0 || addr > UINT32_MAX)
    {
        printf("%s is not a low aligned page: 0x%lx\n", name, (unsigned long)addr);
        return 1;
    }

    return 0;
}

static uint32_t make_x86_pte(void *page, uint32_t flags)
{
    return ((uint32_t)(uintptr_t)page & 0xfffff000u) | flags;
}

static int test_x86_lookup_returns_leaf_physical_page(void)
{
    clear_pages();

    uint32_t *root = (uint32_t *)root_page;
    uint32_t *level0 = (uint32_t *)level0_page;
    void *leaf = leaf_page;
    const uintptr_t va = 0x40049000u;
    const size_t pde = (va >> 22) & 0x3ffu;
    const size_t pte = (va >> 12) & 0x3ffu;

    CHECK(require_32_bit_page(root, "x86 root") == 0);
    CHECK(require_32_bit_page(level0, "x86 level0") == 0);
    CHECK(require_32_bit_page(leaf, "x86 leaf") == 0);

    root[pde] = make_x86_pte(level0, X86_PTE_P | X86_PTE_W | X86_PTE_U);
    level0[pte] = make_x86_pte(leaf, X86_PTE_P | X86_PTE_W | X86_PTE_U);

    CHECK(nanos_pagewalk_lookup_page(root, va) == leaf);
    CHECK(nanos_pagewalk_lookup_page(root, va + 99) == leaf);

    return 0;
}

static int test_x86_lookup_returns_null_for_missing_mapping(void)
{
    clear_pages();

    uint32_t *root = (uint32_t *)root_page;
    void *result = nanos_pagewalk_lookup_page(root, 0x40049000u);
    CHECK(result == NULL);
    return 0;
}

static int test_x86_preserves_borrowed_mmio_inside_user_interval(void)
{
    CHECK(prepare_owned_and_borrowed_subtrees() == 0);

    TestPte *root = (TestPte *)root_page;
    TestPte *kernel_leaves = (TestPte *)kernel_level0_page;
    const uintptr_t mmio_va = 0xa0000000u;

    /* AM's real x86 user interval extends to 0xc0000000 and overlaps the
     * borrowed MMIO directory at 0xa0000000. An interval check alone cannot
     * establish ownership. Even a U leaf remains supervisor-only below a
     * supervisor directory, so the walker must reject the whole subtree.
     */
    root[mmio_va >> 22] = root[0x80000000u >> 22];
    root[0x80000000u >> 22] = 0;
    kernel_leaves[0] = make_test_pte(kernel_leaf_page, 1, 1);
    kernel_leaves[1] = 0;

    const TestPte borrowed_directory = root[mmio_va >> 22];
    const TestPte borrowed_leaf = kernel_leaves[0];
    VisitLog log = {0};

    /* Lookup still exposes borrowed mappings for loader collision checks. */
    CHECK(nanos_pagewalk_lookup_page(root, mmio_va) == kernel_leaf_page);
    CHECK(nanos_pagewalk_can_map_user_page(root, mmio_va) == 0);

    /* An absent leaf in a borrowed directory is not available for a user
     * mapping: inserting there would modify the kernel's shared table.
     */
    CHECK(nanos_pagewalk_lookup_page(root, mmio_va + PAGE_SIZE) == NULL);
    CHECK(nanos_pagewalk_can_map_user_page(root, mmio_va + PAGE_SIZE) == 0);

    CHECK(nanos_pagewalk_visit(root, 0x40000000u, 0xc0000000u, record_visit, &log) == 0);
    CHECK(log.count == 2);
    CHECK(log.pa[0] == leaf_page && log.pa[1] == other_leaf_page);
    CHECK(nanos_pagewalk_unmap(root, mmio_va) == -1);
    CHECK(root[mmio_va >> 22] == borrowed_directory);
    CHECK(kernel_leaves[0] == borrowed_leaf);

    released_count = 0;
    nanos_pagewalk_destroy(root, 0x40000000u, 0xc0000000u, record_release);

    CHECK(released_count == 4);
    CHECK(page_release_count(root_page) == 1);
    CHECK(page_release_count(level0_page) == 1);
    CHECK(page_release_count(leaf_page) == 1);
    CHECK(page_release_count(other_leaf_page) == 1);
    CHECK(page_release_count(kernel_level0_page) == 0);
    CHECK(page_release_count(kernel_leaf_page) == 0);
    CHECK(root[mmio_va >> 22] == borrowed_directory);
    CHECK(kernel_leaves[0] == borrowed_leaf);
    CHECK(kernel_leaf_page[0] == 0x5a);
    return 0;
}

int main(void)
{
    if (test_x86_lookup_returns_leaf_physical_page() != 0 || test_x86_lookup_returns_null_for_missing_mapping() != 0 ||
        test_pagewalk_lifetimes() != 0 || test_x86_preserves_borrowed_mmio_inside_user_interval() != 0)
    {
        return 1;
    }

    puts("nanos pagewalk tests passed");
    return 0;
}

#else
#error "Unsupported PAGEWALK_TEST_MODE"
#endif
