#ifndef __MEMORY_VADDR_H__
#define __MEMORY_VADDR_H__

#include <common.h>

word_t vaddr_ifetch(vaddr_t addr, int len);
word_t vaddr_read(vaddr_t addr, int len);
void vaddr_write(vaddr_t addr, int len, word_t data);

#if defined(CONFIG_ISA_riscv32) || defined(CONFIG_RV64)
/*
 * Checked architectural accesses leave trap entry to the executing instruction.
 * On failure, read output and memory are unchanged; fault identifies the first
 * failing virtual address, which can differ from addr for a split access.
 */
typedef struct
{
    word_t cause;
    vaddr_t addr;
} vaddr_fault_t;

bool vaddr_try_read(vaddr_t addr, int len, word_t *data, vaddr_fault_t *fault);
bool vaddr_try_write(vaddr_t addr, int len, word_t data, vaddr_fault_t *fault);
#endif

#define PAGE_SHIFT 12
#define PAGE_SIZE (1ul << PAGE_SHIFT)
#define PAGE_MASK (PAGE_SIZE - 1)

/*
 * isa_mmu_translate() packs a page-aligned physical page address with a small
 * status code in the low PAGE_MASK bits.  Splitting those two parts here keeps
 * the virtual-memory users from depending on the exact bit layout directly.
 */
static inline int mem_ret_status(paddr_t ret)
{
    return (int)(ret & (paddr_t)PAGE_MASK);
}

static inline paddr_t mem_ret_pgaddr(paddr_t ret)
{
    return (paddr_t)(ret & ~(paddr_t)PAGE_MASK);
}

#endif
