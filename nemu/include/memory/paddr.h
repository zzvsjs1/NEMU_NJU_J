#ifndef __MEMORY_PADDR_H__
#define __MEMORY_PADDR_H__

#include <common.h>

#define RESET_VECTOR (CONFIG_MBASE + CONFIG_PC_RESET_OFFSET)

/* convert the guest physical address in the guest program to host virtual address in NEMU */
uint8_t *guest_to_host(paddr_t paddr);
/* convert the host virtual address in NEMU to guest physical address in the guest program */
paddr_t host_to_guest(uint8_t *haddr);

static inline bool in_pmem(paddr_t addr)
{
    /* The exclusive upper bound may be 2^32 on RV32. Compare offsets
     * so the last physical page remains accessible at that boundary. */
    return addr >= CONFIG_MBASE && addr - (paddr_t)CONFIG_MBASE < CONFIG_MSIZE;
}

static inline bool in_pmem_range(paddr_t addr, int len)
{
    if (len <= 0)
    {
        return false;
    }

    const paddr_t end = addr + (paddr_t)len - 1u;
    return end >= addr && in_pmem(addr) && in_pmem(end);
}

word_t paddr_read(paddr_t addr, int len);

#ifdef CONFIG_MTRACE
void pmem_trace(paddr_t addr, int len, word_t data, bool write);
#endif

/* Fetch and page-table walks validate the full, naturally aligned RAM
 * word before reading it. A failed check must fault without touching MMIO. */
uint32_t pmem_read32(paddr_t addr);
#ifdef CONFIG_ISA64
uint64_t pmem_read64(paddr_t addr);
#endif

/* Notify the CPU and JIT after a store, including writes made via guest_to_host(). */
void paddr_written(paddr_t addr, size_t len);
void paddr_write(paddr_t addr, int len, word_t data);
void paddr_write_no_jit_invalidate(paddr_t addr, int len, word_t data);

#endif
