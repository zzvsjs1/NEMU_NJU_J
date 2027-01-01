/// @file
/// @brief Page-bounded reads of guest memory for emulated devices.

#pragma once

#include <isa.h>
#include <memory/paddr.h>

/**
 * @brief Resolve a readable prefix of a guest DMA source in the current address space.
 *
 * Successive virtual pages can map to unrelated physical pages. Call again
 * at the next guest address before copying any remaining bytes.
 *
 * @param addr First guest virtual address to read.
 * @param wanted Number of bytes still required.
 * @param[out] host Borrowed pointer into guest RAM on success.
 * @param[out] len Bytes available before the request, page or RAM ends.
 * @return True for a non-empty span. Ignore both outputs on failure.
 */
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

        // The translator uses the low bits for status. Recover the byte
        // offset from the original virtual address after checking them.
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
