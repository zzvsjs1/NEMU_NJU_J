#ifndef NEMU_DEVICE_GUEST_READ_H
#define NEMU_DEVICE_GUEST_READ_H

#include <isa.h>
#include <memory/paddr.h>

/* A virtual DMA source can straddle discontiguous physical pages. Never
 * return a host span beyond the current translation or the end of RAM. */
static inline bool device_guest_read_chunk(vaddr_t addr, size_t wanted, uint8_t **host, size_t *len)
{
    const size_t page_size = 4096u, page_mask = page_size - 1u;
    if (wanted == 0)
        return false;

    paddr_t paddr = 0;
    const int mmu = isa_mmu_check(addr, 1, MEM_TYPE_READ);

    if (mmu == MMU_DIRECT)
    {
        paddr = (paddr_t)addr;
    }
    else if (mmu == MMU_TRANSLATE)
    {
        const paddr_t ret = isa_mmu_translate(addr, 1, MEM_TYPE_READ);

        if ((ret & (paddr_t)page_mask) != MEM_RET_OK)
        {
            return false;
        }

        paddr = (ret & ~(paddr_t)page_mask) | (paddr_t)(addr & page_mask);
    }
    else
    {
        return false;
    }

    if (!in_pmem(paddr))
        return false;

    size_t chunk = page_size - (size_t)(addr & page_mask);
    const size_t available = CONFIG_MSIZE - (paddr - (paddr_t)CONFIG_MBASE);
    if (chunk > available)
        chunk = available;

    if (chunk > wanted)
    {
        chunk = wanted;
    }

    *host = guest_to_host(paddr);
    *len = chunk;
    return chunk > 0;
}

#endif
