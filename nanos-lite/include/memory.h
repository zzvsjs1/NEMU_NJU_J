#pragma once

#include <common.h>

#ifndef PGSIZE
// All supported AM page tables use 4 KiB base pages. Stack reservations,
// ELF segments and brk growth must use that same alignment.
#define PGSIZE 4096
#endif

#define PG_ALIGN __attribute((aligned(PGSIZE)))

void *new_page(size_t);
void free_page(void *page);
void retain_page(void *page);
size_t free_page_count(void);
size_t peak_page_count(void);

/* Preflight a contiguous, page-aligned virtual range in an existing address space. */
bool mm_mapping_pages_available(size_t bytes);

/* The supported RISC-V and MIPS profiles use four-byte instructions.
 * IA-32 entry points can start at any byte. */
enum
{
#if defined(__ISA_X86__)
    NANOS_ENTRY_ALIGNMENT = 1,
#else
    NANOS_ENTRY_ALIGNMENT = 4,
#endif
    /* Per-process slots shared by mmap ranges and thread stack/TLS arenas.
     * Unmapping the middle of a range needs one additional slot. */
    NANOS_MAX_MAPPINGS = 64,
    /* The initial thread gets 32 KiB at the top of user space. Keep one
     * unmapped guard page below it, outside both brk and mmap. */
    NANOS_STACK_PAGES = 8,
    NANOS_STACK_RESERVED = (NANOS_STACK_PAGES + 1) * PGSIZE,
};

/*
 * A mapping records one owned virtual range. Shared mappings also own one
 * memory-file reference and one reference for each mapped page.
 */
typedef struct
{
    uintptr_t start;
    size_t length;
    size_t offset;
    void *object;
    int protection;
    int flags;
} NanosMapping;

typedef struct PCB PCB;

/* The ELF initialiser is immutable. Fork shares these kernel-owned pages,
 * while each thread gets a fresh copy and its own zero-filled tail. */
typedef struct
{
    void *initial;
    size_t file_size;
    size_t memory_size;
    size_t alignment;
} TlsTemplate;

typedef struct
{
    uintptr_t arena;
    uintptr_t stack;
    size_t stack_size;
    uintptr_t pointer;
    /* Optional user virtual address inside this thread's static TLS. */
    volatile uint32_t *cancel_word;
} ThreadMemory;

int mm_thread_allocate(PCB *process, ThreadMemory *memory, uintptr_t stack, size_t size, size_t guard);
void mm_thread_release(PCB *process, ThreadMemory *memory);
bool user_buffer_valid(uintptr_t address, size_t length, int protection);

int mm_clone(PCB *child, const PCB *parent, const ThreadMemory *caller);
intptr_t mm_mmap(PCB *process, const void *request, size_t request_size);
int mm_munmap(PCB *process, uintptr_t address, size_t length);
void mm_destroy_image(PCB *process);
void mm_retire(PCB *process);
void mm_reap_retired(Context *context);
void mm_flush_translations(void);
