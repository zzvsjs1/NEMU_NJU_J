#include "pagewalk.h"

#if defined(__ISA__)
#include <klib.h>
#else
#include <assert.h>
#endif
#include <stddef.h>
#include <stdint.h>

// A 4 KiB page leaves 12 offset bits. Sv32 and Sv39 store the physical
// page number above ten flag/software bits. x86 and AM's MIPS32 tables
// keep the physical base in bits 31..12 and use low bits for attributes.
#define PAGE_SHIFT 12u
#define PAGE_SIZE ((uintptr_t)1u << PAGE_SHIFT)
#define PTE_V ((uintptr_t)1u << 0)
#define PTE_R ((uintptr_t)1u << 1)
#define PTE_W ((uintptr_t)1u << 2)
#define PTE_X ((uintptr_t)1u << 3)
#define PTE_RWX (PTE_R | PTE_W | PTE_X)
#define PTE_PPN_SHIFT 10u
#define X86_PTE_P ((uintptr_t)1u << 0)
#define X86_PTE_W ((uintptr_t)1u << 1)
#define X86_PTE_U ((uintptr_t)1u << 2)
#define X86_PTE_ADDR_MASK (~(PAGE_SIZE - 1u))
#define MIPS32_PTE_V ((uintptr_t)1u << 1)
#define MIPS32_PTE_D ((uintptr_t)1u << 2)
#define MIPS32_PTE_ADDR_MASK ((uintptr_t)0xfffff000u)

#if defined(__ISA_MIPS32__) || defined(NANOS_PAGEWALK_MIPS32)
#define NANOS_PAGEWALK_IS_MIPS32
#endif

// A 4 KiB table holds 1024 four-byte entries (10 index bits) or 512
// eight-byte entries (9 bits). Two or three levels respectively cover
// 32 or 39 virtual address bits once the page offset is included.
#if defined(NANOS_PAGEWALK_IS_MIPS32)
typedef uint32_t NanosPte;
#define PAGEWALK_LEVELS 2
#define VPN_BITS 10u
#elif defined(__ISA_X86__)
typedef uint32_t NanosPte;
#define PAGEWALK_LEVELS 2
#define VPN_BITS 10u
#elif defined(__riscv_xlen) && __riscv_xlen == 32
typedef uint32_t NanosPte;
#define PAGEWALK_LEVELS 2
#define VPN_BITS 10u
#elif defined(__riscv_xlen) && __riscv_xlen == 64
typedef uint64_t NanosPte;
#define PAGEWALK_LEVELS 3
#define VPN_BITS 9u
#else
#ifndef NANOS_PAGEWALK_XLEN
#if UINTPTR_MAX == UINT64_MAX
#define NANOS_PAGEWALK_XLEN 64
#else
#define NANOS_PAGEWALK_XLEN 32
#endif
#endif

#if NANOS_PAGEWALK_XLEN == 32
typedef uint32_t NanosPte;
#define PAGEWALK_LEVELS 2
#define VPN_BITS 10u
#elif NANOS_PAGEWALK_XLEN == 64
typedef uint64_t NanosPte;
#define PAGEWALK_LEVELS 3
#define VPN_BITS 9u
#else
#error "Unsupported Nanos page-walk XLEN"
#endif
#endif

#define VPN_MASK (((uintptr_t)1u << VPN_BITS) - 1u)

static uintptr_t pte_page_base(NanosPte pte)
{
#if defined(NANOS_PAGEWALK_IS_MIPS32)
    return (uintptr_t)pte & MIPS32_PTE_ADDR_MASK;
#elif defined(__ISA_X86__)
    return (uintptr_t)pte & X86_PTE_ADDR_MASK;
#else
    return ((uintptr_t)(pte >> PTE_PPN_SHIFT)) << PAGE_SHIFT;
#endif
}

static int pte_is_valid(NanosPte pte)
{
#if defined(NANOS_PAGEWALK_IS_MIPS32)
    return (pte & MIPS32_PTE_V) != 0;
#elif defined(__ISA_X86__)
    return (pte & X86_PTE_P) != 0;
#else
    return (pte & PTE_V) != 0;
#endif
}

static int pte_is_owned_user_entry(NanosPte pte)
{
    if (!pte_is_valid(pte))
    {
        return 0;
    }

#if defined(__ISA_X86__)
    // protect() borrows supervisor kernel subtrees, including MMIO inside
    // the advertised user interval. AM sets U on private user directories
    // and leaves, so ownership needs this bit as well as the address range.
    // Reject a supervisor directory before touching any of its descendants.
    return (pte & X86_PTE_U) != 0;
#else
    return 1;
#endif
}

#if defined(__ISA_X86__) || defined(NANOS_PAGEWALK_IS_MIPS32)
// x86 marks both directory and leaf entries present with bit 0. MIPS likewise
// permits a read-only leaf to contain only the same V bit as a directory entry.
// For both formats, the level therefore decides when the walk reaches a leaf.
#else
static int pte_is_leaf(NanosPte pte)
{
    return (pte & PTE_RWX) != 0;
}
#endif

/**
 * @brief Resolve a virtual address without checking ownership or access rights.
 * @pre The root is valid and the address is within the supported virtual range.
 * @return Physical page base without the byte offset, or NULL if an entry is missing.
 */
void *nanos_pagewalk_lookup_page(void *root, uintptr_t vaddr)
{
    assert(root != NULL);

    NanosPte *table = (NanosPte *)root;
    const uintptr_t page_va = vaddr & ~(PAGE_SIZE - 1u);

    for (int level = PAGEWALK_LEVELS - 1; level >= 0; level--)
    {
        const uintptr_t vpn = (page_va >> (PAGE_SHIFT + (uintptr_t)level * VPN_BITS)) & VPN_MASK;
        const NanosPte pte = table[vpn];

        if (!pte_is_valid(pte))
        {
            return NULL;
        }

#if defined(__ISA_X86__) || defined(NANOS_PAGEWALK_IS_MIPS32)
        if (level == 0)
        {
            return (void *)pte_page_base(pte);
        }
#else
        if (pte_is_leaf(pte))
        {
            // AM maps user pages as 4 KiB leaves. An upper-level leaf would
            // describe a superpage, which the Nanos loader does not create.
            assert(level == 0);
            return (void *)pte_page_base(pte);
        }
#endif

        assert(level > 0);
        table = (NanosPte *)pte_page_base(pte);
    }

    return NULL;
}

static int pte_leaf_at_level(NanosPte pte, int level)
{
#if defined(__ISA_X86__) || defined(NANOS_PAGEWALK_IS_MIPS32)
    (void)pte;
    return level == 0;
#else
    if (pte_is_leaf(pte))
    {
        // Interpreting a superpage as a table would corrupt application
        // data during destruction. AM creates only base pages.
        assert(level == 0);
        return 1;
    }

    return 0;
#endif
}

/** @brief Translate the leaf's write permission to the AM flags used by fork and buffer checks. */
static int pte_protection(NanosPte pte)
{
    int writable;

#if defined(NANOS_PAGEWALK_IS_MIPS32)
    writable = (pte & MIPS32_PTE_D) != 0;
#elif defined(__ISA_X86__)
    writable = (pte & X86_PTE_W) != 0;
#else
    writable = (pte & PTE_W) != 0;
#endif

    // All Nanos user mappings are readable. Use the numeric AM values for
    // MMAP_READ and MMAP_WRITE so the host walker can compile without AM.
    return 1 | (writable ? 2 : 0);
}

/**
 * @brief Check whether a new user leaf can be installed without replacing a mapping.
 * @param root Page-table root of the destination image.
 * @param va Page base within the caller's permitted user range.
 * @return One for a vacant path with no borrowed ancestors, otherwise zero.
 * @note The caller must also check reservations without PTEs, such as stack guards.
 */
int nanos_pagewalk_can_map_user_page(void *root, uintptr_t va)
{
    const unsigned address_bits = PAGE_SHIFT + PAGEWALK_LEVELS * VPN_BITS;

    if (root == NULL || (va & (PAGE_SIZE - 1u)) != 0 || ((uint64_t)va >> address_bits) != 0)
    {
        return 0;
    }

    NanosPte *table = root;

    for (int level = PAGEWALK_LEVELS - 1; level >= 0; level--)
    {
        const uintptr_t vpn = (va >> (PAGE_SHIFT + (uintptr_t)level * VPN_BITS)) & VPN_MASK;
        const NanosPte pte = table[vpn];

        // AM can build a private subtree at the first missing entry because
        // every ancestor examined so far belongs to the user.
        if (!pte_is_valid(pte))
        {
            return 1;
        }

        // Lookup alone cannot distinguish an empty leaf inside a borrowed
        // x86 table from an empty private slot. Refuse that directory before
        // descending, and refuse every existing leaf regardless of its owner.
        if (!pte_is_owned_user_entry(pte) || pte_leaf_at_level(pte, level))
        {
            return 0;
        }

        assert(level > 0);
        table = (NanosPte *)pte_page_base(pte);
    }

    return 0;
}

static int valid_walk_range(uintptr_t start, uintptr_t end)
{
    const unsigned address_bits = PAGE_SHIFT + PAGEWALK_LEVELS * VPN_BITS;
    const uint64_t address_limit = UINT64_C(1) << address_bits;

    // The exclusive limit for a 32-bit walk is 2^32, which needs a wider
    // type even on a 32-bit guest. Nanos uses the low Sv39 interval.
    return start <= end && ((start | end) & (PAGE_SIZE - 1u)) == 0 && (uint64_t)end <= address_limit;
}

static int visit_table(NanosPte *table, int level, uint64_t table_base, uint64_t start, uint64_t end,
                       NanosPageVisitor visitor, void *opaque)
{
    const unsigned shift = PAGE_SHIFT + (unsigned)level * VPN_BITS;
    const uint64_t entry_span = UINT64_C(1) << shift;
    // The caller clips a non-empty interval to this table. Use the last
    // included byte so a boundary-aligned end never indexes the next table.
    const size_t first = (size_t)((start - table_base) >> shift);
    const size_t last = (size_t)(((end - 1u) - table_base) >> shift);

    for (size_t index = first; index <= last; index++)
    {
        const NanosPte pte = table[index];

        if (!pte_is_owned_user_entry(pte))
        {
            continue;
        }

        const uint64_t entry_base = table_base + (uint64_t)index * entry_span;
        int result;

        if (pte_leaf_at_level(pte, level))
        {
            result = visitor((uintptr_t)entry_base, (void *)pte_page_base(pte), pte_protection(pte), opaque);
        }
        else
        {
            assert(level > 0);

            const uint64_t entry_end = entry_base + entry_span;
            const uint64_t child_start = start > entry_base ? start : entry_base;
            const uint64_t child_end = end < entry_end ? end : entry_end;

            result = visit_table((NanosPte *)pte_page_base(pte), level - 1, entry_base, child_start, child_end, visitor, opaque);
        }

        if (result != 0)
        {
            return result;
        }
    }

    return 0;
}

/**
 * @brief Visit owned leaves in ascending address order, skipping gaps and borrowed subtrees.
 * @param root Page-table root to traverse.
 * @param start First page base in the user range.
 * @param end Exclusive page-aligned upper bound.
 * @param visitor Callback receiving each virtual base, physical page, AM flags and opaque data.
 * @param opaque Caller state passed unchanged to the callback.
 * @return Zero on completion, -1 for invalid arguments or the first non-zero callback result.
 */
int nanos_pagewalk_visit(void *root, uintptr_t start, uintptr_t end, NanosPageVisitor visitor, void *opaque)
{
    if (root == NULL || visitor == NULL || !valid_walk_range(start, end))
    {
        return -1;
    }

    if (start == end)
    {
        return 0;
    }

    // An absent upper-level entry skips its entire span in one step.
    return visit_table((NanosPte *)root, PAGEWALK_LEVELS - 1, 0, start, end, visitor, opaque);
}

/**
 * @brief Clear a single owned leaf while retaining the page and its intermediate tables.
 * @pre The caller has bounded va to the user interval.
 * @return Zero if the leaf was removed, otherwise -1.
 */
int nanos_pagewalk_unmap(void *root, uintptr_t va)
{
    if (root == NULL || (va & (PAGE_SIZE - 1u)) != 0)
    {
        return -1;
    }

    NanosPte *table = root;

    for (int level = PAGEWALK_LEVELS - 1; level >= 0; level--)
    {
        const uintptr_t vpn = (va >> (PAGE_SHIFT + (uintptr_t)level * VPN_BITS)) & VPN_MASK;
        const NanosPte pte = table[vpn];

        if (!pte_is_owned_user_entry(pte))
        {
            return -1;
        }

        if (pte_leaf_at_level(pte, level))
        {
            table[vpn] = 0;
            return 0;
        }

        assert(level > 0);
        table = (NanosPte *)pte_page_base(pte);
    }

    return -1;
}

static int table_empty(const NanosPte *table)
{
    for (size_t i = 0; i <= VPN_MASK; ++i)
    {
        if (pte_is_valid(table[i]))
        {
            return 0;
        }
    }

    return 1;
}

static void release_range(NanosPte *table, int level, uintptr_t start, uintptr_t end, void (*release)(void *))
{
    const unsigned shift = PAGE_SHIFT + (unsigned)level * VPN_BITS;
    const uintptr_t span = (uintptr_t)1 << shift;

    while (start < end)
    {
        const uintptr_t index = (start >> shift) & VPN_MASK;
        const NanosPte entry = table[index];
        assert(pte_is_owned_user_entry(entry));
        void *page = (void *)pte_page_base(entry);
        const uintptr_t remaining = span - (start & (span - 1));
        const uintptr_t next = remaining < end - start ? start + remaining : end;

        if (level == 0)
        {
            assert(pte_leaf_at_level(entry, level));
            table[index] = 0;
            release(page);
        }
        else
        {
            // Release the entire overlap before checking whether the child
            // is empty. A large stack then needs just one check per table.
            assert(!pte_leaf_at_level(entry, level));
            release_range(page, level - 1, start, next, release);
            if (table_empty(page))
            {
                table[index] = 0;
                release(page);
            }
        }

        start = next;
    }
}

/**
 * @brief Drop a mapped range and reclaim the intermediate tables it empties.
 * @pre Every page in the aligned half-open interval [start, end) is present and owned.
 * @param root Address-space root, retained even if it becomes empty.
 * @param start First page base, excluding any unmapped guard.
 * @param end Exclusive upper bound.
 * @param release Callback dropping a reference to each removed page or table.
 */
void nanos_pagewalk_release_range(void *root, uintptr_t start, uintptr_t end, void (*release)(void *))
{
    assert(root != NULL && release != NULL && valid_walk_range(start, end));
    release_range(root, PAGEWALK_LEVELS - 1, start, end, release);
}

static void release_table(NanosPte *table, int level, void (*release)(void *))
{
    const size_t entry_count = (size_t)VPN_MASK + 1u;

    for (size_t index = 0; index < entry_count; index++)
    {
        const NanosPte pte = table[index];

        if (!pte_is_owned_user_entry(pte))
        {
            continue;
        }

        void *page = (void *)pte_page_base(pte);
        table[index] = 0;

        if (pte_leaf_at_level(pte, level))
        {
            release(page);
        }
        else
        {
            assert(level > 0);
            release_table((NanosPte *)page, level - 1, release);
        }
    }

    release(table);
}

/**
 * @brief Free an inactive root and its owned user subtrees, including sparse ranges.
 * @pre The interval [start, end) covers the user portion in whole root entries.
 * @param root Inactive root that the caller must no longer use.
 * @param start First user address.
 * @param end Exclusive upper bound of the user range.
 * @param release Callback dropping each owned leaf and table, with the root released last.
 */
void nanos_pagewalk_destroy(void *root, uintptr_t start, uintptr_t end, void (*release)(void *))
{
    const unsigned root_shift = PAGE_SHIFT + (PAGEWALK_LEVELS - 1u) * VPN_BITS;
    const uintptr_t root_span = (uintptr_t)1u << root_shift;

    assert(root != NULL && release != NULL);
    assert(valid_walk_range(start, end));
    assert(((start | end) & (root_span - 1u)) == 0);

    NanosPte *table = root;
    const size_t first = (size_t)(start >> root_shift);
    const size_t limit = (size_t)(end >> root_shift);

    for (size_t index = first; index < limit; index++)
    {
        const NanosPte pte = table[index];

        if (!pte_is_owned_user_entry(pte))
        {
            continue;
        }

        assert(!pte_leaf_at_level(pte, PAGEWALK_LEVELS - 1));
        table[index] = 0;
        release_table((NanosPte *)pte_page_base(pte), PAGEWALK_LEVELS - 2, release);
    }

    // Entries outside [first, limit), and x86 supervisor entries within it,
    // are borrowed. The process owns its root page, but not those subtrees.
    release(root);
}
