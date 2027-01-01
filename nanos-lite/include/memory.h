/// @file
/// @brief Physical page ownership, user address spaces and per-thread mappings.

#pragma once

#include <common.h>

#ifndef PGSIZE
// All supported AM page tables use 4 KiB base pages. Stack reservations,
// ELF segments and brk growth must use that same alignment.
#define PGSIZE 4096
#endif

#define PG_ALIGN __attribute((aligned(PGSIZE)))

/**
 * @brief Allocate a contiguous run of physical pages without clearing it.
 *
 * Each page starts with one reference and must be released individually.
 * @return The first page, or NULL for a zero count or no suitable run.
 */
void *new_page(size_t);

/**
 * @brief Drop one reference and allow reuse when the last owner releases the page.
 * @param page Base of a live physical page, or NULL for a no-op.
 */
void free_page(void *page);

/**
 * @brief Acquire another reference to a live physical page.
 * @param page Page base shared with another owner, such as a memory-file mapping.
 */
void retain_page(void *page);

/** @brief Return the number of free physical pages, regardless of fragmentation. */
size_t free_page_count(void);

/** @brief Return the largest number of pages in use simultaneously since initialisation. */
size_t peak_page_count(void);

/**
 * @brief Check the page budget for a contiguous virtual range in an existing address space.
 * @param bytes Page-aligned length excluding any unmapped guard.
 * @return True if free pages cover the data and a conservative page-table allowance.
 * @note This check reserves no pages and does not inspect the target virtual addresses.
 */
bool mm_mapping_pages_available(size_t bytes);

/// Address constraints shared by the ELF loader, heap and virtual memory manager.
enum
{
#if defined(__ISA_X86__)
    NANOS_ENTRY_ALIGNMENT = 1, ///< IA-32 entry points can start at any byte.
#else
    NANOS_ENTRY_ALIGNMENT = 4, ///< The supported RISC-V and MIPS profiles use four-byte instructions.
#endif
    /// Per-process slots shared by mmap ranges and thread stack/TLS arenas.
    /// Unmapping the middle of a range needs one additional slot.
    NANOS_MAX_MAPPINGS = 64,
    NANOS_STACK_PAGES = 8, ///< Mapped pages at the top of user space for the initial thread.
    /// Bytes excluded from brk and mmap, including one unmapped guard page below the stack.
    NANOS_STACK_RESERVED = (NANOS_STACK_PAGES + 1) * PGSIZE,
};

/// One owned virtual range. A shared range holds one memory-file reference
/// and a separate page reference for each installed leaf.
typedef struct
{
    uintptr_t start; ///< Page-aligned virtual base, including any thread guard.
    size_t length;   ///< Reserved bytes, or zero for a vacant slot.
    size_t offset;   ///< File offset for a shared range or guard bytes for a thread arena.
    void *object;    ///< Retained memory file for a shared range, otherwise NULL.
    int protection;  ///< AM access flags for the mapped pages.
    int flags;       ///< Mapping kind, including the kernel-only VM_THREAD tag.
} NanosMapping;

typedef struct PCB PCB;

/// Immutable PT_TLS initialiser shared across fork. Each thread receives
/// a private copy of the file bytes followed by a zero-filled tail.
typedef struct
{
    void *initial;      ///< Kernel-owned pages, or NULL for an empty initialiser.
    size_t file_size;   ///< Initialised bytes copied from the ELF file.
    size_t memory_size; ///< Total TLS bytes before alignment and page rounding.
    size_t alignment;   ///< Power-of-two alignment in bytes, or zero when PT_TLS is absent.
} TlsTemplate;

/// User addresses needed to resume a thread and release its private mappings.
typedef struct
{
    uintptr_t arena;                ///< VM_THREAD start, or zero if no private arena was needed.
    uintptr_t stack;                ///< Lowest usable stack address, excluding the guard.
    size_t stack_size;              ///< Usable stack bytes, including any kernel rounding.
    uintptr_t pointer;              ///< Base of the private TLS copy, or zero without TLS.
    volatile uint32_t *cancel_word; ///< Optional cancellation flag bound inside this thread's static TLS.
} ThreadMemory;

/**
 * @brief Set up a thread's stack and private TLS in the target address space.
 * @param process Owner of the address space and TLS template.
 * @param[out] memory Thread addresses, valid on success.
 * @param stack Existing stack base, or zero to allocate a stack with the requested guard.
 * @param size Requested usable stack bytes.
 * @param guard Requested guard bytes. Only kernel-managed stacks receive a guard.
 * @return Zero on success or -ENOMEM if the reservation cannot be made.
 */
int mm_thread_allocate(PCB *process, ThreadMemory *memory, uintptr_t stack, size_t size, size_t guard);

/** @brief Release the private arena and clear the thread record, leaving any supplied stack to its owner. */
void mm_thread_release(PCB *process, ThreadMemory *memory);

/**
 * @brief Check that every page touched by a buffer grants the requested AM access flags.
 * @return True for an empty buffer or an accessible range in the current process.
 */
bool user_buffer_valid(uintptr_t address, size_t length, int protection);

/**
 * @brief Clone a process image for fork, copying private pages and retaining shared ones.
 * @param[out] child Destination PCB with no active image.
 * @param parent Source process whose virtual addresses must be preserved.
 * @param caller Identifies the calling thread's arena, if any, to keep protected in the child.
 * @return Zero on success or -ENOMEM if the conservative copy budget exceeds free memory.
 */
int mm_clone(PCB *child, const PCB *parent, const ThreadMemory *caller);

/**
 * @brief Map a shared memory file or private zero-filled pages in a process.
 * @param process Destination address space.
 * @param request Readable NanosMmapRequest record. Its address field is a placement hint.
 * @param request_size Size of the ABI record in bytes.
 * @return The mapped virtual base or a negative error code.
 */
intptr_t mm_mmap(PCB *process, const void *request, size_t request_size);

/**
 * @brief Remove portions of mmap ranges, ignoring holes and rejecting thread arenas.
 * @param process Owner of the mappings.
 * @param address Page-aligned start of the range.
 * @param length Non-zero byte count rounded up to whole pages.
 * @return Zero on success, -EINVAL for an invalid range or -ENOMEM if a split needs an unavailable slot.
 */
int mm_munmap(PCB *process, uintptr_t address, size_t length);

/** @brief Immediately discard an incomplete image that has never been active. */
void mm_destroy_image(PCB *process);

/** @brief Detach an image and defer freeing its page tables until a different root is active. */
void mm_retire(PCB *process);

/**
 * @brief Reclaim retired images whose page tables are no longer in use.
 * @param context Incoming trap frame. A missing root leaves all images pending.
 */
void mm_reap_retired(Context *context);

/** @brief Invalidate cached address translations on the current CPU after page-table edits. */
void mm_flush_translations(void);
