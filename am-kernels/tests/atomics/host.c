#include <isa.h>
#include <difftest-def.h>
#include <memory/atomic.h>
#include <memory/paddr.h>
#include <utils.h>
#include <stdio.h>

#ifdef NDEBUG
#error "The host state replacement tests require assertions."
#endif

void init_mem(void);
void difftest_regcpy(void *dut, bool direction);

static void check_state_replacement(void)
{
    /* Reading the reference CPU preserves an LR reservation. Replacing its registers
     * must consume the reservation even if every incoming bit is identical. */
    const paddr_t addr = RESET_VECTOR + 128;
    AtomicAddress access;
    CPU_state saved;
    assert(atomic_resolve(addr, 4, true, &access) == ATOMIC_OK);
    paddr_write(addr, 4, 12);
    assert(pmem_load_reserved(&access) == 12);

    /* A failed comparison does not publish a store. A successful write of
     * the old bits must still invalidate the reservation. */
    assert(pmem_atomic(&access, ATOMIC_COMPARE_EXCHANGE, 17, 23) == 12);
    assert(pmem_has_reservation());
    assert(pmem_atomic(&access, ATOMIC_EXCHANGE, 12, 0) == 12);
    assert(!pmem_has_reservation());
    assert(pmem_load_reserved(&access) == 12);

    difftest_regcpy(&saved, DIFFTEST_TO_DUT);
    assert(pmem_store_conditional(&access, 13));
    assert(pmem_load_reserved(&access) == 13);
    difftest_regcpy(&saved, DIFFTEST_TO_REF);
    assert(!pmem_store_conditional(&access, 14));
    assert(paddr_read(addr, 4) == 13);
}

int main(void)
{
    init_mem();
    init_isa();
    check_state_replacement();
    puts("ATOMIC HOST STATE OK");
    return 0;
}
