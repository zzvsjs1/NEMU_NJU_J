#include <thread.h>
#include <errno.h>
#include <elf.h>
#include "debug.h"
#include "fs.h"
#include "loader_checks.h"
#include "pagewalk.h"

// A fresh Sv39 mapping can consume a root, two lower-level tables and
// one data page. Keep this conservative margin before protect() and each
// new ELF page, and leave it available after allocating the stack pages.
enum { LOADER_PAGE_RESERVE = 4 };

#ifdef __LP64__
#define ELF_CLASS ELFCLASS64
#define Elf_Ehdr Elf64_Ehdr
#define Elf_Phdr Elf64_Phdr
#else
#define ELF_CLASS ELFCLASS32
#define Elf_Ehdr Elf32_Ehdr
#define Elf_Phdr Elf32_Phdr
#endif

#if defined(__ISA_X86__)
#define EXPECT_TYPE EM_386
#elif defined(__ISA_MIPS32__)
#define EXPECT_TYPE EM_MIPS
#elif defined(__ISA_RISCV32__) || defined(__ISA_RISCV32E__) || defined(__ISA_RISCV64__)
#define EXPECT_TYPE EM_RISCV
// Navy's pinned elf.h predates the RISC-V psABI flags.
#ifndef EF_RISCV_RVE
#define EF_RISCV_RVE 0x0008
#endif
#else
#error unsupported ISA __ISA__
#endif

static uintptr_t align_down(uintptr_t x, uintptr_t a)
{
    return x & ~(a - 1);
}

static uintptr_t align_up(uintptr_t x, uintptr_t a)
{
    assert(a != 0 && (a & (a - 1)) == 0);
    assert(x <= UINTPTR_MAX - (a - 1));
    return (x + a - 1) & ~(a - 1);
}

/**
 * @brief Find the first mapped byte of the initial user stack.
 * @return The shared boundary used by the stack mapper and ELF loader.
 *         The guard occupies the page immediately below it.
 */
static uintptr_t user_stack_base(const AddrSpace *as)
{
    const uintptr_t user_start = (uintptr_t)as->area.start;
    const uintptr_t user_end = (uintptr_t)as->area.end;
    const uintptr_t stack_bytes = (uintptr_t)NANOS_STACK_PAGES * PGSIZE;

    assert(user_end >= user_start);
    assert(stack_bytes <= user_end - user_start);
    assert((user_start & (PGSIZE - 1)) == 0);
    assert((user_end & (PGSIZE - 1)) == 0);

    return user_end - stack_bytes;
}

static int stack_vector_count(char *const vector[])
{
    int count = 0;

    if (vector == NULL)
    {
        return 0;
    }

    while (vector[count] != NULL)
    {
        // The final array slot is reserved for the vector terminator.
        assert(count < USTACK_VECTOR_SLOTS - 1);
        count++;
    }

    return count;
}

static size_t stack_string_bytes(char *const vector[], int count)
{
    size_t total = 0;

    for (int i = 0; i < count; i++)
    {
        size_t length = strlen(vector[i]);

        assert(length < (size_t)-1);
        length++;
        assert(length <= (size_t)-1 - total);
        total += length;
    }

    return total;
}

static size_t checked_add_size(size_t left, size_t right)
{
    assert(right <= (size_t)-1 - left);
    return left + right;
}

/**
 * @brief Move the virtual and physical stack cursors down by the same byte count.
 * @pre Both cursors have enough space above their respective lower bounds.
 */
static void reserve_stack_bytes(uintptr_t *sp_va, uintptr_t va_base, uintptr_t *sp_pa, uintptr_t pa_base, size_t bytes)
{
    const uintptr_t amount = (uintptr_t)bytes;

    assert((size_t)amount == bytes);
    assert(*sp_va >= va_base && *sp_pa >= pa_base);
    assert(amount <= *sp_va - va_base);
    assert(amount <= *sp_pa - pa_base);

    *sp_va -= amount;
    *sp_pa -= amount;
}

static int elf_load_prot(uint32_t flags)
{
    return MMAP_READ | ((flags & PF_W) ? MMAP_WRITE : 0);
}

static bool read_at(int fd, size_t offset, void *destination, size_t size)
{
    // A failed seek can be any negative errno cast to size_t. Requiring the
    // exact position also catches backends which clamp a seek at EOF.
    return offset <= INTPTR_MAX && size <= INTPTR_MAX - offset && fs_lseek(fd, offset, SEEK_SET) == offset && fs_read(fd, destination, size) == size;
}

/**
 * @brief Save a single PT_TLS template for the initial thread and future threads.
 * @return Zero on success, -ENOEXEC for an invalid or unreadable template,
 *         or -ENOMEM if the initialiser cannot be allocated.
 */
static int load_tls(PCB *pcb, int fd, const Elf_Phdr *phdr)
{
    const size_t alignment = phdr->p_align ? phdr->p_align : 1;
    const size_t user_size = (uintptr_t)pcb->as.area.end - (uintptr_t)pcb->as.area.start;

    if (pcb->tls.alignment != 0 || alignment > PGSIZE || (alignment & (alignment - 1)) != 0 || phdr->p_memsz > user_size)
    {
        return -ENOEXEC;
    }

    pcb->tls.alignment = alignment;
    pcb->tls.memory_size = phdr->p_memsz;

    if (phdr->p_filesz != 0)
    {
        // The initial thread can modify its TLS immediately. Keep one
        // immutable copy independent of every live thread and of the fd.
        pcb->tls.initial = new_page(ROUNDUP(phdr->p_filesz, PGSIZE) / PGSIZE);
        if (pcb->tls.initial == NULL)
        {
            return -ENOMEM;
        }

        pcb->tls.file_size = phdr->p_filesz;
        if (!read_at(fd, phdr->p_offset, pcb->tls.initial, pcb->tls.file_size))
        {
            return -ENOEXEC;
        }
    }

    return 0;
}

static int record_user_page(uintptr_t address, void *page, int protection, void *out)
{
    (void)address;
    (void)protection;
    *(void **)out = page;
    return 0;
}

/**
 * @brief Load one PT_LOAD segment into a partially constructed process image.
 * @param pcb Destination image whose break tracks the highest segment end.
 * @param fd Open executable file.
 * @param phdr Segment header with a non-overflowing file range and p_filesz no larger than p_memsz.
 * @param entry ELF entry address.
 * @param[in,out] entry_mapped Set to true if this executable segment covers the entry instruction.
 * @return Zero on success, -ENOEXEC for a bad image or -ENOMEM for insufficient pages.
 */
static int load_mapped(PCB *pcb, int fd, const Elf_Phdr *phdr, uintptr_t entry, bool *entry_mapped)
{
    const uintptr_t user_va_base = (uintptr_t)pcb->as.area.start;
    const uintptr_t seg_va = (uintptr_t)phdr->p_vaddr;
    uintptr_t file_va_end;
    uintptr_t mem_va_end;
    const int prot = elf_load_prot(phdr->p_flags);

    // A zero-sized load segment has no image bytes or address-space effect.
    if (phdr->p_memsz == 0)
    {
        return 0;
    }

    // protect() copies kernel mappings into pcb->as. Validate this range
    // before page-table lookup so an ELF header can never make the loader
    // reuse and overwrite one of those inherited kernel pages.
    const size_t reserved = NANOS_STACK_RESERVED;
    if (!nanos_loader_load_range_fits(user_va_base, (uintptr_t)pcb->as.area.end, reserved, seg_va, phdr->p_memsz, &mem_va_end) ||
        !nanos_loader_checked_add_uintptr(seg_va, phdr->p_filesz, &file_va_end))
    {
        return -ENOEXEC;
    }

    if ((phdr->p_flags & PF_X) != 0 && entry >= seg_va && entry < mem_va_end && mem_va_end - entry >= NANOS_ENTRY_ALIGNMENT)
    {
        *entry_mapped = true;
    }

    // Track the maximum end address of all loadable segments.
    if (mem_va_end > pcb->max_brk)
    {
        pcb->max_brk = mem_va_end;
    }

    uintptr_t page_va_begin = align_down(seg_va, PGSIZE);
    uintptr_t page_va_end = align_up(mem_va_end, PGSIZE);

    assert(page_va_begin >= user_va_base);
    assert(page_va_end <= user_stack_base(&pcb->as) - PGSIZE);

    for (uintptr_t page_va = page_va_begin; page_va < page_va_end; page_va += PGSIZE)
    {
        // An address inside the user interval may still be reserved.
        // Only reuse pages already owned by this user image.
        void *page_pa = NULL;
        if (nanos_pagewalk_can_map_user_page(pcb->as.ptr, page_va))
        {
            if (free_page_count() < LOADER_PAGE_RESERVE)
            {
                return -ENOMEM;
            }

            page_pa = new_page(1);
            assert(page_pa != NULL);
            memset(page_pa, 0, PGSIZE);
            map(&pcb->as, (void *)page_va, page_pa, prot);
        }
        else
        {
            if (nanos_pagewalk_visit(pcb->as.ptr, page_va, page_va + PGSIZE, record_user_page, &page_pa) != 0 || page_pa == NULL)
            {
                return -ENOEXEC;
            }

            // Adjacent segments may share a page. Upgrade the same page to
            // preserve the bytes copied for the preceding segment.
            if (prot & MMAP_WRITE)
            {
                assert(nanos_pagewalk_unmap(pcb->as.ptr, page_va) == 0);
                map(&pcb->as, (void *)page_va, page_pa, MMAP_READ | MMAP_WRITE);
            }
        }

        // Copy only the intersection with the file-backed range to preserve
        // adjacent segments and leave the zero-filled tail intact.
        uintptr_t page_begin = page_va;
        uintptr_t page_end = page_va + PGSIZE;

        uintptr_t is = (page_begin > seg_va) ? page_begin : seg_va;
        uintptr_t ie = (page_end < file_va_end) ? page_end : file_va_end;

        if (is < ie)
        {
            size_t bytes = (size_t)(ie - is);
            size_t inpage_off = (size_t)(is - page_begin);
            size_t file_off = (size_t)phdr->p_offset + (size_t)(is - seg_va);

            if (!read_at(fd, file_off, (uint8_t *)page_pa + inpage_off, bytes))
            {
                return -ENOEXEC;
            }
        }
    }

    return 0;
}

/**
 * @brief Check the ELF ABI and load the segments required to start the executable.
 * @param pcb Fresh image. The caller owns its partially loaded state on failure.
 * @param fd Open executable, retained by the caller.
 * @param[out] entry Start address, published only after an executable segment covers it.
 * @return Zero on success or a negative loader error.
 */
static int load_image(PCB *pcb, int fd, uintptr_t *entry)
{
    Elf_Ehdr header;
    if (!read_at(fd, 0, &header, sizeof(header)) || memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 || header.e_ident[EI_CLASS] != ELF_CLASS ||
        header.e_ident[EI_DATA] != ELFDATA2LSB || header.e_machine != EXPECT_TYPE || header.e_type != ET_EXEC ||
        header.e_entry % NANOS_ENTRY_ALIGNMENT || header.e_phentsize != sizeof(Elf_Phdr) || !header.e_phnum || !header.e_phoff ||
        header.e_phoff > SIZE_MAX - (size_t)header.e_phnum * sizeof(Elf_Phdr))
    {
        return -ENOEXEC;
    }

#if EXPECT_TYPE == EM_RISCV
    // RV32 and RV32E share the machine ID and ELF class. Their syscall
    // numbers arrive in different registers, even for a binary without TLS.
    bool reduced_registers = (header.e_flags & EF_RISCV_RVE) != 0;
    if (reduced_registers != (NR_REGS == 16))
    {
        return -ENOEXEC;
    }
#endif

    bool entry_mapped = false;
    for (unsigned i = 0; i < header.e_phnum; i++)
    {
        Elf_Phdr phdr;
        if (!read_at(fd, header.e_phoff + i * sizeof(phdr), &phdr, sizeof(phdr)))
        {
            return -ENOEXEC;
        }

        if (phdr.p_type != PT_LOAD && phdr.p_type != PT_TLS)
        {
            continue;
        }

        if (phdr.p_filesz > phdr.p_memsz || !nanos_loader_checked_add_uintptr(phdr.p_offset, phdr.p_filesz, NULL))
        {
            return -ENOEXEC;
        }

        int result;
        if (phdr.p_type == PT_TLS)
        {
            result = load_tls(pcb, fd, &phdr);
        }
        else
        {
            result = load_mapped(pcb, fd, &phdr, header.e_entry, &entry_mapped);
        }

        if (result < 0)
        {
            return result;
        }
    }

    if (!entry_mapped)
    {
        return -ENOEXEC;
    }

    *entry = header.e_entry;
    return 0;
}

static int loader(PCB *pcb, const char *filename, uintptr_t *entry)
{
    Log("Load exec filename = %s", filename);
    const int fd = fs_open(filename, 0, 0);
    if (fd < 0)
    {
        return fd;
    }

    int result = load_image(pcb, fd, entry);
    assert(fs_close(fd) == 0);
    return result;
}

/**
 * @brief Build the crt0 argument block and strings in a contiguous physical stack.
 * @pre Both half-open ranges describe the same stack, and the argument and
 *      environment vectors fit the staging arrays and the reserved stack.
 * @return User virtual address of argc, followed by the NULL-terminated argv and envp vectors.
 */
static uintptr_t build_user_stack(uintptr_t ustack_va_base, uintptr_t ustack_va_end, uintptr_t ustack_pa_base, uintptr_t ustack_pa_end,
                                  char *const argv[], char *const envp[])
{
    char *argv_ptrs[USTACK_VECTOR_SLOTS];
    char *envp_ptrs[USTACK_VECTOR_SLOTS];
    const int argc = stack_vector_count(argv);
    const int envc = stack_vector_count(envp);
    const size_t argv_bytes = stack_string_bytes(argv, argc);
    const size_t envp_bytes = stack_string_bytes(envp, envc);
    const size_t string_bytes = checked_add_size(argv_bytes, envp_bytes);
    const size_t pointer_words = checked_add_size(checked_add_size((size_t)argc, (size_t)envc), 3u);
    uintptr_t expected_sp_va;
    uintptr_t expected_sp_pa;

    // The three extra words hold argc and both vector terminators. Check
    // the full layout before copying strings because physical writes can
    // cross into another allocation despite the virtual guard page.
    assert(nanos_loader_stack_layout_fits(ustack_va_base, ustack_va_end, string_bytes, pointer_words, &expected_sp_va));
    assert(nanos_loader_stack_layout_fits(ustack_pa_base, ustack_pa_end, string_bytes, pointer_words, &expected_sp_pa));

    uintptr_t sp_va = ustack_va_end;
    uintptr_t sp_pa = ustack_pa_end;

    // Write through physical addresses while the new root is inactive.
    // Save user virtual addresses for crt0 to dereference after trap return.
    for (int i = 0; i < argc; i++)
    {
        size_t len = strlen(argv[i]);

        assert(len < (size_t)-1);
        len++;
        reserve_stack_bytes(&sp_va, ustack_va_base, &sp_pa, ustack_pa_base, len);
        memcpy((void *)sp_pa, argv[i], len);
        argv_ptrs[i] = (char *)sp_va;
    }

    for (int i = 0; i < envc; i++)
    {
        size_t len = strlen(envp[i]);

        assert(len < (size_t)-1);
        len++;
        reserve_stack_bytes(&sp_va, ustack_va_base, &sp_pa, ustack_pa_base, len);
        memcpy((void *)sp_pa, envp[i], len);
        envp_ptrs[i] = (char *)sp_va;
    }

    // Align for pushing uintptr_t values.
    sp_va = align_down(sp_va, sizeof(uintptr_t));
    sp_pa = align_down(sp_pa, sizeof(uintptr_t));
    assert(sp_va >= ustack_va_base && sp_pa >= ustack_pa_base);

#define PUSH_U(v) \
    do \
    { \
        reserve_stack_bytes(&sp_va, ustack_va_base, &sp_pa, ustack_pa_base, sizeof(uintptr_t)); \
        *(uintptr_t *)sp_pa = (uintptr_t)(v); \
    } while (0)

    // envp NULL terminator
    PUSH_U(0);

    for (int i = envc - 1; i >= 0; i--)
        PUSH_U(envp_ptrs[i]);

    // argv NULL terminator
    PUSH_U(0);

    for (int i = argc - 1; i >= 0; i--)
        PUSH_U(argv_ptrs[i]);

    // argc at the bottom
    PUSH_U((uintptr_t)argc);

#undef PUSH_U

    assert(sp_va == expected_sp_va && sp_pa == expected_sp_pa);

    return sp_va;
}

int context_uload(PCB *pcb, const char *filename, char *const argv[], char *const envp[])
{
    if (free_page_count() < LOADER_PAGE_RESERVE)
    {
        return -ENOMEM;
    }

    protect(&pcb->as);
    uintptr_t entry;
    int result = loader(pcb, filename, &entry);
    if (result < 0)
    {
        return result;
    }

    // Leave a guard page between the initial stack and private mappings.
    uintptr_t ustack_va_end = (uintptr_t)pcb->as.area.end;
    uintptr_t ustack_va_base = user_stack_base(&pcb->as);

    // Keep space for page tables. Fragmentation can still prevent the
    // contiguous allocation required by the physical stack cursor.
    void *ustack_pa_base = free_page_count() >= NANOS_STACK_PAGES + LOADER_PAGE_RESERVE ? new_page(NANOS_STACK_PAGES) : NULL;
    if (ustack_pa_base == NULL)
    {
        return -ENOMEM;
    }

    memset(ustack_pa_base, 0, (size_t)NANOS_STACK_PAGES * PGSIZE);

    for (int i = 0; i < NANOS_STACK_PAGES; i++)
    {
        map(&pcb->as, (void *)(ustack_va_base + (uintptr_t)i * PGSIZE), (void *)((uintptr_t)ustack_pa_base + (uintptr_t)i * PGSIZE),
            MMAP_READ | MMAP_WRITE);
    }

    // Passing the mapped stack explicitly lets the leader allocate just TLS.
    // The stack remains part of the image even if the leader exits first.
    Thread *thread = pcb->leader;
    result = mm_thread_allocate(pcb, &thread->memory, ustack_va_base, NANOS_STACK_PAGES * PGSIZE, 0);
    if (result < 0)
    {
        return result;
    }

    uintptr_t ustack_pa_end = (uintptr_t)ustack_pa_base + (uintptr_t)NANOS_STACK_PAGES * PGSIZE;
    uintptr_t args_va = build_user_stack(ustack_va_base, ustack_va_end, (uintptr_t)ustack_pa_base, ustack_pa_end, argv, envp);

    // AM needs a kernel-owned trap frame even before this image is active.
    // crt0 receives the argument block, unlike a pthread entry function.
    thread->cp = ucontext(&pcb->as, thread->kernel_stack, (void *)entry);
    thread->cp->GPRSP = args_va;
    thread->cp->GPRx = args_va;
    return 0;
}
