#include <memory/host.h>
#include <memory/atomic.h>
#include <memory/paddr.h>
#include <device/mmio.h>
#include <isa.h>
#if defined(CONFIG_ISA_riscv32) || defined(CONFIG_ISA_riscv64) || defined(CONFIG_ISA_x86)
#include <isa-jit.h>
#endif

#include <utils.h>

#if defined(CONFIG_PMEM_MALLOC)
static uint8_t *pmem = NULL;
#else
static uint8_t pmem[CONFIG_MSIZE] PG_ALIGN = {};
#endif

static inline uint8_t *pmem_host_addr(paddr_t paddr)
{
    return pmem + (paddr - (paddr_t)CONFIG_MBASE);
}

uint8_t *guest_to_host(paddr_t paddr)
{
    return pmem_host_addr(paddr);
}

paddr_t host_to_guest(uint8_t *haddr)
{
    return haddr - pmem + CONFIG_MBASE;
}

static void pmem_write(paddr_t addr, int len, word_t data)
{
    IFDEF(CONFIG_MTRACE, pmem_trace(addr, len, data, true));
    host_write(pmem_host_addr(addr), len, data);
}

void init_mem()
{
#if defined(CONFIG_PMEM_MALLOC)
    pmem = malloc(CONFIG_MSIZE);
    assert(pmem);
#endif

    IFDEF(CONFIG_MEM_RANDOM, memset(pmem, rand(), CONFIG_MSIZE));
    Log("physical memory area [" FMT_PADDR ", " FMT_PADDR "]", (paddr_t)CONFIG_MBASE, (paddr_t)CONFIG_MBASE + CONFIG_MSIZE);
}

#ifdef CONFIG_MTRACE
void pmem_trace(paddr_t addr, int len, word_t data, bool write)
{
    /* The exclusive end of a full RV32 trace is one past UINT32_MAX. */
    const uint64_t end = CONFIG_MTRACE_END;
    if (addr >= CONFIG_MTRACE_START && addr < end && (uint64_t)len <= end - addr)
    {
        log_write("mtrace %-5s pc=" FMT_WORD " addr=" FMT_PADDR " len=%d data=" FMT_WORD "\n", write ? "write" : "read", cpu.pc, addr, len, data);
    }
}
#endif

static word_t pmem_read(paddr_t addr, int len)
{
    const word_t data = host_read(pmem_host_addr(addr), len);
    IFDEF(CONFIG_MTRACE, pmem_trace(addr, len, data, false));
    return data;
}

uint32_t pmem_read32(paddr_t addr)
{
    return pmem_read(addr, sizeof(uint32_t));
}

#ifdef CONFIG_ISA64
uint64_t pmem_read64(paddr_t addr)
{
    return pmem_read(addr, sizeof(uint64_t));
}
#endif

word_t paddr_read(paddr_t addr, int len)
{
    if (likely(in_pmem_range(addr, len)))
    {
        return pmem_read(addr, len);
    }

    MUXDEF(CONFIG_DEVICE, return mmio_read(addr, len),
           panic("address = " FMT_PADDR " is out of bound of pmem [" FMT_PADDR ", " FMT_PADDR ") at pc = " FMT_WORD, addr, (paddr_t)CONFIG_MBASE,
                 (paddr_t)CONFIG_MBASE + CONFIG_MSIZE, cpu.pc));
}

/* Regular stores, atomic updates and DMA must all publish the same physical
 * byte range after committing it. A same-value write also breaks a reservation. */
void paddr_written(paddr_t addr, size_t len)
{
    pmem_invalidate_reservation(addr, len);
#if defined(CONFIG_ISA_riscv32) || defined(CONFIG_ISA_riscv64) || defined(CONFIG_ISA_x86)
    if (unlikely(isa_jit_invalidation_active))
    {
        /* Bulk reference and DMA writes carry size_t byte counts. The JIT
         * takes an int, so discard the cache if a range cannot be represented. */
        if (unlikely(len > INT32_MAX))
        {
            isa_jit_flush_all();
            return;
        }

#ifdef CONFIG_ISA_x86
        if (unlikely(isa_jit_may_invalidate_paddr(addr, (int)len)))
#endif
            isa_jit_invalidate_paddr(addr, (int)len);
    }
#endif
}

void paddr_write(paddr_t addr, int len, word_t data)
{
    if (likely(in_pmem_range(addr, len)))
    {
        pmem_write(addr, len, data);
        paddr_written(addr, len);
        return;
    }

    MUXDEF(CONFIG_DEVICE, mmio_write(addr, len, data),
           panic("address = " FMT_PADDR " is out of bound of pmem [" FMT_PADDR ", " FMT_PADDR ") at pc = " FMT_WORD, addr, (paddr_t)CONFIG_MBASE,
                 (paddr_t)CONFIG_MBASE + CONFIG_MSIZE, cpu.pc));
}

void paddr_write_no_jit_invalidate(paddr_t addr, int len, word_t data)
{
    if (likely(in_pmem_range(addr, len)))
    {
        pmem_write(addr, len, data);
        pmem_invalidate_reservation(addr, len);
        return;
    }

    paddr_write(addr, len, data);
}
