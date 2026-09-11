#include <proc.h>
#include <nanos_syscall_abi.h>
#include "pagewalk.h"

enum
{
    VM_SHARED = 1,
    VM_PRIVATE_ANONYMOUS = 2 | 0x20,
    VM_ENOMEM = 12,
    VM_EINVAL = 22,
    VM_PAGE_TABLE_ENTRIES = 512,
    VM_MMAP_SPARE_TABLES = 4,
    VM_USER_STACK_PAGES = 8,
    VM_STACK_GUARD_PAGES = 1,
};

/*
 * An outgoing image may still be the active hardware page table until trap
 * return. Defer its release until the next trap, after AM has switched roots.
 * Only one syscall is in flight, so one retired image is sufficient.
 */
static AddrSpace retired_as;
static NanosMapping retired_mappings[NANOS_MAX_MAPPINGS];

void mm_flush_translations(void)
{
#if defined(__ISA_RISCV32__) || defined(__ISA_RISCV64__)
    asm volatile("sfence.vma zero, zero" ::: "memory");
#elif defined(__ISA_X86__)
    uintptr_t root;
    asm volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r"(root) : : "memory");
#elif defined(__ISA_MIPS32__)
    void __am_tlb_clear(void);
    __am_tlb_clear();
#endif
}

void mm_retire(PCB *process)
{
    assert(retired_as.ptr == NULL);
    retired_as = process->as;
    memcpy(retired_mappings, process->mappings, sizeof(retired_mappings));
    process->as = (AddrSpace){0};
    memset(process->mappings, 0, sizeof(process->mappings));
}

void mm_reap_retired(Context *context)
{
#if defined(__ISA_X86__)
    void *active_root = context->cr3;
#else
    void *active_root = context->pdir;
#endif

    /* Kernel traps carry no root marker and may retain the outgoing root. */
    if (retired_as.ptr == NULL || active_root == NULL || active_root == retired_as.ptr)
    {
        return;
    }

    nanos_pagewalk_destroy(retired_as.ptr, (uintptr_t)retired_as.area.start,
                           (uintptr_t)retired_as.area.end, free_page);

    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        if (retired_mappings[i].object != NULL)
        {
            fs_memfd_release(retired_mappings[i].object);
        }
    }

    retired_as = (AddrSpace){0};
    memset(retired_mappings, 0, sizeof(retired_mappings));
}

static const NanosMapping *mapping_at(const PCB *process, uintptr_t address)
{
    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        const NanosMapping *mapping = &process->mappings[i];

        if (mapping->length != 0 && address >= mapping->start && address - mapping->start < mapping->length)
        {
            return mapping;
        }
    }

    return NULL;
}

static int count_page(uintptr_t address, void *page, int protection, void *opaque)
{
    (void)address;
    (void)page;
    (void)protection;
    (*(size_t *)opaque)++;
    return 0;
}

typedef struct
{
    PCB *child;
    const PCB *parent;
} CloneState;

static int clone_page(uintptr_t address, void *page, int protection, void *opaque)
{
    const CloneState *state = opaque;
    const NanosMapping *mapping = mapping_at(state->parent, address);
    void *copy = page;

    if (mapping != NULL && mapping->flags == VM_SHARED)
    {
        retain_page(copy);
    }
    else
    {
        copy = new_page(1);
        assert(copy != NULL);
        memcpy(copy, page, PGSIZE);
    }

    map(&state->child->as, (void *)address, copy, protection);
    return 0;
}

int mm_clone(PCB *child, const PCB *parent)
{
    size_t pages = 0;
    const uintptr_t begin = (uintptr_t)parent->as.area.start;
    const uintptr_t end = (uintptr_t)parent->as.area.end;
    nanos_pagewalk_visit(parent->as.ptr, begin, end, count_page, &pages);
    const size_t available = free_page_count();
    const size_t reserved_root_pages = 1;
    const size_t pages_per_leaf_upper_bound = 3;

    /*
     * Reserve one page for the child's root. Each copied leaf then needs its
     * data page and, conservatively, up to two intermediate Sv39 tables.
     */
    if (available < reserved_root_pages ||
        pages > (available - reserved_root_pages) / pages_per_leaf_upper_bound)
    {
        return -VM_ENOMEM;
    }

    protect(&child->as);
    child->max_brk = parent->max_brk;
    memcpy(child->mappings, parent->mappings, sizeof(child->mappings));

    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        if (child->mappings[i].object != NULL)
        {
            fs_memfd_retain(child->mappings[i].object);
        }
    }

    CloneState state = {child, parent};
    return nanos_pagewalk_visit(parent->as.ptr, begin, end, clone_page, &state);
}

static int vacant_mapping(const PCB *process)
{
    for (int i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        if (process->mappings[i].length == 0)
        {
            return i;
        }
    }

    return -1;
}

static bool mapping_range_free(const PCB *process, uintptr_t start, size_t length)
{
    for (uintptr_t address = start; address < start + length; address += PGSIZE)
    {
        if (!nanos_pagewalk_can_map_user_page(process->as.ptr, address))
        {
            return false;
        }
    }

    return true;
}

static bool mmap_request_valid(const NanosMmapRequest *request)
{
    return request->version == NANOS_MMAP_VERSION && request->size == sizeof(*request) &&
           request->reserved == 0 && request->length != 0 &&
           request->length <= SIZE_MAX - (PGSIZE - 1u) && request->offset <= SIZE_MAX &&
           request->address <= UINTPTR_MAX && request->offset % PGSIZE == 0 &&
           (request->protection == MMAP_READ || request->protection == (MMAP_READ | MMAP_WRITE)) &&
           (request->flags == VM_SHARED || request->flags == VM_PRIVATE_ANONYMOUS);
}

static bool mmap_pages_available(size_t length)
{
    const size_t leaf_pages = length / PGSIZE;

    /*
     * One page-table page contains at least 512 entries on supported targets.
     * Four spare tables cover boundary crossings and upper-level tables.
     */
    const size_t upper_bound = leaf_pages + leaf_pages / VM_PAGE_TABLE_ENTRIES + VM_MMAP_SPARE_TABLES;
    return upper_bound <= free_page_count();
}

intptr_t mm_mmap(PCB *process, const void *request_pointer, size_t request_size)
{
    if (request_pointer == NULL || request_size != sizeof(NanosMmapRequest))
    {
        return -VM_EINVAL;
    }

    NanosMmapRequest request;
    memcpy(&request, request_pointer, sizeof(request));

    if (!mmap_request_valid(&request))
    {
        return -VM_EINVAL;
    }

    const size_t length = ((size_t)request.length + PGSIZE - 1u) & ~(size_t)(PGSIZE - 1u);
    const uintptr_t lower = ((process->max_brk + PGSIZE - 1u) & ~(uintptr_t)(PGSIZE - 1u));
    /* Keep mmap below the eight-page user stack and its unmapped guard page. */
    const uintptr_t upper = (uintptr_t)process->as.area.end -
                            (VM_USER_STACK_PAGES + VM_STACK_GUARD_PAGES) * PGSIZE;
    const int slot = vacant_mapping(process);

    if (slot < 0 || lower > upper || length > upper - lower || !mmap_pages_available(length))
    {
        return -VM_ENOMEM;
    }

    uintptr_t start = request.address & ~(uintptr_t)(PGSIZE - 1u);

    if (start < lower || start > upper - length || !mapping_range_free(process, start, length))
    {
        /* Allocate downward, leaving the low half available for brk growth. */
        start = upper - length;

        while (!mapping_range_free(process, start, length))
        {
            if (start < lower + PGSIZE)
            {
                return -VM_ENOMEM;
            }

            start -= PGSIZE;
        }
    }

    void *object = NULL;

    if (request.flags == VM_SHARED)
    {
        const int result = fs_memfd_acquire(request.fd, (size_t)request.offset,
                                             (size_t)request.length, request.protection, &object);

        if (result < 0)
        {
            return result;
        }
    }
    else if (request.offset != 0 || request.fd != -1)
    {
        return -VM_EINVAL;
    }

    for (size_t offset = 0; offset < length; offset += PGSIZE)
    {
        void *page;

        if (object != NULL)
        {
            page = fs_memfd_page(object, ((size_t)request.offset + offset) / PGSIZE);
            assert(page != NULL);
            retain_page(page);
        }
        else
        {
            page = new_page(1);
            assert(page != NULL);
            memset(page, 0, PGSIZE);
        }

        map(&process->as, (void *)(start + offset), page, request.protection);
    }

    process->mappings[slot] = (NanosMapping){start, length, (size_t)request.offset,
                                            object, request.protection, request.flags};
    mm_flush_translations();
    return (intptr_t)start;
}

int mm_munmap(PCB *process, uintptr_t address, size_t length)
{
    if (address % PGSIZE != 0 || length == 0 || length > SIZE_MAX - (PGSIZE - 1u))
    {
        return -VM_EINVAL;
    }

    length = (length + PGSIZE - 1u) & ~(size_t)(PGSIZE - 1u);

    if (address < (uintptr_t)process->as.area.start || address >= (uintptr_t)process->as.area.end ||
        length > (uintptr_t)process->as.area.end - address)
    {
        return -VM_EINVAL;
    }

    const uintptr_t end = address + length;

    /* A middle removal splits one mapping; reserve its metadata before editing. */
    for (int i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        NanosMapping *mapping = &process->mappings[i];

        if (mapping->length != 0 && address > mapping->start && end < mapping->start + mapping->length &&
            vacant_mapping(process) < 0)
        {
            return -VM_ENOMEM;
        }
    }

    for (int i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        NanosMapping *mapping = &process->mappings[i];
        const uintptr_t mapping_end = mapping->start + mapping->length;

        if (mapping->length == 0 || address >= mapping_end || end <= mapping->start)
        {
            continue;
        }

        const uintptr_t first = address > mapping->start ? address : mapping->start;
        const uintptr_t last = end < mapping_end ? end : mapping_end;

        for (uintptr_t page_address = first; page_address < last; page_address += PGSIZE)
        {
            void *page = nanos_pagewalk_lookup_page(process->as.ptr, page_address);
            assert(page != NULL);
            assert(nanos_pagewalk_unmap(process->as.ptr, page_address) == 0);
            free_page(page);
        }

        if (first == mapping->start && last == mapping_end)
        {
            if (mapping->object != NULL)
            {
                fs_memfd_release(mapping->object);
            }

            *mapping = (NanosMapping){0};
        }
        else if (first == mapping->start)
        {
            mapping->offset += last - mapping->start;
            mapping->start = last;
            mapping->length = mapping_end - last;
        }
        else
        {
            if (last < mapping_end)
            {
                const int slot = vacant_mapping(process);
                assert(slot >= 0);
                process->mappings[slot] = *mapping;
                process->mappings[slot].start = last;
                process->mappings[slot].offset += last - mapping->start;
                process->mappings[slot].length = mapping_end - last;

                if (mapping->object != NULL)
                {
                    fs_memfd_retain(mapping->object);
                }
            }

            mapping->length = first - mapping->start;
        }
    }

    mm_flush_translations();
    return 0;
}
