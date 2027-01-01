#include <proc.h>
#include <nanos_syscall_abi.h>
#include "pagewalk.h"

enum
{
    // Match Navy's MAP_SHARED and MAP_PRIVATE | MAP_ANONYMOUS. The
    // kernel-only VM_THREAD tag keeps live stacks and TLS out of munmap.
    VM_SHARED = 1,
    VM_THREAD = 0x100,
    VM_PRIVATE_ANONYMOUS = 2 | 0x20,
    // Negative results use the errno numbers from Navy's Newlib headers.
    VM_ENOMEM = 12,
    VM_EFAULT = 14,
    VM_EINVAL = 22,
};

// Contexts with a null page-table marker can still run on the previous
// user root. Hold each retired address space until a trap proves another
// root is active. Kernel stacks belong to thread slots, outside these roots.
typedef struct
{
    AddrSpace as;
    NanosMapping mappings[NANOS_MAX_MAPPINGS];
} RetiredImage;

static RetiredImage retired[MAX_NR_PROC];
static unsigned retired_count;

void mm_flush_translations(void)
{
#if defined(__riscv)
    asm volatile("sfence.vma zero, zero" ::: "memory");
#elif defined(__ISA_X86__)
    uintptr_t root;
    asm volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r"(root) : : "memory");
#elif defined(__ISA_MIPS32__)
    void __am_tlb_clear(void);
    __am_tlb_clear();
#endif
}

static void free_template(PCB *process)
{
    for (size_t offset = 0; offset < process->tls.file_size; offset += PGSIZE)
    {
        free_page((uint8_t *)process->tls.initial + offset);
    }

    process->tls = (TlsTemplate){0};
}

static void release_image(AddrSpace *as, NanosMapping *mappings)
{
    // The walker drops each mapped page reference. Each surviving shared
    // range also owns a memory-file reference outside the page tables.
    if (as->ptr != NULL)
    {
        nanos_pagewalk_destroy(as->ptr, (uintptr_t)as->area.start, (uintptr_t)as->area.end, free_page);
    }

    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        if (mappings[i].object != NULL)
        {
            fs_memfd_release(mappings[i].object);
        }
    }

    *as = (AddrSpace){0};
    memset(mappings, 0, sizeof(NanosMapping) * NANOS_MAX_MAPPINGS);
}

void mm_destroy_image(PCB *process)
{
    free_template(process);
    release_image(&process->as, process->mappings);
}

void mm_retire(PCB *process)
{
    // User TLS mappings contain private copies, so the kernel can drop
    // its template reference before the active root changes.
    free_template(process);
    if (process->as.ptr == NULL)
    {
        return;
    }

    for (size_t i = 0; i < MAX_NR_PROC; i++)
    {
        if (retired[i].as.ptr == NULL)
        {
            retired_count++;
            retired[i].as = process->as;
            memcpy(retired[i].mappings, process->mappings, sizeof(process->mappings));
            process->as = (AddrSpace){0};
            memset(process->mappings, 0, sizeof(process->mappings));
            return;
        }
    }

    panic("all process roots are retired without a user trap");
}

void mm_reap_retired(Context *context)
{
#if defined(__ISA_X86__)
    void *active_root = context->cr3;
#else
    void *active_root = context->pdir;
#endif

    if (!retired_count || active_root == NULL)
    {
        return;
    }

    for (size_t i = 0; i < MAX_NR_PROC; i++)
    {
        if (retired[i].as.ptr != NULL && retired[i].as.ptr != active_root)
        {
            release_image(&retired[i].as, retired[i].mappings);
            retired_count--;
        }
    }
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

int mm_clone(PCB *child, const PCB *parent, const ThreadMemory *caller)
{
    size_t pages = 0;
    const uintptr_t begin = (uintptr_t)parent->as.area.start;
    const uintptr_t end = (uintptr_t)parent->as.area.end;
    nanos_pagewalk_visit(parent->as.ptr, begin, end, count_page, &pages);
    const size_t available = free_page_count();
    const size_t reserved_root_pages = 1;
    const size_t pages_per_leaf_upper_bound = 3;

    // The parent's leaves can be sparse, so the contiguous mapping budget
    // does not apply. Allow a root plus a data page and two Sv39 tables per leaf.
    if (available < reserved_root_pages ||
        pages > (available - reserved_root_pages) / pages_per_leaf_upper_bound)
    {
        return -VM_ENOMEM;
    }

    protect(&child->as);
    child->max_brk = parent->max_brk;
    child->tls = parent->tls;
    for (size_t offset = 0; offset < child->tls.file_size; offset += PGSIZE)
    {
        retain_page((uint8_t *)child->tls.initial + offset);
    }

    memcpy(child->mappings, parent->mappings, sizeof(child->mappings));

    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        NanosMapping *mapping = &child->mappings[i];
        if (mapping->object != NULL)
        {
            fs_memfd_retain(mapping->object);
        }
        else if (mapping->flags == VM_THREAD && mapping->start != caller->arena)
        {
            // Pointers into sibling stacks or TLS must continue to refer
            // to the copied data. No thread in the child owns these pages
            // or their unmapped guard, so permit ordinary munmap.
            mapping->start += mapping->offset;
            mapping->length -= mapping->offset;
            mapping->offset = 0;
            mapping->flags = VM_PRIVATE_ANONYMOUS;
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

/**
 * @brief Check both virtual reservations and page-table ownership before mapping.
 * @pre The page-aligned interval fits between the heap and the initial stack guard.
 */
static bool mapping_range_free(const PCB *process, uintptr_t start, size_t length)
{
    // An unmapped guard page is still owned by its stack.
    for (size_t i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        const NanosMapping *mapping = &process->mappings[i];
        if (mapping->flags == VM_THREAD && start < mapping->start + mapping->length && start + length > mapping->start)
        {
            return false;
        }
    }

    for (uintptr_t address = start; address < start + length; address += PGSIZE)
    {
        if (!nanos_pagewalk_can_map_user_page(process->as.ptr, address))
        {
            return false;
        }
    }

    return true;
}

/**
 * @brief Validate the ABI layout, supported modes and safe conversion to guest word sizes.
 * @note File access and offset bounds are checked when acquiring the memory file.
 */
static bool mmap_request_valid(const NanosMmapRequest *request)
{
    return request->version == NANOS_MMAP_VERSION && request->size == sizeof(*request) &&
           request->reserved == 0 && request->length != 0 &&
           request->length <= SIZE_MAX - (PGSIZE - 1u) && request->offset <= SIZE_MAX &&
           request->address <= UINTPTR_MAX && request->offset % PGSIZE == 0 &&
           (request->protection == MMAP_READ || request->protection == (MMAP_READ | MMAP_WRITE)) &&
           (request->flags == VM_SHARED || request->flags == VM_PRIVATE_ANONYMOUS);
}

int mm_thread_allocate(PCB *process, ThreadMemory *memory, uintptr_t stack, size_t size, size_t guard)
{
    const TlsTemplate *tls = &process->tls;
    const size_t user_size = (uintptr_t)process->as.area.end - (uintptr_t)process->as.area.start;
    const size_t align = tls->alignment ? tls->alignment : 1;
    if (size > user_size || guard > user_size || tls->memory_size > user_size || align > PGSIZE)
    {
        return -VM_ENOMEM;
    }

    // Reserve [guard | stack | TLS] in increasing address order. A supplied
    // stack remains with its owner, so only TLS needs a private reservation.
    const size_t tls_size = ROUNDUP(tls->memory_size, align);
    size_t guard_bytes = stack ? 0 : ROUNDUP(guard, PGSIZE);
    size_t stack_bytes = stack ? 0 : ROUNDUP(size, PGSIZE);
    uint64_t total = (uint64_t)guard_bytes + stack_bytes + ROUNDUP(tls_size, PGSIZE);
    *memory = (ThreadMemory){.stack = stack, .stack_size = size};

    if (total == 0)
    {
        return 0;
    }

    uintptr_t lower = ROUNDUP(process->max_brk, PGSIZE);
    uintptr_t upper = (uintptr_t)process->as.area.end - NANOS_STACK_RESERVED;
    int slot = vacant_mapping(process);
    // The guard consumes virtual space but needs no physical pages. The
    // range check also ensures the 64-bit total fits size_t before casting.
    if (slot < 0 || lower >= upper || total > upper - lower || !mm_mapping_pages_available((size_t)total - guard_bytes))
    {
        return -VM_ENOMEM;
    }

    uintptr_t start = upper - (size_t)total;
    while (!mapping_range_free(process, start, (size_t)total))
    {
        if (start < lower + PGSIZE)
        {
            return -VM_ENOMEM;
        }

        start -= PGSIZE;
    }

    uintptr_t base = start + guard_bytes;
    uintptr_t tls_base = base + stack_bytes;
    memory->arena = start;
    if (!stack)
    {
        memory->stack = base;
        memory->stack_size = stack_bytes;
    }

    for (uintptr_t va = base; va < start + total; va += PGSIZE)
    {
        uint8_t *page = new_page(1);
        assert(page != NULL);
        memset(page, 0, PGSIZE);

        // Copy only the file-backed prefix. The rest of PT_TLS, including
        // a partial final page, retains the zeroes written above.
        if (va >= tls_base && va - tls_base < tls->file_size)
        {
            size_t offset = va - tls_base;
            size_t length = tls->file_size - offset;
            memcpy(page, (uint8_t *)tls->initial + offset, length < PGSIZE ? length : PGSIZE);
        }

        map(&process->as, (void *)va, page, MMAP_READ | MMAP_WRITE);
    }

    if (tls_size != 0)
    {
        memory->pointer = tls_base;
    }

    process->mappings[slot] = (NanosMapping){
        .start = start,
        .length = (size_t)total,
        .offset = guard_bytes,
        .flags = VM_THREAD,
        .protection = MMAP_READ | MMAP_WRITE,
    };
    mm_flush_translations();
    return 0;
}

void mm_thread_release(PCB *process, ThreadMemory *memory)
{
    for (size_t i = 0; memory->arena && i < NANOS_MAX_MAPPINGS; i++)
    {
        NanosMapping *mapping = &process->mappings[i];
        if (mapping->flags != VM_THREAD || mapping->start != memory->arena)
        {
            continue;
        }

        nanos_pagewalk_release_range(process->as.ptr, mapping->start + mapping->offset, mapping->start + mapping->length, free_page);

        *mapping = (NanosMapping){0};
        mm_flush_translations();
        break;
    }

    *memory = (ThreadMemory){0};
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
    // Keep mmap below the initial stack and its unmapped guard page.
    const uintptr_t upper = (uintptr_t)process->as.area.end - NANOS_STACK_RESERVED;
    const int slot = vacant_mapping(process);

    // Use the same conservative budget for both kinds of mapping. A shared
    // range reuses the file's pages but can still require new page tables.
    if (slot < 0 || lower > upper || length > upper - lower || !mm_mapping_pages_available(length))
    {
        return -VM_ENOMEM;
    }

    uintptr_t start = request.address & ~(uintptr_t)(PGSIZE - 1u);

    if (start < lower || start > upper - length || !mapping_range_free(process, start, length))
    {
        // Search downwards from the stack guard to leave room for brk growth.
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

    // Check for protected arenas and a spare slot for a possible split
    // before dropping any page references. An error must leave all ranges intact.
    for (int i = 0; i < NANOS_MAX_MAPPINGS; i++)
    {
        NanosMapping *mapping = &process->mappings[i];

        if (mapping->flags == VM_THREAD && address < mapping->start + mapping->length && end > mapping->start)
        {
            return -VM_EINVAL;
        }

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

        nanos_pagewalk_release_range(process->as.ptr, first, last, free_page);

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
                    // Each remaining range can now be unmapped independently.
                    // Its pages already have references, but the file needs one more.
                    fs_memfd_retain(mapping->object);
                }
            }

            mapping->length = first - mapping->start;
        }
    }

    mm_flush_translations();
    return 0;
}

typedef struct
{
    uintptr_t next_page;
    int required_protection;
} UserBufferCheck;

static int check_user_page(uintptr_t address, void *page, int protection, void *opaque)
{
    (void)page;
    UserBufferCheck *check = opaque;

    // The walker skips gaps and borrowed supervisor mappings. A valid
    // buffer must visit every page in order, including its final page.
    if (address != check->next_page || (protection & check->required_protection) != check->required_protection)
    {
        return -VM_EFAULT;
    }

    check->next_page += PGSIZE;
    return 0;
}

bool user_buffer_valid(uintptr_t address, size_t length, int protection)
{
    if (length == 0)
    {
        return true;
    }

    if (current == NULL || current->as.ptr == NULL || address < (uintptr_t)current->as.area.start)
    {
        return false;
    }

    const uintptr_t limit = (uintptr_t)current->as.area.end;

    // Check the available space before forming the end address to avoid wraparound.
    if (address >= limit || length > limit - address)
    {
        return false;
    }

    UserBufferCheck check = {
        .next_page = ROUNDDOWN(address, PGSIZE),
        .required_protection = protection,
    };
    const uintptr_t end = ROUNDUP(address + length, PGSIZE);
    const int result = nanos_pagewalk_visit(current->as.ptr, check.next_page, end, check_user_page, &check);

    return result == 0 && check.next_page == end;
}
