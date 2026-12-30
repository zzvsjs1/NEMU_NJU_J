#include "debug.h"
#include <isa.h>
#include <memory/paddr.h>
#include <memory/vaddr.h>

#if defined(CONFIG_ISA_riscv32) || defined(CONFIG_RV64)
/*
 * Validate both pages before physical reads or writes. Scalar RISC-V instructions
 * check natural alignment first, but keeping this boundary complete also makes
 * split accesses report the faulting page without partially committing a store.
 */
static bool riscv_resolve_access_pages(vaddr_t addr, int len, int type, paddr_t *first, paddr_t *second, int *first_len, vaddr_fault_t *fault)
{
    assert(len > 0 && len <= (int)sizeof(word_t));
    const int remaining = PAGE_SIZE - (int)(addr & PAGE_MASK);
    *first_len = len < remaining ? len : remaining;

    RiscvAccess access = riscv_resolve_access(addr, *first_len, type);
    *first = access.physical;
    if (access.cause == INTR_EMPTY && *first_len < len)
    {
        addr += *first_len;
        access = riscv_resolve_access(addr, len - *first_len, type);
        *second = access.physical;
    }

    if (access.cause != INTR_EMPTY)
    {
        *fault = (vaddr_fault_t){.addr = addr, .cause = access.cause};
        return false;
    }

    return true;
}

bool vaddr_try_read(vaddr_t addr, int len, word_t *data, vaddr_fault_t *fault)
{
    if (isa_mmu_check(addr, len, MEM_TYPE_READ) == MMU_DIRECT)
    {
        *data = paddr_read((paddr_t)addr, len);
        return true;
    }

    paddr_t first = 0;
    paddr_t second = 0;
    int first_len = 0;

    if (!riscv_resolve_access_pages(addr, len, MEM_TYPE_READ, &first, &second, &first_len, fault))
    {
        return false;
    }

    if (first_len == len)
    {
        *data = paddr_read(first, len);
        return true;
    }

    word_t value = 0;

    for (int i = 0; i < len; i++)
    {
        const paddr_t byte_addr = i < first_len ? first + (paddr_t)i : second + (paddr_t)(i - first_len);
        value |= paddr_read(byte_addr, 1) << (i * 8);
    }

    *data = value;
    return true;
}

bool vaddr_try_write(vaddr_t addr, int len, word_t data, vaddr_fault_t *fault)
{
    if (isa_mmu_check(addr, len, MEM_TYPE_WRITE) == MMU_DIRECT)
    {
        paddr_write((paddr_t)addr, len, data);
        return true;
    }

    paddr_t first = 0;
    paddr_t second = 0;
    int first_len = 0;

    if (!riscv_resolve_access_pages(addr, len, MEM_TYPE_WRITE, &first, &second, &first_len, fault))
    {
        return false;
    }

    if (first_len == len)
    {
        paddr_write(first, len, data);
        return true;
    }

    for (int i = 0; i < len; i++)
    {
        const paddr_t byte_addr = i < first_len ? first + (paddr_t)i : second + (paddr_t)(i - first_len);
        paddr_write(byte_addr, 1, data >> (i * 8));
    }

    return true;
}
#endif

static void __attribute__((noreturn)) handle_translate_failure(int status, const char *caller)
{
#ifdef CONFIG_ISA_x86
    if (status == MEM_RET_FAIL)
    {
        x86_raise_page_fault();
    }
#endif

#ifdef CONFIG_ISA_mips32
    if (status == MEM_RET_FAIL)
    {
        mips32_raise_tlb_exception();
    }
#endif

    panic("%s: mmu translate failed", caller);
}

static paddr_t translated_paddr_or_panic(vaddr_t addr, int len, int type, const char *caller)
{
    paddr_t ret = isa_mmu_translate(addr, len, type);
    int st = mem_ret_status(ret);

    if (st != MEM_RET_OK)
    {
        handle_translate_failure(st, caller);
    }

    return mem_ret_pgaddr(ret) | (paddr_t)(addr & PAGE_MASK);
}

word_t vaddr_ifetch(vaddr_t addr, int len)
{
    int mmu = isa_mmu_check(addr, len, MEM_TYPE_IFETCH);

    if (mmu == MMU_DIRECT)
    {
        return paddr_read((paddr_t)addr, len);
    }

    if (mmu == MMU_TRANSLATE)
    {
        paddr_t ret = isa_mmu_translate(addr, len, MEM_TYPE_IFETCH);
        int st = mem_ret_status(ret);

        if (st == MEM_RET_OK)
        {
            paddr_t pg = mem_ret_pgaddr(ret);
            paddr_t pa = pg | (paddr_t)(addr & PAGE_MASK);
            return paddr_read(pa, len);
        }

        if (st == MEM_RET_CROSS_PAGE)
        {
            word_t data = 0;

            for (int i = 0; i < len; i++)
            {
                data |= vaddr_ifetch(addr + (vaddr_t)i, 1) << (i * 8);
            }

            return data;
        }

        handle_translate_failure(st, "vaddr_ifetch");
    }

    // MMU_FAIL or others
    panic("vaddr_ifetch: mmu check failed");
    return 0;
}

word_t vaddr_read(vaddr_t addr, int len)
{
    const int mmu = isa_mmu_check(addr, len, MEM_TYPE_READ);

    if (mmu == MMU_DIRECT)
    {
        return paddr_read((paddr_t)addr, len);
    }

    if (mmu == MMU_TRANSLATE)
    {
        paddr_t ret = isa_mmu_translate(addr, len, MEM_TYPE_READ);
        int status = mem_ret_status(ret);

        if (status == MEM_RET_OK)
        {
            paddr_t pg = mem_ret_pgaddr(ret);
            paddr_t pa = pg | (paddr_t)(addr & PAGE_MASK);
            return paddr_read(pa, len);
        }

        if (status == MEM_RET_CROSS_PAGE)
        {
            word_t data = 0;

            for (int i = 0; i < len; i++)
            {
                data |= vaddr_read(addr + (vaddr_t)i, 1) << (i * 8);
            }

            return data;
        }

        handle_translate_failure(status, "vaddr_read");
    }

    panic("vaddr_read: mmu check failed");
    return 0;
}

void vaddr_write(vaddr_t addr, int len, word_t data)
{
    int mmu = isa_mmu_check(addr, len, MEM_TYPE_WRITE);

    if (mmu == MMU_DIRECT)
    {
        paddr_write((paddr_t)addr, len, data);
        return;
    }

    if (mmu == MMU_TRANSLATE)
    {
        paddr_t ret = isa_mmu_translate(addr, len, MEM_TYPE_WRITE);
        int st = mem_ret_status(ret);

        if (st == MEM_RET_OK)
        {
            paddr_t pg = mem_ret_pgaddr(ret);
            paddr_t pa = pg | (paddr_t)(addr & PAGE_MASK);
            paddr_write(pa, len, data);
            return;
        }

        if (st == MEM_RET_CROSS_PAGE)
        {
            int first_len = PAGE_SIZE - (int)(addr & PAGE_MASK);
            int second_len = len - first_len;
            paddr_t first_pa = translated_paddr_or_panic(addr, first_len, MEM_TYPE_WRITE, "vaddr_write");
            paddr_t second_pa = translated_paddr_or_panic(addr + (vaddr_t)first_len, second_len, MEM_TYPE_WRITE, "vaddr_write");

            paddr_write(first_pa, first_len, data);
            paddr_write(second_pa, second_len, data >> (first_len * 8));
            return;
        }

        handle_translate_failure(st, "vaddr_write");
    }

    assert(0 && "vaddr_write: mmu check failed");
}
