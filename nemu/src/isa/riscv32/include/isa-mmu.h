#ifndef __RISCV_ISA_MMU_H__
#define __RISCV_ISA_MMU_H__

#include <memory/paddr.h>
#include <memory/vaddr.h>

/*
 * Determine the privilege used for data access checks.  Instruction fetch uses
 * current privilege directly; loads/stores in M-mode can instead use MPP when
 * mstatus.MPRV is set.
 */
static inline word_t riscv_effective_mem_priv(int type)
{
    if (type == MEM_TYPE_IFETCH)
    {
        return cpu.prvi;
    }

    if (cpu.prvi == RISCV_PRIV_M && (cpu.csr.mstatus & RISCV_MSTATUS_MPRV) != 0)
    {
        return (cpu.csr.mstatus & RISCV_MSTATUS_MPP_MASK) >> RISCV_MSTATUS_MPP_SHIFT;
    }

    return cpu.prvi;
}

/* Called for each architectural access. An unsupported RV64 satp mode must
 * fail before the privilege shortcut, even for an M-mode access. */
static inline int isa_mmu_check(vaddr_t vaddr, int len, int type)
{
    (void)vaddr;
    (void)len;

#ifdef CONFIG_RV64
    const word_t mode = (cpu.csr.satp & RISCV64_SATP_MODE_MASK) >> RISCV64_SATP_MODE_SHIFT;
    if (mode != RISCV_SATP_MODE_BARE && mode != RISCV64_SATP_MODE_SV39)
    {
        return MMU_FAIL;
    }
#else
    const word_t mode = cpu.csr.satp & RISCV32_SATP_MODE_MASK;
#endif

    if (likely(mode == RISCV_SATP_MODE_BARE || riscv_effective_mem_priv(type) == RISCV_PRIV_M))
    {
        return MMU_DIRECT;
    }

    return MMU_TRANSLATE;
}

typedef struct
{
    paddr_t physical;
    word_t cause;
} RiscvAccess;

/* Resolve one page without changing trap CSRs or the caller's next PC. */
static inline RiscvAccess riscv_resolve_access(vaddr_t addr, int len, int type)
{
    const int mmu = isa_mmu_check(addr, len, type);

    if (mmu == MMU_DIRECT)
    {
        return (RiscvAccess){.physical = (paddr_t)addr, .cause = INTR_EMPTY};
    }

    if (mmu == MMU_TRANSLATE)
    {
        const paddr_t ret = isa_mmu_translate(addr, len, type);
        if (mem_ret_status(ret) == MEM_RET_OK)
        {
            return (RiscvAccess){.physical = mem_ret_pgaddr(ret) | (addr & PAGE_MASK), .cause = INTR_EMPTY};
        }

        /* A failed physical PTE read is an access fault for the original
         * operation. An invalid or disallowed PTE remains a page fault. */
        if (mem_ret_status(ret) == MEM_RET_ACCESS_FAULT)
        {
            const word_t cause = type == MEM_TYPE_IFETCH ? RISCV_CAUSE_INST_ACCESS_FAULT
                                                         : (type == MEM_TYPE_WRITE ? RISCV_CAUSE_STORE_ACCESS_FAULT : RISCV_CAUSE_LOAD_ACCESS_FAULT);
            return (RiscvAccess){.cause = cause};
        }
    }

    const word_t cause =
        type == MEM_TYPE_IFETCH ? RISCV_CAUSE_INST_PAGE_FAULT : (type == MEM_TYPE_WRITE ? RISCV_CAUSE_STORE_PAGE_FAULT : RISCV_CAUSE_LOAD_PAGE_FAULT);
    return (RiscvAccess){.cause = cause};
}

/* A fixed-width aligned instruction lies on a single page. Only PMEM is
 * executable. Do not consume MMIO input while compiling or fetching code. */
static inline RiscvAccess riscv_resolve_ifetch(vaddr_t pc)
{
    if (unlikely(pc & RISCV_IALIGN_32_MASK))
    {
        return (RiscvAccess){.cause = RISCV_CAUSE_INST_ADDR_MISALIGNED};
    }

    RiscvAccess access = riscv_resolve_access(pc, RISCV_BASE_INSN_BYTES, MEM_TYPE_IFETCH);
    if (access.cause == INTR_EMPTY && !in_pmem_range(access.physical, RISCV_BASE_INSN_BYTES))
    {
        access.cause = RISCV_CAUSE_INST_ACCESS_FAULT;
    }

    return access;
}

#endif
