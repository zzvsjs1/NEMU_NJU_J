#include <isa.h>
#include <memory/atomic.h>
#include <memory/paddr.h>
#include <memory/vaddr.h>

/* One emulated CPU owns a single physical reservation. A zero length means
 * no reservation, irrespective of stale address or value fields. */
static struct
{
    paddr_t addr;
    int len;
    uint64_t value;
} reservation;

#ifndef CONFIG_TARGET_AM
static uint64_t native_ops, serial_ops, sc_successes, sc_failures;
#endif

/* Check write permission even when SC has already lost its reservation. */
AtomicStatus atomic_resolve(vaddr_t addr, int len, bool write, AtomicAddress *access)
{
    assert((len == 4 || len == 8) && (addr & (len - 1)) == 0);
    const int type = write ? MEM_TYPE_WRITE : MEM_TYPE_READ;
    const int mode = isa_mmu_check(addr, len, type);
    paddr_t physical;

    if (mode == MMU_DIRECT)
    {
        physical = addr;
    }
    else if (mode == MMU_TRANSLATE)
    {
#ifdef CONFIG_ISA_riscv32
        const paddr_t page = riscv32_mmu_translate_atomic(addr, len, type);
#else
        const paddr_t page = isa_mmu_translate(addr, len, type);
#endif

        if ((page & PAGE_MASK) != MEM_RET_OK)
            return (page & PAGE_MASK) == MEM_RET_ACCESS_FAULT ? ATOMIC_ACCESS_FAULT : ATOMIC_PAGE_FAULT;

        physical = page | (addr & PAGE_MASK);
    }
    else
    {
        return ATOMIC_ACCESS_FAULT;
    }

    if (!in_pmem_range(physical, len))
        return ATOMIC_ACCESS_FAULT;

    *access = (AtomicAddress){.addr = physical, .len = len};
    return ATOMIC_OK;
}

/* Width is applied before comparison. Flipping the sign bit maps two's
 * complement order onto unsigned order, including the most negative value. */
static uint64_t updated_value(AtomicOp op, int len, uint64_t old, uint64_t value)
{
    const uint64_t sign = UINT64_C(1) << (len * 8 - 1);
    const uint64_t mask = sign | (sign - 1);
    value &= mask;

    switch (op)
    {
    case ATOMIC_EXCHANGE:
    case ATOMIC_COMPARE_EXCHANGE:
        return value;
    case ATOMIC_ADD:
        return (old + value) & mask;
    case ATOMIC_AND:
        return old & value;
    case ATOMIC_OR:
        return old | value;
    case ATOMIC_XOR:
        return old ^ value;
    case ATOMIC_MIN:
        return (old ^ sign) < (value ^ sign) ? old : value;
    case ATOMIC_MAX:
        return (old ^ sign) > (value ^ sign) ? old : value;
    case ATOMIC_MINU:
        return old < value ? old : value;
    case ATOMIC_MAXU:
        return old > value ? old : value;
    default:
        panic("invalid atomic operation %d", op);
    }
}

#if defined(__x86_64__) && !defined(CONFIG_TARGET_AM)
/* Generate fixed-width builtins, avoiding libatomic and unaligned host
 * accesses. Sequential consistency covers every aq/rl combination.
 * Recompute from the newly observed value after a failed compare-exchange. */
#define DEFINE_NATIVE_ATOMIC(type, name) \
    static uint64_t name(type *ptr, AtomicOp op, type value, type expected) \
    { \
        if (op == ATOMIC_LOAD) \
            return __atomic_load_n(ptr, __ATOMIC_SEQ_CST); \
\
        if (op == ATOMIC_EXCHANGE) \
            return __atomic_exchange_n(ptr, value, __ATOMIC_SEQ_CST); \
\
        if (op == ATOMIC_ADD) \
            return __atomic_fetch_add(ptr, value, __ATOMIC_SEQ_CST); \
\
        if (op == ATOMIC_COMPARE_EXCHANGE) \
        { \
            __atomic_compare_exchange_n(ptr, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
            return expected; \
        } \
\
        type old = __atomic_load_n(ptr, __ATOMIC_SEQ_CST); \
        for (;;) \
        { \
            type next = updated_value(op, sizeof(type), old, value); \
            if (__atomic_compare_exchange_n(ptr, &old, next, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) \
                return old; \
        } \
    }

DEFINE_NATIVE_ATOMIC(uint32_t, atomic_u32)
DEFINE_NATIVE_ATOMIC(uint64_t, atomic_u64)
#undef DEFINE_NATIVE_ATOMIC
#endif

/* A failed comparison has no store. A successful same-value store still
 * invalidates other users of the physical range. */
static bool commits_store(AtomicOp op, uint64_t old, uint64_t expected)
{
    return op != ATOMIC_LOAD && (op != ATOMIC_COMPARE_EXCHANGE || old == expected);
}

static uint64_t execute_atomic(const AtomicAddress *access, AtomicOp op, uint64_t value, uint64_t expected)
{
    uint8_t *ptr = guest_to_host(access->addr);
    const int len = access->len;
#if defined(__x86_64__) && !defined(CONFIG_TARGET_AM)
    if (((uintptr_t)ptr & (len - 1)) == 0)
    {
        native_ops++;
        if (len == 4)
            return atomic_u32((uint32_t *)ptr, op, value, expected);

        return atomic_u64((uint64_t *)ptr, op, value, expected);
    }
#endif

    /* The single CPU owns all guest PMEM writes and polls devices between
     * instructions. This serialises the fallback on other hosts. */
    IFNDEF(CONFIG_TARGET_AM, serial_ops++);
    uint64_t old = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy(&old, ptr, len);

    if (commits_store(op, old, expected))
    {
        uint64_t next = updated_value(op, len, old, value);
        memcpy(ptr, &next, len);
    }

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return old;
}

uint64_t pmem_atomic(const AtomicAddress *access, AtomicOp op, uint64_t operand, uint64_t expected)
{
    if (access->len == 4)
        expected = (uint32_t)expected;

    const uint64_t old = execute_atomic(access, op, operand, expected);
#ifdef CONFIG_MTRACE
    /* SC is a conditional store in the guest. Its host comparison does
     * not constitute a second guest load after LR. */
    if (op != ATOMIC_COMPARE_EXCHANGE)
        pmem_trace(access->addr, access->len, old, false);
#endif

    if (commits_store(op, old, expected))
    {
        IFDEF(CONFIG_MTRACE, pmem_trace(access->addr, access->len, updated_value(op, access->len, old, operand), true));
        paddr_written(access->addr, access->len);
    }

    return old;
}

bool pmem_has_reservation(void)
{
    return reservation.len != 0;
}

void pmem_clear_reservation(void)
{
    reservation.len = 0;
}

void pmem_invalidate_reservation(paddr_t addr, size_t len)
{
    if (likely(!pmem_has_reservation()) || !len)
        return;

    /* Subtract the lower start address to avoid wrapping an end address.
     * Even a same-value write or A -> B -> A sequence breaks the pair. */
    const bool overlap = addr <= reservation.addr ? reservation.addr - addr < len : addr - reservation.addr < (paddr_t)reservation.len;
    if (overlap)
        pmem_clear_reservation();
}

uint64_t pmem_load_reserved(const AtomicAddress *access)
{
    reservation.value = pmem_atomic(access, ATOMIC_LOAD, 0, 0);
    reservation.addr = access->addr;
    reservation.len = access->len;
    return reservation.value;
}

bool pmem_store_conditional(const AtomicAddress *access, uint64_t value)
{
    /* Consume even a mismatched reservation. Comparing the loaded bits is a
     * final host check, never a substitute for invalidating overlapping writes. */
    const bool matches = reservation.len == access->len && reservation.addr == access->addr;
    const uint64_t expected = reservation.value;
    pmem_clear_reservation();

    const bool stored = matches && pmem_atomic(access, ATOMIC_COMPARE_EXCHANGE, value, expected) == expected;
#ifndef CONFIG_TARGET_AM
    if (stored)
        sc_successes++;
    else
        sc_failures++;
#endif

    return stored;
}

void pmem_atomic_stats(void)
{
#ifndef CONFIG_TARGET_AM
    const char *enabled = getenv("NEMU_ATOMIC_STATS");
    if (enabled && strcmp(enabled, "1") == 0)
        Log("atomics: native=%" PRIu64 " serial=%" PRIu64 " sc_success=%" PRIu64 " sc_failure=%" PRIu64, native_ops, serial_ops, sc_successes,
            sc_failures);
#endif
}
