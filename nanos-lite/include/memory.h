#ifndef __MEMORY_H__
#define __MEMORY_H__

#include <common.h>

#ifndef PGSIZE
// All current VME code assumes Sv32-style 4 KiB pages: Context stacks, page
// tables, ELF segment loading, and brk growth all round to this size.
#define PGSIZE 4096
#endif

#define PG_ALIGN __attribute((aligned(PGSIZE)))

void *new_page(size_t);
void free_page(void *page);
void retain_page(void *page);
size_t free_page_count(void);

enum { NANOS_MAX_MAPPINGS = 64 };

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

typedef union PCB PCB;

int mm_clone(PCB *child, const PCB *parent);
intptr_t mm_mmap(PCB *process, const void *request, size_t request_size);
int mm_munmap(PCB *process, uintptr_t address, size_t length);
void mm_retire(PCB *process);
void mm_reap_retired(Context *context);
void mm_flush_translations(void);

#endif
